// secrets.h - your Wi-Fi and account details. Do NOT submit or share this file
// with real values in it (blank them before you zip the project for grading).
#pragma once

// 2.4 GHz network only (the ESP32 can't see 5 GHz). A phone hotspot works:
// on an iPhone turn on "Maximize Compatibility".
#define WIFI_SSID  "Wyers"
#define WIFI_PASS  "" //censored for repo

// ntfy: any hard-to-guess name. Anyone who knows it can read your alerts,
// so don't use "fortcluck". Subscribe to the same name in the ntfy app.
#define NTFY_TOPIC "fortcluck-blank" //censored

// Voice Monkey (Alexa). Leave both "" to send phone alerts only.
//   VM_TOKEN : console -> API Tokens
//   VM_DEVICE: the ID of your Speaker device in the console
#define VM_TOKEN   ""
#define VM_DEVICE  ""
