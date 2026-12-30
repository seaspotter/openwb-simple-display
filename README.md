# openwb-simple-display

[![Build and test](https://github.com/seaspotter/openwb-simple-display/actions/workflows/build.yml/badge.svg)](https://github.com/seaspotter/openwb-simple-display/actions/workflows/build.yml)

Ein kleines ESP32-Touchscreen-Display für [openWB](https://openwb.de/)-Ladestationen:
Ladepunkt-Status auf einen Blick, Touch-/Wisch-Steuerung von Lademodus, Ladestrom und
Sperrzustand, eine lokale Weboberfläche für Geräteeinstellungen sowie browserbasierte
(ohne Toolchain) Firmware-Installation und -Updates. Läuft auf zwei Boards — einem
kleinen 4″-Hochformat-Display und einem größeren 10,1″-Querformat-Display mit
zusätzlichem Live-Leistungsverlauf-Diagramm, siehe [Hardware](#hardware) unten.

**Dies ist kein offizielles Produkt der openWB GmbH & Co. KG.** Der Autor arbeitet jedoch
eng mit dem openWB-Team zusammen und entwickelt auch darüber hinaus Software für das
Projekt.

<p align="center">
  <img src="docs/assets/screenshot-light.png" width="200" alt="Ladepunkt-Karte, hell" />
  <img src="docs/assets/screenshot-dark.png" width="200" alt="Ladepunkt-Karte, dunkel" />
  <img src="docs/assets/screenshot-popup-instant.png" width="200" alt="Einstellungen-Popup Sofortladen" />
</p>

📖 **[Projektseite](https://seaspotter.github.io/openwb-simple-display/)** ·
**[Vollständige Anleitung](https://seaspotter.github.io/openwb-simple-display/anleitung/)**

## Status

Funktional vollständig und auf echter Hardware im Dauerbetrieb getestet: Live-Status
aller konfigurierten Ladepunkte, Touch-Steuerung (Lademodus, Ladestrom, Ladebegrenzung,
Eco-Preis, Sperren), lokale Weboberfläche, browserbasierte Erstinstallation und Updates
(mit signierter Firmware und automatischem Rollback), sowie ein automatischer
Hell/Dunkel-Wechsel nach Uhrzeit oder Sonnenstand. Released und über GitHub Pages
installierbar — aktuelle Version siehe [Changelog](https://seaspotter.github.io/openwb-simple-display/changelog/).

## Hardware

Zwei unterstützte Boards, beide über USB-C mit Strom versorgt:

- **Guition ESP32-4848S040C** — ESP32-S3, 4″ 480×480 IPS-Touch-Panel (ST7701S RGB/DPI,
  GT911 kapazitiver Touch). Hochformat, eine Ladepunkt-Karte auf einmal.
- **Guition JC8012P4A1C-I-W-Y** — ESP32-P4, 10,1″ 800×1280 MIPI-DSI-Touch-Panel
  (JD9365-Panel, GSL3680 kapazitiver Touch), WLAN über einen separaten
  ESP32-C6-Co-Prozessor (SDIO). Querformat: Energiefluss-Leiste, ein
  Live-Leistungsverlauf-Diagramm (Pinch-Zoom/Pan per Zwei-Finger-Geste) und bis zu drei
  Ladepunkt-Karten nebeneinander, bei mehr per Wisch-Zeile erreichbar. Frisch
  ausgelieferte Einheiten brauchen ggf. einmalig ein Firmware-Update des
  WLAN-Co-Prozessors — siehe `tools/p4_firmware_installer/README.md`. Der Tagesverlauf
  („Heute"-Ansicht) ist im UI vorhanden, aber noch deaktiviert (siehe dortiger
  Kommentar in `src/ui/screens/screen_status.cpp`); nur die Live-Ansicht ist aktuell
  nutzbar.

## Softwarevoraussetzungen (deine openWB-Installation)

- openWB2 (aktuelle, MQTT/Python-basierte Software). Das Display verbindet sich direkt
  mit dem MQTT-Broker von openWB und liest/schreibt über dessen eigene
  `simpleAPI`-MQTT-Themen (`openWB/simpleAPI/...`), die von openWBs eigenem
  `simpleAPI_mqtt.py`-Daemon bereitgestellt werden — standardmäßig bei jeder
  Standard-Installation aktiv, keine Konfiguration auf openWB-Seite nötig.

## Bauen

Dies ist ein [PlatformIO](https://platformio.org/)-Projekt. Es verwendet ein
Git-Submodul für die Board-Definition — also mit `--recurse-submodules` klonen, oder
nach einem einfachen Klon `git submodule update --init` ausführen.

```sh
pio run -e guition_4848s040c            # bauen (ESP32-S3-Board)
pio run -e guition_4848s040c -t upload  # über USB-C flashen
pio run -e guition_jc8012p4a1           # bauen (ESP32-P4-Board)
pio run -e guition_jc8012p4a1 -t upload # über USB-C flashen
pio test -e native_test                 # Host-seitige Unit-Tests ausführen
```

Die meisten Nutzer werden davon nichts brauchen — sobald veröffentlicht, ist das Flashen
eines fertigen Release ein Ein-Klick-Browser-Install über die GitHub-Pages-Seite des
Projekts, mittels [ESP Web Tools](https://esphome.github.io/esp-web-tools/) (Web Serial,
nur Chrome/Edge).

### Die Oberfläche ohne Hardware ansehen

Derselbe `src/ui/*`-Code, den die Firmware verwendet, lässt sich auch als
Desktop-Programm bauen — nützlich, um Layout-/Theme-/Text-Änderungen zu prüfen, bevor
echte Hardware angefasst wird:

```sh
pio run -e sim_screenshot && .pio/build/sim_screenshot/program   # rendert jeden
                                                                   # Screen nach
                                                                   # src/sim/out/*.bmp

pio run -e sim_interactive && .pio/build/sim_interactive/program [--multi]  # echtes
                                                               # Fenster, Maus = Touch;
                                                               # benötigt libsdl2-dev
```

## Tests

Vier native (hostseitige, ohne Hardware laufende) Testsuiten unter `test/`, alle über
`pio test -e native_test` ausführbar:

- `test_config_store` — NVS-Konfigurationsspeicher: Laden, Speichern, Zurücksetzen
- `test_openwb_mqtt` — MQTT-Themen-Parsing (Topic-Suffix → Statusfeld) gegen reale,
  live vom Broker aufgezeichnete Nutzlasten
- `test_sun_times` — Sonnenauf-/untergang-Berechnung (Sommer-/Wintersonnenwende,
  Zeitfenster- und Sonnenstand-Entscheidungslogik)
- `test_ota_manifest` — Update-Manifest-Parsing und -Validierung

Dazu läuft `pio run -e sim_screenshot` (siehe oben) bei jedem Build mit, als
Rendering-Vergleich jedes Bildschirms — fängt Layout-Regressionen, ohne reale Hardware
anzufassen. Alle vier Testsuiten sowie der Firmware-Build für die reale Hardware laufen
bei jedem Push automatisiert (siehe Build-Status-Badge oben).

## Projektstruktur

```
src/board/    Hardware-Bring-up fürs ESP32-S3-Board: Display-Treiber, Touch-Treiber,
              Pin-Zuordnung
src/board_p4/ Dasselbe für das ESP32-P4-Board — eigene Implementierung derselben
              board::-Schnittstelle, nicht Teil von src/board/
src/config/   Persistente Einstellungen (NVS), gemeinsam genutzt von Captive Portal
              und Web-UI
src/net/      WLAN-Einrichtung, Netzwerk-Task
src/openwb/   openWB-MQTT-Anbindung (Status-Abonnement + Steuerbefehle)
src/state/    Gemeinsamer App-Status zwischen Netzwerk-Task und UI-Task
src/ui/       LVGL-Screens, Widgets und das von quartz abgeleitete Theme
src/web/      Lokaler Web-Einstellungsserver (ESPAsyncWebServer) — einziger Ort für
              Einstellungen, Touch-Kalibrierung und WLAN-Reset
src/ota/      Firmware-Update-Manager
src/sim/      Desktop-Screenshot-/Interaktiv-Tools (siehe "Die Oberfläche ansehen" oben)
              — werden nie in die echte Firmware eingebaut
test/         Native Unit-Tests (siehe "Tests" oben)
tools/        Font-/Icon-Asset-Erzeugung, Release-Paketierung
docs/         GitHub-Pages-Seite: Startseite, Anleitung, Web-Installer, Release-Manifeste
```

## Fehlerbehebung

**Hintergrundbeleuchtung bleibt nach einem Update dunkel oder schwarz (nur
ESP32-4848S040C — das ESP32-P4-Board dimmt über einen anderen Mechanismus ohne
einstellbare PWM-Frequenz):** Die
PWM-Taktfrequenz der Hintergrundbeleuchtung (`PWM_FREQ_BCKL`,
`lib/esp32_smartdisplay/include/esp32_smartdisplay.h`) ist fest im Programm
einkompiliert, aber nicht jede Einheit verträgt denselben Wert gleich gut — die
Treiberschaltung mancher Geräte wird bei höheren Frequenzen zunehmend dunkler statt
abrupt auszufallen. Zum Ausprobieren, ohne das Gerät neu flashen zu müssen, gibt es
einen nicht in der normalen Weboberfläche angezeigten Endpunkt (gesperrt durch die
Web-UI-PIN, falls eine gesetzt ist):

```sh
# Testet 5000 Hz live, nur bis zum nächsten Neustart:
curl -X POST http://<gerät>/api/debug/backlight-freq \
  -H "Content-Type: application/json" -d '{"hz": 5000}'

# Speichert den Wert dauerhaft (wird bei jedem Start erneut angewendet):
curl -X POST http://<gerät>/api/debug/backlight-freq \
  -H "Content-Type: application/json" -d '{"hz": 5000, "save": true}'

# Setzt einen gespeicherten Override zurück auf den einkompilierten Standard:
curl -X POST http://<gerät>/api/debug/backlight-freq \
  -H "Content-Type: application/json" -d '{"hz": 0, "save": true}'
```

Gültiger Bereich: 100–40000 Hz, oder 0 zum Zurücksetzen auf den einkompilierten
Standard. Der aktuell gespeicherte Wert (0 = kein Override) steht im Diagnose-Log unter
„PWM-Takt-Override" bzw. im JSON unter `backlight_pwm_hz_override`. Die Antwort enthält
`saved: true` nur, wenn der Wert tatsächlich ins NVS geschrieben wurde — bei einem
Schreibfehler bleibt er nur bis zum nächsten Neustart aktiv.

## Unterstützung

Macht dir dieses Projekt die Arbeit leichter? Über einen Kaffee freue ich mich:
[Ko-fi](https://ko-fi.com/seaspotter) · [Buy Me a Coffee](https://buymeacoffee.com/seaspotter)

## Lizenz

MIT — siehe [`LICENSE`](LICENSE). Mitgelieferte Schriftarten und Icons stehen unter
eigenen Lizenzen; siehe `tools/fonts/source/LICENSE` und `tools/icons/source/LICENSE`.
