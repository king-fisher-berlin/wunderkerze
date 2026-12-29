# Wunderkerze

Eine Wunderkerze für das **Waveshare ESP32-S3-Touch-AMOLED-1.75C** (rundes AMOLED, 466×466).
Liegt das Gerät flach, sieht man sie von oben: einen kleinen silbernen Kreis. Beim Aufrichten
dreht sie sich dreidimensional mit, bei 90° sieht man sie von der Seite. Sie brennt etwa
30 Sekunden, sprüht Funken und knistert.

![Von oben, brennend von oben, bei 45° und bei 90°](docs/vorschau.png)

## Bedienung

| Aktion | Wirkung |
| --- | --- |
| Tippen | anzünden, danach anhalten/fortsetzen; nach dem Abbrennen neu anzünden |
| Doppelt tippen | neu starten, Zoom zurückgesetzt |
| Nach oben/unten wischen | lauter/leiser (hebt die Stummschaltung auf) |
| Nach rechts/links wischen | vergrößern/verkleinern (0,5- bis 2,5-fach) |
| Untere Taste (BOOT) | stumm/laut |
| Obere Taste (PWR) kurz | Info-Fenster öffnen/schließen |
| Obere Taste (PWR) 6 s halten | ausschalten (macht der AXP2101 selbst); kurz drücken schaltet wieder ein |

Der Bogen am rechten Rand zeigt kurz die Lautstärke, rot bedeutet stumm. Angehalten bleiben
auch die Funken stehen; das Bild lässt sich weiter neigen. Nach dem Einschalten ist die
Lautstärke immer 85 %.

## Info-Fenster

![Info-Fenster: Anfang, Auswahl, QR-Code, mittlerer Akkustand](docs/info-fenster.png)

Zeigt Akkustand (grün über 50 %, gelb ab 20 %, darunter rot; ⚡ bei angeschlossenem Kabel),
Bedienhilfe, Repo-Link und einen QR-Code zu <https://bartos.de/wunderkerze/>; der Inhalt lässt sich scrollen. Die Wunderkerze hält
so lange an.

**Automatisch ausschalten:** nie, 1, 5 (Vorgabe), 15 oder 30 Minuten ohne Benutzung. Als
Benutzung zählen Berührungen, Tasten, Bewegung und eine brennende Wunderkerze. Mit
USB-Kabel schaltet das Gerät nicht ab. Die Wahl bleibt gespeichert (NVS).

## Bauen und flashen

ESP-IDF `master` (geprüft mit `7b9cc1ac79f`), Toolchain für `esp32s3`:

```sh
. ~/esp/esp-idf-master/export.sh
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Alle 5 Sekunden erscheint eine Statuszeile mit Zustand, Bildrate, Lautstärke und Lage.
`CONFIG_WUNDERKERZE_AUTOSTART=y` zündet ohne Tippen (für Messungen am Tisch).

Test am PC (prüft Ablauf und Pause, schreibt Bilder und das Knistern als WAV):

```sh
cmake -S components/sparkler/test_host -B build-host && cmake --build build-host
build-host/sparkler_demo build-host
```

## Aufbau

- `components/sparkler` – portables C ohne ESP-IDF
  - `sparkler.c`: Abbrand, Funkenphysik, Projektion. Die Kerze steht senkrecht in der Welt,
    das Display ist das Fenster darauf. Neigungen unter 3° gelten als flach.
  - `sparkler_render.c`: Streifen-Renderer (Stab per Raycasting, Licht additiv, Dithering auf RGB565)
  - `sparkler_sound.c`: synthetisches Knistern
- `components/info_panel` – Info-Fenster, ebenfalls portables C mit eigenem `test_host`.
  Schrift und QR-Code in `assets.c` erzeugt `tools/gen_assets.py`.
- `main` – Treiber für dieses Board und Tasks (Rendern auf beiden Kernen)

Stellschrauben: `SPARKLER_BURN_S` in `sparkler.h`, Funkenzahl, Tempo und Lebensdauer oben in
`sparkler.c`, Knisterdichte (`CRACKLES_PER_S`) in `sparkler_sound.c`.

## Hardware

| Funktion | Anschluss |
| --- | --- |
| LCD CO5300, QSPI | CS 12, CLK 38, D0–D3 4/5/6/7, RST 1, Spalten-Offset 6 |
| Touch CST9217 | I2C, RST 2, INT 11 (180° gedreht) |
| IMU QMI8658 | I2C 0x6B |
| Codec ES8311 | I2C, MCLK 16, BCLK 9, WS 45, DOUT 8, Verstärker 46 |
| I2C | SDA 15, SCL 14 |
| Power AXP2101 | I2C 0x34; meldet auch die obere Taste (PWR) |
| BOOT (untere Taste) | GPIO0, aktiv low |

Display- und IMU-Treiber stammen aus
[mosaico-astro](https://github.com/king-fisher-berlin/mosaico-astro), die Pins aus dem
Waveshare-BSP `esp32_s3_touch_amoled_1_75c` 3.0.1.

Lizenz: Apache-2.0; Schrift DejaVu Sans siehe `components/info_panel/FONT_LICENSE`
