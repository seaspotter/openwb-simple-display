#include <Arduino.h>

#include "ESP32P4C6_FirmwareInstaller.h"
#include "gsl3680_firmware_blob.h"

// Must match gsl3680_touch.h's NVS_NAMESPACE / NVS_KEY exactly.
static const char *NVS_NAMESPACE = "jc8012";
static const char *NVS_KEY       = "gsl3680fw";

void setup() {
    Serial0.begin(115200);
    delay(2000);
    Serial0.println("Installing GSL3680 touch firmware into NVS...");

    p4c6fw::Result r = p4c6fw::storeBlob(NVS_NAMESPACE, NVS_KEY,
                                          GSL3680_BLOB, sizeof(GSL3680_BLOB),
                                          GSL3680_IMAGE_BYTES, GSL3680_IMAGE_SHA256,
                                          Serial0);
    Serial0.printf("Result: %s\n", p4c6fw::resultText(r));
}

void loop() {
    delay(1000);
}
