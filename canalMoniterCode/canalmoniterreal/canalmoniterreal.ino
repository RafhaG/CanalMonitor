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

// 1. Set how often you want a measurement uploaded (in milliseconds)
// Examples: 10 min = 600000UL | 15 min = 900000UL | 1 hour = 3600000UL
const unsigned long MEASURE_INTERVAL_MS = 2UL * 60UL * 60UL * 1000UL; // 2 hours (7,200,000 ms)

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

// Sensor Power Control Pins (connect to MOSFET gates or relay inputs)
#define PIN_PWR_MQ    25     // Controls 5V rail for MQ-136, MQ-137, MQ-4
#define PIN_PWR_PH    26     // Controls 5V rail for pH module
#define PIN_PWR_ENV   27     // Controls 3.3V rail for BME280 & DS18B20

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

unsigned long lastMeasureTime = 0;
bool mqPowered  = false;
bool phPowered  = false;
bool envPowered = false;
bool firstRun   = true;
bool bmeOK      = false;

// ================= HELPER FUNCTIONS ===================
void setMQPower(bool on) {
  if (mqPowered == on) return;
  digitalWrite(PIN_PWR_MQ, on ? HIGH : LOW);
  mqPowered = on;
  Serial.println(on ? "[PWR] MQ Gas Sensors ON (warming up...)" : "[PWR] MQ Gas Sensors OFF");
}

void setPHPower(bool on) {
  if (phPowered == on) return;
  digitalWrite(PIN_PWR_PH, on ? HIGH : LOW);
  phPowered = on;
  Serial.println(on ? "[PWR] pH Sensor ON (stabilizing...)" : "[PWR] pH Sensor OFF");
}

void setEnvPower(bool on) {
  if (envPowered == on) return;
  digitalWrite(PIN_PWR_ENV, on ? HIGH : LOW);
  envPowered = on;
  if (on) {
    delay(50); // Brief rail settle before I2C/OneWire init
    bmeOK = bme.begin(0x76) || bme.begin(0x77);
    if (!bmeOK) Serial.println("[BME280] Not found at 0x76 or 0x77");
    ds18b20.begin();
  }
  Serial.println(on ? "[PWR] BME280 & DS18B20 ON" : "[PWR] BME280 & DS18B20 OFF");
}

void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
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

// Waits for NTP time. Returns false if the clock is still not set.
bool ensureTime(uint32_t timeoutMs = 15000) {
  struct tm timeinfo;
  if (getLocalTime(&timeinfo, 100)) return true;
  ensureWiFi();
  if (WiFi.status() != WL_CONNECTED) return false;
  configTime(7 * 3600, 0, "pool.ntp.org", "time.nist.gov");
  return getLocalTime(&timeinfo, timeoutMs);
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

void takeAndUploadMeasurement() {
  Serial.println("\n=== Taking Scheduled Measurement ===");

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
    Serial.println("[Time] No NTP time, skipping this upload.");
    return;
  }
  String timestamp = getISOTimestamp();
  String filename  = getTimestampFilename();

  // 6. Build JSON payload (keys must match dashboard/index.html METRICS)
  String jsonData = "{\n";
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

  // 7. Push to GitHub (retry a couple of times on failure)
  for (int attempt = 1; attempt <= 3; attempt++) {
    if (uploadToGitHub(jsonData, filename)) return;
    Serial.printf("[GitHub] Upload attempt %d failed\n", attempt);
    delay(5000);
  }
}

// ================= SETUP & LOOP =======================
void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(PIN_PWR_MQ, OUTPUT);
  pinMode(PIN_PWR_PH, OUTPUT);
  pinMode(PIN_PWR_ENV, OUTPUT);
  digitalWrite(PIN_PWR_MQ, LOW);
  digitalWrite(PIN_PWR_PH, LOW);
  digitalWrite(PIN_PWR_ENV, LOW);

  Wire.begin(21, 22);

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_MQ136, ADC_11db);
  analogSetPinAttenuation(PIN_MQ137, ADC_11db);
  analogSetPinAttenuation(PIN_MQ4,   ADC_11db);
  analogSetPinAttenuation(PIN_PH,    ADC_11db);

  ensureWiFi();
  Serial.println(ensureTime() ? "[Time] Clock synced" : "[Time] Clock not synced yet, will retry before upload");

  // Start initial warm-up right away on boot so the first measurement happens after WARMUP_MQ_MS
  lastMeasureTime = millis();
  firstRun = true;
  Serial.println("System booted. Running initial sensor warm-up before first reading...");
}

void loop() {
  unsigned long now = millis();

  // On boot, use WARMUP_MQ_MS as the first target so you don't wait a full interval on startup
  unsigned long activeInterval = firstRun ? WARMUP_MQ_MS : MEASURE_INTERVAL_MS;
  unsigned long elapsed = now - lastMeasureTime;

  if (elapsed >= activeInterval) {
    // Ensure everything was on if interval was ultra-short
    setMQPower(true);
    setPHPower(true);
    setEnvPower(true);

    takeAndUploadMeasurement();

    lastMeasureTime = millis();
    firstRun = false;

    // Turn sensors OFF after reading (unless the next interval is shorter than warm-up)
    if (MEASURE_INTERVAL_MS > WARMUP_MQ_MS)  setMQPower(false);
    if (MEASURE_INTERVAL_MS > WARMUP_PH_MS)  setPHPower(false);
    if (MEASURE_INTERVAL_MS > WARMUP_ENV_MS) setEnvPower(false);
  } else {
    unsigned long timeRemaining = activeInterval - elapsed;

    // Staggered power-on ahead of measurement time
    if (timeRemaining <= WARMUP_MQ_MS)  setMQPower(true);
    if (timeRemaining <= WARMUP_PH_MS)  setPHPower(true);
    if (timeRemaining <= WARMUP_ENV_MS) setEnvPower(true);
  }

  delay(250);
}