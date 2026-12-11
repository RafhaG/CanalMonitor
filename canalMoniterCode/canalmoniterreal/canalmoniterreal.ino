#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <base64.h>   // ESP32 core's base64 (lowercase). "Base64.h" is a different library.
#include <time.h>
#include <esp_sleep.h>
#include <driver/gpio.h>

// ================= SECRETS (FILL THESE IN) ============
// WiFi name/password, GitHub token, repo and device ID live in secrets.h,
// which is NOT committed to git (see .gitignore).
// To set it up: copy secrets.example.h to secrets.h in this same folder,
// then open secrets.h and fill in your values.
#if __has_include("secrets.h")
  #include "secrets.h"
#else
  #error "secrets.h is missing. Copy secrets.example.h to secrets.h in the sketch folder and fill in your WiFi, GitHub token and device ID."
#endif

// ================= USER CONFIGURATION =================

// HOW IT RUNS
// The board deep-sleeps between readings, with every sensor powered OFF.
// It wakes 5 minutes before each reading, warms the sensors up in stages
// (sleeping lightly while it waits), takes the reading, turns the sensors
// off, uploads over WiFi, then deep-sleeps until the next wake-up.
// Readings land on the clock: with 120 minutes they happen at 00:00, 02:00,
// 04:00 ... local time.
// Right after power-on (or reset) it does one reading straight away, so you
// can check it works without waiting for the next :00 or :30.

// 1. Minutes between readings. 120 = one reading every 2 hours.
//    Use a number that divides 1440 (e.g. 30, 60, 120, 180). Must be longer
//    than the MQ warm-up below.
const unsigned long MEASURE_INTERVAL_MIN = 120;

// Local time zone offset from UTC, in seconds (UTC+7)
const long TZ_OFFSET_S = 7L * 3600L;

// 2. Set how early each sensor group turns ON before the measurement
const unsigned long WARMUP_MQ_MS  = 5UL * 60UL * 1000UL;  // 5 minutes for MQ-136, MQ-137, MQ-4
const unsigned long WARMUP_PH_MS  = 60UL * 1000UL;        // 60 seconds for pH probe
const unsigned long WARMUP_ENV_MS = 3UL * 1000UL;         // 3 seconds for BME280 & DS18B20

// ================= PIN DEFINITIONS ====================
// Sensor Signal Pins
#define PIN_ONEWIRE   4      // DS18B20 data
#define PIN_MQ136     34     // H2S (via voltage divider)
#define PIN_MQ137     35     // NH3 (via voltage divider)
#define PIN_MQ4       32     // CH4 (via voltage divider)
#define PIN_PH        33     // pH  (via voltage divider)
// I2C default: SDA = 21, SCL = 22

// Power Control Pins (connect to relay inputs or MOSFET gates)
#define PIN_PWR_MQ    25     // Controls 5V rail for MQ-136, MQ-137, MQ-4
#define PIN_PWR_PH    26     // Controls 5V rail for pH module
#define PIN_PWR_ENV   27     // Controls 3.3V rail for BME280 & DS18B20
#define PIN_PWR_MODEM 13     // Controls 5V to the 4G USB WiFi stick

// What level turns a channel ON. Most 4-channel relay boards switch ON when
// the input is LOW: if yours clicks ON when the pin is LOW, set this to LOW.
// MOSFET gates are usually HIGH = ON.
#define POWER_ON_LEVEL  HIGH
#define POWER_OFF_LEVEL (POWER_ON_LEVEL == HIGH ? LOW : HIGH)

// How long the 4G stick needs after power-on before its WiFi is ready
const unsigned long MODEM_BOOT_MS = 45UL * 1000UL;

// ================= CALIBRATION CONSTANTS ==============
const float ADC_MAX      = 4095.0;
const float ADC_VREF     = 3.3;
const float DIVIDER_GAIN = 2.0;      // Divider ratio, confirmed 2.0 for this board

float PH_SLOPE  = 9.48;
float PH_OFFSET = -14.42;

// ================= OBJECTS & STATE ====================
Adafruit_BME280 bme;
OneWire oneWire(PIN_ONEWIRE);
DallasTemperature ds18b20(&oneWire);

bool mqPowered  = false;
bool phPowered  = false;
bool envPowered = false;
bool modemPowered = false;
bool bmeOK      = false;

// Survives deep sleep (lives in RTC memory), reset on power-on.
RTC_DATA_ATTR uint32_t wakeCount = 0;

const gpio_num_t POWER_PINS[] = { (gpio_num_t)PIN_PWR_MQ, (gpio_num_t)PIN_PWR_PH,
                                  (gpio_num_t)PIN_PWR_ENV, (gpio_num_t)PIN_PWR_MODEM };

// ================= HELPER FUNCTIONS ===================
void setMQPower(bool on) {
  if (mqPowered == on) return;
  digitalWrite(PIN_PWR_MQ, on ? POWER_ON_LEVEL : POWER_OFF_LEVEL);
  mqPowered = on;
  Serial.println(on ? "[PWR] MQ Gas Sensors ON (warming up...)" : "[PWR] MQ Gas Sensors OFF");
}

void setPHPower(bool on) {
  if (phPowered == on) return;
  digitalWrite(PIN_PWR_PH, on ? POWER_ON_LEVEL : POWER_OFF_LEVEL);
  phPowered = on;
  Serial.println(on ? "[PWR] pH Sensor ON (stabilizing...)" : "[PWR] pH Sensor OFF");
}

void setEnvPower(bool on) {
  if (envPowered == on) return;
  digitalWrite(PIN_PWR_ENV, on ? POWER_ON_LEVEL : POWER_OFF_LEVEL);
  envPowered = on;
  if (on) {
    delay(50); // Brief rail settle before I2C/OneWire init
    bmeOK = bme.begin(0x76) || bme.begin(0x77);
    if (!bmeOK) Serial.println("[BME280] Not found at 0x76 or 0x77");
    ds18b20.begin();
  }
  Serial.println(on ? "[PWR] BME280 & DS18B20 ON" : "[PWR] BME280 & DS18B20 OFF");
}

void lightSleepMs(unsigned long ms);

// Turns the 4G stick on (and waits for it to boot) or off.
void setModemPower(bool on) {
  if (modemPowered == on) return;
  digitalWrite(PIN_PWR_MODEM, on ? POWER_ON_LEVEL : POWER_OFF_LEVEL);
  modemPowered = on;
  if (on) {
    Serial.printf("[PWR] 4G stick ON, waiting %lu s for it to boot\n", MODEM_BOOT_MS / 1000UL);
    lightSleepMs(MODEM_BOOT_MS);
  } else {
    Serial.println("[PWR] 4G stick OFF");
  }
}

void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  setModemPower(true);
  Serial.print("Connecting to WiFi");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    Serial.print(".");
    delay(500);
    attempts++;
  }
  Serial.println(WiFi.status() == WL_CONNECTED ? " Connected!" : " Failed!");
}

// WiFi radio off and 4G stick off
void wifiOff() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  setModemPower(false);
}

// True if the clock holds a real date. The clock keeps running through
// deep sleep, so after the first NTP sync this stays true until power-off.
bool clockIsSet() {
  struct tm timeinfo;
  return getLocalTime(&timeinfo, 10);
}

// Waits for NTP time. Returns false if the clock is still not set.
bool ensureTime(uint32_t timeoutMs = 15000) {
  if (clockIsSet()) return true;
  ensureWiFi();
  if (WiFi.status() != WL_CONNECTED) return false;
  configTime(TZ_OFFSET_S, 0, "pool.ntp.org", "time.nist.gov");
  struct tm timeinfo;
  return getLocalTime(&timeinfo, timeoutMs);
}

// Keep the sensor power pins at their current level while the chip sleeps,
// so the MOSFETs don't float and switch sensors on by accident.
void holdPowerPins(bool hold) {
  for (gpio_num_t pin : POWER_PINS) {
    if (hold) gpio_hold_en(pin); else gpio_hold_dis(pin);
  }
}

// Light sleep: CPU paused, RAM and pin states kept, wakes after ms.
// Used while sensors warm up, instead of burning power in delay().
void lightSleepMs(unsigned long ms) {
  if (ms == 0) return;
  Serial.flush();
  holdPowerPins(true);
  esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000ULL);
  esp_light_sleep_start();
  holdPowerPins(false);
}

String getTimestampFilename() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "";
  }
  char filename[64];
  // Includes seconds (%S) so unique files are always created without GitHub SHA conflicts
  strftime(filename, sizeof(filename), "data/%Y-%m-%d_%H-%M-%S.json", &timeinfo);
  return String(filename);
}

String getISOTimestamp() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "";
  }
  char iso[32];
  strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S+07:00", &timeinfo);
  return String(iso);
}

float readVoltage(int pin, int samples = 20) {
  long acc = 0;
  for (int i = 0; i < samples; i++) {
    acc += analogRead(pin);
    delay(5);
  }
  float raw = acc / (float)samples;
  return (raw / ADC_MAX) * ADC_VREF * DIVIDER_GAIN;
}

// PUTs one new file into the repo via the GitHub Contents API.
// No "sha" is sent because every filename is new (it includes seconds).
// Returns true on HTTP 201 (created).
bool uploadToGitHub(const String& jsonData, const String& filePath) {
  ensureWiFi();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[GitHub] Aborted upload: No WiFi.");
    return false;
  }

  Serial.println("[GitHub] Uploading to " + filePath);
  WiFiClientSecure client;
  client.setInsecure(); // Skips server certificate check. Traffic is still encrypted.

  HTTPClient http;
  String url = "https://api.github.com/repos/" + String(GITHUB_USER) + "/" +
               String(GITHUB_REPO) + "/contents/" + filePath;

  if (!http.begin(client, url)) {
    Serial.println("[GitHub] http.begin failed");
    return false;
  }
  http.setTimeout(15000);
  http.addHeader("Authorization", "Bearer " + String(GITHUB_TOKEN));
  http.addHeader("Accept", "application/vnd.github+json");
  http.addHeader("X-GitHub-Api-Version", "2022-11-28");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("User-Agent", "ESP32-Sensor");

  String encoded = base64::encode(jsonData);
  // Strip any newlines in case the encoder inserts them
  encoded.replace("\n", "");
  encoded.replace("\r", "");

  String payload = "{\"message\":\"Add sensor reading " + filePath +
                   "\",\"branch\":\"" + String(GITHUB_BRANCH) +
                   "\",\"content\":\"" + encoded + "\"}";

  int responseCode = http.PUT(payload);
  Serial.printf("[GitHub] HTTP Response: %d\n", responseCode);
  bool ok = (responseCode == 200 || responseCode == 201);
  if (!ok) {
    // 401 = bad token, 403/404 = token has no write access to this repo,
    // 422 = file already exists, negative = network/TLS error
    Serial.println(http.getString());
  }
  http.end();
  return ok;
}

// Formats a number for JSON, or "null" if the sensor gave no valid value.
String jsonNum(float v, int decimals, bool valid = true) {
  if (!valid || isnan(v) || isinf(v)) return "null";
  return String(v, decimals);
}

// Reads every sensor and builds the JSON. Returns false if there is no clock.
bool takeMeasurement(String& jsonData, String& filename) {
  Serial.println("\n=== Taking Measurement ===");

  // 1. Read BME280
  float airTemp  = bmeOK ? bme.readTemperature() : NAN;
  float humidity = bmeOK ? bme.readHumidity() : NAN;
  float pressure = bmeOK ? bme.readPressure() / 100.0F : NAN; // hPa

  // 2. Read DS18B20 (-127 means the probe was not found)
  ds18b20.requestTemperatures();
  float waterTemp = ds18b20.getTempCByIndex(0);
  bool waterOK = (waterTemp != DEVICE_DISCONNECTED_C);
  if (!waterOK) Serial.println("[DS18B20] Probe not detected, water_temp_c will be null");

  // 3. Read Gas Sensors (raw voltages; plug in Rs/R0 curve formulas once calibrated)
  float vMQ136 = readVoltage(PIN_MQ136);
  float vMQ137 = readVoltage(PIN_MQ137);
  float vMQ4   = readVoltage(PIN_MQ4);

  // 4. Read pH
  float vPH = readVoltage(PIN_PH);
  float ph  = PH_SLOPE * vPH + PH_OFFSET;

  // 5. Need a real clock for the filename and timestamp
  if (!ensureTime()) {
    Serial.println("[Time] No NTP time, skipping this reading.");
    return false;
  }
  String timestamp = getISOTimestamp();
  filename = getTimestampFilename();

  // 6. Build JSON payload (keys must match dashboard/index.html METRICS)
  jsonData = "{\n";
  jsonData += "  \"device\": \"" + String(DEVICE_ID) + "\",\n";
  jsonData += "  \"timestamp\": \"" + timestamp + "\",\n";
  jsonData += "  \"water_temp_c\": "      + jsonNum(waterTemp, 2, waterOK) + ",\n";
  jsonData += "  \"ph\": "                + jsonNum(ph, 2) + ",\n";
  jsonData += "  \"ph_voltage\": "        + jsonNum(vPH, 3) + ",\n";
  jsonData += "  \"mq136_h2s_voltage\": " + jsonNum(vMQ136, 3) + ",\n";
  jsonData += "  \"mq137_nh3_voltage\": " + jsonNum(vMQ137, 3) + ",\n";
  jsonData += "  \"mq4_ch4_voltage\": "   + jsonNum(vMQ4, 3) + ",\n";
  jsonData += "  \"air_temp_c\": "        + jsonNum(airTemp, 2) + ",\n";
  jsonData += "  \"humidity_percent\": "  + jsonNum(humidity, 1) + ",\n";
  jsonData += "  \"pressure_hpa\": "      + jsonNum(pressure, 1) + "\n";
  jsonData += "}";
  Serial.println(jsonData);
  return true;
}

// Push to GitHub, retrying a couple of times on failure.
void uploadWithRetry(const String& jsonData, const String& filename) {
  for (int attempt = 1; attempt <= 3; attempt++) {
    if (uploadToGitHub(jsonData, filename)) return;
    Serial.printf("[GitHub] Upload attempt %d failed\n", attempt);
    delay(5000);
  }
}

// One full cycle: staged warm-up, reading, sensors off, upload.
void runCycle() {
  // MQ heaters first (longest warm-up)
  setMQPower(true);
  lightSleepMs(WARMUP_MQ_MS - WARMUP_PH_MS);

  setPHPower(true);
  lightSleepMs(WARMUP_PH_MS - WARMUP_ENV_MS);

  setEnvPower(true);
  delay(WARMUP_ENV_MS);

  String jsonData, filename;
  bool haveReading = takeMeasurement(jsonData, filename);

  // Sensors off before WiFi, so heaters and radio don't draw at the same time
  setMQPower(false);
  setPHPower(false);
  setEnvPower(false);

  if (haveReading) {   // ensureWiFi() inside the upload turns the 4G stick on
    uploadWithRetry(jsonData, filename);
    // WiFi is up anyway: refresh the clock from NTP so it doesn't drift
    configTime(TZ_OFFSET_S, 0, "pool.ntp.org", "time.nist.gov");
    delay(2000);
  }
  wifiOff();
}

// Seconds until the next wake-up, which is WARMUP_MQ before the next reading slot.
uint64_t secondsUntilNextWake() {
  const long intervalS = (long)MEASURE_INTERVAL_MIN * 60L;
  const long warmupS   = (long)(WARMUP_MQ_MS / 1000UL);
  if (!clockIsSet()) {
    return intervalS - warmupS;  // no clock: just wait one interval
  }
  time_t now;
  time(&now);
  // Slots are whole multiples of the interval counted in LOCAL time,
  // so a 2 hour interval lands on 00:00, 02:00, 04:00 ... local.
  long localNow = (long)now + TZ_OFFSET_S;
  long nextSlot = ((localNow / intervalS) + 1) * intervalS - TZ_OFFSET_S;
  long wake = nextSlot - warmupS;
  if (wake - (long)now < 30) wake += intervalS;  // too close or past: take the next one
  return (uint64_t)(wake - (long)now);
}

void goToDeepSleep() {
  uint64_t sleepS = secondsUntilNextWake();
  Serial.printf("[Sleep] Deep sleep for %llu s (wake #%u done)\n", (unsigned long long)sleepS, (unsigned)wakeCount);
  Serial.flush();
  for (gpio_num_t pin : POWER_PINS) digitalWrite(pin, POWER_OFF_LEVEL);
  holdPowerPins(true);
  gpio_deep_sleep_hold_en();
  esp_sleep_enable_timer_wakeup(sleepS * 1000000ULL);
  esp_deep_sleep_start();
}

// ================= SETUP & LOOP =======================
// Every wake from deep sleep starts again at setup(). loop() is never reached.
void setup() {
  Serial.begin(115200);
  delay(200);
  wakeCount++;

  // Set every power pin to OFF, then release the hold left from deep sleep.
  // Doing it in this order means nothing blips ON while the board wakes.
  for (gpio_num_t pin : POWER_PINS) {
    digitalWrite(pin, POWER_OFF_LEVEL);
    pinMode(pin, OUTPUT);
  }
  holdPowerPins(false);

  Wire.begin(21, 22);

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_MQ136, ADC_11db);
  analogSetPinAttenuation(PIN_MQ137, ADC_11db);
  analogSetPinAttenuation(PIN_MQ4,   ADC_11db);
  analogSetPinAttenuation(PIN_PH,    ADC_11db);

  bool timerWake = (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER);
  Serial.println(timerWake ? "\n[Boot] Woke from deep sleep" : "\n[Boot] Power-on or reset: doing one reading now");

  // Get the time first if the clock isn't set (first power-on), then WiFi off for warm-up
  if (!clockIsSet()) {
    Serial.println(ensureTime() ? "[Time] Clock synced" : "[Time] Clock not synced yet, will retry before upload");
    wifiOff();
  }

  runCycle();
  goToDeepSleep();
}

void loop() {
  // Not used: the board deep-sleeps at the end of setup().
}
