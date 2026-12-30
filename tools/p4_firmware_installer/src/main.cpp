#include <Arduino.h>
#include "esp32-hal-hosted.h"

#include "ESP32P4C6_FirmwareInstaller.h"
#include "gsl3680_firmware_blob.h"
#include "c6_firmware_2_13_1.h"

// On this board, Serial0 is the physical UART0 pins (GPIO37/38) — not the native USB
// port `pio device monitor` actually reads, which only sees stdout/printf. Everything
// below, including what we hand to storeBlob()'s Print& log parameter, goes through this
// instead so nothing silently goes to a UART nobody's listening to.
class UsbConsole : public Print {
public:
    size_t write(uint8_t c) override { putchar(c); return 1; }
    size_t write(const uint8_t *buf, size_t len) override {
        size_t n = fwrite(buf, 1, len, stdout);
        fflush(stdout);
        return n;
    }
};
static UsbConsole console;

// Must match gsl3680_touch.h's NVS_NAMESPACE / NVS_KEY exactly.
static const char *NVS_NAMESPACE = "jc8012";
static const char *NVS_KEY       = "gsl3680fw";

static void InstallTouchFirmware() {
    console.println("Installing GSL3680 touch firmware into NVS...");
    p4c6fw::Result r = p4c6fw::storeBlob(NVS_NAMESPACE, NVS_KEY,
                                          GSL3680_BLOB, sizeof(GSL3680_BLOB),
                                          GSL3680_IMAGE_BYTES, GSL3680_IMAGE_SHA256,
                                          console);
    console.printf("Result: %s\n", p4c6fw::resultText(r));
}

// Updates the ESP32-C6 co-processor's ESP-Hosted firmware to match the host version this
// Arduino core build expects (C6_FW_VERSION, see lib/c6hosted/c6_firmware_2_13_1.h) — a
// mismatch here isn't just a version nag: on the unit this was found on, the C6's
// factory-loaded 2.3.2 could still scan WiFi networks, but every attempt at a secured STA
// connection failed right after associating (disconnect reason 8, ASSOC_LEAVE). Updating
// to the matching version fixed it. See this tool's README.md for the full story.
static void UpdateC6Firmware() {
    console.println();
    console.println("Checking ESP32-C6 ESP-Hosted firmware...");

    pinMode(54, INPUT); // release the C6 from reset (R59 pulls CHIP_PU high on its own)
    delay(500);

    if (!hostedInitWiFi()) {
        console.println("Result: could not bring up the hosted link at all (C6 unresponsive?)");
        return;
    }

    uint32_t smaj, smin, spat;
    hostedGetSlaveVersion(&smaj, &smin, &spat);
    console.printf("C6 currently reports ESP-Hosted %u.%u.%u; this core needs %s\n",
                    smaj, smin, spat, C6_FW_VERSION);

    if (smaj == C6_FW_MAJOR && smin == C6_FW_MINOR && spat == C6_FW_PATCH) {
        console.println("Result: already installed (identical); nothing written");
        return;
    }

    console.printf("Writing %u bytes...\n", (unsigned)sizeof(C6_FIRMWARE));
    if (!hostedBeginUpdate()) {
        console.println("Result: hostedBeginUpdate() failed");
        return;
    }

    const uint32_t kChunk = 4096;
    uint32_t written = 0;
    bool ok = true;
    while (written < sizeof(C6_FIRMWARE)) {
        uint32_t n = sizeof(C6_FIRMWARE) - written;
        if (n > kChunk) n = kChunk;
        if (!hostedWriteUpdate((uint8_t *)&C6_FIRMWARE[written], n)) {
            console.printf("Result: write failed at offset %u\n", written);
            ok = false;
            break;
        }
        written += n;
    }
    if (!ok) return;

    if (!hostedEndUpdate()) {
        console.println("Result: hostedEndUpdate() failed");
        return;
    }
    // Can fail harmlessly on older co-processor firmware (see esp32-hal-hosted.c) — the
    // write itself is what matters; the C6 picks up the new image on its next reset either
    // way.
    bool activated = hostedActivateUpdate();
    console.printf("Result: installed and verified (activate: %s)\n",
                    activated ? "ok" : "will apply after next reset");
}

void setup() {
    delay(2000);

    InstallTouchFirmware();
    UpdateC6Firmware();

    console.println();
    console.println("Done. Reset the board to pick up the updated firmware.");
}

void loop() {
    delay(1000);
}
