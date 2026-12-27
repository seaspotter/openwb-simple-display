#include "touch_driver.h"

// Shared code (api_routes.cpp) includes this by its literal "board/..." path, which always
// resolves to src/board/gt911_diag.h regardless of which board env is building — see
// touch_driver.h's top comment. Only Gt911Diag's type and ReadGt911Diag()'s signature are
// used here; the GT911-specific field semantics don't apply to this board.
#include "board/gt911_diag.h"
#include "hw_bridge.h"

namespace board {

// Rotation is fixed at boot: chipguy_JC8012P4A1C_display's begin(rotation) configures the
// DSI/DPI framebuffer layout and hardware PPA rotation once, and the library exposes no way
// to re-rotate live afterward (only a read-only rotation() getter) — unlike the GT911
// board, where rotation is pure coordinate math applied per-read. display_driver.cpp's
// InitDisplay() always starts at rotation 1 (landscape), so this is a no-op for now: a
// user who changes AppConfig::rotation via settings on this board won't see it take
// effect without a firmware-level change (out of scope for this bring-up).
void SetTouchRotation(uint16_t /*rotation_degrees*/) {}

// The GSL3680 is a capacitive touch panel that needs no linear fit — its native
// coordinates already map 1:1 to the active rotation via the driver's own mapTouch().
void ApplyTouchCalibration(float /*scale_x*/, float /*offset_x*/, float /*scale_y*/,
                            float /*offset_y*/) {}

void BeginTouchCalibration() {}
void EndTouchCalibration() {}

// No calibration wizard support on this board: always "no press", so
// screen_touch_calibration.cpp's 25s per-step timeout simply skips it and returns to the
// status screen rather than hanging.
bool PollRawTouchPress(int32_t* /*out_x*/, int32_t* /*out_y*/) { return false; }

// Not a GT911 — there's no rescale to disable in the first place.
bool WasGt911RescaleDisabled() { return false; }

// No saved calibration or auto-scale concept applies here; nothing to apply.
void ApplyCalibrationOrAutoScale(const config::AppConfig& /*cfg*/) {}

// Not a GT911 — there's nothing to read. read_ok stays false; the debug log's web UI
// already treats that as "unavailable" rather than erroring.
Gt911Diag ReadGt911Diag() { return Gt911Diag{}; }

uint8_t PollTwoFingerContacts(int32_t out_x[2], int32_t out_y[2]) {
    return p4_hw::GetTouchPoints(out_x, out_y, 2);
}

} // namespace board
