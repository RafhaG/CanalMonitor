# Sulphide Shadows: Canal Monitoring Project

## Project Logo
![Sulphide Shadows Logo](logo.jpg)

## What it does

An ESP32 reads canal sensors every 2 hours and pushes one JSON file per reading
into the `data/` folder of this repo through the GitHub API. The dashboard in
`dashboard/index.html` (served by GitHub Pages) reads those files and charts them.

Sensors: MQ-136 (H2S), MQ-137 (NH3), MQ-4 (CH4), pH probe, DS18B20 (water temp),
BME280 (air temp, humidity, pressure).

## Flashing the ESP32

1. Open `canalMoniterCode/canalmoniterreal/canalmoniterreal.ino` in the Arduino IDE.
2. In that same folder, copy `secrets.example.h` to `secrets.h`.
3. Fill in `secrets.h`: WiFi name and password, GitHub token, device ID.
   The token should be a fine-grained token with access to only this repo and
   **Contents: Read and write**.
4. Install libraries: Adafruit BME280, Adafruit Unified Sensor, OneWire, DallasTemperature.
5. Board: ESP32 Dev Module (esp32 by Espressif). Upload and open Serial Monitor at 115200.

`secrets.h` is in `.gitignore`. Never commit it.

## JSON format written by the firmware

```json
{
  "device": "esp32-01",
  "timestamp": "2026-12-10T15:05:08+07:00",
  "water_temp_c": 29.10,
  "ph": 7.05,
  "ph_voltage": 2.450,
  "mq136_h2s_voltage": 0.440,
  "mq137_nh3_voltage": 1.310,
  "mq4_ch4_voltage": 1.900,
  "air_temp_c": 30.20,
  "humidity_percent": 75.0,
  "pressure_hpa": 1009.8
}
```

A sensor that gives no valid value is written as `null`.
