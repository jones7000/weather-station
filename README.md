# ESP Weather Station
* **Reverse engineered TFA Dostmann SKY Outdoor Sensor**
* Wemos D1 mini (ESP8266) + CC1101 fangen und decodieren das 433 MHz Funksignal
eines TFA Dostmann SKY Außensensors (Temperatur + Luftfeuchtigkeit), dazu ein
BME280/BMP280 als Innensensor. **Kein WLAN:** alle Werte gehen als JSON-Zeilen
über USB an den Server, an dem der D1 mini hängt.

## Hardware

**Empfänger**
- ESP8266 Wemos D1 mini
- CC1101 433 MHz Transceiver-Modul (SMA-Antenne, 8-Pin-Breakout)
- BME280/BMP280 Innensensor (4-Pin-I2C-Modul: VIN, GND, SCL, SDA)

**Sender**
- TFA Dostmann SKY Funk-Wetterstation, Außensensor 30.3195
- Trägerfrequenz laut Hersteller: 433 MHz, per RSSI-Scan verifiziert: **433.92 MHz**

## Pinbelegung

Alles auf 3,3 V (CC1101 verträgt kein 5V!). Siehe auch
`pinout_c1101.png` / `pinout_d1mini.png`.

### Gesamtübersicht (nach D1-mini-Pins)

| D1-mini-Pin | GPIO | Verbunden mit | Funktion |
|---|---|---|---|
| **3V3** | -  | CC1101 **VCC** + BME280 **VIN** | 3,3-V-Versorgung |
| **GND** | -  | CC1101 **GND** + BME280 **GND** | Masse |
| 5V      | -  | -               | frei (nicht an die Sensoren!) |
| RST     | -  | -               | frei |
| A0      | ADC | -              | frei |
| D0      | 16 | -               | frei, vorgesehen für CC1101-Power-MOSFET (siehe `todo.md`) |
| **D1**  | 5  | CC1101 **GDO0** | Funk-Rohsignal (Interrupt) |
| **D2**  | 4  | BME280 **SDA**  | I2C-Daten |
| **D3**  | 0  | BME280 **SCL**  | I2C-Takt |
| D4      | 2  | -               | frei (Onboard-LED) |
| **D5**  | 14 | CC1101 **SCK**  | SPI-Takt |
| **D6**  | 12 | CC1101 **MISO** | SPI-Daten zum ESP |
| **D7**  | 13 | CC1101 **MOSI** | SPI-Daten zum CC1101 |
| **D8**  | 15 | CC1101 **CSN**  | SPI-Chip-Select |
| TX      | 1  | -               | USB-Seriell zum Server |
| RX      | 3  | -               | USB-Seriell zum Server |

```
                 ┌──────────────┐
             RST │●            ●│ TX
              A0 │●            ●│ RX
              D0 │●            ●│ D1 ── CC1101 GDO0
CC1101 SCK ── D5 │●            ●│ D2 ── BME280 SDA
CC1101 MISO ─ D6 │●            ●│ D3 ── BME280 SCL
CC1101 MOSI ─ D7 │●            ●│ D4
CC1101 CSN ── D8 │●            ●│ GND ─ CC1101 GND + BME280 GND
CC1101 VCC ┬─ 3V3│●            ●│ 5V
BME280 VIN ┘     │    [USB]     │
                 └──────────────┘
   (Draufsicht, ESP-Antenne oben, USB-Buchse unten)
```

Die 433-MHz-SMA-Antenne wird direkt am CC1101-Modul angeschraubt.
Stützkondensatoren (100-470 µF Elko + 100 nF Keramik) direkt an VCC/GND des
CC1101.

### CC1101 (Hardware-SPI)

| CC1101-Pin | D1-mini-Pin | GPIO   | Hinweis |
|---|---|---|---|
| VCC  | 3V3 | -      | nur 3,3 V |
| GND  | GND | -      | |
| SCK  | D5  | GPIO14 | Hardware-SPI-Clock |
| MISO | D6  | GPIO12 | Hardware-SPI-MISO |
| MOSI | D7  | GPIO13 | Hardware-SPI-MOSI |
| CSN  | D8  | GPIO15 | Chip-Select |
| GDO0 | D1  | GPIO5  | demodulierter Rohsignal-Bitstream |
| GDO2 | -   | -      | nicht angeschlossen (D2 ist jetzt I2C-SDA) |

### BME280/BMP280 (I2C)

I2C liegt **nicht** auf den Standard-Pins D1/D2, weil D1 von GDO0 belegt ist
(GDO0 braucht einen interruptfähigen Pin, der kein Boot-Pin ist).
Firmware: `Wire.begin(4, 0)` (SDA, SCL).

| BME280-Pin | D1-mini-Pin | GPIO  | Hinweis |
|---|---|---|---|
| VIN | 3V3 | -     | 3,3 V, damit die Pull-ups auf dem Modul auf 3,3 V liegen |
| GND | GND | -     | |
| SDA | D2  | GPIO4 | |
| SCL | D3  | GPIO0 | Boot-Pin; ok, weil SCL im Ruhezustand HIGH ist und nur der ESP ihn treibt |

I2C-Adresse meist 0x76 (manche Module 0x77). Chip-ID 0x60 = BME280 (mit
Luftfeuchte), 0x58 = BMP280 (ohne). Den Sensor ein paar cm vom D1 mini
absetzen, sonst misst er dessen Eigenwärme mit.

## Dev Environment

- PlatformIO (VSCode-Extension)
- Nix Flake für die Toolchain: `nix develop` startet eine Shell mit `pio`, `esptool`
- USB-Serial-Zugriff braucht die Gruppe `dialout` (System-Config, nicht Teil
  dieses Repos) oder als Notlösung `sudo chmod 666 /dev/ttyUSB0`

## Protokoll (reverse-engineered)

OOK, PWM-kodiert: fester ~475µs Mark-Puls + variable Lücke
(~1950-2100µs = Bit 0, ~4020-4065µs = Bit 1). Jede Übertragung wiederholt
denselben 36-Bit-Frame 3x, getrennt durch ~8.4-8.9ms Pausen.

```
[0:8]   ID         8 Bit, zufällig pro Batteriewechsel
[8]     Batterie   0 = ok
[9]     ?          unbekannt
[10:12] Kanal      2 Bit
[12:24] Temperatur 12 Bit, bitweise umgekehrt (LSB zuerst), signed, x0.1 °C
[24:30] Feuchte    6 Bit, bitweise umgekehrt (LSB zuerst), + 36
[30:36] Checksum   6 Bit, Algorithmus nicht rekonstruiert
```

Da die Checksum-Formel unbekannt ist, validiert der Decoder Frames stattdessen
per Mehrheitsentscheid über die 2-3 Wiederholungen pro Übertragung, plus einer
Plausibilitätsprüfung (Temperatur/Feuchte in sinnvollem Bereich).

## Vorgehen

1. PlatformIO-Projekt + Nix-Toolchain aufsetzen, ESP8266 flashen/testen
2. CC1101 per SPI anschließen, Verbindung prüfen (`self_check`)
3. Trägerfrequenz per RSSI-Scan über das 433 MHz Band finden (`rssi_scan`)
4. Rohsignal (Pulslängen) bei erkannter Übertragung aufzeichnen (`raw_capture`)
5. Protokoll aus den Pulsmustern von Hand rekonstruiert (Bitlayout siehe oben)
6. Decoder, zunächst in `src/main.cpp`, dann als ESPHome-Komponente
7. WLAN wegen Stromspitzen (CC1101-Aussetzer) abgeschaltet: ESPHome ersetzt
   durch eine eigene Firmware mit JSON-Ausgabe über USB

## Tools (`tools/`)

Eigene PlatformIO-Environments, überschreiben nicht `src/main.cpp`:

| Environment | Zweck |
|---|---|
| `self_check` | CC1101-SPI-Grundcheck (PARTNUM/VERSION, RSSI-Jitter) |
| `rssi_scan`  | RSSI-Scan 433.70-434.20 MHz, Trägerfrequenz finden/verifizieren |
| `raw_capture`| RSSI-getriggerte Rohsignal-Aufzeichnung (Pulslängen als Debug-Ausgabe) |

```
pio run -e <name> -t upload
```

## Nutzung

```
pio run -e d1_mini -t upload
pio device monitor -b 115200
```

### Aufbau der Firmware

| Datei | Schicht | Zuständigkeit |
|---|---|---|
| `lib/tfa_sky/cc1101_receiver.h/.cpp` | **Funk** | CC1101-Setup, RSSI-Polling, rohes Pulslängen-Capture auf GDO0 (per Interrupt, blockiert die Main-Loop nicht), Register-Selbstprüfung. Kennt das TFA-Protokoll nicht. |
| `lib/tfa_sky/tfa_sky_decoder.h/.cpp` | **Decoding** | Reine Protokoll-Logik: Pulslängen → Frame (Temp/Feuchte/ID/...). Kein Hardware-Bezug, unabhängig testbar. |
| `src/main.cpp` | **Anwendung** | WLAN aus, CC1101 überwachen und bei Bedarf neu initialisieren, BME280/BMP280 auslesen, JSON-Zeilen über USB ausgeben. |

### Serielle Ausgabe (JSON Lines)

115200 Baud, **ein JSON-Objekt pro Zeile**, unterschieden über `type`.
Beispiel: [`examples/serial_output.jsonl`](examples/serial_output.jsonl).
Direkt nach einem Reset gibt der ROM-Bootloader eine Zeile Datenmüll (74880
Baud) aus. Der Empfänger muss also Zeilen überspringen, die kein gültiges
JSON sind.

| `type` | Wann | Felder |
|---|---|---|
| `boot` | einmal nach dem Start | `firmware`, `reset_reason`, `cc1101_ok`, `indoor_sensor` (`"bme280"`, `"bmp280"` oder `null`) |
| `outdoor` | pro gültigem Frame des Außensensors (~alle 64 s) | `id` (zufällig pro Batteriewechsel), `channel`, `battery_low`, `temperature` (°C), `humidity` (%), `rssi` (dBm), `repeats_agreeing`, `repeats_total` |
| `indoor` | alle 60 s | `sensor`, `temperature` (°C), `humidity` (%, `null` beim BMP280), `pressure` (hPa, Stationsdruck, nicht auf Meereshöhe umgerechnet) |
| `status` | alle 60 s | `uptime` (s), `cc1101_ok`, `cc1101_reinit_count`, `outdoor_age` (s seit letztem gültigem Außen-Frame, `null` bis zum ersten), `indoor_ok`, `free_heap` |
| `log` | bei Ereignissen | `level` (`info`/`warning`/`error`), `message` |

Robustheit:

- **Funk-Überwachung:** Der CC1101 wird jede Minute geprüft: Antwortet er,
  stimmen die Konfigurationsregister noch, ist er im RX-Modus? Wenn nicht,
  wird er neu initialisiert und `cc1101_reinit_count` steigt.
- **Empfangs-Timeout:** Kommt 15 min kein gültiger Frame, wird der CC1101
  einmal vorsorglich neu initialisiert. Ob die Außenwerte veraltet sind,
  entscheidet der Server anhand von `outdoor_age`.
- **Innensensor:** Antwortet er nicht (mehr), wird er bei jedem Intervall neu
  gesucht (`log` mit `info`, sobald er wieder da ist).
- Der CC1101-Treiber ist in `platformio.ini` auf einen festen Commit gepinnt,
  damit ein Clean-Build nicht unbemerkt eine neue Upstream-Version einbaut.
