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

# Local patch: tolerate a missed PINGREQ/PINGRESP

`loop()` now retries the ping up to `MQTT_MAX_MISSED_PINGS` times (via a `missedPings`
counter) instead of declaring the connection dead after a single missed one.

Re-check against upstream before ever re-pinning to a registry release.
