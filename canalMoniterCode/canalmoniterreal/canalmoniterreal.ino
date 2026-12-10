#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "Base64.h"
#include <time.h>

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
const float DIVIDER_GAIN = 2.0;      // (10k + 20k) / 20k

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
    if (!bme.begin(0x76)) {
      bme.begin(0x77);
    }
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

String getTimestampFilename() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "data/unknown_" + String(millis()) + ".json";
  }
  char filename[64];
  // Includes seconds (%S) so unique files are always created without GitHub SHA conflicts
  strftime(filename, sizeof(filename), "data/%Y-%m-%d_%H-%M-%S.json", &timeinfo);
  return String(filename);
}

String getISOTimestamp() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "1970-01-01T00:00:00+07:00";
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

void uploadToGitHub(const String& jsonData, const String& filePath) {
  ensureWiFi();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[GitHub] Aborted upload: No WiFi.");
    return;
  }

  Serial.println("[GitHub] Uploading to " + filePath);
  WiFiClientSecure client;
  client.setInsecure(); // Prototype only

  HTTPClient http;
  String url = "https://api.github.com/repos/" + String(GITHUB_USER) + "/" +
               String(GITHUB_REPO) + "/contents/" + filePath;

  http.begin(client, url);
  http.addHeader("Authorization", "Bearer " + String(GITHUB_TOKEN));
  http.addHeader("Accept", "application/vnd.github+json");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("User-Agent", "ESP32-Sensor");

  String encoded = base64::encode(jsonData);
  // Strip any newlines base64::encode might insert
  encoded.replace("\n", "");
  encoded.replace("\r", "");

  String payload = "{\"message\":\"Add sensor reading " + filePath +
                   "\",\"content\":\"" + encoded + "\"}";

  int responseCode = http.PUT(payload);
  Serial.printf("[GitHub] HTTP Response: %d\n", responseCode);
  if (responseCode != 200 && responseCode != 201) {
    Serial.println(http.getString());
  }
  http.end();
}

void takeAndUploadMeasurement() {
  Serial.println("\n=== Taking Scheduled Measurement ===");

  // 1. Read BME280
  float airTemp  = bme.readTemperature();
  float humidity = bme.readHumidity();
  float pressure = bme.readPressure() / 100.0F; // hPa

  // 2. Read DS18B20
  ds18b20.requestTemperatures();
  float waterTemp = ds18b20.getTempCByIndex(0);

  // 3. Read Gas Sensors (raw voltages; plug in Rs/R0 curve formulas once calibrated)
  float vMQ136 = readVoltage(PIN_MQ136);
  float vMQ137 = readVoltage(PIN_MQ137);
  float vMQ4   = readVoltage(PIN_MQ4);

  // 4. Read pH
  float vPH = readVoltage(PIN_PH);
  float ph  = PH_SLOPE * vPH + PH_OFFSET;

  // 5. Build JSON payload
  String timestamp = getISOTimestamp();
  char jsonBuffer[512];
  snprintf(jsonBuffer, sizeof(jsonBuffer),
    "{\n"
    "  \"device\": \"%s\",\n"
    "  \"timestamp\": \"%s\",\n"
    "  \"water_temp_c\": %.2f,\n"
    "  \"ph\": %.2f,\n"
    "  \"ph_voltage\": %.3f,\n"
    "  \"mq136_h2s_voltage\": %.3f,\n"
    "  \"mq137_nh3_voltage\": %.3f,\n"
    "  \"mq4_ch4_voltage\": %.3f,\n"
    "  \"air_temp_c\": %.2f,\n"
    "  \"humidity_percent\": %.1f,\n"
    "  \"pressure_hpa\": %.1f\n"
    "}",
    DEVICE_ID, timestamp.c_str(),
    isnan(waterTemp) ? -999.0 : waterTemp,
    ph, vPH,
    vMQ136, vMQ137, vMQ4,
    isnan(airTemp) ? -999.0 : airTemp,
    isnan(humidity) ? -999.0 : humidity,
    isnan(pressure) ? -999.0 : pressure
  );

  String jsonData = String(jsonBuffer);
  Serial.println(jsonData);

  // 6. Push to GitHub
  String filename = getTimestampFilename();
  uploadToGitHub(jsonData, filename);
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
  configTime(7 * 3600, 0, "pool.ntp.org", "time.nist.gov");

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