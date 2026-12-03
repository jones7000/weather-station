#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <Wire.h>
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <math.h>
#include <stdarg.h>

#include "cc1101_receiver.h"
#include "tfa_sky_decoder.h"

// Weather station firmware: TFA Dostmann SKY outdoor sensor via CC1101 +
// BME280/BMP280 indoor sensor via I2C. No WiFi - everything goes out over
// the USB serial port as one JSON object per line (see README "Serielle
// Ausgabe" and examples/serial_output.jsonl). The server reads those lines
// and forwards them (e.g. to Home Assistant).

namespace {

constexpr const char *FIRMWARE = "weather-station-serial 1.0";
constexpr uint32_t BAUD = 115200;

// --- Pins, see README "Pinbelegung" ---
constexpr uint8_t CC1101_SCK = 14;  // D5
constexpr uint8_t CC1101_MISO = 12; // D6
constexpr uint8_t CC1101_MOSI = 13; // D7
constexpr uint8_t CC1101_CSN = 15;  // D8
constexpr uint8_t CC1101_GDO0 = 5;  // D1
// I2C is not on the D1 mini defaults (D1/D2): D1 is taken by GDO0.
constexpr uint8_t I2C_SDA = 4; // D2
constexpr uint8_t I2C_SCL = 0; // D3 (boot pin - fine for SCL, idles high)

// --- Radio ---
constexpr float FREQUENCY_MHZ = 433.92f;
// Noise floor sits around -74..-79dBm, real transmissions measured -30dBm
// (close range) to -61dBm (normal outdoor spot).
constexpr int16_t RSSI_THRESHOLD_DBM = -70;
// Register/state check of the CC1101, re-init if it lost its config.
constexpr uint32_t HEALTH_CHECK_INTERVAL_MS = 60000UL;
// The sensor sends every ~64s. If nothing valid arrived for this long, the
// radio gets a fresh init in case it went deaf without the health check
// noticing. The server should treat the outdoor values as stale by then.
constexpr uint32_t OUTDOOR_TIMEOUT_MS = 15UL * 60UL * 1000UL;

// --- Indoor sensor / status ---
constexpr uint32_t INDOOR_INTERVAL_MS = 60000UL;
constexpr uint32_t STATUS_INTERVAL_MS = 60000UL;

// ---------------------------------------------------------------------------
// Minimal JSON line builder. All keys and string values are ASCII under our
// control, so only quotes/backslashes get escaped. NaN floats become null.
class JsonLine {
 public:
  explicit JsonLine(const char *type) {
    append_("{");
    text("type", type);
  }

  JsonLine &text(const char *key, const char *value) {
    key_(key);
    append_("\"");
    for (const char *p = value; *p != '\0'; p++) {
      if (*p == '"' || *p == '\\') append_("\\");
      append_("%c", *p);
    }
    append_("\"");
    return *this;
  }

  JsonLine &integer(const char *key, long value) {
    key_(key);
    append_("%ld", value);
    return *this;
  }

  JsonLine &decimal(const char *key, float value, uint8_t decimals) {
    key_(key);
    if (isnan(value) || isinf(value)) {
      append_("null");
    } else {
      append_("%.*f", decimals, value);
    }
    return *this;
  }

  JsonLine &boolean(const char *key, bool value) {
    key_(key);
    append_(value ? "true" : "false");
    return *this;
  }

  JsonLine &null(const char *key) {
    key_(key);
    append_("null");
    return *this;
  }

  void send() {
    append_("}");
    Serial.println(buf_);
  }

 private:
  void key_(const char *key) {
    if (fields_++ > 0) append_(",");
    append_("\"%s\":", key);
  }

  void append_(const char *fmt, ...) {
    if (len_ >= sizeof(buf_) - 1) return;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf_ + len_, sizeof(buf_) - len_, fmt, args);
    va_end(args);
    if (n > 0) len_ = min(len_ + (size_t) n, sizeof(buf_) - 1);
  }

  char buf_[320] = {0};
  size_t len_ = 0;
  uint8_t fields_ = 0;
};

void send_log(const char *level, const char *fmt, ...) {
  char msg[160];
  va_list args;
  va_start(args, fmt);
  vsnprintf(msg, sizeof(msg), fmt, args);
  va_end(args);
  JsonLine("log").text("level", level).text("message", msg).send();
}

// millis() wraps after ~49 days - extend it to 64 bit. Called at least
// once per loop, so no wrap can be missed.
uint64_t uptime_ms() {
  static uint32_t last = 0;
  static uint64_t high = 0;
  uint32_t now = millis();
  if (now < last) high += (1ULL << 32);
  last = now;
  return high + now;
}

// ---------------------------------------------------------------------------
// Outdoor: TFA SKY via CC1101

tfa_sky::Cc1101Receiver receiver;
tfa_sky::Cc1101Receiver::Config radio_config{
    CC1101_SCK, CC1101_MISO, CC1101_MOSI, CC1101_CSN, CC1101_GDO0, FREQUENCY_MHZ, RSSI_THRESHOLD_DBM,
};

uint32_t last_health_check_ms = 0;
uint32_t last_valid_frame_ms = 0;
bool have_valid_frame = false;
bool outdoor_timed_out = false;
uint32_t reinit_count = 0;

void reinit_radio(const char *reason) {
  send_log("warning", "CC1101 wird neu initialisiert (%s)", reason);
  receiver.setup(radio_config);
  reinit_count++;
  if (!receiver.chip_present()) {
    send_log("error", "CC1101 nach Neu-Initialisierung weiterhin nicht erreichbar");
  }
}

void handle_burst(uint16_t count, uint32_t now) {
  tfa_sky::DecodedFrame frame = tfa_sky::decode_frame(receiver.buffer(), count);

  if (!frame.valid) {
    if (frame.implausible) {
      send_log("warning", "Frame verworfen (unplausibel, %u/%u Wiederholungen einig): Temp=%.1f Feuchte=%u%%",
               frame.repeats_agreeing, frame.repeats_total, frame.temperature_c, frame.humidity_pct);
    }
    return;
  }

  last_valid_frame_ms = now;
  have_valid_frame = true;
  outdoor_timed_out = false;

  JsonLine("outdoor")
      .integer("id", frame.id)
      .integer("channel", frame.channel)
      .boolean("battery_low", frame.battery_low)
      .decimal("temperature", frame.temperature_c, 1)
      .integer("humidity", frame.humidity_pct)
      .integer("rssi", receiver.last_rssi_dbm())
      .integer("repeats_agreeing", frame.repeats_agreeing)
      .integer("repeats_total", frame.repeats_total)
      .send();
}

void supervise_radio(uint32_t now) {
  if (receiver.capturing()) return; // never touch SPI while a burst is being recorded

  if (receiver.spi_stalled()) {
    reinit_radio("SPI-Zugriff haengt");
    last_health_check_ms = now;
    return;
  }

  // Measured from boot until the first frame arrives.
  if (!outdoor_timed_out && now - last_valid_frame_ms > OUTDOOR_TIMEOUT_MS) {
    outdoor_timed_out = true;
    send_log("warning", "Seit %lus kein gueltiger Frame empfangen", (unsigned long) (OUTDOOR_TIMEOUT_MS / 1000));
    reinit_radio("Empfangs-Timeout");
    last_health_check_ms = now;
    return;
  }

  if (now - last_health_check_ms < HEALTH_CHECK_INTERVAL_MS) return;
  last_health_check_ms = now;

  if (!receiver.check_health()) {
    reinit_radio(receiver.chip_present() ? "Konfiguration verloren / nicht im RX-Modus" : "Chip antwortet nicht");
  }
}

// ---------------------------------------------------------------------------
// Indoor: BME280 (temperature, humidity, pressure) or BMP280 (no humidity).
// Many modules sold as "BME280" are really BMP280s - the chip ID tells.

enum class IndoorChip { NONE, BME280, BMP280 };

Adafruit_BME280 bme;
Adafruit_BMP280 bmp(&Wire);
IndoorChip indoor_chip = IndoorChip::NONE;
uint8_t indoor_address = 0;
uint32_t last_indoor_ms = 0;

const char *indoor_chip_name() {
  switch (indoor_chip) {
    case IndoorChip::BME280:
      return "bme280";
    case IndoorChip::BMP280:
      return "bmp280";
    default:
      return nullptr;
  }
}

// Forced mode: one measurement per read, sensor sleeps in between. Avoids
// self-heating and is what the datasheet recommends for weather monitoring.
bool init_indoor() {
  static const uint8_t ADDRESSES[] = {0x76, 0x77};
  for (uint8_t addr : ADDRESSES) {
    if (bme.begin(addr, &Wire)) {
      bme.setSampling(Adafruit_BME280::MODE_FORCED, Adafruit_BME280::SAMPLING_X1, Adafruit_BME280::SAMPLING_X1,
                      Adafruit_BME280::SAMPLING_X1, Adafruit_BME280::FILTER_OFF);
      indoor_chip = IndoorChip::BME280;
      indoor_address = addr;
      return true;
    }
  }
  for (uint8_t addr : ADDRESSES) {
    if (bmp.begin(addr)) {
      bmp.setSampling(Adafruit_BMP280::MODE_FORCED, Adafruit_BMP280::SAMPLING_X1, Adafruit_BMP280::SAMPLING_X1,
                      Adafruit_BMP280::FILTER_OFF);
      indoor_chip = IndoorChip::BMP280;
      indoor_address = addr;
      return true;
    }
  }
  indoor_chip = IndoorChip::NONE;
  return false;
}

void read_indoor() {
  if (indoor_chip == IndoorChip::NONE) {
    // Retry: the sensor may have a loose contact or been plugged in later.
    if (!init_indoor()) return;
    send_log("info", "Innensensor gefunden: %s an 0x%02X", indoor_chip_name(), indoor_address);
  }

  float temperature = NAN;
  float humidity = NAN;
  float pressure_pa = NAN;
  bool ok;
  if (indoor_chip == IndoorChip::BME280) {
    ok = bme.takeForcedMeasurement();
    temperature = bme.readTemperature();
    humidity = bme.readHumidity();
    pressure_pa = bme.readPressure();
  } else {
    ok = bmp.takeForcedMeasurement();
    temperature = bmp.readTemperature();
    pressure_pa = bmp.readPressure();
  }

  if (!ok || isnan(temperature) || isnan(pressure_pa)) {
    send_log("warning", "Innensensor (%s) antwortet nicht, neuer Versuch in %lus", indoor_chip_name(),
             (unsigned long) (INDOOR_INTERVAL_MS / 1000));
    indoor_chip = IndoorChip::NONE;
    return;
  }

  JsonLine line("indoor");
  line.text("sensor", indoor_chip_name()).decimal("temperature", temperature, 2);
  if (indoor_chip == IndoorChip::BME280) {
    line.decimal("humidity", humidity, 1);
  } else {
    line.null("humidity");
  }
  line.decimal("pressure", pressure_pa / 100.0f, 2).send(); // hPa, station pressure (not sea level)
}

// ---------------------------------------------------------------------------

uint32_t last_status_ms = 0;

void send_status(uint32_t now) {
  JsonLine line("status");
  line.integer("uptime", (long) (uptime_ms() / 1000ULL))
      .boolean("cc1101_ok", receiver.chip_present() && !receiver.spi_stalled())
      .integer("cc1101_reinit_count", (long) reinit_count);
  if (have_valid_frame) {
    line.integer("outdoor_age", (long) ((now - last_valid_frame_ms) / 1000));
  } else {
    line.null("outdoor_age");
  }
  line.boolean("indoor_ok", indoor_chip != IndoorChip::NONE)
      .integer("free_heap", (long) ESP.getFreeHeap())
      .send();
}

} // namespace

void setup() {
  // Arduino core 3.x already keeps the radio off at boot unless the sketch
  // asks for it - this makes it explicit and also powers the RF part down.
  // WiFi TX bursts (~300mA) were the suspected cause of the CC1101 hangs.
  WiFi.persistent(false);
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();
  delay(1);

  Serial.begin(BAUD);
  // The ROM bootloader prints garbage at 74880 baud first; start on a fresh
  // line so the server's JSON parser only has to skip that one line.
  Serial.println();

  // Must come before the Adafruit libs: their begin() calls Wire.begin()
  // without pins, which reuses the pins of the last Wire.begin(sda, scl).
  Wire.begin(I2C_SDA, I2C_SCL);
  init_indoor();

  receiver.setup(radio_config);

  JsonLine boot("boot");
  boot.text("firmware", FIRMWARE)
      .text("reset_reason", ESP.getResetReason().c_str())
      .boolean("cc1101_ok", receiver.chip_present());
  if (indoor_chip != IndoorChip::NONE) {
    boot.text("indoor_sensor", indoor_chip_name());
  } else {
    boot.null("indoor_sensor");
  }
  boot.send();

  if (!receiver.chip_present()) {
    send_log("error", "CC1101 nicht gefunden - Verkabelung pruefen, neuer Versuch in %lus",
             (unsigned long) (HEALTH_CHECK_INTERVAL_MS / 1000));
  }
  if (indoor_chip == IndoorChip::NONE) {
    send_log("error", "Kein BME280/BMP280 an 0x76/0x77 gefunden - Verkabelung pruefen");
  }

  uint32_t now = millis();
  last_health_check_ms = now;
  last_valid_frame_ms = now;
  // First indoor reading + status right away instead of after one interval.
  last_indoor_ms = now - INDOOR_INTERVAL_MS;
  last_status_ms = now - STATUS_INTERVAL_MS;
}

void loop() {
  uptime_ms(); // keep the 64-bit uptime counter in step with millis()
  uint32_t now = millis();

  uint16_t count = 0;
  if (receiver.poll(&count)) {
    handle_burst(count, now);
  }

  supervise_radio(now);

  // I2C and the status line wait while a burst is being recorded: the
  // capture window is at most 400ms, and this keeps the GDO0 ISR timing
  // free of anything else going on.
  if (receiver.capturing()) return;

  if (now - last_indoor_ms >= INDOOR_INTERVAL_MS) {
    last_indoor_ms = now;
    read_indoor();
  }

  if (now - last_status_ms >= STATUS_INTERVAL_MS) {
    last_status_ms = now;
    send_status(now);
  }
}
