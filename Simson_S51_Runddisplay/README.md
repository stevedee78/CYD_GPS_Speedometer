# GPS-Tacho für Simson S51 (Runddisplay)

GPS-Tacho für die Simson S51 auf Basis eines ESP32-C3-Runddisplays.
Der Sketch zeigt Geschwindigkeit, Trip, Maximalgeschwindigkeit, Kilometerstand (ODO), Höhe, Fahrzeit, Durchschnittsgeschwindigkeit und Kurs auf einem runden 1,28-Zoll-Display.

**Stand: v1.0.3 (10.12.2026), auf der Zielhardware getestet („Läuft sehr gut“).**

## Hardware

| Teil | Details |
|---|---|
| Displayboard | ESP32-2424S012C (ESP32-C3), GC9A01 240×240, CST816S-Touch |
| GPS-Modul | ATGM336H (GOOUUU), ca. 14 × 16 mm, externe Antenne 6 × 18 mm an 90 mm Kabel (U.FL) |
| Versorgung | 12 V vom Moped über MP1584EN-Step-down (Ausgang auf 5,0 V eingestellt) |

## Verdrahtung

Das GPS-Modul hängt an UART0 des ESP32-C3 (SH1.0-4P-Buchse des Boards):

| ATGM336H | ESP32-2424S012C |
|---|---|
| TX | GPIO20 (RX) |
| RX | GPIO21 (TX) |
| VCC | 3,3 V |
| GND | GND |

Optional: Taster an GPIO8 gegen GND (Seitenwechsel / langer Druck = Trip-Reset).

> **Wichtig:** In der Arduino IDE „USB CDC On Boot“ aktivieren, sonst teilt sich der serielle Monitor denselben UART0 wie das GPS-Modul.

## Arduino IDE

- Board: ESP32C3 Dev Module
- „USB CDC On Boot“: **Enabled**
- Libraries: `LovyanGFX`, `TinyGPSPlus` (`Preferences` ist Teil des ESP32-Cores)

## Funktionen (v1.0.3)

- 4 Seiten: Tacho / Trip, Max, ODO, Höhe / Fahrzeit, Schnitt, Kurs / ODO einstellen
- Bedienung per Wischgesten und Taster (GPIO8)
- Bogen-Skala 0–120 km/h, Schutz gegen Max-Speed-Spikes
- Trip und ODO werden im NVS gespeichert (höchstens alle 30 s), ODO nur über SAVE änderbar
- Trip-Reset per Tippen („TIPPEN = RESET“) oder langem Tastendruck
- Streckenmessung mit Ankerpunkt (Segment ≥ 4 m) und Plausibilitätsprüfung
- ATGM336H wird per CASIC auf 5 Hz konfiguriert (RMC 5 Hz + GGA 1 Hz), RX-Puffer 1024 Byte
- Altersprüfung der GPS-Daten, Anzeige mit 10 fps
- Diagnose im seriellen Monitor: Zeichen/s, Checksum-Fehler, Speed-Alter (1× pro Sekunde)

## Gehäuse

Das zylindrische 3D-Druck-Gehäuse (außen Ø 52 mm, Innenraum durchgehend Ø 46,4 mm ohne Stufe, Display hält an der Fensterlippe, Rückdeckel mit M20×1,5-Kabelverschraubung) ist in Erprobung: Frontschale v39 und Testteil v8 warten auf den Testdruck. Die STL-Dateien kommen erst nach bestandenem Passformtest in dieses Repository.

Noch offen: Dichtung/O-Ring, Halterungen für GPS-Modul und Spannungswandler, Platz für die ESP32-Folienantenne, Lenkerbefestigung.

## Hinweis zur Display-Konfiguration

Die LovyanGFX-Konfiguration im Sketch (u. a. Panel-`pin_rst` 3, kein Touch-Reset) entspricht dem auf der Hardware funktionierenden Stand. Änderungen daran führten in der Entwicklung zu einem dunklen Display – bitte nicht leichtfertig ändern.
