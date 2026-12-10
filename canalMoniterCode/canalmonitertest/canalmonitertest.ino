#include <dummy.h>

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

//Cut this part out


//dont cut this part out



// ---------- Pin definitions ----------
#define PIN_ONEWIRE   4      // DS18B20 data
#define PIN_MQ136     34     // H2S   (via divider)
#define PIN_MQ137     35     // NH3   (via divider)
#define PIN_MQ4       32     // CH4   (via divider)
#define PIN_PH        33     // pH    (via divider)
// I2C default: SDA=21, SCL=22

// ---------- ADC / divider constants ----------
const float ADC_MAX      = 4095.0;   // 12-bit
const float ADC_VREF     = 3.3;      // nominal; calibrate per board
const float DIVIDER_GAIN = 2.0;      // (R1+R2)/R2 = (10k+20k)/20k -> multiply back to real V

// pH calibration (set these from buffer solutions)
// float PH_SLOPE  = -5.70;   // pH units per volt (typical, MUST calibrate)
// float PH_OFFSET = 21.34;   // (typical, MUST calibrate)
// float PH_SLOPE  = 7.22;
// float PH_OFFSET = -10.41;
float PH_SLOPE  = 9.48;
float PH_OFFSET = -14.42;
Adafruit_BME280 bme;
OneWire oneWire(PIN_ONEWIRE);
DallasTemperature ds18b20(&oneWire);



String getTimestampFilename() { 
  Serial.println("Time");
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) { 
    Serial.println("Failed to get time"); return "data/unknown.json"; 
    }
  char filename[50];
  strftime( filename, sizeof(filename), "data/%Y-%m-%d_%H-%M.json", &timeinfo );
  return String(filename); 
}

void uploadToGitHub(String jsonData, String filePath) {
  Serial.println("Upload");
  WiFiClientSecure client; client.setInsecure(); // Prototype only
  HTTPClient http;
  String url = "https://api.github.com/repos/" + String(GITHUB_USER) + "/" + String(GITHUB_REPO) + "/contents/" + filePath;
  http.begin(client, url);
  http.addHeader("Authorization", "Bearer " + String(GITHUB_TOKEN)); http.addHeader("Accept", "application/vnd.github+json"); http.addHeader("Content-Type", "application/json"); http.addHeader("User-Agent", "ESP32-Sensor");
  String encoded = base64::encode(jsonData);
  String payload = "{" "\"message\":\"Update sensor data\"," "\"content\":\"" + encoded + "\"" "}";
  int responseCode = http.PUT(payload);
  Serial.print("GitHub response: "); Serial.println(responseCode);
  Serial.println(http.getString());
  http.end(); 
}


float readVoltage(int pin, int samples = 16) {
  long acc = 0;
  for (int i = 0; i < samples; i++) { acc += analogRead(pin); delay(2); }
  float raw = acc / (float)samples;
  return (raw / ADC_MAX) * ADC_VREF * DIVIDER_GAIN;  // real sensor-output voltage
}

void setup() {
  Serial.begin(115200);
  delay(500);

  WiFi.mode(WIFI_STA);

  int attempts =0;
  WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
  Serial.println("connecting to wifi");
  while (WiFi.status() != WL_CONNECTED && attempts < 30){
    Serial.println("Still connecting");
    delay(500);
    attempts++;

  }
  Serial.println(WiFi.status());
  configTime(7 * 3600, 0, "pool.ntp.org", "time.nist.gov");
  struct tm timeinfo;
  String jsonData = R"({ "device": "esp32-01", "timestamp": "2026-09-27T15:00:00Z", "ph": 6.82, "h2s_ppm": 2.14, "methane_ppm": 184, "temperature_c": 28.4, "humidity_percent": 71.2, "co2_ppm": 618, "dissolved_oxygen_mg_l": 7.31 })";
  
  String filename = getTimestampFilename();
  uploadToGitHub(jsonData, filename);

  
  Wire.begin(21, 22);
  if (!bme.begin(0x76)) {            // try 0x77 if 0x76 fails
    Serial.println("BME280 not found at 0x76, trying 0x77...");
    if (!bme.begin(0x77)) Serial.println("BME280 not found!");
  }

  ds18b20.begin();

  // ESP32 ADC: full 0-3.3V range
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_MQ136, ADC_11db);
  analogSetPinAttenuation(PIN_MQ137, ADC_11db);
  analogSetPinAttenuation(PIN_MQ4,   ADC_11db);
  analogSetPinAttenuation(PIN_PH,    ADC_11db);

  Serial.println("Sensors initializing (let MQ sensors preheat)...");
}

void loop() {
  // --- BME280 ---
  float temp = bme.readTemperature();
  float hum  = bme.readHumidity();
  float pres = bme.readPressure() / 100.0F;   // hPa

  // --- DS18B20 ---
  ds18b20.requestTemperatures();
  float probeTemp = ds18b20.getTempCByIndex(0);

  // --- Gas sensors (raw voltage; convert to ppm after calibration) ---
  float vMQ136 = readVoltage(PIN_MQ136);
  float vMQ137 = readVoltage(PIN_MQ137);
  float vMQ4   = readVoltage(PIN_MQ4);

  // --- pH ---
  float vPH = readVoltage(PIN_PH);
  float ph  = PH_SLOPE * vPH + PH_OFFSET;

  // --- Output ---
  Serial.println("------------------------------");
  Serial.printf("BME280:  %.2f C  %.1f %%RH  %.1f hPa\n", temp, hum, pres);
  Serial.printf("DS18B20: %.2f C\n", probeTemp);
  Serial.printf("MQ-136 (H2S): %.3f V\n", vMQ136);
  Serial.printf("MQ-137 (NH3): %.3f V\n", vMQ137);
  Serial.printf("MQ-4  (CH4): %.3f V\n", vMQ4);
  Serial.printf("pH: %.2f  (%.3f V)\n", ph, vPH);

  delay(2000);
}