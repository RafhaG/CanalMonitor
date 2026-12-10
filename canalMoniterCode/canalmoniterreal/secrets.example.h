// ================= SECRETS TEMPLATE =================
// 1. Copy this file to "secrets.h" in this same folder.
// 2. Fill in the values below in secrets.h.
// secrets.h is in .gitignore, so your password and token never get committed.
// Do NOT put real values in this example file.

#pragma once

// WiFi network the ESP32 joins (2.4 GHz only, ESP32 cannot use 5 GHz)
#define WIFI_SSID      "your-wifi-name"
#define WIFI_PASSWORD  "your-wifi-password"

// GitHub fine-grained personal access token.
// Create at https://github.com/settings/personal-access-tokens/new
// Repository access: only RafhaG/CanalMonitor. Permissions: Contents = Read and write.
#define GITHUB_TOKEN   "github_pat_xxxxxxxxxxxxxxxxxxxx"

// Repo the readings get pushed to (files go into the data/ folder)
#define GITHUB_USER    "RafhaG"
#define GITHUB_REPO    "CanalMonitor"
#define GITHUB_BRANCH  "main"

// Name of this board, shows up on the dashboard
#define DEVICE_ID      "esp32-01"
