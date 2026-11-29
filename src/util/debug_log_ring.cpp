#include "debug_log_ring.h"

#include <cstdio>
#include <cstring>

#include <Arduino.h>

namespace util {
namespace {

constexpr size_t kBufSize = 4096;
constexpr uint32_t kMagic = 0x44424c47; // "DBLG"

// RTC_NOINIT_ATTR: not touched by the normal startup memory-zeroing that runs on every
// boot, so its value from before a software reset/panic/watchdog reboot survives into
// the new boot — that's the whole point here. A cold power-on also leaves it as
// whatever was electrically present, which is why g_magic guards against treating that
// as real buffered content.
RTC_NOINIT_ATTR uint32_t g_magic;
RTC_NOINIT_ATTR uint32_t g_write_pos;
RTC_NOINIT_ATTR uint32_t g_wrapped;
RTC_NOINIT_ATTR char g_buf[kBufSize];

portMUX_TYPE g_lock = portMUX_INITIALIZER_UNLOCKED;
bool g_checked_cold_boot = false;

void EnsureInitLocked() {
    if (g_checked_cold_boot) return;
    g_checked_cold_boot = true;
    if (g_magic != kMagic) {
        g_magic = kMagic;
        g_write_pos = 0;
        g_wrapped = 0;
    }
}

} // namespace

void AppendDebugLogLine(char level, const char* tag, const char* msg) {
    char line[160];
    int n = snprintf(line, sizeof(line), "[%c][%10u][%s] %s\n", level, static_cast<unsigned>(millis()), tag, msg);
    if (n <= 0) return;
    size_t len = static_cast<size_t>(n) < sizeof(line) ? static_cast<size_t>(n) : sizeof(line) - 1;

    portENTER_CRITICAL(&g_lock);
    EnsureInitLocked();
    for (size_t i = 0; i < len; ++i) {
        g_buf[g_write_pos] = line[i];
        ++g_write_pos;
        if (g_write_pos == kBufSize) {
            g_write_pos = 0;
            g_wrapped = 1;
        }
    }
    portEXIT_CRITICAL(&g_lock);
}

size_t ReadDebugLog(char* out, size_t out_size) {
    if (out_size == 0) return 0;

    portENTER_CRITICAL(&g_lock);
    EnsureInitLocked();
    size_t write_pos = g_write_pos;
    bool wrapped = g_wrapped != 0;
    size_t out_len = 0;
    if (wrapped) {
        for (size_t i = write_pos; i < kBufSize && out_len < out_size - 1; ++i) out[out_len++] = g_buf[i];
        for (size_t i = 0; i < write_pos && out_len < out_size - 1; ++i) out[out_len++] = g_buf[i];
    } else {
        for (size_t i = 0; i < write_pos && out_len < out_size - 1; ++i) out[out_len++] = g_buf[i];
    }
    portEXIT_CRITICAL(&g_lock);

    out[out_len] = '\0';
    return out_len;
}

} // namespace util
