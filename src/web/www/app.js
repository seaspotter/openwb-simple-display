// The web page's own light/dark appearance is independent of the display's own
// "Darstellung" setting below — this is just how the page looks in your browser,
// remembered per-browser via localStorage, not written to the device at all.
function initWebUiTheme() {
  const toggle = document.getElementById("webui-theme-toggle");
  const saved = localStorage.getItem("webui-theme");
  const dark = saved ? saved === "dark" : window.matchMedia("(prefers-color-scheme: dark)").matches;
  applyWebUiTheme(dark);
  toggle.checked = dark;
  toggle.addEventListener("change", () => applyWebUiTheme(toggle.checked));
}

function applyWebUiTheme(dark) {
  document.documentElement.setAttribute("data-theme", dark ? "dark" : "light");
  localStorage.setItem("webui-theme", dark ? "dark" : "light");
}

function showToast(message) {
  const toast = document.getElementById("toast");
  toast.textContent = message;
  toast.classList.add("visible");
  setTimeout(() => toast.classList.remove("visible"), 2500);
}

function postJson(url, body) {
  return fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
}

// A plain fetch() has no timeout of its own — observed, for the device's own polling
// endpoints, sitting far longer than expected before rejecting once the device is no
// longer there to answer (e.g. mid-reboot), which read as the UI getting stuck on
// whatever it last showed. Every poll loop against this device uses this instead of a
// bare fetch().
function fetchWithTimeout(url, timeoutMs = 3000) {
  const controller = new AbortController();
  const timeoutId = setTimeout(() => controller.abort(), timeoutMs);
  return fetch(url, { signal: controller.signal }).finally(() => clearTimeout(timeoutId));
}

async function loadConfig() {
  const res = await fetch("/api/config");
  const cfg = await res.json();

  document.getElementById("device-title").textContent = cfg.device_name;
  document.getElementById("device_name").value = cfg.device_name || "";
  currentDeviceName = cfg.device_name || "";
  currentRevision = cfg.revision;
  document.getElementById("ota_auto_check").value = String(cfg.ota_auto_check);
  document.getElementById("ota_auto_install").value = String(cfg.ota_auto_install);
  document.getElementById("mqtt_host").value = cfg.mqtt_host || "";
  document.getElementById("mqtt_username").value = cfg.mqtt_username || "";
  document.getElementById("mqtt_use_tls").value = String(cfg.mqtt_use_tls);
  currentMqttPort = cfg.mqtt_port;
  document.getElementById("chargepoint_ids").value = (cfg.chargepoint_ids || []).join(", ");
  // The common first-setup gap: a broker is saved, but no chargepoint has been picked
  // yet — that's always two separate saves (chargepoints only appear once the device
  // has actually connected to the broker just saved, which needs its own restart
  // first), not a sign anything failed. Shown by state, not by how the user got here,
  // so it also covers manually typing the host instead of using broker discovery.
  const needsChargepointPick = Boolean(cfg.mqtt_host) && (cfg.chargepoint_ids || []).length === 0;
  document.getElementById("chargepoint-setup-hint").hidden = !needsChargepointPick;
  document.getElementById("brightness_pct").value = cfg.brightness_pct;
  // The P4 board's UI layout is landscape-only — 90/270 would ask for a portrait layout
  // that doesn't exist, so they're removed rather than offered as settings that save fine
  // but silently do nothing (see api_routes.cpp's board_landscape_only comment).
  if (cfg.board_landscape_only) {
    const rotationSelect = document.getElementById("rotation");
    for (const option of Array.from(rotationSelect.options)) {
      if (option.value === "90" || option.value === "270") option.remove();
    }
  }
  document.getElementById("rotation").value = String(cfg.rotation || 0);
  document.getElementById("screen_timeout_s").value = cfg.screen_timeout_s;
  document.getElementById("sleep_schedule_enabled").value = String(cfg.sleep_schedule_enabled);
  document.getElementById("sleep_start").value = toTimeInput(cfg.sleep_start_hour, cfg.sleep_start_min);
  document.getElementById("wake_start").value = toTimeInput(cfg.wake_start_hour, cfg.wake_start_min);
  document.getElementById("seasonal_decorations_enabled").value = String(cfg.seasonal_decorations_enabled);
  document.getElementById("graph_consumption_below_zero").value = String(cfg.graph_consumption_below_zero);
  document.getElementById("dark_mode").value = String(cfg.dark_mode);
  document.getElementById("dark_mode_schedule").value = String(cfg.dark_mode_schedule);
  document.getElementById("schedule_light_start").value = toTimeInput(
    cfg.schedule_light_start_hour,
    cfg.schedule_light_start_min
  );
  document.getElementById("schedule_dark_start").value = toTimeInput(
    cfg.schedule_dark_start_hour,
    cfg.schedule_dark_start_min
  );
  applyAllFieldToggles();
  document.getElementById("pin-status").textContent = cfg.has_web_ui_pin ? "Aktiv" : "Deaktiviert";
  loadDiscoveredChargepoints();
}

function toTimeInput(hour, minute) {
  return `${String(hour).padStart(2, "0")}:${String(minute).padStart(2, "0")}`;
}

// Shows targetId exactly when selectId's current value equals showValue (as a string,
// since <select> values are always strings) — the shared shape behind every "pick a
// mode, reveal the fields that mode needs" toggle on this page. `displayValue` is the
// CSS display mode to show it with — "flex" for the two-up .field-row time pickers,
// "block" (the default) for a plain single-column div.
function toggleFieldVisibility(selectId, targetId, showValue, displayValue = "block") {
  const shown = document.getElementById(selectId).value === showValue;
  document.getElementById(targetId).style.display = shown ? displayValue : "none";
}

// Declared once, here, rather than as a separate named function plus a separate
// addEventListener call for each (how this page previously shipped a toggle whose
// listener got forgotten) — initFieldToggles() below wires every entry's listener from
// this same list, so adding one can't miss that step.
const kFieldToggles = [
  { select: "ota_auto_check", target: "ota-auto-install-field", showValue: "true" },
  { select: "sleep_schedule_enabled", target: "sleep-schedule-time-fields", showValue: "true", displayValue: "flex" },
  { select: "dark_mode_schedule", target: "schedule-time-fields", showValue: "1", displayValue: "flex" },
  { select: "mqtt_use_tls", target: "mqtt-auth-fields", showValue: "true" },
];

// No editable port field — simpleAPI only ever listens on 1883/8883, derived from the
// Verbindung select, unless a just-picked discovered broker set an exact one (one-shot;
// see renderBrokerResults). currentMqttPort carries that (or the already-saved port)
// through later saves that don't touch the broker fields at all — without it, e.g.
// saving a brightness change would silently flip a discovered non-default port back to
// 1883/8883.
// Set by loadConfig(), compared in saveAndRestart() against the submitted value — a
// rename changes the mDNS hostname this very page is reachable at, which no other
// setting does, so that one case can't just reload/poll the page's own (about to go
// stale) origin like every other save does.
let currentDeviceName = null;

// The config revision this page last loaded — sent back with every save so the device
// can tell a stale save (this page was left open while something else, e.g. a second tab
// or the on-device brightness slider, saved in between) apart from a fresh one. See
// ConfigStore::UpdateIfRevisionMatches's own comment for why.
let currentRevision = null;

let pendingDiscoveredPort = null;
let currentMqttPort = null;

function mqttPortForCurrentSelection() {
  if (pendingDiscoveredPort !== null) {
    currentMqttPort = pendingDiscoveredPort;
    pendingDiscoveredPort = null;
  }
  return currentMqttPort;
}

function applyFieldToggle(toggle) {
  toggleFieldVisibility(toggle.select, toggle.target, toggle.showValue, toggle.displayValue || "block");
}

// Re-applies every toggle's current state — called once after loadConfig() populates
// all the <select>s, rather than once per toggle in the middle of that function.
function applyAllFieldToggles() {
  kFieldToggles.forEach(applyFieldToggle);
}

function initFieldToggles() {
  kFieldToggles.forEach((toggle) => {
    document.getElementById(toggle.select).addEventListener("change", () => applyFieldToggle(toggle));
  });
  // Manually switching Verschlüsselung (not picking a discovered broker, which sets
  // pendingDiscoveredPort instead) moves the port to that choice's standard one.
  document.getElementById("mqtt_use_tls").addEventListener("change", (e) => {
    currentMqttPort = e.target.value === "true" ? 8883 : 1883;
  });
}

// Wires every (i) button to show/hide the .info-box its data-target names — one listener
// setup for every "heading or label with a longer explanation behind a click" instance on
// the page, rather than repeating this per button.
function initInfoButtons() {
  document.querySelectorAll(".info-btn").forEach((btn) => {
    const target = document.getElementById(btn.dataset.target);
    if (!target) return;
    btn.addEventListener("click", () => {
      const show = target.hasAttribute("hidden");
      if (show) target.removeAttribute("hidden");
      else target.setAttribute("hidden", "");
      btn.classList.toggle("active", show);
    });
  });
}

const kMaxChargepoints = 6; // matches AppConfig::kMaxChargepoints

// Keeps the checkbox list in sync with chargepoint_ids' *current* value rather than
// overwriting it from scratch each poll — otherwise a box the user just (un)checked
// would flicker back to its pre-click state on the next 5s refresh, before their own
// change actually reaches Speichern & Neustart.
function currentChargepointIds() {
  return document
    .getElementById("chargepoint_ids")
    .value.split(",")
    .map((s) => parseInt(s.trim(), 10))
    .filter((n) => !isNaN(n));
}

function onChargepointCheckboxChanged(event) {
  const checked = Array.from(document.querySelectorAll(".chargepoint-pick input:checked")).map((el) =>
    parseInt(el.value, 10)
  );
  if (checked.length > kMaxChargepoints) {
    showToast(`Maximal ${kMaxChargepoints} Ladepunkte gleichzeitig.`);
    // Revert: uncheck whichever box just pushed the count over the limit.
    event.target.checked = false;
    return;
  }
  document.getElementById("chargepoint_ids").value = checked.join(", ");
}

let brokerDiscoveryPollTimer = null;

function stopBrokerDiscoveryPoll() {
  if (brokerDiscoveryPollTimer !== null) {
    clearInterval(brokerDiscoveryPollTimer);
    brokerDiscoveryPollTimer = null;
  }
}

function renderBrokerResults(brokers) {
  const status = document.getElementById("broker-discovery-status");
  if (brokers.length === 0) {
    status.textContent = "Keine openWB-Installation gefunden — bitte Host/IP unten manuell eintragen.";
    return;
  }
  status.innerHTML = brokers
    .map(
      (b) =>
        `<button type="button" class="secondary broker-pick" data-host="${escapeHtml(b.host)}" data-port="${b.port}">${escapeHtml(b.host)}:${b.port} verwenden</button>`
    )
    .join(" ");
  status.querySelectorAll(".broker-pick").forEach((btn) => {
    btn.addEventListener("click", () => {
      document.getElementById("mqtt_host").value = btn.dataset.host;
      // Always verified unencrypted, but mDNS can report a non-default port — carry
      // that exact value through instead of assuming 1883.
      document.getElementById("mqtt_use_tls").value = "false";
      pendingDiscoveredPort = parseInt(btn.dataset.port, 10);
      applyAllFieldToggles();
      // Saves the whole form, not just the broker fields — same as the main
      // "Speichern & Neustart" button, just triggered here instead of requiring a
      // separate click after picking a broker.
      saveAndRestart("broker-discovery-status");
    });
  });
}

async function pollBrokerDiscovery() {
  try {
    const res = await fetchWithTimeout("/api/mqtt/discover/progress");
    const data = await res.json();
    const status = document.getElementById("broker-discovery-status");
    if (data.running) {
      const pct = data.progress_percent >= 0 ? ` ${data.progress_percent} %` : "";
      status.textContent = `Suche läuft…${pct}`;
    } else {
      stopBrokerDiscoveryPoll();
      if (data.error) {
        status.textContent = `Suche nicht möglich: ${data.error}`;
      } else {
        renderBrokerResults(data.brokers || []);
      }
    }
  } catch {
    stopBrokerDiscoveryPoll();
    document.getElementById("broker-discovery-status").textContent =
      "Verbindung zum Display unterbrochen — Suche ggf. erneut starten.";
  }
}

async function discoverBroker() {
  document.getElementById("broker-discovery-status").textContent = "Suche gestartet…";
  await fetch("/api/mqtt/discover", { method: "POST" });
  stopBrokerDiscoveryPoll();
  brokerDiscoveryPollTimer = setInterval(pollBrokerDiscovery, 1000);
}

async function loadDiscoveredChargepoints() {
  const list = document.getElementById("discovered-chargepoints-list");
  let data;
  try {
    const res = await fetchWithTimeout("/api/chargepoints/discovered");
    data = await res.json();
  } catch {
    return; // transient — the next 5s poll tries again, same as loadStatus
  }
  const discovered = data.chargepoints || [];

  if (discovered.length === 0) {
    list.textContent = "Noch keine Ladepunkte erkannt — siehe Hinweis unten.";
    return;
  }

  const selected = new Set(currentChargepointIds());
  list.innerHTML = discovered
    .map((cp) => {
      const checked = selected.has(cp.id) ? "checked" : "";
      const name = cp.name ? escapeHtml(cp.name) : "(Name noch nicht empfangen)";
      return `<label class="chargepoint-pick">
        <input type="checkbox" value="${cp.id}" ${checked} onchange="onChargepointCheckboxChanged(event)" />
        ${name} <span class="cp-id">ID ${cp.id}</span>
      </label>`;
    })
    .join("");
}

// Only catches "no credentials at all" — a configured but insufficiently-privileged
// user is invisible from here (denied subscribes just deliver nothing), see the manual.
// Deliberately doesn't require global.valid: that flag tracks energy data, which is
// exactly what a denied subscribe prevents from ever arriving — requiring it here would
// make the warning unreachable in the one case it exists to explain. The security/
// diagnostic topics it reads are readable anonymously even when user management blocks
// everything else (see GlobalStatus's comment), so they're available regardless.
function updateUserManagementWarning(global) {
  const warning = document.getElementById("user-management-warning");
  const hasUsername = document.getElementById("mqtt_username").value.trim() !== "";
  warning.hidden = !(global && global.openwb_user_management_active && !hasUsername);
}

async function loadStatus() {
  const res = await fetch("/api/status");
  const data = await res.json();

  updateUserManagementWarning(data.global);

  const rows = [];
  if (data.global) {
    rows.push(rowHtml("PV-Leistung", `${Math.round(data.global.pv_power_w)} W`, "tag-pv"));
    rows.push(rowHtml("Netzleistung", `${Math.round(data.global.grid_power_w)} W`, "tag-grid"));
    if (data.global.battery_soc_percent >= 0) {
      rows.push(rowHtml("Speicher-Leistung", `${Math.round(data.global.battery_power_w)} W`, "tag-battery"));
      rows.push(rowHtml("Speicher-Ladestand", `${Math.round(data.global.battery_soc_percent)}%`, "tag-battery"));
    }
    rows.push(rowHtml("Verbraucher", `${Math.round(data.global.consumer_power_w)} W`, "tag-consumer"));
    rows.push(rowHtml("Hausverbrauch", `${Math.round(data.global.home_consumption_w)} W`, "tag-home"));
    if (data.global.meter_power_w) {
      rows.push(rowHtml("Zähler", `${Math.round(data.global.meter_power_w)} W`, "tag-grid"));
    }
  }
  for (const cp of data.chargepoints || []) {
    const label = cp.charging ? "Lädt" : cp.plugged ? "Angesteckt, wartet" : "Nicht angesteckt";
    const name = cp.name || `Ladepunkt ${cp.id}`;
    rows.push(rowHtml(name, `${label} · ${Math.round(cp.power_w)} W`, "tag-chargepoint"));
  }
  document.getElementById("status-rows").innerHTML = rows.join("") || "Noch keine Daten.";
}

function escapeHtml(text) {
  return String(text)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&#39;");
}

function rowHtml(label, value, cssClass) {
  return `<div class="status-row"><span>${escapeHtml(label)}</span><span class="value ${cssClass}">${escapeHtml(value)}</span></div>`;
}

async function loadInfo() {
  const res = await fetch("/api/info");
  const info = await res.json();
  document.getElementById("fw-version").textContent = info.firmware_version;
}

// A cleared <input type="time"> has value "" — "".split(":").map(Number) is [NaN], which
// JSON.stringify would turn into a bare `null` for the hour key and drop the minute key
// entirely; the server's `is<int>()` check then silently skips both, leaving the old
// value in place despite the page reporting a successful save. Falling back to 0:00
// instead sends a well-formed, visibly-wrong value the person can actually notice and
// correct, rather than an edit that silently didn't take.
function parseTimeInput(elementId, hourKey, minKey) {
  const [hour, minute] = document.getElementById(elementId).value.split(":").map(Number);
  return { [hourKey]: Number.isNaN(hour) ? 0 : hour, [minKey]: Number.isNaN(minute) ? 0 : minute };
}

function readSettingsForm() {
  const chargepointIds = document
    .getElementById("chargepoint_ids")
    .value.split(",")
    .map((s) => parseInt(s.trim(), 10))
    .filter((n) => !isNaN(n))
    .slice(0, kMaxChargepoints);

  const body = {
    revision: currentRevision,
    device_name: document.getElementById("device_name").value,
    ota_auto_check: document.getElementById("ota_auto_check").value === "true",
    ota_auto_install: document.getElementById("ota_auto_install").value === "true",
    mqtt_host: document.getElementById("mqtt_host").value,
    mqtt_port: mqttPortForCurrentSelection(),
    mqtt_username: document.getElementById("mqtt_username").value,
    mqtt_use_tls: document.getElementById("mqtt_use_tls").value === "true",
    chargepoint_ids: chargepointIds,
    brightness_pct: parseInt(document.getElementById("brightness_pct").value, 10),
    rotation: parseInt(document.getElementById("rotation").value, 10),
    screen_timeout_s: parseInt(document.getElementById("screen_timeout_s").value, 10),
    sleep_schedule_enabled: document.getElementById("sleep_schedule_enabled").value === "true",
    ...parseTimeInput("sleep_start", "sleep_start_hour", "sleep_start_min"),
    ...parseTimeInput("wake_start", "wake_start_hour", "wake_start_min"),
    seasonal_decorations_enabled: document.getElementById("seasonal_decorations_enabled").value === "true",
    graph_consumption_below_zero: document.getElementById("graph_consumption_below_zero").value === "true",
    dark_mode: document.getElementById("dark_mode").value === "true",
    dark_mode_schedule: parseInt(document.getElementById("dark_mode_schedule").value, 10),
    ...parseTimeInput("schedule_light_start", "schedule_light_start_hour", "schedule_light_start_min"),
    ...parseTimeInput("schedule_dark_start", "schedule_dark_start_hour", "schedule_dark_start_min"),
  };
  const password = document.getElementById("mqtt_password").value;
  if (password) body.mqtt_password = password;
  return body;
}

// Polls the device until it answers again after a restart, then reloads the page so the
// settings form reflects what's now actually running instead of the stale pre-restart
// state. `statusElementId`, when given, gets the progress text instead of a toast — used
// for the broker-pick flow, where that status line is already visible right next to what
// the person just clicked.
async function waitForDeviceThenReload(statusElementId) {
  const statusEl = statusElementId ? document.getElementById(statusElementId) : null;
  const setStatus = (msg) => (statusEl ? (statusEl.textContent = msg) : showToast(msg));

  setStatus("Neustart läuft — Seite wird automatisch neu geladen…");
  // The restart response can arrive before the device actually drops off the network
  // (it reboots right after responding) — wait a beat before polling, or the first few
  // attempts would just hit the still-live old instance and return immediately.
  await new Promise((resolve) => setTimeout(resolve, 4000));
  // Up to ~3 minutes total: a plain app restart is back in seconds, but a board whose
  // WiFi needs longer to reassociate (observed on the P4's hosted-over-SDIO link) can
  // still take over a minute just to answer its first request again.
  for (let i = 0; i < 50; i++) {
    try {
      const res = await fetchWithTimeout("/api/info", 2000);
      if (res.ok) {
        location.reload();
        return;
      }
    } catch {
      // Still rebooting — keep polling.
    }
    await new Promise((resolve) => setTimeout(resolve, 2000));
  }

  // Falls back to a manual reload rather than leaving the page on its stale
  // pre-restart state indefinitely — a toast alone (2.5s) could easily be missed during
  // a wait this long, so a status element is required here, not optional.
  if (statusEl) {
    statusEl.textContent = "Gerät antwortet noch nicht. ";
    const link = document.createElement("a");
    link.href = "#";
    link.textContent = "Jetzt neu laden";
    link.addEventListener("click", (e) => {
      e.preventDefault();
      location.reload();
    });
    statusEl.appendChild(link);
  } else {
    showToast("Gerät antwortet noch nicht — Seite bei Bedarf manuell neu laden.");
  }
}

async function saveAndRestart(statusElementId) {
  // currentRevision was captured once at page load and goes stale the longer the page
  // sits open — the device bumps its own revision counter on its own (e.g. the on-device
  // brightness slider's debounced auto-save), with nothing telling this tab. Blindly
  // adopting the server's latest revision here would defeat the whole point of the check
  // (it exists so a stale form can't silently overwrite a change made elsewhere); instead,
  // detect the drift and reload the form — same recovery a manual page reload already
  // gave, just automatic, with a clear reason instead of a bare 409. Only acts on a
  // well-formed response: a 401 or an error body that still parses as JSON but has no
  // numeric revision falls through to the save attempt below, whose own check (and 409
  // handling) is the real safety net regardless of whether this probe worked.
  try {
    const freshCfg = await (await fetch("/api/config")).json();
    if (typeof freshCfg.revision === "number" && freshCfg.revision !== currentRevision) {
      await loadConfig();
      showToast("Einstellungen wurden zwischenzeitlich an anderer Stelle geändert — bitte prüfen und erneut speichern.");
      return;
    }
  } catch (e) {
    // Network hiccup on the freshness probe — fall through to the save itself.
  }
  const body = readSettingsForm();
  const renamed = body.device_name && body.device_name !== currentDeviceName;
  const res = await postJson("/api/config", body);
  if (!res.ok) {
    const result = await res.json().catch(() => ({}));
    showToast(result.error || "Einstellungen konnten nicht gespeichert werden.");
    return;
  }
  showToast("Gespeichert — Neustart...");
  try {
    await fetch("/api/restart", { method: "POST" });
  } catch (e) {
    // Expected: the device reboots right after responding.
  }
  if (renamed) {
    // This page's own origin (whether it's the old mDNS name or an IP that happened to
    // match) stops being a reliable way to reach the device the moment it reboots under
    // the new name — mDNS only ever answers for the one hostname currently registered,
    // and polling/reloading this same origin could hang forever on a browser that got
    // here via the old name. Send the person to the new address directly instead of
    // guessing whether the old one still works.
    const statusEl = statusElementId ? document.getElementById(statusElementId) : null;
    const url = `http://${body.device_name}.local/`;
    if (statusEl) {
      // Built with DOM calls rather than innerHTML: device_name is server-validated to
      // alnum+hyphen by the time a save succeeds, but innerHTML with any interpolated
      // value is an XSS anti-pattern regardless — textContent/createElement can't execute
      // whatever ends up in the string.
      statusEl.textContent = "Neustart läuft — danach erreichbar unter ";
      const link = document.createElement("a");
      link.href = url;
      link.textContent = url;
      statusEl.appendChild(link);
    } else {
      showToast(`Neustart läuft — danach erreichbar unter ${url}`);
    }
    return;
  }
  waitForDeviceThenReload(statusElementId);
}

let lastCheckHadUpdate = false;

// The device hands the actual manifest fetch off to its own task and responds to
// /api/ota/check immediately (see ota_manager.cpp's StartUpdateCheck) — running that
// fetch inline on this request used to block the web server's own request-handling
// task for up to a minute, which on the 10.1" board's known-lossy link was long enough
// to trip that task's own watchdog and reboot the device before the check ever
// finished. Poll /api/ota/check/progress instead, same pattern as the install poll below.
let checkPollTimer = null;
// Guards against a slow poll (fetchWithTimeout can itself take longer than the 1s
// interval on this board's lossy link) overlapping the next tick — without this, two
// in-flight polls could both land on the same finished result and each independently
// call confirm()/installUpdate(), risking a double install start.
let checkPollBusy = false;

function stopCheckPoll() {
  if (checkPollTimer !== null) {
    clearInterval(checkPollTimer);
    checkPollTimer = null;
  }
  checkPollBusy = false;
}

async function checkForUpdate() {
  const el = document.getElementById("ota-status");
  el.textContent = "Prüfe…";
  try {
    const res = await fetch("/api/ota/check", { method: "POST" });
    if (!res.ok) {
      el.textContent = "Prüfung konnte nicht gestartet werden.";
      return;
    }
  } catch {
    el.textContent = "Prüfung fehlgeschlagen: Gerät nicht erreichbar.";
    return;
  }
  stopCheckPoll();
  checkPollTimer = setInterval(async () => {
    if (checkPollBusy) return;
    checkPollBusy = true;
    try {
      const res = await fetchWithTimeout("/api/ota/check/progress");
      const progress = await res.json();
      if (progress.in_progress) return;
      stopCheckPoll();
      if (!progress.success) {
        el.textContent = `Prüfung fehlgeschlagen: ${progress.message}`;
        return;
      }
      lastCheckHadUpdate = progress.update_available;
      if (!progress.update_available) {
        el.textContent = "Aktuell — kein Update verfügbar.";
        return;
      }
      el.textContent = `Update verfügbar: ${progress.latest_version}`;
      if (confirm(`Update verfügbar: ${progress.latest_version}. Jetzt installieren?`)) {
        installUpdate();
      }
    } catch {
      el.textContent = "Prüfung fehlgeschlagen: Gerät nicht erreichbar.";
      stopCheckPoll();
    } finally {
      checkPollBusy = false;
    }
  }, 1000);
}

// The device hands the actual download+flash off to its own task and responds to
// /api/ota/start immediately (see ota_manager.cpp) — this polls /api/ota/progress to
// show real status instead of a static "please wait" message. The poll itself is
// expected to eventually fail with a network error once the device reboots into the
// new firmware; that's treated as success, not shown as an error.
let otaPollTimer = null;

function stopOtaPoll() {
  if (otaPollTimer !== null) {
    clearInterval(otaPollTimer);
    otaPollTimer = null;
  }
}

function startOtaPoll() {
  stopOtaPoll();
  const el = document.getElementById("ota-status");
  otaPollTimer = setInterval(async () => {
    try {
      const res = await fetchWithTimeout("/api/ota/progress");
      const progress = await res.json();
      if (progress.failure_reason) {
        el.textContent = `Fehlgeschlagen: ${progress.failure_reason}`;
        stopOtaPoll();
      } else if (progress.progress_percent >= 0 && progress.progress_percent < 100) {
        el.textContent = `Installiere… ${progress.progress_percent} %`;
      } else if (progress.progress_percent >= 100) {
        el.textContent = "Installation abgeschlossen — Neustart folgt.";
      }
    } catch {
      // The device likely just rebooted into the new firmware mid-request (or this
      // poll's own timeout fired for the same reason) — treated as success, not an
      // error, since that's the expected end of a working install.
      el.textContent = "Neustart — bitte Seite in Kürze neu laden.";
      stopOtaPoll();
    }
  }, 1000);
}

async function installUpdate() {
  if (!lastCheckHadUpdate) return;
  const res = await fetch("/api/ota/start", { method: "POST" });
  const result = await res.json();
  const el = document.getElementById("ota-status");
  if (result.started) {
    el.textContent = "Installation läuft…";
    startOtaPoll();
  } else if (result.reason === "charging_active") {
    if (confirm("Ein Ladepunkt lädt gerade. Update trotzdem installieren?")) {
      const forced = await fetch("/api/ota/start", {
        method: "POST",
        headers: { "Content-Type": "application/x-www-form-urlencoded" },
        body: "force=1",
      });
      const forcedResult = await forced.json();
      if (forcedResult.started) {
        el.textContent = "Installation läuft…";
        startOtaPoll();
      } else {
        el.textContent = `Fehlgeschlagen: ${forcedResult.reason}`;
      }
    }
  } else {
    el.textContent = `Installation konnte nicht gestartet werden: ${result.reason}`;
  }
}

async function setWebUiPin() {
  const pin = document.getElementById("web_ui_pin").value;
  const res = await postJson("/api/webui/pin", { pin });
  if (res.ok) {
    showToast(pin ? "PIN gesetzt." : "PIN entfernt.");
  } else if (res.status === 400) {
    const body = await res.json().catch(() => ({}));
    showToast(body.error || "Ungültiger PIN.");
  } else {
    showToast("Fehlgeschlagen — falscher aktueller PIN?");
  }
  document.getElementById("web_ui_pin").value = "";
  loadConfig();
}

async function resetSettingsToDefaults() {
  if (!confirm("MQTT-Broker-, Ladepunkt- und Display-Einstellungen wirklich auf die Standardwerte " +
      "zurücksetzen? WLAN-Zugangsdaten und PIN bleiben erhalten. Das Display startet danach neu.")) {
    return;
  }
  const res = await postJson("/api/config/reset", {});
  if (!res.ok) {
    showToast("Zurücksetzen fehlgeschlagen.");
    return;
  }
  showToast("Zurückgesetzt — Neustart...");
  try {
    await fetch("/api/restart", { method: "POST" });
  } catch (e) {
    // Expected: the device reboots right after responding.
  }
  waitForDeviceThenReload();
}

async function resetWifi() {
  if (!confirm("WLAN wirklich zurücksetzen? Das Display startet danach im Einrichtungsmodus neu.")) return;
  try {
    await fetch("/api/wifi/reset", { method: "POST" });
  } catch (e) {
    // Expected: the device reboots right after responding.
  }
  showToast("WLAN wird zurückgesetzt — Display startet neu.");
}

async function calibrateTouch() {
  const status = document.getElementById("touch-calibrate-status");
  const res = await fetch("/api/touch/calibrate/start", { method: "POST" });
  if (!res.ok) {
    status.textContent = "Konnte nicht gestartet werden.";
    return;
  }
  status.textContent = "Am Display: nacheinander auf die zwei angezeigten Punkte tippen.";
}

document.getElementById("save-restart-btn").addEventListener("click", () => saveAndRestart("save-restart-status"));
document.getElementById("reset-defaults-btn").addEventListener("click", resetSettingsToDefaults);
document.getElementById("check-update-btn").addEventListener("click", checkForUpdate);
document.getElementById("reset-wifi-btn").addEventListener("click", resetWifi);
document.getElementById("calibrate-touch-btn").addEventListener("click", calibrateTouch);
document.getElementById("set-pin-btn").addEventListener("click", setWebUiPin);
document.getElementById("discover-broker-btn").addEventListener("click", discoverBroker);
// A plain navigation (not fetch) so the browser's own download handling applies —
// matches how /api/debug/log sets Content-Disposition: attachment.
document.getElementById("download-debug-log-btn").addEventListener("click", () => {
  window.location.href = "/api/debug/log";
});
initFieldToggles();
initInfoButtons();

initWebUiTheme();
loadConfig();
loadStatus();
loadInfo();
setInterval(loadStatus, 5000);
setInterval(loadDiscoveredChargepoints, 5000);
