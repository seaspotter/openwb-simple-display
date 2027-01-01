#include "openwb_mqtt.h"

#include <PubSubClient.h>
#include <Stream.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <cstdio>
#include <cstring>

#include "config/config_store.h"
#include "openwb_graph_parse.h"
#include "openwb_mqtt_topics.h"
#include "state/app_state.h"
#include "util/logging.h"

// This file is ESP-only (PubSubClient/WiFi above aren't available on the native/UNIT_TEST
// builds), so unlike state/app_state.cpp's own LOCK/UNLOCK this needs no host-side no-op
// fallback.
#define LOCK(x) portENTER_CRITICAL(x)
#define UNLOCK(x) portEXIT_CRITICAL(x)

namespace openwb {
namespace mqtt {
namespace {

constexpr char kTag[] = "openwb_mqtt";
constexpr char kSimpleApiChargepointPrefix[] = "openWB/simpleAPI/chargepoint/";
constexpr char kRawChargepointPrefix[] = "openWB/chargepoint/";
#ifdef ARDUINO_ESP32P4_DEV
constexpr char kVehiclePrefix[] = "openWB/vehicle/";
#endif
constexpr uint32_t kReconnectIntervalMs = 5000;
constexpr uint8_t kMaxMessagesPerLoop = 20; // drain a backlog instead of lagging behind it
// openWB/chargepoint/<id>/set/log's JSON payload (charging session totals) runs well
// past 256 bytes on a real install with charging history — measured ~800 bytes live.
// Must match the PubSubClient buffer set via setBufferSize() below, or the real MQTT
// packet arrives intact but gets truncated again by our own local copy of it (see
// kScalarPayloadScratchSize, the size that copy itself actually uses).
#ifdef ARDUINO_ESP32P4_DEV
// JC8012P4A1C-only: the power-history graph's two big topic families need far more than
// any ordinary simpleAPI scalar — a single openWB/graph/alllivevaluesJsonN chunk can hold
// up to 50 JSON lines (tens of KB on an install with many components), and a getDailyLog
// reply is one single, non-chunked message for an entire day (288 entries, each with a
// nested per-component breakdown — potentially bigger still). This is PubSubClient's own
// receive buffer (a single heap allocation, not per-message), and CONFIG_SPIRAM_MALLOC_
// ALWAYSINTERNAL=4096 in this board's sdkconfig means anything this size automatically
// lands in PSRAM, not the much tighter internal SRAM both tasks' stacks/heap share — so
// this costs real flash-adjacent PSRAM, not anything scarce. Not applied to the
// ESP32-S3 board, which never shows this graph and would otherwise carry the cost of a
// feature it can't use.
//
// Capped at 65535, not sized to the comment above's "potentially bigger still" — this is
// PubSubClient::setBufferSize(uint16_t)'s hard ceiling. An earlier version of this code set
// 256*1024 here, which silently wrapped to 0 going into that uint16_t parameter; 0 makes
// setBufferSize() fail outright (it explicitly refuses to go back to 0) and leaves the real
// buffer at its tiny constructor default, so every oversized retained graph/day-log message
// then got read back from the socket one byte at a time (to stay in sync with the stream)
// while mostly being discarded — slow enough on real hardware to starve the idle task and
// trip the watchdog. A getDailyLog reply for a system with many configured components could
// still exceed even 65535; deserializeJson() already rejects a truncated payload with a
// DeserializationError (logged, not acted on) rather than parsing it as if complete, so that
// case degrades to "this day's chart silently stays empty" instead of corrupting anything.
constexpr size_t kMqttBufferSize = 65535;
#else
constexpr size_t kMqttBufferSize = 1200;
#endif
// The OnMessage callback's own local copy of an ordinary (small, scalar) payload, kept
// separate from kMqttBufferSize above so that bump doesn't also force a 64KB *stack*
// array into existence — see OnMessage, which parses the graph/day-log topics directly
// out of the raw (heap-backed) payload instead of through this at all.
constexpr size_t kScalarPayloadScratchSize = 1200;

WiFiClient g_plain_client;
WiFiClientSecure g_secure_client;
PubSubClient g_mqtt;
char g_client_id[48] = ""; // set once in Connect(); reused by RequestDailyLog's command topic
uint32_t g_last_message_ms = 0; // last time OnMessage actually ran; see MillisSinceLastMessage

// PubSubClient::subscribe() just writes the SUBSCRIBE packet directly, with no read or
// yield afterward — fine in isolation, but Subscribe() below fires well over a dozen of
// these back-to-back right after every connect, and on this project's weakest link (the
// JC8012P4A1C's ESP32-C6 hosted-over-SDIO WiFi) that can queue packets faster than the
// link actually drains them. Reproduced live: of two configured chargepoints, the SECOND
// one in chargepoint_ids (last into the burst, since Subscribe()'s per-chargepoint loop
// runs in order) never received any data for an entire session across multiple
// reconnects, while the first one did — not random loss, which wouldn't so consistently
// favor whichever topic happens to go out earliest. A short delay after every subscribe
// call everywhere in this file goes through this instead of calling g_mqtt.subscribe()
// directly, giving the link time to actually send each packet before the next one is
// even built, rather than trying to queue over a dozen at once.
bool SubscribeTopic(const char* topic) {
    bool ok = g_mqtt.subscribe(topic);
    delay(20);
    return ok;
}

#ifdef ARDUINO_ESP32P4_DEV
// "" until the first RequestDailyLog call; tracked so a later call (a different date, or
// the same date again after a reconnect) can unsubscribe the old topic first — openWB
// answers on a per-date topic forever (retained-like in practice, though published
// without the retain flag), so an abandoned subscription would otherwise just sit there.
char g_daily_log_subscribed_topic[40] = "";
#endif

// Auto-discovers any extra sub-counter ("Zähler") or consumer ("Verbraucher") beyond the
// grid root via openWB's own counter hierarchy topic, instead of requiring the user to
// configure an id. The hierarchy can nest arbitrarily deep server-side
// (control/counter_all/counter_all.py recurses into every child counter's own children —
// confirmed directly against that source, not guessed) — a real user's switchable
// consumers turned out to be wired behind a sub-distribution counter, one level below the
// root, which this project didn't see at all until this fix (it only ever subscribed to
// direct-child topics). g_tree_nodes below tracks the whole discovered tree up to
// kMaxHierarchyDepth, so EnsureExtra*Discovered() below fires at any depth, not just 1.
//
// A discovered extra counter that itself has children (a sub-distribution counter, not a
// leaf meter) gets openWB's own "local_power" treatment too — SumTrackedChildrenPower
// subtracts its direct children's power from its own raw `get/power` before classifying
// it, mirroring control/counter_all/counter_all.py::_get_local_power_from_counter, so
// nested power isn't counted once in the child and again in the parent. One residual gap:
// a child that's a *discovered-but-not-configured* chargepoint has no power this project
// ever learns (SubscribeChargepointName is the only topic fetched for one of those, by
// design — see EnsureChargepointDiscovered), so it can't be subtracted; ExtraComponentDiag's
// `local_power_uncertain` surfaces exactly that case instead of silently producing a wrong
// number with no way to tell why.
//
// Each discovered node's power is only ever added to Verbraucher/Zähler if its effective
// home-consumption flag resolves to NOT home consumption — confirmed by reading openWB's
// own calculation (control/counter_all/counter_all.py::_calc_home_consumption_from_counter)
// and its web frontend's independent re-derivation of the same thing
// (web_themes/koala/source/src/stores/mqtt-store.ts::homeConsumptionAssignment): a node
// flagged (explicitly, or via "auto" inheriting its effective parent's flag, resolved all
// the way up to the root — see ResolveEffectiveFlag) AS home consumption is already
// included inside home_consumption_w by openWB itself, so adding it again here would
// double-count it.
constexpr char kHierarchyChildPrefix[] = "openWB/simpleAPI/counter/get/hierarchy/1/children/";
// The hierarchy list's own first (and only) entry is the grid root itself — same positional
// "1" as kHierarchyChildPrefix, just without "/children/" after it. This is the ONLY way to
// learn the root counter's real openWB id: openWB assigns ids by configuration order, not by
// role, so the grid/EVU root is not guaranteed to be id 1 (confirmed live against a real
// install: control/counter_all/counter_all.py's own get_id_evu_counter() reads
// hierarchy[0]['id'] for exactly this reason, rather than assuming a fixed value — an earlier
// version of this file assumed 1, which silently read a different, unrelated component's
// config on that install instead of the grid root's).
constexpr char kHierarchyRootIdTopic[] = "openWB/simpleAPI/counter/get/hierarchy/1/id";
// Every counter/consumer/chargepoint node openWB's hierarchy tree can report, at any
// nesting depth (see ParseHierarchyChildPath/kMaxHierarchyDepth). Previously 16 (flat,
// depth-1-only), then 32 — which a real install's full hierarchy (5 chargepoints, 4
// inverters, 1 battery, 2 counters, 27 consumers = 39 nodes, confirmed live) already
// exceeded: FindOrAddTreeNodeByPath silently drops whatever doesn't fit once full, so that
// install was *already* losing nodes to this cap, not just hypothetically close to it.
constexpr uint8_t kMaxTreeNodes = 64;
constexpr uint8_t kMaxExtraCounters = kMaxTreeNodes;
constexpr uint8_t kMaxExtraConsumers = kMaxTreeNodes;

// The grid root counter's real id, learned from kHierarchyRootIdTopic rather than assumed —
// see that constant's comment. Unknown until the first retained id message arrives after
// connect.
uint8_t g_root_counter_id = 0;
bool g_root_counter_id_known = false;
// Bounded retry budget for Loop()'s hierarchy-root-id retry (see its own comment) — same
// lost-subscribe-packet mechanism as the chargepoint retry above, but for the one topic
// almost everything else in this file depends on, so it gets a longer budget. Re-armed on
// every (re)connect in Subscribe() even though g_root_counter_id_known itself never resets
// once learned — a reconnect after it's already known never needs to retry.
constexpr uint8_t kHierarchyRootIdMaxRetries = 10;
uint8_t g_hierarchy_root_id_retries_left = kHierarchyRootIdMaxRetries;
uint32_t g_last_hierarchy_root_id_retry_ms = 0;
// The root home-consumption-flag topic currently subscribed to, so a changed root id (in
// practice: only ever going from unknown to known once per connection) unsubscribes the
// stale topic instead of leaking a subscription. Empty when nothing's subscribed yet.
char g_root_flag_topic[64] = "";

// One node anywhere in the counter/consumer/chargepoint hierarchy below the grid root,
// keyed by its path of 1-based list positions rather than by openWB id — id and type
// arrive as separate retained messages that can land in either order, so the path is the
// only stable identity available before both have shown up.
struct TreeNode {
    uint8_t path[kMaxHierarchyDepth] = {0};
    uint8_t path_len = 0;
    uint8_t id = 0;
    bool id_known = false;
    bool is_counter = false;
    bool is_consumer = false;    // ComponentType.CONSUMER.value == "consumer" in openWB
    bool is_chargepoint = false; // ComponentType.CHARGEPOINT.value == "cp" in openWB
};
TreeNode g_tree_nodes[kMaxTreeNodes];
uint8_t g_tree_node_count = 0;

// The grid root's own flag — needed to resolve any child's "auto" value (see
// ExcludedFromHomeConsumption in openwb_mqtt_topics.h).
HcFlag g_root_flag = HcFlag::kAuto;

// Shared shape for both discovered-extra-counter and discovered-extra-consumer tracking —
// kept as one type (rather than two identical structs) specifically so the subscribe/
// match logic below can be one parameterized set of functions instead of two near-
// identical copies that could silently drift apart (exactly how an earlier draft of this
// fix ended up with a buffer-size bug on only the consumer side).
struct ExtraComponent {
    uint8_t id = 0;
    float power = 0;
    bool power_valid = false; // false until its first get/power message arrives
    HcFlag flag = HcFlag::kAuto;
    // Both derived from the hierarchy tree (g_tree_nodes), recomputed on every
    // RecomputeExtraCounterTotal()/RecomputeExtraConsumerTotal() call rather than read
    // live from the tree by GetExtraCounter()/GetExtraConsumer() — those are called from
    // a different task than the one that owns the tree, and stashing the already-resolved
    // result here avoids needing to lock the tree itself for a cross-task read.
    bool excluded_from_home_consumption = false;
    bool local_power_uncertain = false; // see SumTrackedChildrenPower's own comment
};
ExtraComponent g_extra_counters[kMaxExtraCounters];
uint8_t g_extra_counter_count = 0;

ExtraComponent g_extra_consumers[kMaxExtraConsumers];
uint8_t g_extra_consumer_count = 0;

// Guards g_extra_counters/g_extra_counter_count/g_extra_consumers/g_extra_consumer_count/
// g_root_flag: written only from the net task (via Loop()'s message handlers below), but
// read from GetExtraCounter()/GetExtraConsumer()/GetRootHomeConsumptionFlag() — called
// from a web request handler, a different task. Without this, /api/debug could read a
// half-updated entry (e.g. a power value from before a concurrent flag change recomputed
// the totals that go with it).
portMUX_TYPE g_extra_components_lock = portMUX_INITIALIZER_UNLOCKED;

// Every chargepoint id openWB actually reports via the hierarchy topic, independent of
// which ones are configured — feeds the web UI's pick-list (see api_routes.cpp), so a
// stale/typo'd id can be caught before it's ever saved instead of silently showing no
// data (the exact bug this was built to prevent).
constexpr uint8_t kMaxDiscoveredChargepoints = 8;
openwb::DiscoveredChargepoint g_discovered_chargepoints[kMaxDiscoveredChargepoints];
uint8_t g_discovered_chargepoint_count = 0;

// `component` is "counter" or "consumer", `flag_field` the matching
// is_home_consumption_{counter,consumer} config key — see ExtraComponent's comment for why
// this is one parameterized function instead of two copies. Sized for the longest real
// topic this builds: "openWB/simpleAPI/consumer/255/config/is_home_consumption_consumer"
// is 65 chars + NUL; a tighter buffer previously truncated it for 2+ digit ids, silently
// subscribing to a topic the broker never publishes.
//
// Raw openWB never gives is_home_consumption_consumer its own topic (it's one key in the
// consumer's whole config JSON blob) — but simpleAPI's generic mirror expands any JSON
// object value into per-key sub-topics, so it IS individually addressable here even though
// it isn't on the raw, non-simpleAPI broker (confirmed by reading simpleAPI_mqtt.py's
// `_expand_value_to_topics` and consumer_data.py's `ConsumerConfig`, which carries no
// per-field topic metadata of its own, unlike the counter equivalent).
void SubscribeExtraComponent(const char* component, const char* flag_field, uint8_t id) {
    char topic[80];
    snprintf(topic, sizeof(topic), "openWB/simpleAPI/%s/%u/get/power", component, id);
    SubscribeTopic(topic);
    snprintf(topic, sizeof(topic), "openWB/simpleAPI/%s/%u/config/%s", component, id, flag_field);
    SubscribeTopic(topic);
}

void SubscribeExtraCounter(uint8_t id) { SubscribeExtraComponent("counter", "is_home_consumption_counter", id); }
void SubscribeExtraConsumer(uint8_t id) { SubscribeExtraComponent("consumer", "is_home_consumption_consumer", id); }

bool TreeNodePathEquals(const TreeNode& node, const uint8_t* path, uint8_t path_len) {
    return node.path_len == path_len && memcmp(node.path, path, path_len) == 0;
}

TreeNode* FindTreeNodeByPath(const uint8_t* path, uint8_t path_len) {
    for (uint8_t i = 0; i < g_tree_node_count; ++i) {
        if (TreeNodePathEquals(g_tree_nodes[i], path, path_len)) return &g_tree_nodes[i];
    }
    return nullptr;
}

TreeNode* FindTreeNodeByIdAndType(uint8_t id, bool is_counter) {
    for (uint8_t i = 0; i < g_tree_node_count; ++i) {
        TreeNode& node = g_tree_nodes[i];
        if (node.id_known && node.id == id && (is_counter ? node.is_counter : node.is_consumer)) return &node;
    }
    return nullptr;
}

// Finds the node at `path`, or creates it (default-constructed, just the path set) if
// there's room. Returns nullptr — after logging — if the tree is already full; the one
// case this project treats as a real, loggable problem rather than normal steady state,
// same philosophy as kFull below.
TreeNode* FindOrAddTreeNodeByPath(const uint8_t* path, uint8_t path_len) {
    TreeNode* existing = FindTreeNodeByPath(path, path_len);
    if (existing != nullptr) return existing;
    if (g_tree_node_count >= kMaxTreeNodes) {
        util::LogWarn(kTag, "hierarchy tree is full, dropping a newly-seen node");
        return nullptr;
    }
    TreeNode& node = g_tree_nodes[g_tree_node_count++];
    node = TreeNode{};
    memcpy(node.path, path, path_len);
    node.path_len = path_len;
    return &node;
}

// A tracked extra counter's/consumer's own (possibly still-kAuto) flag, by id — used only
// by ResolveEffectiveFlag's ancestor walk, which needs the untouched per-node value rather
// than one of the two totals this file keeps. Returns kAuto for a chargepoint node (not
// tracked in either array) or one whose config/is_home_consumption_* hasn't arrived yet.
HcFlag OwnFlagForNode(const TreeNode& node) {
    const ExtraComponent* items = node.is_counter ? g_extra_counters : g_extra_consumers;
    uint8_t count = node.is_counter ? g_extra_counter_count : g_extra_consumer_count;
    for (uint8_t i = 0; i < count; ++i) {
        if (items[i].id == node.id) return items[i].flag;
    }
    return HcFlag::kAuto;
}

// Resolves whichever node sits at `path` into a final kHome/kNotHome verdict — never
// kAuto — by walking the ancestor chain up to the grid root. Mirrors openWB's own
// recursion (control/counter_all/counter_all.py::_get_is_home_consumption/
// _get_is_home_consumption_consumer) instead of this project's previous shortcut of
// always resolving "auto" straight against the root, which only happened to be correct
// for depth-1 nodes (where the root IS the immediate parent).
HcFlag ResolveEffectiveFlag(const uint8_t* path, uint8_t path_len) {
    if (path_len == 0) {
        // Conceptually the grid root itself: no parent to inherit from, so its own "auto"
        // hardcodes to home consumption (openWB's starting value for the EVU root).
        return g_root_flag == HcFlag::kNotHome ? HcFlag::kNotHome : HcFlag::kHome;
    }
    TreeNode* node = FindTreeNodeByPath(path, path_len);
    // Not (yet) known — its id/type retained messages haven't both arrived. kAuto here
    // just means "inherit the parent", so this doesn't bias the result either way.
    HcFlag own = node == nullptr ? HcFlag::kAuto : OwnFlagForNode(*node);
    HcFlag parent_effective = ResolveEffectiveFlag(path, path_len - 1);
    return ExcludedFromHomeConsumption(own, parent_effective) ? HcFlag::kNotHome : HcFlag::kHome;
}

// Distinguishes "nothing to do, id already tracked" from "array is full" — the latter is a
// real, loggable problem (silently dropping a discovered component), the former is the
// normal steady state once everything's been discovered. A plain bool previously collapsed
// both into the same `false`, so an overflow produced no log line at all.
enum class FindOrAddResult { kAdded, kAlreadyKnown, kFull };

// Scans `items[0..*count)` for an existing `id`; if it's new and there's room, appends a
// default-constructed slot with that `id` set and increments `*count`. This is the one
// "find-or-add, bounded" shape behind every Ensure*Discovered function below (extra
// counters, extra consumers, chargepoints) — each only differs in what runs once something
// new is actually added, which stays in the caller rather than being copy-pasted here
// three times.
template <typename T, uint8_t N>
FindOrAddResult FindOrAdd(T (&items)[N], uint8_t* count, uint8_t id) {
    for (uint8_t i = 0; i < *count; ++i) {
        if (items[i].id == id) return FindOrAddResult::kAlreadyKnown;
    }
    if (*count >= N) return FindOrAddResult::kFull;
    items[*count] = T{};
    items[*count].id = id;
    ++*count;
    return FindOrAddResult::kAdded;
}

// Adds `id` to the discovered set and subscribes to its power + home-consumption-flag
// topics, unless already known.
void EnsureExtraCounterDiscovered(uint8_t id) {
    LOCK(&g_extra_components_lock);
    FindOrAddResult result = FindOrAdd(g_extra_counters, &g_extra_counter_count, id);
    UNLOCK(&g_extra_components_lock);
    if (result == FindOrAddResult::kAlreadyKnown) return;
    if (result == FindOrAddResult::kFull) {
        util::LogWarn(kTag, "extra counter discovered but the tracking array is full, dropping it");
        return;
    }
    SubscribeExtraCounter(id);
    util::LogInfo(kTag, "discovered an extra counter via the hierarchy topic");
}

// Adds `id` to the discovered set and subscribes to its power + home-consumption-flag
// topics, unless already known.
void EnsureExtraConsumerDiscovered(uint8_t id) {
    LOCK(&g_extra_components_lock);
    FindOrAddResult result = FindOrAdd(g_extra_consumers, &g_extra_consumer_count, id);
    UNLOCK(&g_extra_components_lock);
    if (result == FindOrAddResult::kAlreadyKnown) return;
    if (result == FindOrAddResult::kFull) {
        util::LogWarn(kTag, "extra consumer discovered but the tracking array is full, dropping it");
        return;
    }
    SubscribeExtraConsumer(id);
    util::LogInfo(kTag, "discovered an extra consumer via the hierarchy topic");
}

void PublishDiscoveredChargepoints() {
    state::State().SetDiscoveredChargepoints(g_discovered_chargepoints, g_discovered_chargepoint_count);
}

void SubscribeChargepointName(uint8_t id) {
    char topic[64];
    snprintf(topic, sizeof(topic), "openWB/simpleAPI/chargepoint/%u/config/name", id);
    SubscribeTopic(topic);
}

// Adds `id` to the discovered set, unless already known. Already-configured chargepoints
// are already subscribed to their full `#` wildcard (see Subscribe()), which includes
// config/name — subscribing again here is a harmless duplicate. For a discovered-but-
// not-configured one, this is the only topic fetched for it, keeping discovery cheap.
void EnsureChargepointDiscovered(uint8_t id) {
    FindOrAddResult result = FindOrAdd(g_discovered_chargepoints, &g_discovered_chargepoint_count, id);
    if (result == FindOrAddResult::kAlreadyKnown) return;
    if (result == FindOrAddResult::kFull) {
        util::LogWarn(kTag, "discovered chargepoint but the tracking array is full, dropping it");
        return;
    }
    SubscribeChargepointName(id);
    PublishDiscoveredChargepoints();
    util::LogInfo(kTag, "discovered a chargepoint via the hierarchy topic");
}

// Records a discovered (not necessarily configured) chargepoint's name. Returns false if
// `id` isn't a known discovered chargepoint — the common case being one that IS
// configured, where the name instead flows through HandleChargepointMessage as normal.
bool HandleDiscoveredChargepointName(uint8_t id, const char* name) {
    for (uint8_t i = 0; i < g_discovered_chargepoint_count; ++i) {
        if (g_discovered_chargepoints[i].id == id) {
            strlcpy(g_discovered_chargepoints[i].name, name, sizeof(g_discovered_chargepoints[i].name));
            PublishDiscoveredChargepoints();
            return true;
        }
    }
    return false;
}

// Defined further down; forward-declared here so SumTrackedChildrenPower can look up a
// nested chargepoint child's power from AppState (only available once it's configured).
int SlotForChargepointId(uint8_t id);

// Sums the power of every immediate child of `path` that this project already tracks,
// converting a counter's raw `power` into openWB's own "local_power" (power minus the
// portion already accounted for by its own direct children) before classifying it — see
// kHierarchyChildPrefix's own comment. Only meaningful for counters: openWB never applies
// this subtraction to a consumer's own power (control/counter_all/counter_all.py's
// _get_local_power_from_counter is only ever called for counter-type nodes). A node with
// no children sums to 0, leaving the caller's power untouched — safe to call unconditionally
// rather than gating on "does this node have children" first. Sets *any_unknown when at
// least one child's contribution couldn't be subtracted (a discovered-but-not-configured
// chargepoint, or a child whose first get/power message hasn't arrived yet), so the caller
// can surface that as a residual, now-visible uncertainty instead of a silently wrong
// number.
float SumTrackedChildrenPower(const uint8_t* path, uint8_t path_len, bool* any_unknown) {
    float sum = 0;
    *any_unknown = false;
    for (uint8_t i = 0; i < g_tree_node_count; ++i) {
        TreeNode& child = g_tree_nodes[i];
        if (child.path_len != static_cast<uint8_t>(path_len + 1) || memcmp(child.path, path, path_len) != 0) {
            continue;
        }
        if (child.is_counter || child.is_consumer) {
            const ExtraComponent* items = child.is_counter ? g_extra_counters : g_extra_consumers;
            uint8_t count = child.is_counter ? g_extra_counter_count : g_extra_consumer_count;
            bool found = false;
            for (uint8_t j = 0; j < count; ++j) {
                if (items[j].id == child.id) {
                    found = true;
                    if (items[j].power_valid) sum += items[j].power;
                    else *any_unknown = true;
                    break;
                }
            }
            if (!found) *any_unknown = true; // discovered in the tree, not yet in the array
        } else if (child.is_chargepoint) {
            int slot = SlotForChargepointId(child.id);
            if (slot >= 0) {
                openwb::ChargepointStatus cp = state::State().GetChargepointStatus(static_cast<uint8_t>(slot));
                if (cp.valid) sum += cp.power_w;
                else *any_unknown = true;
            } else {
                *any_unknown = true; // discovered but not one of the configured display slots
            }
        } else {
            *any_unknown = true; // type not yet known — conservatively flag rather than assume 0
        }
    }
    return sum;
}

// Recomputes one extra-component array's derived `excluded_from_home_consumption`/
// `local_power_uncertain` (via the hierarchy tree) and sums the local_power (see
// SumTrackedChildrenPower) of whichever entries are excluded. `is_counter` picks which of
// the two type flags identifies this array's nodes in the tree (FindTreeNodeByIdAndType).
float RecomputeExtraComponentTotal(ExtraComponent* items, uint8_t count, bool is_counter) {
    float total = 0;
    for (uint8_t i = 0; i < count; ++i) {
        TreeNode* node = FindTreeNodeByIdAndType(items[i].id, is_counter);
        bool excluded = node != nullptr && ResolveEffectiveFlag(node->path, node->path_len) == HcFlag::kNotHome;
        float power_for_total = items[i].power;
        bool uncertain = false;
        if (is_counter && node != nullptr) {
            power_for_total -= SumTrackedChildrenPower(node->path, node->path_len, &uncertain);
        }
        LOCK(&g_extra_components_lock);
        items[i].excluded_from_home_consumption = excluded;
        items[i].local_power_uncertain = uncertain;
        UNLOCK(&g_extra_components_lock);
        if (excluded) total += power_for_total;
    }
    return total;
}

void RecomputeExtraCounterTotal() {
    float total = RecomputeExtraComponentTotal(g_extra_counters, g_extra_counter_count, /*is_counter=*/true);
    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    global.meter_power_w = total;
    global.valid = true;
    global.last_update_ms = millis();
    state::State().SetGlobalStatus(global);
}

void RecomputeExtraConsumerTotal() {
    float total = RecomputeExtraComponentTotal(g_extra_consumers, g_extra_consumer_count, /*is_counter=*/false);
    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    global.consumer_power_w = total;
    global.valid = true;
    global.last_update_ms = millis();
    state::State().SetGlobalStatus(global);
}

// Matches one discovered extra counter's/consumer's own get/power or home-consumption-flag
// update against `items[0..count)` and updates it in place. Returns false if `topic` isn't
// one of them (the common case for every other global message) — see
// SubscribeExtraComponent for why `component`/`flag_field` are parameters rather than two
// copies of this function.
//
// Both totals are always recomputed together, regardless of which array `items` changed —
// deliberately not just the matching one. A counter's own flag change can flip the
// resolved flag of descendant *consumers* nested under it (ResolveEffectiveFlag walks the
// real ancestor chain now, not just the root), and a child's power change can shift an
// ancestor counter's local_power (SumTrackedChildrenPower). Recomputing only the array the
// message happened to belong to left exactly those two cases stale until some other,
// unrelated update next touched the same array.
bool HandleExtraComponentMessage(const char* component, const char* flag_field, ExtraComponent* items, uint8_t count,
                                   const char* topic, const char* payload) {
    for (uint8_t i = 0; i < count; ++i) {
        char expected[80];
        snprintf(expected, sizeof(expected), "openWB/simpleAPI/%s/%u/get/power", component, items[i].id);
        if (strcmp(topic, expected) == 0) {
            LOCK(&g_extra_components_lock);
            items[i].power = static_cast<float>(atof(payload));
            items[i].power_valid = true;
            UNLOCK(&g_extra_components_lock);
            RecomputeExtraCounterTotal();
            RecomputeExtraConsumerTotal();
            return true;
        }
        snprintf(expected, sizeof(expected), "openWB/simpleAPI/%s/%u/config/%s", component, items[i].id, flag_field);
        if (strcmp(topic, expected) == 0) {
            LOCK(&g_extra_components_lock);
            items[i].flag = ParseHcFlag(payload);
            UNLOCK(&g_extra_components_lock);
            RecomputeExtraCounterTotal();
            RecomputeExtraConsumerTotal();
            return true;
        }
    }
    return false;
}

bool HandleExtraCounterMessage(const char* topic, const char* payload) {
    return HandleExtraComponentMessage("counter", "is_home_consumption_counter", g_extra_counters,
                                        g_extra_counter_count, topic, payload);
}

bool HandleExtraConsumerMessage(const char* topic, const char* payload) {
    return HandleExtraComponentMessage("consumer", "is_home_consumption_consumer", g_extra_consumers,
                                        g_extra_consumer_count, topic, payload);
}

// Subscribes to `id`'s own home-consumption-flag topic, unsubscribing the previous one first
// if `id` changed since the last call — the only path a changed root id can take, since
// PubSubClient subscriptions are static strings, not values re-resolved per message.
void EnsureRootCounterFlagSubscribed(uint8_t id) {
    char topic[64];
    snprintf(topic, sizeof(topic), "openWB/simpleAPI/counter/%u/config/is_home_consumption_counter", id);
    if (strcmp(topic, g_root_flag_topic) == 0) return; // already subscribed to the right one
    if (g_root_flag_topic[0] != '\0') g_mqtt.unsubscribe(g_root_flag_topic);
    SubscribeTopic(topic);
    strlcpy(g_root_flag_topic, topic, sizeof(g_root_flag_topic));
}

// The grid root counter's real id (see kHierarchyRootIdTopic) — learned here instead of
// assumed, then used to subscribe to that same counter's own home-consumption flag below.
bool HandleHierarchyRootIdMessage(const char* topic, const char* payload) {
    if (strcmp(topic, kHierarchyRootIdTopic) != 0) return false;
    g_root_counter_id = static_cast<uint8_t>(atoi(payload));
    g_root_counter_id_known = true;
    EnsureRootCounterFlagSubscribed(g_root_counter_id);
#ifdef ARDUINO_ESP32P4_DEV
    // Timing breadcrumb for the "how long until everything shows up" investigation —
    // see DoDeferredGraphSubscribe's own breadcrumb and screen_status.cpp's two.
    char msg[48];
    snprintf(msg, sizeof(msg), "hierarchy root id received at %lums", static_cast<unsigned long>(millis()));
    util::LogInfo(kTag, msg);
#endif
    return true;
}

// The grid root's own flag affects every discovered child whose own flag is "auto" — a
// change here can flip which children count as excluded, so both totals get recomputed.
bool HandleRootCounterFlag(const char* topic, const char* payload) {
    if (!g_root_counter_id_known || g_root_flag_topic[0] == '\0' || strcmp(topic, g_root_flag_topic) != 0) {
        return false;
    }
    LOCK(&g_extra_components_lock);
    g_root_flag = ParseHcFlag(payload);
    UNLOCK(&g_extra_components_lock);
    RecomputeExtraCounterTotal();
    RecomputeExtraConsumerTotal();
    return true;
}

// Matches "openWB/simpleAPI/counter/get/hierarchy/1/children/<n>/id" and ".../type" at any
// nesting depth (see ParseHierarchyChildPath) — not just direct children of the root.
// Returns false if `topic` isn't under that prefix at all.
bool HandleHierarchyChildMessage(const char* topic, const char* payload) {
    size_t prefix_len = strlen(kHierarchyChildPrefix);
    if (strncmp(topic, kHierarchyChildPrefix, prefix_len) != 0) return false;

    uint8_t path[kMaxHierarchyDepth];
    uint8_t path_len = 0;
    char field[16];
    if (!ParseHierarchyChildPath(topic + prefix_len, path, &path_len, field, sizeof(field))) {
        // Deeper than kMaxHierarchyDepth, or a shape this project doesn't expect — logged
        // rather than silently ignored, since swallowing it here is exactly how the old
        // depth-1-only version of this function hid a real nesting case from every
        // diagnostic (see kHierarchyChildPrefix's own comment).
        util::LogWarn(kTag, "hierarchy topic deeper or stranger than expected, ignoring it");
        return true;
    }

    bool is_id_field = strcmp(field, "id") == 0;
    bool is_type_field = !is_id_field && strcmp(field, "type") == 0;
    if (!is_id_field && !is_type_field) {
        // Some other leaf field this project doesn't track — checked before allocating a
        // tree slot for it, so a stream of topics we'll never use anyway (anything openWB
        // might one day add alongside id/type/children) can't exhaust the bounded pool
        // ahead of the real id/type messages for nodes we actually care about.
        return true;
    }

    TreeNode* node = FindOrAddTreeNodeByPath(path, path_len);
    if (node == nullptr) return true; // tree full — already logged by FindOrAddTreeNodeByPath

    if (is_id_field) {
        node->id = static_cast<uint8_t>(atoi(payload));
        node->id_known = true;
    } else {
        node->is_counter = (strcmp(payload, "counter") == 0);
        node->is_consumer = (strcmp(payload, "consumer") == 0);
        node->is_chargepoint = (strcmp(payload, "cp") == 0);
    }

    if (node->id_known && node->is_counter && node->id != 0) EnsureExtraCounterDiscovered(node->id);
    if (node->id_known && node->is_consumer && node->id != 0) EnsureExtraConsumerDiscovered(node->id);
    if (node->id_known && node->is_chargepoint && node->id != 0) EnsureChargepointDiscovered(node->id);
    // A newly-learned id/type can change what an already-tracked sibling or descendant
    // resolves to (ResolveEffectiveFlag) or how much local_power subtraction applies
    // (SumTrackedChildrenPower) — recomputed unconditionally rather than trying to work out
    // exactly which existing entries this particular message could have affected.
    RecomputeExtraCounterTotal();
    RecomputeExtraConsumerTotal();
    return true;
}

// Maps an openWB-side chargepoint id to this project's fixed-size AppState slot.
int SlotForChargepointId(uint8_t id) {
    const config::AppConfig& cfg = config::Store().Get();
    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
        if (config::GetChargepointId(cfg, i) == id) return i;
    }
    return -1;
}

void HandleChargepointMessage(uint8_t id, const char* suffix, const char* payload) {
    // Kept in sync regardless of whether `id` is currently configured — a chargepoint
    // the user already enabled is just as real a discovery-list entry as one they
    // haven't, so the web UI's pick-list can show a name for either.
    if (strcmp(suffix, "config/name") == 0) HandleDiscoveredChargepointName(id, payload);

    int slot = SlotForChargepointId(id);
    if (slot < 0) return;

    openwb::ChargepointStatus status = state::State().GetChargepointStatus(static_cast<uint8_t>(slot));

    // openWB only republishes a topic when its value changes, so when a vehicle unplugs and
    // a different one plugs in, fields the new vehicle hasn't republished yet (name/SoC/
    // session energy) would otherwise keep showing the previous vehicle's last known values.
    if (strcmp(suffix, "plug_state") == 0) {
        bool now_plugged = ParseBool(payload);
        if (status.plugged && !now_plugged) {
            status.connected_vehicle_name[0] = '\0';
            status.soc_percent = -1;
            status.energy_charged_wh = 0;
        }
    }

    if (!ParseChargepointField(suffix, payload, status)) return; // unrecognized suffix
    // Diagnostic breadcrumb for the subscribe-pacing fix above (see SubscribeTopic's own
    // comment) — logs once per chargepoint per connection, right when it first recovers,
    // so a debug-log read after a future reconnect can confirm every configured
    // chargepoint actually went valid, not just "any" (screen_status.cpp's own log only
    // ever needed that much for the UI, which doesn't distinguish which one first showed
    // real data).
    if (!status.valid) {
        char msg[48];
        snprintf(msg, sizeof(msg), "chargepoint %u valid at %lums", id, static_cast<unsigned long>(millis()));
        util::LogInfo(kTag, msg);
    }
    status.id = id;
    status.valid = true;
    status.last_update_ms = millis();
    state::State().SetChargepointStatus(static_cast<uint8_t>(slot), status);
}

void HandleLogMessage(uint8_t id, const char* payload) {
    int slot = SlotForChargepointId(id);
    if (slot < 0) return;

    openwb::ChargepointStatus status = state::State().GetChargepointStatus(static_cast<uint8_t>(slot));
    ParseLogPayload(payload, status);
    state::State().SetChargepointStatus(static_cast<uint8_t>(slot), status);
}

// Read-only: openWB/chargepoint/<id>/set/charge_template is what simpleAPI_mqtt.py itself
// writes to when it applies an external command — reading from here directly mirrors in
// milliseconds (confirmed live: ~5ms for chargemode), instead of waiting for openWB's own
// control loop to next reconcile the simpleAPI GET-mirror topics (confirmed 3+ seconds
// behind, twice, for chargemode). Same applies to every per-mode setting nested in this
// same blob, so all of them are extracted here too for the settings popup. We never
// publish to this topic ourselves — doing a read-merge-write against the full blob from
// this device would risk corrupting unrelated settings (time_charging plans, other
// modes' parameters, etc.) if anything failed to round-trip exactly; writes stay on
// simpleAPI (openwb_mqtt.h's SetInstantLimit*/SetPvLimit*/SetMaxPriceEcoCt).
void HandleChargeTemplateMessage(uint8_t id, const char* payload) {
    int slot = SlotForChargepointId(id);
    if (slot < 0) return;

    JsonDocument doc;
    if (deserializeJson(doc, payload) != DeserializationError::Ok) return;
    JsonObject chargemode = doc["chargemode"].as<JsonObject>();
    if (chargemode.isNull()) return;

    openwb::ChargepointStatus status = state::State().GetChargepointStatus(static_cast<uint8_t>(slot));

    const char* selected = chargemode["selected"] | "";
    if (selected[0] != '\0') strlcpy(status.chargemode, selected, sizeof(status.chargemode));

    JsonObject instant = chargemode["instant_charging"].as<JsonObject>();
    if (!instant.isNull()) {
        status.instant_current_a = instant["current"] | status.instant_current_a;
        const char* limit_type = instant["limit"]["selected"] | "";
        if (limit_type[0] != '\0') {
            strlcpy(status.instant_limit_type, limit_type, sizeof(status.instant_limit_type));
        }
        status.instant_limit_soc = instant["limit"]["soc"] | status.instant_limit_soc;
        // charge_template stores the amount in Wh; the popup and the simpleAPI write
        // topic both work in kWh.
        float amount_wh = instant["limit"]["amount"] | (status.instant_limit_amount_kwh * 1000.0f);
        status.instant_limit_amount_kwh = amount_wh / 1000.0f;
    }

    JsonObject pv = chargemode["pv_charging"].as<JsonObject>();
    if (!pv.isNull()) {
        const char* limit_type = pv["limit"]["selected"] | "";
        if (limit_type[0] != '\0') strlcpy(status.pv_limit_type, limit_type, sizeof(status.pv_limit_type));
        status.pv_limit_soc = pv["limit"]["soc"] | status.pv_limit_soc;
        float amount_wh = pv["limit"]["amount"] | (status.pv_limit_amount_kwh * 1000.0f);
        status.pv_limit_amount_kwh = amount_wh / 1000.0f;
    }

    JsonObject eco = chargemode["eco_charging"].as<JsonObject>();
    if (!eco.isNull()) {
        // charge_template stores this in EUR/Wh; openWB's own GET mirror (and our popup)
        // use ct/kWh — confirmed live: 0.0002517 EUR/Wh == 25.17 ct/kWh, a factor of 100000.
        float price_eur_per_wh = eco["max_price"] | (status.max_price_eco_ct / 100000.0f);
        status.max_price_eco_ct = price_eur_per_wh * 100000.0f;
    }

    status.valid = true;
    status.last_update_ms = millis();
    state::State().SetChargepointStatus(static_cast<uint8_t>(slot), status);
}

void HandleGlobalMessage(const char* topic, const char* payload) {
    if (HandleHierarchyChildMessage(topic, payload)) return;
    if (HandleHierarchyRootIdMessage(topic, payload)) return;
    if (HandleRootCounterFlag(topic, payload)) return;
    if (HandleExtraCounterMessage(topic, payload)) return;
    if (HandleExtraConsumerMessage(topic, payload)) return;

    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    if (!ParseGlobalTopic(topic, payload, global)) return;
    // The two security/diagnostic topics stay readable even when user management denies
    // every energy subscription (see GlobalStatus's comment) — only real energy data
    // should flip valid, or a denied install would show a chart full of zeroes instead
    // of no chart at all.
    bool is_security_topic = strcmp(topic, "openWB/system/security/user_management_active") == 0 ||
                              strcmp(topic, "openWB/general/allow_unencrypted_access") == 0;
    if (!is_security_topic) global.valid = true;
    global.last_update_ms = millis();
    state::State().SetGlobalStatus(global);
}

// Matches "<prefix><id>/<rest>" and splits out the id and the part after the next '/'.
bool ParseIdAfterPrefix(const char* topic, const char* prefix, uint8_t* out_id, const char** out_rest) {
    size_t prefix_len = strlen(prefix);
    if (strncmp(topic, prefix, prefix_len) != 0) return false;
    const char* rest = topic + prefix_len;
    const char* slash = strchr(rest, '/');
    if (slash == nullptr) return false;
    *out_id = static_cast<uint8_t>(atoi(rest));
    *out_rest = slash + 1;
    return true;
}

// Bounded per-slot retry budget for Loop()'s chargepoint-subscribe retry (see its own
// comment) — re-armed for every configured slot on every (re)connect in Subscribe(), same
// reasoning as the graph-chunk budget below. Not under ARDUINO_ESP32P4_DEV — the retry
// itself applies to every board, unlike almost everything else in this file.
constexpr uint8_t kChargepointSubscribeMaxRetries = 6;
uint8_t g_chargepoint_subscribe_retries_left[config::AppConfig::kMaxChargepoints] = {};
// Also reset in Subscribe(), same reasoning as g_last_graph_chunk_retry_ms below.
uint32_t g_last_chargepoint_subscribe_retry_ms = 0;

#ifdef ARDUINO_ESP32P4_DEV
// Captures one entire incoming MQTT publish payload into a single growable PSRAM-backed
// buffer, bypassing PubSubClient's own receive buffer (capped at uint16_t — see
// kMqttBufferSize's comment) entirely. Wired in via PubSubClient::setStream() in Connect(),
// which calls write() once per payload byte for every publish, with no topic awareness of
// its own — see OnMessage's SinkResetGuard for how that's handled. Exists solely for
// getDailyLog's reply: a real day log was measured at 461KB on just one real install —
// far past what could ever fit in a uint16_t-bounded buffer — yet openWB sends it as one
// single, non-chunked message (unlike the live feed's 16 retained chunks), so there's no
// way to shrink it from this side of the protocol.
class GrowableByteSink : public Stream {
public:
    size_t write(uint8_t b) override {
        if (length_ >= capacity_ && !Grow()) return 0; // past the safety cap — drop it
        buffer_[length_++] = b;
        return 1;
    }
    int available() override { return 0; } // write-only: PubSubClient never reads this back
    int read() override { return -1; }
    int peek() override { return -1; }

    const uint8_t* data() const { return buffer_; }
    size_t length() const { return length_; }
    // Keeps the underlying allocation (reused for the next message) — only the "how much
    // of it is this message's data" counter goes back to zero.
    void Reset() { length_ = 0; }

private:
    bool Grow() {
        if (capacity_ >= kMaxBytes) return false;
        size_t new_capacity = capacity_ == 0 ? 8192 : capacity_ * 2;
        if (new_capacity > kMaxBytes) new_capacity = kMaxBytes;
        uint8_t* new_buffer = static_cast<uint8_t*>(realloc(buffer_, new_capacity));
        if (new_buffer == nullptr) return false; // out of (P)SRAM — keep the old buffer, just stop growing
        buffer_ = new_buffer;
        capacity_ = new_capacity;
        return true;
    }

    // Generous headroom over the one real measurement this project has (461KB) for a
    // bigger/future install, while still bounding a runaway allocation from a corrupt or
    // unexpectedly huge message — deserializeJson() already turns a payload truncated by
    // this cap into a clean DeserializationError (logged, not acted on) rather than
    // quietly parsing a partial day as if it were complete.
    static constexpr size_t kMaxBytes = 768 * 1024;
    uint8_t* buffer_ = nullptr;
    size_t capacity_ = 0;
    size_t length_ = 0;
};

GrowableByteSink g_daily_log_sink;

constexpr char kAllLiveValuesPrefix[] = "alllivevaluesJson";

// Bit i set once chunk i+1's retained message has been seen since the last (re)connect
// (whether it carried real samples or graphing.sh's "-" not-populated-yet placeholder) —
// used by Loop()'s retry below to tell "the whole openWB/graph/+ burst arrived" from "some
// of it got lost," since this board's weak RSSI occasionally drops a message mid-burst
// (same mechanism already confirmed and fixed for vehicle names). Reset in
// DoDeferredGraphSubscribe(), not Subscribe() itself — see Loop()'s retry guard below.
static_assert(state::AppState::kLiveGraphChunkCount <= 16, "g_graph_chunks_seen_mask is 16 bits");
uint16_t g_graph_chunks_seen_mask = 0;
// Unbounded on purpose: every chunk's bit above gets set the moment ITS OWN retained
// message is seen, placeholder or not, so once all 16 are in this naturally stops
// retrying — there's no "legitimate forever-missing chunk" case left to cap against, only
// a connection too broken to deliver any of them yet, which just means keep trying.
// Also reset in DoDeferredGraphSubscribe() so the first retry is a full
// kGraphChunkRetryIntervalMs after THIS burst, not however long it's been since some
// earlier one.
uint32_t g_last_graph_chunk_retry_ms = 0;
uint32_t g_last_vehicle_name_retry_ms = 0; // see Loop()'s retry and DoDeferredGraphSubscribe()

#ifdef ARDUINO_ESP32P4_DEV
// See Subscribe()'s own comment and DoDeferredGraphSubscribe below — the graph/vehicle-
// name subscriptions are deliberately asked for a few seconds after everything else.
bool g_deferred_subscribe_pending = false;
uint32_t g_deferred_subscribe_armed_at_ms = 0;
constexpr uint32_t kDeferredSubscribeDelayMs = 5000;
#endif

// Splits `payload` (NOT NUL-terminated — a raw slice of PubSubClient's own receive
// buffer) into newline-separated lines and parses each into `out`. Returns how many of
// up to `max_count` lines parsed successfully — a malformed or partial line (the last
// line of a mid-write snapshot, in principle) is just skipped, not fatal to the rest.
uint8_t ParseLiveChunkLines(const uint8_t* payload, size_t length, openwb::GraphSample* out, uint8_t max_count) {
    uint8_t count = 0;
    size_t line_start = 0;
    for (size_t i = 0; i <= length && count < max_count; ++i) {
        if (i == length || payload[i] == '\n') {
            size_t line_len = i - line_start;
            if (line_len > 0 &&
                openwb::graph::ParseLiveSampleLine(reinterpret_cast<const char*>(payload + line_start), line_len,
                                                    out[count])) {
                ++count;
            }
            line_start = i + 1;
        }
    }
    return count;
}

// `chunk_suffix` is whatever followed "openWB/graph/" in the topic — "alllivevaluesJson3",
// the bare "alllivevaluesJson" (graphing.sh's duplicate of chunk 1, ignored here), or
// "lastlivevaluesJson" (a single most-recent value, not history — also ignored; this
// project already gets an equivalent live reading from its own simpleAPI subscriptions).
void HandleGraphMessage(const char* chunk_suffix, const uint8_t* payload, size_t length) {
    size_t prefix_len = sizeof(kAllLiveValuesPrefix) - 1;
    if (strncmp(chunk_suffix, kAllLiveValuesPrefix, prefix_len) != 0) return;
    const char* digits = chunk_suffix + prefix_len;
    if (*digits == '\0') return;
    int chunk_num = atoi(digits);
    if (chunk_num < 1 || chunk_num > state::AppState::kLiveGraphChunkCount) return;
    uint8_t chunk_index = static_cast<uint8_t>(chunk_num - 1);
    g_graph_chunks_seen_mask |= static_cast<uint16_t>(1u << chunk_index);

    // graphing.sh publishes a literal "-" for a chunk with fewer than 10 characters of
    // real content — i.e. not populated yet, not "parses to zero samples".
    if (length < 10) {
        state::State().SetLiveGraphChunk(chunk_index, nullptr, 0);
        return;
    }
    // static: OnMessage runs single-threaded on the net task's own 8KB stack, and this
    // plus HandleDailyLogMessage's own array got inlined into one frame there, overflowing
    // it (crash confirmed on real hardware) — moving both off the stack fixed it.
    static openwb::GraphSample samples[50]; // = AppState::kLiveGraphChunkSize (a private detail here)
    uint8_t count = ParseLiveChunkLines(payload, length, samples, 50);
    state::State().SetLiveGraphChunk(chunk_index, samples, count);
}

// `date_in_topic` is the "YYYYMMDD" that followed "openWB/log/daily/" — openWB answers
// whichever date was last asked for via RequestDailyLog, on this same topic family; this
// project only ever has one date subscribed at a time (see RequestDailyLog), so there's
// no ambiguity about which request a given reply belongs to. The actual payload bytes
// come from g_daily_log_sink, not a parameter here — see its own comment for why.
void HandleDailyLogMessage(const char* date_in_topic) {
    if (g_daily_log_sink.length() == 0) {
        util::LogWarn(kTag, "daily log payload empty");
        state::State().SetDayGraphSamples(date_in_topic, nullptr, 0);
        return;
    }

    // Built once and reused — a Filter only describes a fixed shape to keep, independent
    // of any particular day's actual content, and ArduinoJson's own docs call out
    // constructing one as comparatively expensive. Keeping this document's resulting
    // parsed size small regardless of the full payload's raw size is the other half of
    // handling a payload this big (see g_daily_log_sink) — without it, the result would
    // carry every per-instance/day-metadata field ParseDailyLogEntry never reads (prices,
    // forecast, ev, sh, energy_source, and non-"all" per-instance pv/bat/cp breakdowns),
    // which is most of why the raw payload is as big as it is in the first place.
    static JsonDocument filter;
    static bool filter_built = false;
    if (!filter_built) {
        filter_built = true;
        JsonObject entry_filter = filter["entries"][0].to<JsonObject>();
        entry_filter["timestamp"] = true;
        entry_filter["pv"]["all"] = true;
        entry_filter["bat"]["all"] = true;
        entry_filter["cp"]["all"] = true;
        entry_filter["hc"]["all"] = true;
        entry_filter["consumer"]["all"] = true;
        // "*" matches every counter/ev id ArduinoJson's filter doesn't otherwise recognize
        // (every one of them — there's no way to list real ids in a filter built before
        // ever seeing one) — see ParseDailyLogEntry's own grid-counter summing loop and
        // its per-vehicle "ev0".."ev5" lookup.
        entry_filter["counter"]["*"]["grid"] = true;
        entry_filter["counter"]["*"]["power_imported"] = true;
        entry_filter["counter"]["*"]["power_exported"] = true;
        entry_filter["ev"]["*"]["soc"] = true;
    }

    // PSRAM-backed (see kMqttBufferSize's comment) — even filtered down to what
    // ParseDailyLogEntry actually reads, a full day's worth of entries is well past what's
    // comfortable on internal SRAM alone.
    JsonDocument doc;
    DeserializationError err =
        deserializeJson(doc, reinterpret_cast<const char*>(g_daily_log_sink.data()), g_daily_log_sink.length(),
                         DeserializationOption::Filter(filter));
    if (err != DeserializationError::Ok) {
        util::LogWarn(kTag, "daily log payload failed to parse (truncated past the safety cap?)");
        state::State().SetDayGraphSamples(date_in_topic, nullptr, 0);
        return;
    }

    // static — see HandleGraphMessage's samples[] comment; this one's the bigger of the two
    // (288 * sizeof(GraphSample) ~= 5.6KB), the one that actually overflowed the net task's
    // stack on real hardware.
    static openwb::GraphSample entries[state::AppState::kDayGraphCapacity];
    uint16_t count = 0;
    for (JsonObjectConst entry : doc["entries"].as<JsonArrayConst>()) {
        if (count >= state::AppState::kDayGraphCapacity) break;
        if (openwb::graph::ParseDailyLogEntry(entry, entries[count])) ++count;
    }
    state::State().SetDayGraphSamples(date_in_topic, entries, count);
}
#endif

void OnMessage(char* topic, uint8_t* payload_bytes, unsigned int length) {
    g_last_message_ms = millis();
#ifdef ARDUINO_ESP32P4_DEV
    // g_daily_log_sink accumulates bytes for EVERY publish, not just this one topic (see
    // its own comment) — PubSubClient's stream hook has no topic awareness. Reset it on
    // every way out of this function, so the next message's bytes always start from zero
    // here rather than appending onto whatever's already in it.
    struct SinkResetGuard {
        ~SinkResetGuard() { g_daily_log_sink.Reset(); }
    } sink_reset_guard;

    // Dispatched before the generic small-scalar path below: these can be tens-to-
    // hundreds of KB, parsed directly out of the raw (already-heap-backed) buffer rather
    // than copied into a stack array first.
    constexpr char kGraphPrefix[] = "openWB/graph/";
    constexpr char kDailyLogPrefix[] = "openWB/log/daily/";
    if (strncmp(topic, kGraphPrefix, sizeof(kGraphPrefix) - 1) == 0) {
        HandleGraphMessage(topic + sizeof(kGraphPrefix) - 1, payload_bytes, length);
        return;
    }
    if (strncmp(topic, kDailyLogPrefix, sizeof(kDailyLogPrefix) - 1) == 0) {
        HandleDailyLogMessage(topic + sizeof(kDailyLogPrefix) - 1);
        return;
    }
#endif

    char payload[kScalarPayloadScratchSize];
    size_t copy_len = length < sizeof(payload) - 1 ? length : sizeof(payload) - 1;
    memcpy(payload, payload_bytes, copy_len);
    payload[copy_len] = '\0';

    uint8_t id;
    const char* rest;
    if (ParseIdAfterPrefix(topic, kSimpleApiChargepointPrefix, &id, &rest)) {
        HandleChargepointMessage(id, rest, payload);
        return;
    }
    if (ParseIdAfterPrefix(topic, kRawChargepointPrefix, &id, &rest)) {
        if (strcmp(rest, "set/log") == 0) HandleLogMessage(id, payload);
        else if (strcmp(rest, "set/charge_template") == 0) HandleChargeTemplateMessage(id, payload);
        return;
    }
#ifdef ARDUINO_ESP32P4_DEV
    if (ParseIdAfterPrefix(topic, kVehiclePrefix, &id, &rest)) {
        if (strcmp(rest, "name") == 0) state::State().SetVehicleName(id, payload);
        return;
    }
#endif
    HandleGlobalMessage(topic, payload);
}

// Shared by Subscribe()'s initial per-chargepoint burst and Loop()'s retry for whichever
// chargepoint didn't go valid from that burst (see Loop()'s own comment) — one place to
// keep the three topics in sync rather than two copies that could drift apart.
void SubscribeChargepointTopics(uint8_t id) {
    char topic[48];
    snprintf(topic, sizeof(topic), "openWB/simpleAPI/chargepoint/%u/#", id);
    SubscribeTopic(topic);
    snprintf(topic, sizeof(topic), "openWB/chargepoint/%u/set/log", id);
    SubscribeTopic(topic);
    snprintf(topic, sizeof(topic), "openWB/chargepoint/%u/set/charge_template", id);
    SubscribeTopic(topic);
}

void Subscribe() {
    const config::AppConfig& cfg = config::Store().Get();

    // Battery has no simpleAPI total topic yet (only PV does) — switch once it lands.
    SubscribeTopic("openWB/simpleAPI/pv/total/get/power");
    SubscribeTopic("openWB/bat/get/power");
    SubscribeTopic("openWB/bat/get/soc");
    SubscribeTopic("openWB/simpleAPI/counter/get/power");
    SubscribeTopic("openWB/simpleAPI/counter/set/home_consumption");
    // Readable anonymously even with user management on — see GlobalStatus's comment.
    SubscribeTopic("openWB/system/security/user_management_active");
    SubscribeTopic("openWB/general/allow_unencrypted_access");
    SubscribeTopic(kHierarchyRootIdTopic);
#ifdef ARDUINO_ESP32P4_DEV
    // Deferred to DoDeferredGraphSubscribe, called from Loop() a few seconds from now —
    // not subscribed here directly. These are the only subscriptions covering
    // potentially-large retained payloads (16 graph history chunks, each up to several
    // KB); asking for them immediately would let the broker start streaming them before
    // hierarchy's own reply (subscribed just above) has even been read off the socket,
    // let alone parsed into the chargepoint-specific subscribes it triggers — on this
    // board's weaker hosted-over-SDIO link, that reproduced live as chargepoint/flow data
    // (and the "no chargepoint data" hint) taking noticeably longer to appear than on the
    // S3. Giving hierarchy discovery a clear few seconds before even requesting the large
    // stuff keeps it from ever queuing up ahead of the data that actually matters first.
    g_deferred_subscribe_pending = true;
    g_deferred_subscribe_armed_at_ms = millis();
#endif
    // Already known from a prior connection on this boot — a new MQTT session has no memory
    // of our old subscriptions, same reconnect handling as the extra counters/consumers
    // below, so resubscribe unconditionally rather than through
    // EnsureRootCounterFlagSubscribed's dedup check (which would wrongly skip this, since
    // g_root_flag_topic already holds the right string from before the disconnect). If the
    // root id isn't known yet, HandleHierarchyRootIdMessage subscribes it once the retained
    // id message above arrives.
    if (g_root_counter_id_known) SubscribeTopic(g_root_flag_topic);
    // A single multi-level wildcard (instead of two single-level "+/id"/"+/type" ones) is
    // what actually lets this project see nodes nested behind a sub-distribution counter —
    // "+" only ever matches exactly one topic level, so the previous subscriptions could
    // never have matched a grandchild's topic in the first place, with no error on either
    // side (a subscription that matches nothing looks identical to a broker that's quiet).
    // Checked and logged here specifically (unlike every other subscribe() call in this
    // function) because a broker ACL permissive enough for the old, narrower "+/id"/"+/type"
    // filters could still reject this broader one outright — the exact same "looks healthy,
    // discovers nothing" failure mode this whole fix is trying to make diagnosable.
    if (!SubscribeTopic("openWB/simpleAPI/counter/get/hierarchy/1/children/#")) {
        util::LogWarn(kTag, "hierarchy subscribe failed (broker ACL?) — nested counters/consumers won't be discovered");
    }
    // Already-discovered extra counters/consumers (from a prior connection) need
    // re-subscribing explicitly on every fresh connect — a new MQTT session has no memory
    // of them, and they won't be rediscovered until/unless the hierarchy topic republishes.
    for (uint8_t i = 0; i < g_extra_counter_count; ++i) SubscribeExtraCounter(g_extra_counters[i].id);
    for (uint8_t i = 0; i < g_extra_consumer_count; ++i) SubscribeExtraConsumer(g_extra_consumers[i].id);

    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
        SubscribeChargepointTopics(config::GetChargepointId(cfg, i));
    }
    // See Loop()'s retry — a fresh burst starts each slot's budget over.
    for (uint8_t i = 0; i < config::AppConfig::kMaxChargepoints; ++i) {
        g_chargepoint_subscribe_retries_left[i] = kChargepointSubscribeMaxRetries;
    }
    g_last_chargepoint_subscribe_retry_ms = millis();
    if (!g_root_counter_id_known) {
        g_hierarchy_root_id_retries_left = kHierarchyRootIdMaxRetries;
        g_last_hierarchy_root_id_retry_ms = millis();
    }
}

#ifdef ARDUINO_ESP32P4_DEV
// The deferred half of Subscribe() — see its own comment for why. Called once from
// Loop(), kDeferredSubscribeDelayMs after a successful connect.
void DoDeferredGraphSubscribe() {
    // Timing breadcrumb — see HandleHierarchyRootIdMessage's own.
    char msg[48];
    snprintf(msg, sizeof(msg), "deferred graph subscribe firing at %lums", static_cast<unsigned long>(millis()));
    util::LogInfo(kTag, msg);
    // "+" (one topic level), not a literal "alllivevaluesJson+" — MQTT wildcards only ever
    // match a whole level between slashes, never a partial string within one; this matches
    // every leaf topic openWB publishes directly under openWB/graph/ (alllivevaluesJson,
    // alllivevaluesJson1..16, lastlivevaluesJson) — see HandleGraphMessage for how the
    // ones this project doesn't want are filtered back out.
    SubscribeTopic("openWB/graph/+");
    g_graph_chunks_seen_mask = 0; // see Loop()'s retry — a fresh burst starts the count over
    g_last_graph_chunk_retry_ms = millis();
    // A reconnect drops every subscription; if a day was being viewed when that happened,
    // its topic needs re-subscribing the same way the extra counters/consumers above do.
    if (g_daily_log_subscribed_topic[0] != '\0') SubscribeTopic(g_daily_log_subscribed_topic);
    // Real names for the graph legend's vehicle SoC lines (see AppState::SetVehicleName) —
    // one subscription per possible ev{id}-soc slot rather than discovery-based like
    // chargepoints, since the id range is already fixed by GraphSample::kMaxVehicles.
    for (uint8_t i = 0; i < openwb::GraphSample::kMaxVehicles; ++i) {
        char topic[32];
        snprintf(topic, sizeof(topic), "openWB/vehicle/%u/name", i);
        SubscribeTopic(topic);
    }
    g_last_vehicle_name_retry_ms = millis(); // this burst already just asked for all of them
}
#endif

bool Connect() {
    const config::AppConfig& cfg = config::Store().Get();

    Client* net_client = &g_plain_client;
    if (cfg.mqtt_use_tls) {
        if (!cfg.mqtt_validate_cert) g_secure_client.setInsecure(); // broker cert is self-signed
        net_client = &g_secure_client;
    }
    g_mqtt.setClient(*net_client);
    g_mqtt.setServer(cfg.mqtt_host, cfg.mqtt_port);
    g_mqtt.setCallback(OnMessage);
    g_mqtt.setBufferSize(kMqttBufferSize);
#ifdef ARDUINO_ESP32P4_DEV
    g_mqtt.setStream(g_daily_log_sink); // see its own comment and OnMessage's SinkResetGuard
#endif
    // PubSubClient's default socketTimeout is 15s; its own blocking read loop
    // (readByte's while(!available()) yield();) only cooperatively yields, which doesn't
    // reliably let CPU 0's idle task run under this project's 5s task watchdog
    // (CONFIG_ESP_TASK_WDT_TIMEOUT_S) — confirmed live: a slow-to-answer socket during
    // the post-connect subscribe burst tripped it and rebooted the device. 4s here still
    // leaves a watchdog-safe margin while giving connect()'s CONNACK read real broker
    // latency slack; raised further once the connection is up, below.
    g_mqtt.setSocketTimeout(4);
#ifdef ARDUINO_ESP32P4_DEV
    // loop() tolerates MQTT_MAX_MISSED_PINGS missed pings (see lib/pubsubclient's own
    // README-OPENWB-PATCH.md) before giving up, so keepAlive*(MQTT_MAX_MISSED_PINGS+1) is
    // the total silence this board's link gets before a reconnect is forced: 15s*3 = 45s
    // — shorter than this board's "periodic full-link stall" (see the same README)
    // actually lasts sometimes, confirmed live via the debug log showing a steady ~45s
    // reconnect cadence even at idle. 20s*3 = 60s gives the stall more room to pass on
    // its own before paying for a full reconnect + resubscribe cycle (itself what was
    // leaving chargepoint data stale for minutes at a time) — kept safely under
    // net_task.cpp's separate kLinkWedgeRestartMs (90s), which reboots the whole device
    // if nothing at all comes through for that long; this should never race that.
    g_mqtt.setKeepAlive(20);
#endif

    // g_client_id (<=31 chars device_name + '-' + 8 hex chars + NUL) outlives this
    // function — RequestDailyLog's command topic reuses it, same id every reconnect.
    snprintf(g_client_id, sizeof(g_client_id), "%s-%08x", cfg.device_name,
              static_cast<unsigned>(ESP.getEfuseMac() & 0xFFFFFFFF));

    bool connected = cfg.mqtt_username[0] != '\0'
                          ? g_mqtt.connect(g_client_id, cfg.mqtt_username, cfg.mqtt_password)
                          : g_mqtt.connect(g_client_id);

    if (connected) {
        util::LogInfo(kTag, "connected to broker");
        g_last_message_ms = millis(); // see MillisSinceLastMessage
        // Was tightened to 2s here, just for the post-connect subscribe burst that
        // actually crashed (see above) — on the JC8012P4A1C's ESP-Hosted WiFi (SDIO link
        // to a separate ESP32-C6, not this chip's own radio), that turned out tight
        // enough to misread an ordinary momentary stall on the link as a dead connection,
        // forcing a reconnect every ~40s even at idle (confirmed live via the debug log's
        // repeated "connected to broker" lines) — and avoiding exactly that kind of
        // reconnect-mid-transfer is why getDailyLog's reply (hundreds of KB, taking real
        // time to arrive) was going through g_daily_log_sink's own Stream path instead of
        // PubSubClient's small internal buffer in the first place; a timeout this tight
        // defeated that by dropping the connection before the transfer ever finished. 2s
        // was only ever a stand-in for the watchdog fix below, not a real deadline this
        // link can actually meet — now that readByte's wait loop truly yields (delay(1),
        // not yield() — see lib/pubsubclient's own README-OPENWB-PATCH.md) instead of
        // starving the idle task, the watchdog no longer needs a tight timeout to avoid
        // tripping, so this can give the link realistic slack instead.
        g_mqtt.setSocketTimeout(8);
        Subscribe();
    } else {
        util::LogWarn(kTag, "broker connect failed");
    }
    return connected;
}

void Publish(uint8_t chargepoint_id, const char* param, const char* value) {
    // "openWB/simpleAPI/set/chargepoint/<id>/instant_charging_limit_amount" alone is 65
    // bytes including the null terminator — a 64-byte buffer silently truncated it to
    // ".../instant_charging_limit_amoun", a topic openWB never recognized, so the write
    // was dropped with no error. Sized with real headroom instead of the next-exact fit.
    char topic[96];
    snprintf(topic, sizeof(topic), "openWB/simpleAPI/set/chargepoint/%u/%s", chargepoint_id, param);
    g_mqtt.publish(topic, value, /*retained=*/true);
}

} // namespace

void Init() { Connect(); }

void Loop() {
    if (!g_mqtt.connected()) {
        static uint32_t last_attempt_ms = 0;
        uint32_t now = millis();
        if (now - last_attempt_ms < kReconnectIntervalMs) return;
        last_attempt_ms = now;
        Connect();
        return;
    }
    uint32_t now_ms = millis();
#ifdef ARDUINO_ESP32P4_DEV
    // See Subscribe()'s own comment on why this is deferred rather than immediate. Same
    // rollover-safe unsigned-subtraction idiom as every other retry/interval check in
    // this function.
    if (g_deferred_subscribe_pending && millis() - g_deferred_subscribe_armed_at_ms >= kDeferredSubscribeDelayMs) {
        g_deferred_subscribe_pending = false;
        DoDeferredGraphSubscribe();
    }
    // A vehicle name topic is retained, so a fresh SUBSCRIBE should always get it back —
    // but this board's own weak RSSI means a subscribe burst right after a reconnect (see
    // Subscribe()'s own vehicle-name loop) occasionally loses one, leaving that legend
    // entry on its "Fahrzeug N" fallback indefinitely (reproduced live: names never
    // self-recovered without a full reboot). Re-issuing the subscribe for whichever
    // vehicles still have no name, every kVehicleNameRetryIntervalMs, is a cheap, safe way
    // to self-heal that without touching the underlying link instability — MQTT redelivers
    // a topic's retained message on every SUBSCRIBE, whether or not already subscribed.
    // g_last_vehicle_name_retry_ms is also stamped by DoDeferredGraphSubscribe() itself
    // (that burst just asked for all of them), so this doesn't immediately re-fire the
    // moment g_deferred_subscribe_pending clears.
    constexpr uint32_t kVehicleNameRetryIntervalMs = 30000;
    if (!g_deferred_subscribe_pending && now_ms - g_last_vehicle_name_retry_ms >= kVehicleNameRetryIntervalMs) {
        g_last_vehicle_name_retry_ms = now_ms;
        for (uint8_t i = 0; i < openwb::GraphSample::kMaxVehicles; ++i) {
            char name[24] = "";
            state::State().GetVehicleName(i, name, sizeof(name));
            if (name[0] != '\0') continue;
            char topic[32];
            snprintf(topic, sizeof(topic), "openWB/vehicle/%u/name", i);
            SubscribeTopic(topic);
        }
    }

    // Same loss mechanism as the vehicle-name retry above, but for the live graph's 16
    // openWB/graph/alllivevaluesJsonN chunks — each potentially several KB, so a weak-RSSI
    // burst right after connect is even more likely to drop one than it is a few-byte
    // vehicle name. A dropped chunk just stays empty forever otherwise (nothing else ever
    // re-publishes a SPECIFIC chunk on its own — see Subscribe()'s wildcard), which is
    // exactly what reproduced live as "graph only shows ~10 minutes after a restart"
    // instead of the full ~2h window. Re-issuing the whole openWB/graph/+ subscribe
    // re-delivers every chunk's retained message, whether or not already subscribed, so it
    // re-wins the race for whichever ones got lost. Unbounded, unlike the per-connection
    // retries above: HandleGraphMessage sets a chunk's bit whether it carried real samples
    // or graphing.sh's "-" not-populated-yet placeholder, so once all 16 are in this stops
    // on its own — there's nothing here that can legitimately stay missing forever.
    constexpr uint32_t kGraphChunkRetryIntervalMs = 30000;
    constexpr uint16_t kAllGraphChunksSeenMask =
        static_cast<uint16_t>((1u << state::AppState::kLiveGraphChunkCount) - 1);
    // g_graph_chunks_seen_mask is only actually reset inside DoDeferredGraphSubscribe, not
    // by Subscribe() itself on a reconnect — so right after a reconnect it can still hold a
    // stale, incomplete snapshot from the connection that just dropped. Without this guard,
    // that stale state could satisfy every condition below on the very next Loop() tick,
    // firing the large openWB/graph/+ burst immediately instead of waiting the 5s this
    // whole deferral exists to enforce.
    if (!g_deferred_subscribe_pending && g_graph_chunks_seen_mask != kAllGraphChunksSeenMask &&
        now_ms - g_last_graph_chunk_retry_ms >= kGraphChunkRetryIntervalMs) {
        g_last_graph_chunk_retry_ms = now_ms;
        SubscribeTopic("openWB/graph/+");
    }
#endif
    // A chargepoint's simpleAPI/#, set/log, and set/charge_template subscribes (see
    // SubscribeChargepointTopics, called from Subscribe()'s per-chargepoint loop) are three
    // separate SUBSCRIBE packets sent back-to-back with no read of the socket in between —
    // PubSubClient::subscribe() can silently fail to write one if the TCP send stalls, and
    // nothing upstream retries or even logs it. Reproduced live: with two chargepoints
    // configured, one never went valid for the rest of the session while the other worked
    // fine, with no reconnect or error anywhere in the log. openWB republishes a
    // chargepoint's retained state on every fresh SUBSCRIBE, so re-asking for whichever
    // configured chargepoint hasn't gone valid yet, every
    // kChargepointSubscribeRetryIntervalMs, self-heals this the same way as the vehicle-name
    // retry above. Bounded per chargepoint, like the graph-chunk retry: a misconfigured id
    // that doesn't exist on the openWB side would otherwise retry forever. Not under
    // ARDUINO_ESP32P4_DEV — the lost-subscribe-packet mechanism isn't specific to this
    // board's hosted WiFi, just more likely on it.
    //
    // Deliberately NOT gated on GetChargepointStatus(i).valid (unlike the similarly-shaped
    // vehicle-name/graph-chunk retries): valid only reflects simpleAPI/#'s own SUBSCRIBE —
    // of the three packets SubscribeChargepointTopics fires, set/charge_template (chargemode
    // feedback) or set/log could independently be the one silently dropped while
    // simpleAPI/# succeeds, leaving the chargepoint "valid" and this retry permanently
    // skipped even though chargemode echoes never arrive. Reproduced live: a chargemode
    // change took 21+ seconds to show up on-screen, recovering only once an unrelated full
    // reconnect happened to re-subscribe everything from scratch. Retrying all three
    // unconditionally is cheap — a redundant SUBSCRIBE just gets the same retained state
    // republished again — and still bounded by the existing per-chargepoint retry budget.
    constexpr uint32_t kChargepointSubscribeRetryIntervalMs = 15000;
    if (now_ms - g_last_chargepoint_subscribe_retry_ms >= kChargepointSubscribeRetryIntervalMs) {
        g_last_chargepoint_subscribe_retry_ms = now_ms;
        const config::AppConfig& cfg = config::Store().Get();
        for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
            if (g_chargepoint_subscribe_retries_left[i] == 0) continue;
            --g_chargepoint_subscribe_retries_left[i];
            SubscribeChargepointTopics(config::GetChargepointId(cfg, i));
        }
    }
    // Same lost-subscribe-packet mechanism, but for the one topic almost everything else in
    // this file depends on (chargepoint/counter/consumer discovery, home-consumption
    // totals) — reproduced live sitting unknown for minutes on a stable connection while
    // this board's weak RSSI kept dropping it. Every openWB install has a root counter, so
    // unlike the chargepoint retry this isn't gated on config; it just stops once learned
    // (g_root_counter_id_known never resets once true).
    constexpr uint32_t kHierarchyRootIdRetryIntervalMs = 15000;
    if (!g_root_counter_id_known && g_hierarchy_root_id_retries_left > 0 &&
        now_ms - g_last_hierarchy_root_id_retry_ms >= kHierarchyRootIdRetryIntervalMs) {
        g_last_hierarchy_root_id_retry_ms = now_ms;
        --g_hierarchy_root_id_retries_left;
        SubscribeTopic(kHierarchyRootIdTopic);
    }
    // PubSubClient::loop() reads at most one queued MQTT packet per call (confirmed in
    // its source: `if (_client->available())`, not a `while`). The net task only calls
    // Loop() once per 50ms tick, so a burst of topics changing together (e.g. several
    // fields after a chargemode switch on openWB) could take many ticks to fully drain
    // — seconds of real lag behind what the broker already has. Draining a bounded
    // batch per call catches up immediately; it's cheap when there's nothing queued,
    // since loop() just checks the keepalive timer and returns.
    //
    // vTaskDelay(1) between iterations — not just yield() — matters on the JC8012P4A1C:
    // its openWB/graph/+ subscription (see Subscribe()) means a burst right after connect
    // can include several multi-KB retained messages, each taking real time to read off
    // the socket and JSON-parse, where every other board in this loop only ever sees tiny
    // scalar payloads. 20 of those back-to-back with no yield starved CPU0's idle task
    // past the watchdog timeout and rebooted the device (confirmed live). yield() alone
    // doesn't fix it: FreeRTOS only lets it hand off to an equal-or-higher-priority task,
    // and idle runs at the lowest priority there is, so it's never actually scheduled by
    // a plain yield() here — an actual delay (even one tick) is what gives it a turn.
    for (uint8_t i = 0; i < kMaxMessagesPerLoop && g_mqtt.connected(); ++i) {
        g_mqtt.loop();
        vTaskDelay(1);
    }
}

bool IsConnected() { return g_mqtt.connected(); }

uint32_t MillisSinceLastMessage() { return millis() - g_last_message_ms; }

void SetChargemode(uint8_t chargepoint_id, ChargeMode mode) {
    Publish(chargepoint_id, "chargemode", ChargeModeToApiValue(mode));
}

void SetChargecurrent(uint8_t chargepoint_id, float amps) {
    char value[8];
    snprintf(value, sizeof(value), "%d", static_cast<int>(amps));
    Publish(chargepoint_id, "chargecurrent", value);
}

void SetChargepointLock(uint8_t chargepoint_id, bool locked) {
    Publish(chargepoint_id, "chargepoint_lock", locked ? "true" : "false");
}

void SetInstantLimitType(uint8_t chargepoint_id, const char* type) {
    Publish(chargepoint_id, "instant_charging_limit", type);
}

void SetInstantLimitSoc(uint8_t chargepoint_id, float soc_percent) {
    char value[8];
    snprintf(value, sizeof(value), "%d", static_cast<int>(soc_percent));
    Publish(chargepoint_id, "instant_charging_limit_soc", value);
}

void SetInstantLimitAmount(uint8_t chargepoint_id, float amount_kwh) {
    char value[8];
    snprintf(value, sizeof(value), "%d", static_cast<int>(amount_kwh));
    Publish(chargepoint_id, "instant_charging_limit_amount", value);
}

void SetPvLimitType(uint8_t chargepoint_id, const char* type) {
    Publish(chargepoint_id, "pv_charging_limit", type);
}

void SetPvLimitSoc(uint8_t chargepoint_id, float soc_percent) {
    char value[8];
    snprintf(value, sizeof(value), "%d", static_cast<int>(soc_percent));
    Publish(chargepoint_id, "pv_charging_limit_soc", value);
}

void SetPvLimitAmount(uint8_t chargepoint_id, float amount_kwh) {
    char value[8];
    snprintf(value, sizeof(value), "%d", static_cast<int>(amount_kwh));
    Publish(chargepoint_id, "pv_charging_limit_amount", value);
}

void SetMaxPriceEcoCt(uint8_t chargepoint_id, float price_ct) {
    // Despite the wiki calling this topic's unit "EUR" (example "0.25"), empirically
    // openWB expects the plain ct/kWh number and does its own ct->EUR/Wh conversion
    // (confirmed live: sending price_ct/100 here, i.e. pre-converting to EUR, produced
    // a stored price 100x too small — exactly the gap closed by not pre-dividing).
    char value[16];
    snprintf(value, sizeof(value), "%.1f", price_ct);
    Publish(chargepoint_id, "max_price_eco", value);
}

uint8_t GetExtraCounterCount() {
    LOCK(&g_extra_components_lock);
    uint8_t count = g_extra_counter_count;
    UNLOCK(&g_extra_components_lock);
    return count;
}

ExtraComponentDiag GetExtraCounter(uint8_t index) {
    LOCK(&g_extra_components_lock);
    ExtraComponentDiag diag{};
    if (index < g_extra_counter_count) {
        const ExtraComponent& c = g_extra_counters[index];
        diag = {c.id, c.power, c.power_valid, c.flag, c.excluded_from_home_consumption, c.local_power_uncertain};
    }
    UNLOCK(&g_extra_components_lock);
    return diag;
}

uint8_t GetExtraConsumerCount() {
    LOCK(&g_extra_components_lock);
    uint8_t count = g_extra_consumer_count;
    UNLOCK(&g_extra_components_lock);
    return count;
}

ExtraComponentDiag GetExtraConsumer(uint8_t index) {
    LOCK(&g_extra_components_lock);
    ExtraComponentDiag diag{};
    if (index < g_extra_consumer_count) {
        const ExtraComponent& c = g_extra_consumers[index];
        diag = {c.id, c.power, c.power_valid, c.flag, c.excluded_from_home_consumption, c.local_power_uncertain};
    }
    UNLOCK(&g_extra_components_lock);
    return diag;
}

HcFlag GetRootHomeConsumptionFlag() {
    LOCK(&g_extra_components_lock);
    HcFlag flag = g_root_flag;
    UNLOCK(&g_extra_components_lock);
    return flag;
}

#ifdef ARDUINO_ESP32P4_DEV
void RequestDailyLog(const char* date_yyyymmdd) {
    char topic[48];
    snprintf(topic, sizeof(topic), "openWB/log/daily/%s", date_yyyymmdd);
    // Subscribed before publishing the command below, same ordering as quartz's own
    // useDailyLog.ts — openWB answers with no retain flag, so a reply that lands before
    // we're subscribed is simply gone.
    if (strcmp(g_daily_log_subscribed_topic, topic) != 0) {
        if (g_daily_log_subscribed_topic[0] != '\0') g_mqtt.unsubscribe(g_daily_log_subscribed_topic);
        SubscribeTopic(topic);
        strncpy(g_daily_log_subscribed_topic, topic, sizeof(g_daily_log_subscribed_topic) - 1);
        g_daily_log_subscribed_topic[sizeof(g_daily_log_subscribed_topic) - 1] = '\0';
    }

    state::State().SetDayGraphRequested();

    // openWB/command.py subscribes "openWB/command/#" and reads the connection id from
    // the topic itself purely for its own error-toast bookkeeping — the reply above
    // isn't addressed to it, so any stable id works; this project's own MQTT client id
    // is as good as any.
    char command_topic[100];
    snprintf(command_topic, sizeof(command_topic), "openWB/set/command/%s/todo/getDailyLog", g_client_id);
    char payload[72];
    snprintf(payload, sizeof(payload), "{\"command\":\"getDailyLog\",\"data\":{\"date\":\"%s\"}}", date_yyyymmdd);
    g_mqtt.publish(command_topic, payload, /*retained=*/false);
}
#else
void RequestDailyLog(const char* /*date_yyyymmdd*/) {}
#endif

} // namespace mqtt
} // namespace openwb
