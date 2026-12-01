#pragma once

// Wi-Fi credentials are copied locally from the working sketch into secrets.h.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID_STR "CHANGE_ME"
#define WIFI_PASS_STR "CHANGE_ME"
#endif

#define SERVER_HOST_STR "34.87.63.30.sslip.io"
#define SERVER_PORT_NUM 443U
#define SERVER_ASK_PATH "/api/hub/ask"
#define DEVICE_HUB_ID "HL-18"
#define VOICE_LANGUAGE "vi"
#define VOICE_DEFAULT_ARTIFACT 1
#define HUB_FIRMWARE_VERSION "3.3.12-fast-once2"
#define HUB_HEARTBEAT_ENABLED 1
#define HUB_HEARTBEAT_MS 10000U
// Set when the server enables device authentication. Keep it in secrets.h.
#ifndef DEVICE_AUTH_TOKEN
#define DEVICE_AUTH_TOKEN ""
#endif

// Locate Beacon: select this UUID, Major=1, Minor=1..4.
// Change at runtime with UUID <uuid>, persisted in NVS.
#define IPHONE_IBEACON_UUID "E2C56DB5-DFFB-48D2-B060-D0F5A71096E0"
#define IPHONE_IBEACON_MAJOR 1U
// nRF Connect Advertiser -> Add Service. Replace the fourth byte with 01..04.
// Example artifact 001: 7D3A0001-6D8F-4B31-9C62-1A2B3C4D5E6F.
#define NRF_SERVICE_UUID_BASE "7D3A0000-6D8F-4B31-9C62-1A2B3C4D5E6F"
#define MIC_SWITCH_PIN 17
#define MIC_SWITCH_DEBOUNCE_MS 35U
#define MIC_MIN_RECORD_MS 300U
#define MIC_RECORD_TIMEOUT_MS 15000U
#define AI_RESPONSE_TIMEOUT_MS 45000U

// Starting values; tune with two physical transmitters in the actual room.
#define BEACON_ENTER_METRES 2.0f
#define BEACON_EXIT_METRES 2.5f
#define BEACON_ACQUIRE_MS 200U
#define BEACON_ADVANTAGE_DB 2.0f
#define BEACON_SWITCH_HOLD_MS 200U
#define BEACON_MISSING_MS 1000U
#define BEACON_LEAVE_MS 2000U
#define BEACON_MIN_SAMPLES 2U
#define BEACON_MIN_SCANS 2U
#define BEACON_NEAREST_ONLY true
#define BEACON_OBSERVATION_MS 250U
#define BEACON_REVISIT_LOCK_MS 3000U
#define BEACON_FILE_RETRY_MS 10000U
#define BEACON_FADE_OUT_MS 80U
#define BEACON_FADE_IN_MS 40U

// Optional legacy server features are off for the supplied raw-WAV test API.
#define LEGACY_DEVICE_API_ENABLED 0
#define LEGACY_WEBSOCKET_ENABLED 0
#define DEVICE_SECRET_KEY ""

// Existing sketch used setInsecure(). Keep compatibility with that test setup.
// A supplied CA PEM enables validation instead; device time must also be valid.
#ifndef SERVER_CA_PEM
#define SERVER_CA_PEM ""
#endif
