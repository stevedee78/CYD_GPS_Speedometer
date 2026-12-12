# Changelog

## v1.0.3 – 10.12.2026

- Erster auf der Zielhardware (ESP32-2424S012C + ATGM336H) bestätigter Stand: „Läuft sehr gut“
- 4 Anzeige-Seiten mit Wisch- und Taster-Bedienung
- Trip/ODO-Persistenz im NVS, ODO-Edit nur über SAVE
- ATGM336H per CASIC auf 5 Hz (RMC 5 Hz + GGA 1 Hz), 1024-Byte-RX-Puffer
- Diagnosezeile im seriellen Monitor (Zeichen/s, Checksum-Fehler, Speed-Alter)
