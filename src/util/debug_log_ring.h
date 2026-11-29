// A small ring buffer of recent log lines kept in RTC memory, so it survives a software
// reset/panic/watchdog reboot (though not a brownout or power-loss, which wipe RTC
// memory along with everything else) — exposed via /api/debug/log so a restart's cause
// can be diagnosed from what led up to it, not just util::LogInfo/Warn/Error's own
// reset_reason snapshot at the moment someone happens to check.
#pragma once

#include <cstddef>

namespace util {

void AppendDebugLogLine(char level, const char* tag, const char* msg);

// Copies the buffered lines (oldest first) into out as a NUL-terminated string, up to
// out_size - 1 bytes. Returns the number of bytes written, excluding the NUL.
size_t ReadDebugLog(char* out, size_t out_size);

} // namespace util
