# Local patch: FreeRTOS watchdog starvation in readByte()

Vendored from the registry release `knolleary/PubSubClient@2.8` (MIT) instead of pulled via
`lib_deps`, solely to carry this one patch.

`PubSubClient::readByte()`'s wait-for-more-data loop called `yield()` while waiting for the
next byte to arrive on the socket. On FreeRTOS, `yield()` (`taskYIELD()`) only ever hands
off to another task that's already *ready* at an equal or higher priority — it never lets a
*lower*-priority task (like `IDLE0`, which has to run periodically just to feed its own
watchdog) get scheduled. If this task is the only thing actually wanting the CPU, `yield()`
just reschedules it again immediately, so the loop never actually descends to idle for as
long as it keeps calling it — which is exactly what it was calling on every pass around this
loop.

For an ordinary small MQTT payload this never mattered: the whole message is usually already
sitting in the socket's receive buffer by the time `readByte()` gets to it, so the loop body
in question rarely even runs. It became a real, reproducible problem once this project
started reading much larger messages (the JC8012P4A1C's live/day power-history graph, see
`src/openwb/openwb_mqtt.cpp`) — a payload that arrives in several TCP segments with real
gaps between them spends real, non-trivial wall-clock time waiting, during which this loop
span without ever yielding to `IDLE0`, confirmed live to starve its watchdog and reboot the
device.

Patch: `yield()` → `delay(1)`. `delay()` actually blocks via `vTaskDelay()`, which lets the
scheduler run something else — idle included — for that tick, instead of just immediately
re-queuing the same task.

Re-check against upstream before ever re-pinning to a registry release.

# Local patch: tolerate a single missed PINGREQ/PINGRESP

`loop()`'s keepalive check declared the connection dead (`MQTT_CONNECTION_TIMEOUT`) the
moment one PINGREQ went unanswered for a full `keepAlive` interval. On the JC8012P4A1C's
ESP-Hosted link (SDIO to a separate ESP32-C6, see `src/board_p4/`), individual packets are
already known to occasionally get silently dropped in transit — this project already works
around the same mechanism for lost SUBSCRIBE packets, vehicle-name topics, and graph chunks
(see `src/openwb/openwb_mqtt.cpp`'s retry loops) — but the keepalive ping/pong had no such
tolerance: a single dropped PINGREQ or PINGRESP, with no other cause, reproduced live as a
full MQTT reconnect roughly every 2-3 minutes even with a healthy, strong-RSSI WiFi link (see
that same file's `Connect()` comment).

Patch: a `missedPings` counter (reset on every successful CONNACK and on every real
PINGRESP) lets `loop()` retry the ping up to `MQTT_MAX_MISSED_PINGS` (default 2) times before
giving up, instead of giving up after the first miss.

Re-check against upstream before ever re-pinning to a registry release.
