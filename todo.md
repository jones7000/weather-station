# TODO: CC1101-Ausfall beheben (Verdrahtung + Stützkondensator)

## Ausgangslage (Stand 2026-11-25)

- ESP läuft stabil (~23,7 h ohne Absturz, Reset-Grund "External System").
- Nach ~22,7 h hat der CC1101 aufgehört, über SPI zu antworten. Im Log stand
  jede Minute `CC1101 wird neu initialisiert (Chip antwortet nicht)`, der
  Zähler stieg bis 68.
- Nach einem Software-Neustart per OTA antwortet der Chip über SPI wieder,
  **empfängt aber nichts**. Ein Neustart des ESP allein reicht also nicht.
- Vermutete Ursache: Einbrüche der 3,3-V-Versorgung, wenn das WLAN sendet.
  Das WLAN-Signal ist mit -75 bis -78 dBm schwach, deshalb sendet der ESP mit
  voller Leistung und zieht dabei kurze Stromspitzen von ~300 mA. Dazu kommen
  wackelige Dupont-Steckverbindungen.

## 1. Diagnose vor dem Umbau

- [ ] **Strom komplett trennen** (USB ab, 10 s warten, wieder dran) und im Log
      prüfen, ob wieder Frames ankommen (`ID=0x.. Temp=..`).
      Wenn ja, bestätigt das den Verdacht: Der Chip hängt sich auf und nur ein
      Stromtrennen setzt ihn zurück.
- [ ] Mit dem Multimeter die Spannung **direkt an den CC1101-Pins VCC/GND**
      messen. Sollwert: 3,2-3,4 V. Wenn ein Oszilloskop da ist: Einbrüche
      unter ~3,0 V während WLAN-Aktivität suchen.
- [ ] **Wackeltest:** Logs laufen lassen
      (`esphome logs esphome/weather-station.yaml --device 10.0.0.93`) und
      jede Leitung einzeln leicht bewegen. Wenn dabei Fehler oder
      Neu-Initialisierungen auftauchen, ist die Verbindung schlecht.

## 2. Stützkondensatoren am CC1101

- [ ] **Elko 100-470 µF** (mind. 6,3 V, besser 10 V) **direkt** an den
      CC1101-Pins VCC und GND anlöten.
  - Polung: **+ an VCC**, **- (Streifen) an GND**. Ein falsch gepolter Elko
    kann platzen.
  - Beinchen so kurz wie möglich (< 1 cm). Ein Kondensator am anderen Ende
    eines 10-cm-Kabels hilft kaum.
  - Nicht über ~1000 µF gehen, sonst wird der Einschaltstrom für den
    3,3-V-Regler des D1 mini zu groß.
- [ ] **Keramikkondensator 100 nF** (X7R) **zusätzlich parallel** dazu,
      ebenfalls direkt an VCC/GND. Er fängt die schnellen Spitzen ab, die der
      Elko nicht schafft.
- [ ] Optional einen zweiten Elko mit 100 µF am **3V3/GND des D1 mini**, der
      die WLAN-Spitzen schon an der Quelle puffert.

## 3. Verdrahtung

- [ ] Dupont-Steckverbindungen durch **gelötete Verbindungen** ersetzen,
      mindestens bei VCC und GND.
- [ ] Alle Leitungen **so kurz wie möglich**, Ziel < 10 cm.
- [ ] **GND als eigene, direkte Leitung** vom D1 mini zum CC1101 führen, nicht
      über Umwege oder ein Breadboard verkettet.
- [ ] Pinbelegung dabei gegenprüfen (siehe README):

| CC1101 | D1 mini | GPIO   |
|--------|---------|--------|
| VCC    | 3V3     | -      |
| GND    | GND     | -      |
| SCK    | D5      | GPIO14 |
| MISO   | D6      | GPIO12 |
| MOSI   | D7      | GPIO13 |
| CSN    | D8      | GPIO15 |
| GDO0   | D1      | GPIO5  |

- [ ] **Niemals 5 V** an den CC1101. Er verträgt nur 3,3 V.

## 4. Stromversorgung und Antenne

- [ ] Ein ordentliches USB-Netzteil (≥ 1 A) und ein kurzes, dickes USB-Kabel
      verwenden. Lange oder dünne Kabel verursachen Spannungsabfall.
- [ ] Wenn möglich den Standort verbessern, damit das WLAN-Signal besser als
      -70 dBm wird. Der ESP sendet dann leiser und erzeugt kleinere Spitzen.
- [ ] Die SMA-Antenne am CC1101 fest anschrauben und mit etwas Abstand
      (ein paar cm) zur Platinenantenne des D1 mini platzieren.

## 5. Optional: CC1101 per Firmware stromlos schalten

Das ist die robusteste Lösung, falls der Chip trotz Kondensatoren gelegentlich
hängen bleibt. Damit kann die Firmware ihn selbst aus- und wieder einschalten.

- [ ] P-Kanal-MOSFET (z.B. AO3401 oder Si2301, Logic-Level) als High-Side-
      Schalter in die VCC-Leitung des CC1101 einbauen:
  - Source an 3V3, Drain an CC1101-VCC (und an die Kondensatoren aus Schritt 2)
  - Gate an einen freien GPIO, z.B. **D2/GPIO4**. Falls GDO2 dort angeschlossen
    ist, stattdessen **D0/GPIO16** nehmen.
  - **10 kΩ Pull-up** vom Gate nach 3V3, damit der CC1101 beim Booten aus
    bleibt, bis die Firmware den GPIO auf LOW zieht (LOW = an).
- [ ] Danach die Firmware anpassen (übernimmt Claude): Vor dem Abschalten alle
      SPI-Pins auf LOW/Eingang setzen, sonst wird der Chip über die
      Schutzdioden der Datenleitungen weiter versorgt und gar nicht richtig
      stromlos. Danach Power-Cycle statt reinem SPI-Reinit, wenn der Chip nicht
      antwortet oder nach dem Timeout nichts empfängt.

## 6. Nach dem Umbau prüfen

- [ ] Logs: Frames kommen etwa alle 64 s an, "Letzter Empfang" in HA ist
      aktuell.
- [ ] **24-48 h laufen lassen.** "CC1101 Neu-Initialisierungen" sollte bei 0
      bleiben oder nur sehr selten steigen.
- [ ] Wenn er trotzdem wieder ausfällt: Schritt 5 umsetzen.
