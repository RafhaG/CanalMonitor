# Sulphide Shadows: Canal Monitoring Project

## Project Logo
![Sulphide Shadows Logo](logo.jpg)

## What it does

An ESP32 reads canal sensors every 2 hours and pushes one JSON file per reading
into the `data/` folder of this repo through the GitHub API. The dashboard in
`dashboard/index.html` (served by GitHub Pages) reads those files and charts them.

Sensors: MQ-136 (H2S), MQ-137 (NH3), MQ-4 (CH4), pH probe, DS18B20 (water temp),
BME280 (air temp, humidity, pressure).

## How the device runs

- Takes a reading every 2 hours, on the clock (00:00, 02:00, 04:00 ... local time).
- Between readings the ESP32 is in deep sleep and every sensor is powered off.
- 5 minutes before a reading it wakes and powers the gas sensors, then the pH
  probe 1 minute before, then the temperature and air sensors 3 seconds before.
- After the reading the sensors turn off, the 4G stick turns on, the reading is
  uploaded, the 4G stick turns off, and the board goes back to deep sleep.
- Right after power-on or reset it does one reading straight away, so you can
  check it works.

Power pins: GPIO 25 (MQ sensors), 26 (pH), 27 (BME280 + DS18B20), 13 (4G stick).
If your relay board switches ON when its input is LOW, set `POWER_ON_LEVEL` to
`LOW` near the top of the sketch.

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
