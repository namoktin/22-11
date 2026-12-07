// 2Guide: adapted from the user's working esp32s3_audio_microsd sketch.
// Target: ESP32-S3 N16R8, Arduino-ESP32 3.3.12, OPI PSRAM, 16 MB flash.
// SD CS/MOSI/SCK/MISO = 10/11/12/4; DAC BCK/LRCK/DIN/XSMT = 6/5/13/7.
// INMP441 SCK/WS/SD = 14/15/16; L/R=GND; switch GPIO17 <-> GND.
// ON: record; OFF: submit a valid utterance; 15-second safety limit.
// iPhone nRF service UUID or iBeacon UUID/Major/Minor -> local Beacon_N.wav.
// Module supply voltages must follow the actual breakout-board specification.
// Keep the original sketch untouched. See README.md for setup and limitations.

#include <Arduino.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/semphr.h"
#include "config.h"
#include "core_logic.h"
#include "beacon_logic.h"
#include "wav_source.h"
#include "hub_logic.h"
#include "esp_arduino_version.h"

static_assert(ESP_ARDUINO_VERSION == ESP_ARDUINO_VERSION_VAL(3, 3, 12), "Use Arduino-ESP32 core 3.3.12");

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "mbedtls/base64.h"

#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <Preferences.h>
#include <ESP_I2S.h>

#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>

// ============================================================================
// 1. CAU HINH PHAN CUNG & THAM SO (MACROS)
// ============================================================================

// MicroSD (SPI - tach MISO sang GPIO4 tranh trung GPIO13 cua PCM5102A)
#define SD_PIN_CS                    (10)
#define SD_PIN_MOSI                  (11)
#define SD_PIN_CLK                   (12)
#define SD_PIN_MISO                  (4)
#define SD_SPI_FREQ_FAST_HZ          (16000000UL)
#define SD_SPI_FREQ_SAFE_HZ          (4000000UL)
#define SD_MAX_PATH_LEN              (96U)
#define SD_RX_CHUNK_BYTES            (2048U)
#define SD_RX_TIMEOUT_MS             (8000UL)

// PCM5102A DAC (I2S_NUM_1 -> Tai nghe Jack 3.5mm)
#define PCM_PIN_BCK                  (6)
#define PCM_PIN_LCK                  (5)
#define PCM_PIN_DIN                  (13)
#define PCM_PIN_XSMT                 (7)      // Giong test_max97220_rieng: xuat HIGH de mo tieng neu cam lo XSMT
#define PCM_DEFAULT_RATE_HZ          (44100U)
#define PCM_TONE_MAX_AMP             (28000.0f)

// Dieu chinh Volume qua Serial Monitor (+ / -)
#define HP_VOL_DEFAULT_PCT           (80U)
#define HP_VOL_MIN_PCT               (0U)
#define HP_VOL_MAX_PCT               (100U)
#define HP_VOL_STEP_PCT              (10U)

// Streaming WAV Buffer & PCM Fade-In / Switch Fade-Out (Static SRAM @ 44100 Hz)
#define PLAYER_READ_FRAMES           (512U)
#define PLAYER_READ_BUF_BYTES        (PLAYER_READ_FRAMES * 6U)
#define PLAYER_STEREO_SAMPLES        (PLAYER_READ_FRAMES * 2U)
#define PLAYER_FADE_IN_FRAMES        (256U) // Existing mic/network playback envelope.
#define PLAYER_TRACK_FADE_IN_FRAMES  (PCM_DEFAULT_RATE_HZ * BEACON_FADE_IN_MS / 1000U)
#define PLAYER_FADE_OUT_FRAMES       (PCM_DEFAULT_RATE_HZ * BEACON_FADE_OUT_MS / 1000U)
#define MP3_MAX_PSRAM_BYTES          (4UL * 1024UL * 1024UL)
#define BLE_TASK_STACK_BYTES         (8192U)

// BLE Scan & Bo loc chong nhieu (Trimmed Mean + MAD + Kalman 1D Anti-Shadowing)
#define BLE_SCAN_INTERVAL_MS         (80U)
#define BLE_SCAN_WINDOW_MS           (72U)
#define BLE_LOOP_PAUSE_MS            (1UL)
#define BLE_MAX_TRACKED_DEVICES      (24U)
#define BLE_MAX_SCAN_SAMPLES         (48U)
#define BLE_DEVICE_STALE_MS          (8000UL)
#define BLE_DEFAULT_TX_POWER_1M      (-59.0f)
#define BLE_DEFAULT_PATH_LOSS_N      (2.2f)

#define BLE_KALMAN_R                 (1.6f)
#define BLE_KALMAN_R_SHADOW          (25.0f)
#define BLE_KALMAN_Q_SLOW            (0.55f)
#define BLE_KALMAN_Q_SHADOW_HOLD     (0.02f)
#define BLE_KALMAN_Q_FAST            (2.80f)
#define BLE_KALMAN_JUMP_THRESH       (3.5f)
#define BLE_SHADOW_DROP_THRESH       (6.5f)
#define BLE_SHADOW_CONFIRM_SCANS     (2U)
#define BLE_MAX_AWAY_SPEED_MPS       (1.8f)

#define BLE_MAX_COOLDOWN_RECORDS     (16U)
static_assert(PLAYER_TRACK_FADE_IN_FRAMES > 0 && PLAYER_FADE_OUT_FRAMES > 0,
              "Beacon fade durations must be positive");
static_assert(BEACON_ENTER_METRES > 0 && BEACON_EXIT_METRES > BEACON_ENTER_METRES &&
              BEACON_ADVANTAGE_DB > 0 && BEACON_MIN_SAMPLES >= 2 &&
              BEACON_MIN_SAMPLES <= BLE_MAX_SCAN_SAMPLES && BEACON_MIN_SCANS >= 2 &&
              BEACON_OBSERVATION_MS >= 100U && BEACON_OBSERVATION_MS < BEACON_MISSING_MS,
              "Invalid beacon proximity/evidence settings");

#define NVS_NAMESPACE                "ble_audio_cfg"
#define SERIAL_BAUD_RATE             (115200UL)
#define SERIAL_CMD_MAX_LEN           (96U)

// Wi-Fi, Server Pinggy & Micro INMP441 (I2S_NUM_0)
#define SERVER_VERIFY_URL            "https://" SERVER_HOST_STR "/api/device/verify"
#define SERVER_TELEMETRY_URL         "https://" SERVER_HOST_STR "/api/telemetry"

#define MIC_PIN_BCLK                 (14)
#define MIC_PIN_WS                   (15)
#define MIC_PIN_SD                   (16)
#define MIC_SAMPLE_RATE_HZ           (16000U)
#define MIC_RECORD_SECONDS           (15U)
#define MIC_SAMPLE_COUNT             (MIC_SAMPLE_RATE_HZ * MIC_RECORD_SECONDS)
#define MIC_MIN_SEND_SAMPLES         (MIC_SAMPLE_RATE_HZ + (MIC_SAMPLE_RATE_HZ / 2U))
#define MIC_VAD_SILENCE_MS           (1100UL)
#define MIC_VAD_NO_SPEECH_MS         (5000UL)
#define MIC_WAV_DATA_BYTES           (MIC_SAMPLE_COUNT * 2U)
#define MIC_WAV_TOTAL_BYTES          (44U + MIC_WAV_DATA_BYTES)
#define MAX_AI_AUDIO_BYTES           (4UL * 1024UL * 1024UL)
#define VOICE_MAX_PROGRESSIVE_CHUNKS (12U)

#define WS_TASK_STACK_BYTES          (8192U)
#define WS_RECONNECT_INTERVAL_MS     (5000UL)
#define WS_HEARTBEAT_INTERVAL_MS     (10000UL)
#define WIFI_RECONNECT_INTERVAL_MS   (20000UL)
#define VOICE_BOOT_BTN_PIN           (0)
// GPIO0/GPIO2 buttons are no longer used for recording. GPIO7 remains DAC XSMT.
static_assert(MIC_SWITCH_PIN != PCM_PIN_XSMT && MIC_SWITCH_PIN != PCM_PIN_BCK &&
              MIC_SWITCH_PIN != PCM_PIN_LCK && MIC_SWITCH_PIN != PCM_PIN_DIN &&
              MIC_SWITCH_PIN != MIC_PIN_BCLK && MIC_SWITCH_PIN != MIC_PIN_WS &&
              MIC_SWITCH_PIN != MIC_PIN_SD && MIC_SWITCH_PIN != SD_PIN_CS &&
              MIC_SWITCH_PIN != SD_PIN_MOSI && MIC_SWITCH_PIN != SD_PIN_CLK &&
              MIC_SWITCH_PIN != SD_PIN_MISO, "Mic switch conflicts with an audio/SD pin");

// ============================================================================
// 2. KIEU DU LIEU HE THONG
// ============================================================================

typedef enum {
  AUDIO_STATE_IDLE = 0,
  AUDIO_STATE_PLAYING_WAV,
  AUDIO_STATE_PLAYING_MP3
} audio_state_t;

typedef struct {
  uint16_t audioFormat;
  uint16_t numChannels;
  uint32_t sampleRate;
  uint16_t bitsPerSample;
  uint32_t dataOffset;
  uint32_t dataSize;
} wav_info_t;

typedef struct {
  bool     active;
  char     mac[18];
  char     name[36];
  bool     isMocBeacon;
  int32_t  beaconNumber;
  int8_t   scanSamples[BLE_MAX_SCAN_SAMPLES];
  uint8_t  scanSampleCount;
  uint8_t  lastSampleCount;
  bool     seenThisScan;
  float    txPower1m;
  bool     kalmanInit;
  float    kalmanRssi;
  float    kalmanP;
  float    lastRawRssi;
  float    lastDistanceM;
  uint8_t  dropStreak;
  bool     shadowSuspected;
  uint32_t lastSeenMs;
  uint32_t prevUpdateMs;
} ble_tracker_t;

// ============================================================================
// 3. BIEN TRANG THAI NOI BO (STATIC)
// ============================================================================

static I2SClass    g_speakerI2s(I2S_NUM_1);
static Preferences g_prefs;

static bool          g_sdMounted          = false;
static bool          g_speakerReady       = false;
static uint32_t      g_speakerRateHz      = 0U;
static int32_t       g_pcmBckPin          = PCM_PIN_BCK;
static int32_t       g_pcmLckPin          = PCM_PIN_LCK;
static int32_t       g_pcmDinPin          = PCM_PIN_DIN;
static uint8_t       g_volumePct          = HP_VOL_DEFAULT_PCT;
static audio_state_t g_audioState         = AUDIO_STATE_IDLE;

// Audio playback state
static File       g_playFile;
static wav_info_t g_playWavInfo           = { 0 };
static uint32_t   g_playBytesRemaining    = 0U;
static uint32_t   g_playFadeFrameIdx      = 0U;
static char       g_currentFilePath[SD_MAX_PATH_LEN] = "";
static uint8_t    g_playReadBuf[PLAYER_READ_BUF_BYTES];
static int16_t    g_playStereoBuf[PLAYER_STEREO_SAMPLES];
static uint32_t   g_playBufPos            = 0U;
static uint32_t   g_playBufLen            = 0U;
static int32_t    g_rsPrevL               = 0;
static int32_t    g_rsPrevR               = 0;
static int32_t    g_rsNextL               = 0;
static int32_t    g_rsNextR               = 0;
static bool       g_rsHasNext             = false;
static uint32_t   g_rsPhaseQ16            = 0U;
static uint32_t   g_rsStepQ16             = 65536U;
static int32_t    g_playingBeaconNum      = -1;
static int16_t    g_lastOutL              = 0;
static int16_t    g_lastOutR              = 0;

// Active BLE beacon tracking & smooth cross-track switch state (fade-out -> 0 -> next file)
static bool     g_switchFadeActive                   = false;
static uint32_t g_switchFadeFrameIdx                 = 0U;
static float    g_switchFadeStartGain                = 1.0f;
static char     g_pendingSwitchPath[SD_MAX_PATH_LEN] = "";
static int32_t  g_pendingSwitchBeaconNum             = -1;

// The next file is validated and read before the current file fades out.
struct PreparedAudio {
  File file;
  wav_info_t info = {};
  uint8_t pcm[PLAYER_READ_BUF_BYTES];
  uint32_t pcmBytes = 0;
  uint8_t* mp3 = nullptr;
  size_t mp3Bytes = 0;
  char path[SD_MAX_PATH_LEN] = "";
  int32_t beacon = -1;
  bool ready = false;
  bool automatic = false;
  uint32_t observedMs = 0;
};
static PreparedAudio g_preparedAudio;
static twoguide::BeaconHandover g_handover({
  BEACON_ENTER_METRES, BEACON_EXIT_METRES, BEACON_ADVANTAGE_DB,
  BEACON_ACQUIRE_MS, BEACON_SWITCH_HOLD_MS, BEACON_MISSING_MS,
  BEACON_LEAVE_MS, BEACON_MIN_SAMPLES, BEACON_MIN_SCANS, BEACON_NEAREST_ONLY
});
static twoguide::NarrationRound g_narrationRound;
static bool g_narrationReplayPending = false;
static uint8_t g_narrationRearmMask = 0x0F;
static volatile bool g_hubHeartbeatRearmPending = false;
static volatile uint8_t g_hubHeartbeatRearmMask = 0x0F;

// BLE state (Core 0 scanner + Core 1 snapshot)
static ble_tracker_t        g_bleTrackers[BLE_MAX_TRACKED_DEVICES];
static ble_tracker_t        g_bleSnapTrackers[BLE_MAX_TRACKED_DEVICES];
// Publish a completed scan, so Core 1 cannot mix next scan's packet flags with
// the previous scan's sample count and filter output.
static ble_tracker_t        g_blePublishedTrackers[BLE_MAX_TRACKED_DEVICES];
static int32_t              g_blePublishedOrder[BLE_MAX_TRACKED_DEVICES];
static size_t               g_blePublishedCount = 0;
static uint32_t             g_blePublishedMs = 0;
static uint32_t             g_bleSnapshotMs = 0;
static uint32_t             g_blePublishedGeneration = 0;
static uint32_t             g_bleSnapshotGeneration = 0;
static uint32_t             g_bleEvidenceGeneration = 1;
typedef struct {
  bool     used;
  int32_t  beaconNum;
  char     path[SD_MAX_PATH_LEN];
  uint32_t untilMs;
} ble_cooldown_entry_t;
static ble_cooldown_entry_t g_bleCooldownHistory[BLE_MAX_COOLDOWN_RECORDS];
static int32_t       g_sortedBleOrder[BLE_MAX_TRACKED_DEVICES];
static int32_t       g_sortedSnapOrder[BLE_MAX_TRACKED_DEVICES];
static size_t        g_sortedBleCount     = 0U;
static size_t        g_sortedSnapCount    = 0U;
static portMUX_TYPE  g_bleMux             = portMUX_INITIALIZER_UNLOCKED;
static volatile bool g_bleScanRunning     = false;
static volatile bool g_bleNewScanReady    = false;
static volatile bool g_bleAutoScan        = true;
static TaskHandle_t  g_bleTaskHandle      = nullptr;
static uint32_t      g_bleScanCounter     = 0U;
static uint32_t      g_lastBleScanEndMs   = 0U;
static float         g_blePathLossN       = BLE_DEFAULT_PATH_LOSS_N;

using BeaconCalibration = twoguide::BeaconCalibration;
static BeaconCalibration g_beaconCalibrations[16] = {};

// Serial CLI buffer
static char   g_serialCmdBuf[SERIAL_CMD_MAX_LEN];
static size_t g_serialCmdLen              = 0U;

// Mic INMP441 (I2S_NUM_0) + Wi-Fi + Pinggy HTTPS/WSS State
static I2SClass         g_micI2s(I2S_NUM_0);
static WiFiClientSecure g_wsClient;
static TaskHandle_t     g_wsTaskHandle        = nullptr;
static bool             g_micReady            = false;
static int              g_micBclkPin          = MIC_PIN_BCLK;
static int              g_micWsPin            = MIC_PIN_WS;
static int              g_micSdPin            = MIC_PIN_SD;
static int              g_activeMicSlot       = -1;
static volatile bool    g_wsConnected         = false;
static volatile bool    g_wsRegistered        = false;
static volatile bool    g_wsTaskInNetCall     = false;
static volatile bool    g_isUploadingAudio    = false;
static volatile bool    g_wsTriggerRecord     = false;
static twoguide::MicSwitch g_micSwitch;
static int32_t          g_currentArtifactNum = VOICE_DEFAULT_ARTIFACT;
static char             g_ibeaconUuidText[37] = IPHONE_IBEACON_UUID;
static uint8_t          g_ibeaconUuid[16] = {};
static uint8_t          g_nrfServiceBase[16] = {};
static bool             g_nrfServiceReady = false;
static String          g_speechEndEpochText;

static volatile bool    g_inAiPlayback        = false;
static volatile bool    g_aiStopRequested     = false;
static volatile bool    g_aiUserAborted       = false;
static portMUX_TYPE     g_chunkMux            = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE     g_wavStreamRxMux      = portMUX_INITIALIZER_UNLOCKED;
static int32_t          g_micDmaStereoBuf[512];
static int32_t          g_micMonoScratch[256];
static volatile uint32_t g_voicePostRecStartMs = 0U;

typedef struct {
  char   urls[VOICE_MAX_PROGRESSIVE_CHUNKS][256];
  size_t count;
} voice_url_list_t;

typedef struct {
  uint8_t*        buf;
  volatile size_t bytesReady;
  volatile bool   rxDone;
  volatile bool   rxOk;
  volatile bool   abortRequested;
  volatile bool   taskDone;
  WiFiClient*     client;
  int             contentLength;
  bool            chunked;
} wav_stream_rx_ctx_t;



static uint8_t          g_wsPayload[4097];
static twoguide::WifiRetry g_wifiRetry;
static bool g_wifiConfigured = false;
static bool g_wifiWasOnline = false;
enum class HubVoicePhase : uint8_t { None, Recording, Sending };
static volatile HubVoicePhase g_hubVoicePhase = HubVoicePhase::None;
struct HubSnapshot {
  char code[8] = "";
  char state[16] = "idle";
  char error[96] = "";
  bool sdReady = false;
  twoguide::SdContentVersion content[4];
  uint8_t contentCount = 0;
  uint8_t narrationStartedMask = 0;
};
static HubSnapshot g_hubSnapshot;
static twoguide::SdContentVersion g_sdVersions[4];
static uint8_t g_sdVersionCount = 0;
static char g_hubError[96] = "";
static uint32_t g_hubRevision = 0;
static volatile int g_hubLastHttp = 0;
static portMUX_TYPE g_hubMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t g_hubNetworkMutex = nullptr;
static TaskHandle_t g_hubTaskHandle = nullptr;
static uint32_t         g_lastAutoVoiceChkMs  = 0U;

// ============================================================================
// 4. TIEN ICH CHUOI & TOAN HOC
// ============================================================================

static twoguide::SwitchEvent mic_switch_poll(void) {
  return g_micSwitch.poll(digitalRead(MIC_SWITCH_PIN) == LOW, millis(), MIC_SWITCH_DEBOUNCE_MS);
}

static bool mic_switch_enabled(void) {
  return g_micSwitch.enabled() && digitalRead(MIC_SWITCH_PIN) == LOW;
}

static void configure_tls(WiFiClientSecure& client) {
  if (strlen(SERVER_CA_PEM) > 0U) client.setCACert(SERVER_CA_PEM);
  else client.setInsecure(); // Same test-server mode as the working baseline.
}

static void hub_publish_status(void) {
  HubSnapshot next = {};
  memset(&next, 0, sizeof(next));
  int32_t artifact = g_playingBeaconNum > 0 ? g_playingBeaconNum : g_handover.anchor();
  if (g_hubVoicePhase != HubVoicePhase::None) artifact = g_currentArtifactNum;
  if (artifact > 0) snprintf(next.code, sizeof(next.code), "%03ld", (long)artifact);
  const char* state = g_hubVoicePhase == HubVoicePhase::Recording ? "recording" :
    g_hubVoicePhase == HubVoicePhase::Sending ? (g_inAiPlayback ? "ai_reply" : "asking_ai") :
    g_audioState != AUDIO_STATE_IDLE ? "playing" : g_playFile ? "paused" : "idle";
  snprintf(next.state, sizeof(next.state), "%s", state);
  snprintf(next.error, sizeof(next.error), "%s", g_hubError);
  next.sdReady = g_sdMounted;
  next.narrationStartedMask = g_narrationRound.startedMask();
  next.contentCount = g_sdVersionCount;
  memcpy(next.content, g_sdVersions, sizeof(next.content));
  taskENTER_CRITICAL(&g_hubMux);
  if (memcmp(&next, &g_hubSnapshot, sizeof(next)) != 0) { g_hubSnapshot = next; ++g_hubRevision; }
  taskEXIT_CRITICAL(&g_hubMux);
}

static inline float clampf(float v, float lo, float hi) {
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static void ble_restart_evidence(void) {
  const uint32_t now = millis();
  g_handover.resume(now);
  taskENTER_CRITICAL(&g_bleMux);
  ++g_bleEvidenceGeneration;
  g_bleNewScanReady = false;
  taskEXIT_CRITICAL(&g_bleMux);
}

static bool str_eq_ci(const char* a, const char* b) {
  if (a == nullptr || b == nullptr) return false;
  while (*a != '\0' && *b != '\0') {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
    if (ca != cb) return false;
  }
  return (*a == '\0' && *b == '\0');
}

static bool str_ends_with_ci(const char* str, const char* suffix) {
  if (str == nullptr || suffix == nullptr) return false;
  size_t l1 = strlen(str);
  size_t l2 = strlen(suffix);
  return (l2 <= l1) && str_eq_ci(str + (l1 - l2), suffix);
}

static void copy_clean_name(char* dst, size_t dstLen, const char* src) {
  if (dst == nullptr || dstLen == 0U) return;
  if (src == nullptr) {
    dst[0] = '\0';
    return;
  }
  while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
  size_t i = 0U;
  while (*src != '\0' && (i + 1U) < dstLen) {
    char c = *src++;
    if ((uint8_t)c < 0x20U) c = ' ';
    dst[i++] = c;
  }
  while (i > 0U && (dst[i - 1U] == ' ' || dst[i - 1U] == '\t')) i--;
  dst[i] = '\0';
}

static bool normalize_sd_path(const char* rawPath, char* outPath, size_t outLen) {
  if (rawPath == nullptr || outPath == nullptr || outLen < 4U) return false;
  while (*rawPath == ' ' || *rawPath == '\t') rawPath++;
  if (*rawPath == '\0') return false;

  if (rawPath[0] == '/') snprintf(outPath, outLen, "%s", rawPath);
  else                   snprintf(outPath, outLen, "/%s", rawPath);
  return (strstr(outPath, "..") == nullptr);
}

// ============================================================================
// 5. DRIVER THE NHO MICRO SD (SPI: CS=10, MOSI=11, CLK=12, MISO=4)
// ============================================================================

static void sd_read_content_versions(void) {
  g_sdVersionCount = 0;
  memset(g_sdVersions, 0, sizeof(g_sdVersions));
  File manifest = SD.open("/content_versions.txt", FILE_READ);
  if (!manifest || manifest.isDirectory() || manifest.size() > 4096) {
    if (manifest) manifest.close();
    Serial.println("[CONTENT] No valid SD manifest; narration remains available, versions unknown.");
    return;
  }
  while (manifest.available() && g_sdVersionCount < 4) {
    char line[64] = {};
    const size_t length = manifest.readBytesUntil('\n', line, sizeof(line) - 1);
    twoguide::SdContentVersion entry;
    if (!twoguide::parseSdVersion(line, length, entry)) continue;
    const int number = atoi(entry.code);
    if (number < 1 || number > 4) continue;
    bool duplicate = false;
    for (uint8_t i = 0; i < g_sdVersionCount; ++i) if (strcmp(entry.code, g_sdVersions[i].code) == 0) duplicate = true;
    if (duplicate) { g_sdVersionCount = 0; Serial.println("[CONTENT] Duplicate codes in SD manifest; versions unknown."); break; }
    char path[32]; snprintf(path, sizeof(path), "/Beacon_%d.wav", number);
    File audio = SD.open(path, FILE_READ);
    entry.fileSize = audio && !audio.isDirectory() ? (uint32_t)audio.size() : 0;
    if (audio) audio.close();
    g_sdVersions[g_sdVersionCount++] = entry;
  }
  manifest.close();
  Serial.printf("[CONTENT] %u declared SD versions loaded (metadata, not full-file hash verification).\n", g_sdVersionCount);
}

static bool sd_init(void) {
  if (g_playFile || g_preparedAudio.ready) player_stop();
  g_sdVersionCount = 0;
  if (g_sdMounted) {
    SD.end();
    g_sdMounted = false;
  }

  pinMode(SD_PIN_CS, OUTPUT);
  digitalWrite(SD_PIN_CS, HIGH);
  pinMode(SD_PIN_MISO, INPUT_PULLUP);
  delay(10);

  SPI.end();
  SPI.begin(SD_PIN_CLK, SD_PIN_MISO, SD_PIN_MOSI, SD_PIN_CS);

  if (SD.begin(SD_PIN_CS, SPI, SD_SPI_FREQ_FAST_HZ) && SD.cardType() != CARD_NONE) {
    g_sdMounted = true;
  } else {
    SD.end();
    delay(15);
    if (SD.begin(SD_PIN_CS, SPI, SD_SPI_FREQ_SAFE_HZ) && SD.cardType() != CARD_NONE) {
      g_sdMounted = true;
    }
  }

  if (!g_sdMounted) {
    snprintf(g_hubError, sizeof(g_hubError), "SD_NOT_READY");
    Serial.println("[SD] LOI: Khong nhan the MicroSD (CS=10, MOSI=11, CLK=12, MISO=4, 3V3, FAT32)!");
    return false;
  }

  Serial.print("[SD] OK | Dung luong: ");
  Serial.print((unsigned long)(SD.totalBytes() / (1024ULL * 1024ULL)));
  Serial.println(" MB");
  g_hubError[0] = '\0';
  sd_read_content_versions();
  hub_publish_status();
  return true;
}

static void sd_list_files(void) {
  if (!g_sdMounted) {
    Serial.println("[SD] Chua san sang (go 'SD' de mount lai).");
    return;
  }
  File root = SD.open("/");
  if (!root) return;

  Serial.println("\n--- FILE TREN THE MICRO SD ---");
  File entry = root.openNextFile();
  uint32_t count = 0U;
  while (entry) {
    Serial.print(entry.isDirectory() ? "  [DIR]  " : "  [FILE] ");
    Serial.print(entry.name());
    if (!entry.isDirectory()) {
      Serial.print(" (");
      Serial.print((unsigned long)entry.size());
      Serial.print(" B)");
    }
    Serial.println();
    count++;
    entry.close();
    entry = root.openNextFile();
  }
  root.close();
  Serial.print("Tong: ");
  Serial.print(count);
  Serial.println(" muc.\n");
}

// ============================================================================
// 6. DRIVER PCM5102A DAC (I2S1 -> JACK 3.5MM) & DIEU CHINH VOLUME (+ / -)
// ============================================================================

/**
 * @brief Duong cong am luong theo cam giac tai nghe (0% -> 0.0, 60% -> 0.36, 100% -> 1.0)
 */
static float spk_get_volume_scale(void) {
  float norm = (float)g_volumePct / 100.0f;
  return norm * norm;
}

static void spk_set_volume_pct(uint8_t pct, bool saveNvs) {
  if (pct > HP_VOL_MAX_PCT) pct = HP_VOL_MAX_PCT;
  g_volumePct = pct;

  if (saveNvs) {
    g_prefs.begin(NVS_NAMESPACE, false);
    g_prefs.putUChar("vol", g_volumePct);
    g_prefs.end();
  }

  Serial.print("[VOLUME] ");
  Serial.print(g_volumePct);
  Serial.print("% (scale=");
  Serial.print(spk_get_volume_scale(), 2);
  Serial.println(")");
}

static void spk_adjust_volume(int8_t deltaPct) {
  int32_t nextVol = (int32_t)g_volumePct + (int32_t)deltaPct;
  if (nextVol < (int32_t)HP_VOL_MIN_PCT) nextVol = (int32_t)HP_VOL_MIN_PCT;
  if (nextVol > (int32_t)HP_VOL_MAX_PCT) nextVol = (int32_t)HP_VOL_MAX_PCT;
  spk_set_volume_pct((uint8_t)nextVol, true);
}

static void spk_flush_silence(void) {
  if (!g_speakerReady) return;
  static int16_t s_zero[256];
  memset(s_zero, 0, sizeof(s_zero));
  for (uint8_t i = 0U; i < 4U; i++) {
    g_speakerI2s.write((const uint8_t*)s_zero, sizeof(s_zero));
  }
}

static bool spk_set_sample_rate(uint32_t rateHz) {
  if (!g_speakerReady || rateHz < 8000U || rateHz > 96000U) return false;
  if (g_speakerRateHz == rateHz) return true;

  if (!g_speakerI2s.configureTX(rateHz, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    g_speakerI2s.end();
    delay(15);
    g_speakerI2s.setPins((int)g_pcmBckPin, (int)g_pcmLckPin, (int)g_pcmDinPin, -1);
    if (!g_speakerI2s.begin(I2S_MODE_STD, rateHz, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
      g_speakerReady  = false;
      g_speakerRateHz = 0U;
      return false;
    }
  }
  g_speakerRateHz = rateHz;
  return true;
}

static bool spk_init(void) {
  g_prefs.begin(NVS_NAMESPACE, true);
  uint8_t savedVol = g_prefs.getUChar("vol", HP_VOL_DEFAULT_PCT);
  g_prefs.end();
  g_volumePct = (savedVol > 0U && savedVol <= HP_VOL_MAX_PCT) ? savedVol : HP_VOL_DEFAULT_PCT;

  // Bat chan XSMT len 3.3V (GPIO7) phong truong hop board PCM5102A dang cam chan XSMT vao day
  pinMode(PCM_PIN_XSMT, OUTPUT);
  digitalWrite(PCM_PIN_XSMT, HIGH);

  if (g_speakerReady) {
    g_speakerI2s.end();
    delay(20);
    g_speakerReady = false;
  }
  g_speakerI2s.setPins((int)g_pcmBckPin, (int)g_pcmLckPin, (int)g_pcmDinPin, -1);

  if (!g_speakerI2s.begin(I2S_MODE_STD, PCM_DEFAULT_RATE_HZ, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    g_speakerReady = false;
    Serial.println("[PCM5102A] LOI khoi tao I2S1!");
    return false;
  }

  g_speakerReady  = true;
  g_speakerRateHz = PCM_DEFAULT_RATE_HZ;
  spk_flush_silence();
  Serial.print("[PCM5102A] OK | BCK=");
  Serial.print((long)g_pcmBckPin);
  Serial.print(" LCK=");
  Serial.print((long)g_pcmLckPin);
  Serial.print(" DIN=");
  Serial.print((long)g_pcmDinPin);
  Serial.print(" (XSMT=GPIO7 HIGH) -> Jack 3.5mm | Volume=");
  Serial.print(g_volumePct);
  Serial.println("%");
  return true;
}

static bool spk_reconfigure_pins(int32_t bck, int32_t lck, int32_t din) {
  g_pcmBckPin = bck;
  g_pcmLckPin = lck;
  g_pcmDinPin = din;
  return spk_init();
}

static void spk_play_tone(float freqHz, uint32_t durationMs) {
  if (!g_speakerReady || !spk_set_sample_rate(PCM_DEFAULT_RATE_HZ)) return;
  const uint32_t totalFrames = (PCM_DEFAULT_RATE_HZ * durationMs) / 1000U;
  uint32_t fadeFrames = (PCM_DEFAULT_RATE_HZ * 12U) / 1000U;
  if (fadeFrames * 2U > totalFrames) fadeFrames = totalFrames / 4U;

  const float maxAmp = PCM_TONE_MAX_AMP * spk_get_volume_scale();
  const float step   = (2.0f * (float)M_PI * freqHz) / (float)PCM_DEFAULT_RATE_HZ;
  float phase = 0.0f;
  uint32_t done = 0U;

  while (done < totalFrames) {
    uint32_t chunk = totalFrames - done;
    if (chunk > PLAYER_READ_FRAMES) chunk = PLAYER_READ_FRAMES;
    for (uint32_t i = 0U; i < chunk; i++) {
      uint32_t idx = done + i;
      float env = 1.0f;
      if (fadeFrames > 0U) {
        if (idx < fadeFrames) env = (float)idx / (float)fadeFrames;
        else if (idx > (totalFrames - fadeFrames)) env = (float)(totalFrames - idx) / (float)fadeFrames;
      }
      int16_t s = (int16_t)(sinf(phase) * maxAmp * env);
      phase += step;
      if (phase >= 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      g_playStereoBuf[i * 2U]      = s;
      g_playStereoBuf[i * 2U + 1U] = s;
    }
    g_speakerI2s.write((const uint8_t*)g_playStereoBuf, chunk * 2U * sizeof(int16_t));
    done += chunk;
  }
}

static void spk_play_startup_chime(void) {
  spk_play_tone(523.25f, 150U);
  delay(35);
  spk_play_tone(659.25f, 150U);
  delay(35);
  spk_play_tone(783.99f, 220U);
  spk_flush_silence();
}

static void spk_run_test(void) {
  if (!g_speakerReady) {
    Serial.println("[TEST] PCM5102A chua khoi tao duoc!");
    return;
  }
  Serial.println("[TEST] Phat giai dieu kiem tra PCM5102A ra Jack 3.5mm...");
  Serial.println("       Kiem tra SCK->GND, nguon theo module, XSMT->3V3/ GPIO7. PIN2 da tat de tranh trung mic.");
  static const float kNotes[4] = { 523.25f, 659.25f, 783.99f, 1046.50f };
  for (uint8_t i = 0U; i < 4U; i++) {
    spk_play_tone(kNotes[i], 220U);
    delay(35);
  }
  spk_flush_silence();
  Serial.println("[TEST] Hoan tat phat am test!");
}

// ============================================================================
// 7. PHAT NHAC TU THE SD (WAV STREAMING + VOLUME LIVE & MP3 FALLBACK)
// ============================================================================


static bool wav_parse_header_buffer_ex(const uint8_t* buf, size_t len, wav_info_t* info, bool clampToLen) {
  if (buf == nullptr || info == nullptr || len < 44U) return false;
  memset(info, 0, sizeof(wav_info_t));
  if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) return false;

  size_t pos = 12U;
  bool hasFmt = false, hasData = false;
  while (pos + 8U <= len) {
    uint32_t csize = 0U;
    memcpy(&csize, buf + pos + 4U, 4);
    if (memcmp(buf + pos, "fmt ", 4) == 0 && csize >= 16U && (pos + 8U + 16U) <= len) {
      const uint8_t* fmt = buf + pos + 8U;
      memcpy(&info->audioFormat,   fmt + 0,  2);
      memcpy(&info->numChannels,   fmt + 2,  2);
      memcpy(&info->sampleRate,    fmt + 4,  4);
      memcpy(&info->bitsPerSample, fmt + 14, 2);
      hasFmt = true;
    } else if (memcmp(buf + pos, "data", 4) == 0) {
      info->dataOffset = (uint32_t)(pos + 8U);
      uint32_t avail   = (info->dataOffset < len) ? (uint32_t)(len - info->dataOffset) : 0U;
      info->dataSize   = (!clampToLen || csize <= avail) ? csize : avail;
      hasData          = true;
      if (hasFmt) break;
    }
    uint32_t pad = csize + (csize & 1U);
    if (pos + 8U + pad <= pos) break;
    pos += 8U + pad;
  }

  return hasFmt && hasData && (info->audioFormat == 1U) &&
         (info->numChannels >= 1U && info->numChannels <= 2U) &&
         (info->bitsPerSample == 8U || info->bitsPerSample == 16U || info->bitsPerSample == 24U) &&
         (info->sampleRate >= 8000U && info->sampleRate <= 96000U);
}

static bool wav_parse_header_buffer(const uint8_t* buf, size_t len, wav_info_t* info) {
  return wav_parse_header_buffer_ex(buf, len, info, true);
}

static inline void decode_pcm_sample_frame(
  const uint8_t* p,
  uint16_t bitsPerSample,
  uint16_t numChannels,
  int32_t* outL,
  int32_t* outR
) {
  int32_t sL = 0, sR = 0;
  if (bitsPerSample == 16U) {
    int16_t rL = 0;
    memcpy(&rL, p, 2);
    sL = rL;
    if (numChannels == 2U) {
      int16_t rR = 0;
      memcpy(&rR, p + 2, 2);
      sR = rR;
    } else {
      sR = sL;
    }
  } else if (bitsPerSample == 8U) {
    sL = ((int32_t)p[0] - 128) << 8;
    sR = (numChannels == 2U) ? (((int32_t)p[1] - 128) << 8) : sL;
  } else {
    int32_t r24L = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
    if (r24L & 0x800000L) r24L |= (int32_t)0xFF000000UL;
    sL = r24L >> 8;
    if (numChannels == 2U) {
      int32_t r24R = (int32_t)((uint32_t)p[3] | ((uint32_t)p[4] << 8) | ((uint32_t)p[5] << 16));
      if (r24R & 0x800000L) r24R |= (int32_t)0xFF000000UL;
      sR = r24R >> 8;
    } else {
      sR = sL;
    }
  }
  *outL = sL;
  *outR = sR;
}

static int32_t player_extract_beacon_num(const char* path) {
  if (path == nullptr) return -1;
  const char* base = path;
  for (const char* p = path; *p != '\0'; p++) {
    if (*p == '/' || *p == '\\') base = p + 1;
  }
  char upper[48];
  size_t len = 0U;
  for (size_t i = 0U; base[i] != '\0' && (i + 1U) < sizeof(upper); i++) {
    char c = base[i];
    if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
    upper[len++] = c;
  }
  upper[len] = '\0';
  if (strncmp(upper, "BEACON", 6) != 0) return -1;
  const char* p = upper + 6;
  while (*p == '_' || *p == ' ' || *p == '-' || *p == '#') p++;
  if (*p < '0' || *p > '9') return -1;
  int32_t num = 0;
  while (*p >= '0' && *p <= '9') {
    num = num * 10 + (int32_t)(*p - '0');
    if (num > 9999) return -1;
    p++;
  }
  return (num > 0) ? num : -1;
}

static void ble_cooldown_store_locked(int32_t beaconNum, const char* filePath, uint32_t untilMs) {
  if (beaconNum <= 0 && (filePath == nullptr || filePath[0] == '\0')) return;

  int32_t matchIdx = -1, freeIdx = -1, oldestIdx = 0;
  uint32_t oldestUntil = g_bleCooldownHistory[0].untilMs;

  for (size_t i = 0U; i < BLE_MAX_COOLDOWN_RECORDS; i++) {
    ble_cooldown_entry_t& e = g_bleCooldownHistory[i];
    if (!e.used) {
      if (freeIdx == -1) freeIdx = (int32_t)i;
      continue;
    }
    if ((beaconNum > 0 && e.beaconNum == beaconNum) ||
        (filePath != nullptr && filePath[0] != '\0' && str_eq_ci(e.path, filePath))) {
      matchIdx = (int32_t)i;
      break;
    }
    if ((int32_t)(e.untilMs - oldestUntil) < 0) {
      oldestUntil = e.untilMs;
      oldestIdx   = (int32_t)i;
    }
  }

  int32_t slot = (matchIdx != -1) ? matchIdx : ((freeIdx != -1) ? freeIdx : oldestIdx);
  ble_cooldown_entry_t& dst = g_bleCooldownHistory[slot];
  memset(&dst, 0, sizeof(dst));
  dst.used    = true;
  dst.untilMs = untilMs;
  if (beaconNum > 0) dst.beaconNum = beaconNum;
  if (filePath != nullptr && filePath[0] != '\0') {
    snprintf(dst.path, sizeof(dst.path), "%s", filePath);
  }
}

static uint32_t ble_cooldown_lookup_locked(int32_t beaconNum, const char* filePath, uint32_t nowMs) {
  uint32_t bestUntil = 0U;
  for (size_t i = 0U; i < BLE_MAX_COOLDOWN_RECORDS; i++) {
    ble_cooldown_entry_t& e = g_bleCooldownHistory[i];
    if (!e.used) continue;
    if (!twoguide::deadlinePending(e.untilMs, nowMs)) {
      e.used = false;
      continue;
    }
    bool match = (beaconNum > 0 && e.beaconNum == beaconNum) ||
                 (filePath != nullptr && filePath[0] != '\0' && e.path[0] != '\0' && str_eq_ci(e.path, filePath));
    if (match && (bestUntil == 0U || (int32_t)(e.untilMs - bestUntil) > 0)) {
      bestUntil = e.untilMs;
    }
  }
  return bestUntil;
}

static void player_mark_beacon_cooldown(int32_t prevBeaconNum, const char* prevFilePath) {
  uint32_t untilMs = twoguide::deadlineAfter(millis(), BEACON_REVISIT_LOCK_MS);
  bool hasPath = (prevFilePath != nullptr && prevFilePath[0] != '\0');
  if (prevBeaconNum > 0 || hasPath) {
    taskENTER_CRITICAL(&g_bleMux);
    ble_cooldown_store_locked(prevBeaconNum, prevFilePath, untilMs);
    taskEXIT_CRITICAL(&g_bleMux);
  }
}

static void player_discard_prepared(void) {
  if (g_preparedAudio.file) g_preparedAudio.file.close();
  if (g_preparedAudio.mp3) free(g_preparedAudio.mp3);
  g_preparedAudio.mp3 = nullptr;
  g_preparedAudio.mp3Bytes = 0;
  g_preparedAudio.ready = false;
}

static void player_stop(void) {
  const bool transitioning = g_switchFadeActive;
  player_discard_prepared();
  if (g_playFile) g_playFile.close();
  int32_t prevBeaconNum = g_playingBeaconNum;
  char prevFilePath[SD_MAX_PATH_LEN];
  snprintf(prevFilePath, sizeof(prevFilePath), "%s", g_currentFilePath);

  g_playBytesRemaining      = 0U;
  g_playBufPos              = 0U;
  g_playBufLen              = 0U;
  g_rsHasNext               = false;
  g_playingBeaconNum        = -1;
  g_switchFadeActive        = false;
  g_switchFadeFrameIdx      = 0U;
  g_pendingSwitchPath[0]    = '\0';
  g_pendingSwitchBeaconNum  = -1;
  if (g_audioState != AUDIO_STATE_IDLE) {
    if (g_speakerReady && (g_lastOutL != 0 || g_lastOutR != 0)) {
      const uint32_t rampFrames = 128U;
      for (uint32_t i = 0U; i < rampFrames; i++) {
        float t = 1.0f - ((float)(i + 1U) / (float)rampFrames);
        g_playStereoBuf[i * 2U]      = (int16_t)((float)g_lastOutL * t);
        g_playStereoBuf[i * 2U + 1U] = (int16_t)((float)g_lastOutR * t);
      }
      g_speakerI2s.write((const uint8_t*)g_playStereoBuf, rampFrames * 2U * sizeof(int16_t));
    }
    g_lastOutL = 0;
    g_lastOutR = 0;
    if (!transitioning) spk_flush_silence();
    g_audioState = AUDIO_STATE_IDLE;
    g_currentFilePath[0] = '\0';
    player_mark_beacon_cooldown(prevBeaconNum, prevFilePath);
    Serial.println("[PLAYER] Da dung phat nhac.");
  }
}

static bool player_read_wav_frame(int32_t* outL, int32_t* outR) {
  const uint16_t bps = g_playWavInfo.bitsPerSample / 8U;
  const uint16_t bpf = bps * g_playWavInfo.numChannels;
  if (bpf == 0U || bpf > 6U) return false;

  if ((g_playBufLen - g_playBufPos) < bpf) {
    uint32_t rem = g_playBufLen - g_playBufPos;
    if (rem > 0U && g_playBufPos > 0U) {
      memmove(g_playReadBuf, g_playReadBuf + g_playBufPos, rem);
    }
    g_playBufLen = rem;
    g_playBufPos = 0U;

    uint32_t space = (uint32_t)(((sizeof(g_playReadBuf) - rem) / bpf) * bpf);
    uint32_t toRead = space;
    if (toRead > g_playBytesRemaining) {
      toRead = (g_playBytesRemaining / bpf) * bpf;
    }
    if (toRead > 0U && g_playFile) {
      size_t got = g_playFile.read(g_playReadBuf + g_playBufLen, toRead);
      if (got == 0 && g_playBytesRemaining >= bpf) {
        snprintf(g_hubError, sizeof(g_hubError), "SD_READ_FAILED");
        g_sdMounted = false;
        g_sdVersionCount = 0;
      }
      g_playBytesRemaining -= (got <= g_playBytesRemaining) ? (uint32_t)got : g_playBytesRemaining;
      g_playBufLen += (uint32_t)got;
    }
  }

  if ((g_playBufLen - g_playBufPos) < bpf) return false;

  decode_pcm_sample_frame(g_playReadBuf + g_playBufPos,
                          g_playWavInfo.bitsPerSample,
                          g_playWavInfo.numChannels,
                          outL, outR);
  g_playBufPos += bpf;
  return true;
}

static bool player_is_wav_signature(const char* path) {
  File f = SD.open(path, FILE_READ);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    return false;
  }
  uint8_t sig[12] = { 0 };
  size_t n = f.read(sig, sizeof(sig));
  f.close();
  return (n == sizeof(sig) && memcmp(sig, "RIFF", 4) == 0 && memcmp(sig + 8, "WAVE", 4) == 0);
}

static bool player_prepare_file(const char* rawPath, int32_t beaconNum) {
  player_discard_prepared();
  g_preparedAudio.automatic = false;
  if (!g_sdMounted || !g_speakerReady ||
      !normalize_sd_path(rawPath, g_preparedAudio.path, sizeof(g_preparedAudio.path))) return false;
  g_preparedAudio.beacon = beaconNum > 0 ? beaconNum : player_extract_beacon_num(g_preparedAudio.path);
  File& next = g_preparedAudio.file;
  next = SD.open(g_preparedAudio.path, FILE_READ);
  if (!next || next.isDirectory()) { player_discard_prepared(); return false; }

  const bool wav = str_ends_with_ci(g_preparedAudio.path, ".wav") ||
      str_ends_with_ci(g_preparedAudio.path, ".wave") ||
      (!str_ends_with_ci(g_preparedAudio.path, ".mp3") && player_is_wav_signature(g_preparedAudio.path));
  if (wav) {
    if (!twoguide::preparePcmWav(next, g_preparedAudio.info, g_preparedAudio.pcm,
                                sizeof(g_preparedAudio.pcm), g_preparedAudio.pcmBytes)) {
      player_discard_prepared(); return false;
    }
  } else {
#if defined(ARDUINO_HAS_MP3_DECODER)
    const size_t bytes = next.size();
    if (bytes == 0 || bytes > MP3_MAX_PSRAM_BYTES) { player_discard_prepared(); return false; }
    if (psramFound()) g_preparedAudio.mp3 = (uint8_t*)ps_malloc(bytes);
    else if (ESP.getMaxAllocHeap() >= bytes + 32768U) g_preparedAudio.mp3 = (uint8_t*)malloc(bytes);
    if (!g_preparedAudio.mp3 || next.read(g_preparedAudio.mp3, bytes) != bytes) {
      player_discard_prepared(); return false;
    }
    g_preparedAudio.mp3Bytes = bytes;
    next.close();
#else
    Serial.println("[PLAYER] MP3 decoder unavailable; use PCM WAV.");
    player_discard_prepared(); return false;
#endif
  }
  g_preparedAudio.ready = true;
  return true;
}

static bool player_activate_prepared(void) {
  if (!g_preparedAudio.ready) return false;
  if (g_preparedAudio.automatic && (uint32_t)(millis() - g_preparedAudio.observedMs) > BEACON_MISSING_MS) {
    player_discard_prepared(); return false;
  }
  const bool isWav = g_preparedAudio.mp3 == nullptr;
  if (isWav && (!g_preparedAudio.file || !spk_set_sample_rate(PCM_DEFAULT_RATE_HZ))) {
    player_discard_prepared(); return false;
  }
  // File shares its implementation in core 3.3.12. Drop the prepared reference
  // without calling close() on the stream transferred to the player.
  File next = g_preparedAudio.file;
  g_preparedAudio.file = File();
  uint8_t* mp3 = g_preparedAudio.mp3;
  const size_t mp3Bytes = g_preparedAudio.mp3Bytes;
  g_preparedAudio.mp3 = nullptr;
  g_preparedAudio.ready = false;
  const int32_t beacon = g_preparedAudio.beacon;
  char nextPath[SD_MAX_PATH_LEN];
  snprintf(nextPath, sizeof(nextPath), "%s", g_preparedAudio.path);
  player_stop();

  g_playingBeaconNum = beacon;
  if (beacon > 0) {
    g_currentArtifactNum = beacon;
    g_handover.commit(beacon, millis());
  }
  snprintf(g_currentFilePath, sizeof(g_currentFilePath), "%s", nextPath);
  g_hubError[0] = '\0';
  if (isWav) {
    g_playFile = next;
    g_playWavInfo = g_preparedAudio.info;
    memcpy(g_playReadBuf, g_preparedAudio.pcm, g_preparedAudio.pcmBytes);
    g_playBufPos = 0;
    g_playBufLen = g_preparedAudio.pcmBytes;
    g_playBytesRemaining = g_playWavInfo.dataSize - g_playBufLen;
    g_playFadeFrameIdx = 0;
    g_rsPhaseQ16 = 0;
    g_rsStepQ16 = (uint32_t)(((uint64_t)g_playWavInfo.sampleRate << 16) / PCM_DEFAULT_RATE_HZ);
    player_read_wav_frame(&g_rsPrevL, &g_rsPrevR); // Guaranteed by the validated first block.
    g_rsHasNext = player_read_wav_frame(&g_rsNextL, &g_rsNextR);
    if (!g_rsHasNext) { g_rsNextL = g_rsPrevL; g_rsNextR = g_rsPrevR; }
    g_audioState = AUDIO_STATE_PLAYING_WAV;
    if (g_narrationRound.markStarted(beacon))
      Serial.printf("[ROUND] Artifact %ld consumed; mask=%u. Say 'toi muon nghe lai' for a new round.\n", (long)beacon, g_narrationRound.startedMask());
    Serial.print("[PLAYER] WAV ready -> "); Serial.println(nextPath);
    return true;
  }
#if defined(ARDUINO_HAS_MP3_DECODER)
  g_audioState = AUDIO_STATE_PLAYING_MP3;
  g_narrationRound.markStarted(beacon);
  Serial.print("[PLAYER] MP3 (blocking legacy decoder) -> "); Serial.println(nextPath);
  const bool ok = g_speakerI2s.playMP3(mp3, mp3Bytes);
  free(mp3);
  g_speakerRateHz = 0;
  player_stop();
  return ok;
#else
  (void)mp3;
  (void)mp3Bytes;
  return false; // Preparation rejects MP3 when the core has no decoder.
#endif
}

static bool player_start_file(const char* rawPath) {
  if (!player_prepare_file(rawPath, -1)) {
    snprintf(g_hubError, sizeof(g_hubError), "SD_FILE_UNAVAILABLE");
    Serial.println("[PLAYER] Cannot open/read/decode next file; current audio is preserved.");
    return false;
  }
  return player_activate_prepared();
}

static void narration_begin_round(uint8_t rearmMask = 0x0F) {
  player_stop(); // Discard the paused old narration; never resume it without a fresh beacon.
  g_narrationRound.rearmMask(rearmMask);
  g_handover.reset();
  taskENTER_CRITICAL(&g_bleMux);
  memset(g_bleCooldownHistory, 0, sizeof(g_bleCooldownHistory));
  taskEXIT_CRITICAL(&g_bleMux);
  ble_restart_evidence();
  Serial.printf("[ROUND] Rearmed narration mask=0x%02X (started_mask=%u). Waiting for fresh nearest beacon.\n",
                (unsigned)rearmMask, (unsigned)g_narrationRound.startedMask());
}

static bool player_request_switch(const char* rawPath, int32_t beaconNum) {
  if (!player_prepare_file(rawPath, beaconNum)) {
    snprintf(g_hubError, sizeof(g_hubError), "SD_FILE_UNAVAILABLE");
    Serial.println("[CHUYEN MOC] Next file invalid/unreadable; keeping current audio.");
    return false;
  }
  g_preparedAudio.automatic = true;
  g_preparedAudio.observedMs = g_bleSnapshotMs;
  if ((uint32_t)(millis() - g_preparedAudio.observedMs) > BEACON_MISSING_MS) {
    player_discard_prepared();
    g_handover.resetCandidate();
    Serial.println("[CHUYEN MOC] Preparation took too long; waiting for fresh beacon evidence.");
    return true;
  }
  if (g_audioState != AUDIO_STATE_PLAYING_WAV) return player_activate_prepared();
  snprintf(g_pendingSwitchPath, sizeof(g_pendingSwitchPath), "%s", g_preparedAudio.path);
  g_pendingSwitchBeaconNum = beaconNum;
  g_switchFadeStartGain = g_playFadeFrameIdx < PLAYER_TRACK_FADE_IN_FRAMES
      ? (float)g_playFadeFrameIdx / PLAYER_TRACK_FADE_IN_FRAMES : 1.0f;
  g_switchFadeFrameIdx = 0;
  g_switchFadeActive = true;
  Serial.print("[CHUYEN MOC] Next file buffered; fade out -> "); Serial.println(g_pendingSwitchPath);
  return true;
}

static void player_step(void) {
  if (g_audioState != AUDIO_STATE_PLAYING_WAV || !g_playFile) return;

  uint32_t outFrames = 0U;
  const float volScale = spk_get_volume_scale();
  bool eof = false;

  for (uint32_t f = 0U; f < PLAYER_READ_FRAMES; f++) {
    while (g_rsPhaseQ16 >= 65536U) {
      g_rsPhaseQ16 -= 65536U;
      if (!g_rsHasNext) {
        eof = true;
        break;
      }
      g_rsPrevL = g_rsNextL;
      g_rsPrevR = g_rsNextR;
      g_rsHasNext = player_read_wav_frame(&g_rsNextL, &g_rsNextR);
      if (!g_rsHasNext) {
        g_rsNextL = g_rsPrevL;
        g_rsNextR = g_rsPrevR;
      }
    }
    if (eof) break;

    int32_t frac = (int32_t)(g_rsPhaseQ16 & 0xFFFFU);
    int32_t sL = g_rsPrevL + (int32_t)(((int64_t)(g_rsNextL - g_rsPrevL) * (int64_t)frac) >> 16);
    int32_t sR = g_rsPrevR + (int32_t)(((int64_t)(g_rsNextR - g_rsPrevR) * (int64_t)frac) >> 16);
    g_rsPhaseQ16 += g_rsStepQ16;

    float env = 1.0f;
    if (g_switchFadeActive) {
      if (g_switchFadeFrameIdx >= PLAYER_FADE_OUT_FRAMES) {
        break;
      }
      env = g_switchFadeStartGain * twoguide::fadeOutGain(g_switchFadeFrameIdx, PLAYER_FADE_OUT_FRAMES);
      g_switchFadeFrameIdx++;
    } else if (g_playFadeFrameIdx < PLAYER_TRACK_FADE_IN_FRAMES) {
      env = (float)g_playFadeFrameIdx / (float)PLAYER_TRACK_FADE_IN_FRAMES;
      g_playFadeFrameIdx++;
    }

    float gain = volScale * env;
    int32_t outL = (int32_t)((float)sL * gain);
    int32_t outR = (int32_t)((float)sR * gain);
    if (outL > 32767) outL = 32767; else if (outL < -32768) outL = -32768;
    if (outR > 32767) outR = 32767; else if (outR < -32768) outR = -32768;

    g_lastOutL = (int16_t)outL;
    g_lastOutR = (int16_t)outR;
    g_playStereoBuf[outFrames * 2U]      = g_lastOutL;
    g_playStereoBuf[outFrames * 2U + 1U] = g_lastOutR;
    outFrames++;
  }

  if (outFrames > 0U) {
    size_t wantBytes = outFrames * 2U * sizeof(int16_t);
    size_t written = g_speakerI2s.write((const uint8_t*)g_playStereoBuf, wantBytes);
    if (written == 0U) {
      Serial.println("[PLAYER] CANH BAO: I2S write tra ve 0 bytes!");
    }
  }

  if (g_switchFadeActive && (g_switchFadeFrameIdx >= PLAYER_FADE_OUT_FRAMES || eof)) {
    if (!player_activate_prepared()) {
      // Restore gain smoothly if activation fails; preparation has not closed
      // the old stream. A later scan will propose the target again.
      g_switchFadeActive = false;
      g_pendingSwitchBeaconNum = -1;
      g_pendingSwitchPath[0] = '\0';
      g_playFadeFrameIdx = 0;
      g_handover.resetCandidate();
      Serial.println("[CHUYEN MOC] Activation failed; resuming current file.");
    }
    return;
  }

  if (eof) {
    Serial.println("[PLAYER] Da phat xong file nhac.");
    player_stop();
  }
}

// ============================================================================
// 7B. NAP / XOA FILE TU PC QUA CAP USB SERIAL (KHONG CAN DAU DOC THE SD)
// ============================================================================

static bool sd_rx_read_exact(uint8_t* dst, size_t wantLen, uint32_t timeoutMs) {
  size_t got = 0U;
  uint32_t lastActivityMs = millis();
  while (got < wantLen) {
    int avail = Serial.available();
    if (avail > 0) {
      size_t take = (size_t)avail;
      if (take > (wantLen - got)) take = wantLen - got;
      size_t n = Serial.readBytes(dst + got, take);
      if (n > 0U) {
        got += n;
        lastActivityMs = millis();
      }
    } else {
      if ((millis() - lastActivityMs) >= timeoutMs) return false;
      delay(1);
    }
  }
  return true;
}

static bool sd_ensure_parent_dirs(const char* cleanPath) {
  char tmp[SD_MAX_PATH_LEN];
  snprintf(tmp, sizeof(tmp), "%s", cleanPath);
  for (size_t i = 1U; tmp[i] != '\0'; i++) {
    if (tmp[i] == '/') {
      tmp[i] = '\0';
      if (!SD.exists(tmp) && !SD.mkdir(tmp)) return false;
      tmp[i] = '/';
    }
  }
  return true;
}

static void sd_remove_file(const char* rawPath) {
  if (!g_sdMounted) {
    Serial.println("[SD] Chua san sang.");
    return;
  }
  char cleanPath[SD_MAX_PATH_LEN];
  if (!normalize_sd_path(rawPath, cleanPath, sizeof(cleanPath))) {
    Serial.println("[SD] Duong dan khong hop le.");
    return;
  }
  player_stop();
  if (!SD.exists(cleanPath)) {
    Serial.print("[SD] Khong tim thay: ");
    Serial.println(cleanPath);
    return;
  }
  Serial.println(SD.remove(cleanPath) ? "[SD] Da xoa file." : "[SD] Xoa file that bai.");
}

static bool sd_receive_over_serial(const char* rawPath, uint32_t totalBytes) {
  static const char* kTmpPath = "/.rx_upload.tmp";
  if (!g_sdMounted) {
    Serial.println("RX_ERR_NO_SD");
    return false;
  }
  char cleanPath[SD_MAX_PATH_LEN];
  if (!normalize_sd_path(rawPath, cleanPath, sizeof(cleanPath)) ||
      totalBytes == 0U || totalBytes > (256UL * 1024UL * 1024UL)) {
    Serial.println("RX_ERR_ARG");
    return false;
  }

  player_stop();
  g_isUploadingAudio = true;
  g_bleAutoScan = false;
  uint32_t waitBleMs = millis();
  while (g_bleScanRunning && (millis() - waitBleMs) < 1600UL) {
    delay(10);
  }
  g_bleNewScanReady = false;
  if (!sd_ensure_parent_dirs(cleanPath)) {
    g_isUploadingAudio = false;
    Serial.println("RX_ERR_DIR");
    return false;
  }
  if (SD.exists(kTmpPath)) SD.remove(kTmpPath);

  File outFile = SD.open(kTmpPath, FILE_WRITE);
  if (!outFile) {
    g_isUploadingAudio = false;
    Serial.println("RX_ERR_OPEN");
    return false;
  }

  while (Serial.available() > 0) Serial.read();
  Serial.println("RX_READY");
  Serial.flush();

  uint32_t received = 0U;
  while (received < totalBytes) {
    uint8_t sync[2] = { 0U, 0U };
    uint32_t waitStartMs = millis();
    bool synced = false;
    while ((millis() - waitStartMs) < SD_RX_TIMEOUT_MS) {
      if (Serial.available() > 0) {
        uint8_t b = (uint8_t)Serial.read();
        sync[0] = sync[1];
        sync[1] = b;
        if (sync[0] == 0xA5U && sync[1] == 0x5AU) {
          synced = true;
          break;
        }
        waitStartMs = millis();
      } else {
        delay(1);
      }
    }
    if (!synced) {
      outFile.close();
      SD.remove(kTmpPath);
      g_isUploadingAudio = false;
      Serial.println("RX_ERR_TIMEOUT");
      return false;
    }

    uint8_t lenBuf[2];
    if (!sd_rx_read_exact(lenBuf, 2U, SD_RX_TIMEOUT_MS)) {
      outFile.close();
      SD.remove(kTmpPath);
      g_isUploadingAudio = false;
      Serial.println("RX_ERR_TIMEOUT");
      return false;
    }
    uint16_t chunkLen = (uint16_t)lenBuf[0] | ((uint16_t)lenBuf[1] << 8);
    if (chunkLen == 0U || chunkLen > SD_RX_CHUNK_BYTES ||
        chunkLen > (uint16_t)sizeof(g_playReadBuf) ||
        ((uint64_t)received + (uint64_t)chunkLen) > (uint64_t)totalBytes) {
      outFile.close();
      SD.remove(kTmpPath);
      g_isUploadingAudio = false;
      Serial.println("RX_ERR_LEN");
      return false;
    }

    uint8_t sumBuf[2];
    if (!sd_rx_read_exact(g_playReadBuf, chunkLen, SD_RX_TIMEOUT_MS) ||
        !sd_rx_read_exact(sumBuf, 2U, SD_RX_TIMEOUT_MS)) {
      outFile.close();
      SD.remove(kTmpPath);
      g_isUploadingAudio = false;
      Serial.println("RX_ERR_TIMEOUT");
      return false;
    }

    uint16_t pktSum = (uint16_t)sumBuf[0] | ((uint16_t)sumBuf[1] << 8);
    uint16_t sum1 = 0U, sum2 = 0U;
    for (uint16_t i = 0U; i < chunkLen; i++) {
      sum1 = (sum1 + g_playReadBuf[i]) % 255U;
      sum2 = (sum2 + sum1) % 255U;
    }
    uint16_t calcSum = (sum2 << 8) | sum1;
    if (calcSum != pktSum) {
      while (Serial.available() > 0) Serial.read();
      Serial.println("RX_RETRY");
      Serial.flush();
      continue;
    }

    if (outFile.write(g_playReadBuf, chunkLen) != chunkLen) {
      outFile.close();
      SD.remove(kTmpPath);
      g_isUploadingAudio = false;
      Serial.println("RX_ERR_SD");
      return false;
    }

    received += chunkLen;
    yield();
    Serial.println("RX_OK");
    Serial.flush();
  }

  outFile.flush();
  outFile.close();
  if (SD.exists(cleanPath)) SD.remove(cleanPath);
  if (!SD.rename(kTmpPath, cleanPath)) {
    SD.remove(kTmpPath);
    g_isUploadingAudio = false;
    Serial.println("RX_ERR_RENAME");
    return false;
  }

  g_isUploadingAudio = false;
  Serial.print("RX_DONE ");
  Serial.println((unsigned long)received);
  Serial.flush();
  return true;
}

// ============================================================================
// 7C. MICRO INMP441 + WI-FI + SERVER HTTPS/WSS PINGGY (THU VOICE GUI AI)
// ============================================================================

static void cli_poll_serial(void);

static void wav_stream_query_avail(const wav_info_t& info, size_t fixedLen,
                                   wav_stream_rx_ctx_t* rxCtx, uint16_t bpf,
                                   uint32_t* framesOut, bool* doneOut) {
  size_t curLen = fixedLen;
  bool done     = true;
  if (rxCtx != nullptr) {
    taskENTER_CRITICAL(&g_wavStreamRxMux);
    curLen = rxCtx->bytesReady;
    done   = rxCtx->rxDone;
    taskEXIT_CRITICAL(&g_wavStreamRxMux);
  }
  size_t availBytes = (curLen > info.dataOffset) ? (curLen - info.dataOffset) : 0U;
  if (info.dataSize != 0xFFFFFFFFUL && availBytes > (size_t)info.dataSize) {
    availBytes = (size_t)info.dataSize;
  }
  *framesOut = (uint32_t)(availBytes / bpf);
  *doneOut   = done;
}

static bool spk_play_wav_core_44100(const uint8_t* wavBuf, size_t fixedLen,
                                    const wav_info_t& info, wav_stream_rx_ctx_t* rxCtx) {
  if (!g_speakerReady || wavBuf == nullptr) return false;
  if (!spk_set_sample_rate(PCM_DEFAULT_RATE_HZ)) return false;

  const uint16_t bps = info.bitsPerSample / 8U;
  const uint16_t bpf = bps * info.numChannels;
  if (bpf == 0U || (rxCtx == nullptr && info.dataSize < bpf)) return false;

  uint32_t curInFrames = 0U;
  bool     streamDone  = false;
  wav_stream_query_avail(info, fixedLen, rxCtx, bpf, &curInFrames, &streamDone);
  if (curInFrames < 1U) return false;

  const uint8_t* pcmPtr = wavBuf + info.dataOffset;
  uint32_t       inIdx  = 0U;
  int32_t        prevL  = 0, prevR = 0, nextL = 0, nextR = 0;

  decode_pcm_sample_frame(pcmPtr, info.bitsPerSample, info.numChannels, &prevL, &prevR);
  inIdx = 1U;
  bool hasNext = (inIdx < curInFrames);
  if (hasNext) {
    decode_pcm_sample_frame(pcmPtr + (inIdx * bpf), info.bitsPerSample, info.numChannels, &nextL, &nextR);
    inIdx++;
  } else {
    nextL = prevL;
    nextR = prevR;
  }

  uint32_t stepQ16  = (uint32_t)(((uint64_t)info.sampleRate << 16) / (uint64_t)PCM_DEFAULT_RATE_HZ);
  if (stepQ16 == 0U) stepQ16 = 65536U;
  uint32_t phaseQ16       = 0U;
  uint32_t fadeIdx        = 0U;
  bool     eof            = false;
  bool     firstOutLogged = false;

  g_inAiPlayback    = true;
  g_aiStopRequested = false;

  Serial.print(rxCtx != nullptr ? "[AI-SPK] Dang stream-phat WAV (" : "[AI-SPK] Dang phat phan hoi WAV (");
  Serial.print(info.sampleRate);
  Serial.print("Hz ");
  Serial.print(info.numChannels);
  Serial.print("ch -> I2S 44100Hz | Vol=");
  Serial.print(g_volumePct);
  Serial.println("% | Bam '+/-' hoac 'S' de dung)");

  while (!eof && !g_aiStopRequested) {
    cli_poll_serial();
    if (!streamDone) {
      wav_stream_query_avail(info, fixedLen, rxCtx, bpf, &curInFrames, &streamDone);
    }
    uint32_t outFrames = 0U;
    const float volScale = spk_get_volume_scale();

    for (uint32_t f = 0U; f < PLAYER_READ_FRAMES; f++) {
      while (phaseQ16 >= 65536U) {
        phaseQ16 -= 65536U;
        if (!hasNext) {
          eof = true;
          break;
        }
        prevL = nextL;
        prevR = nextR;
        if (inIdx < curInFrames) {
          decode_pcm_sample_frame(pcmPtr + (inIdx * bpf), info.bitsPerSample, info.numChannels, &nextL, &nextR);
          inIdx++;
        } else if (!streamDone) {
          wav_stream_query_avail(info, fixedLen, rxCtx, bpf, &curInFrames, &streamDone);
          uint32_t waitMoreMs = millis();
          bool silencedDma = false;
          // Neu bi thieu du lieu giua luong: day silence ra DMA (tranh re/lap tieng cu) va dem ~100ms truoc khi noi tiep!
          const uint32_t rebufFrames = (info.sampleRate / 10U) > 0U ? (info.sampleRate / 10U) : 1600U;
          while (((silencedDma ? (curInFrames < inIdx + rebufFrames) : (inIdx >= curInFrames))) &&
                 !streamDone && !g_aiStopRequested) {
            if ((millis() - waitMoreMs) > 12000UL || (rxCtx != nullptr && rxCtx->abortRequested)) break;
            if (!silencedDma && (millis() - waitMoreMs) >= 12UL) {
              spk_flush_silence();
              silencedDma = true;
            }
            delay(2);
            cli_poll_serial();
            wav_stream_query_avail(info, fixedLen, rxCtx, bpf, &curInFrames, &streamDone);
          }
          if (inIdx < curInFrames) {
            if (silencedDma) {
              fadeIdx = 0U; // Smooth 6ms fade-in sau khi phuc hoi underrun -> khong bi tieng tach!
            }
            decode_pcm_sample_frame(pcmPtr + (inIdx * bpf), info.bitsPerSample, info.numChannels, &nextL, &nextR);
            inIdx++;
          } else {
            hasNext = false;
            nextL   = prevL;
            nextR   = prevR;
          }
        } else {
          hasNext = false;
          nextL   = prevL;
          nextR   = prevR;
        }
      }
      if (eof) break;

      int32_t frac = (int32_t)(phaseQ16 & 0xFFFFU);
      int32_t sL   = prevL + (int32_t)(((int64_t)(nextL - prevL) * (int64_t)frac) >> 16);
      int32_t sR   = prevR + (int32_t)(((int64_t)(nextR - prevR) * (int64_t)frac) >> 16);
      phaseQ16    += stepQ16;

      float env = 1.0f;
      if (fadeIdx < PLAYER_FADE_IN_FRAMES) {
        env = (float)fadeIdx / (float)PLAYER_FADE_IN_FRAMES;
        fadeIdx++;
      }

      float gain  = volScale * env;
      int32_t outL = (int32_t)((float)sL * gain);
      int32_t outR = (int32_t)((float)sR * gain);
      if (outL > 32767) outL = 32767; else if (outL < -32768) outL = -32768;
      if (outR > 32767) outR = 32767; else if (outR < -32768) outR = -32768;

      g_playStereoBuf[outFrames * 2U]      = (int16_t)outL;
      g_playStereoBuf[outFrames * 2U + 1U] = (int16_t)outR;
      outFrames++;
    }

    if (outFrames > 0U) {
      if (!firstOutLogged) {
        firstOutLogged = true;
        if (g_voicePostRecStartMs > 0U) {
          Serial.print("[AI-TIMER] First-Sound ESP=");
          Serial.print(millis() - g_voicePostRecStartMs);
          Serial.println("ms (sau khi noi)");
          g_voicePostRecStartMs = 0U;
        }
      }
      g_speakerI2s.write((const uint8_t*)g_playStereoBuf, outFrames * 2U * sizeof(int16_t));
    }
  }

  spk_flush_silence();
  if (g_aiStopRequested) {
    g_aiUserAborted = true;
    if (rxCtx != nullptr) rxCtx->abortRequested = true;
  }
  g_inAiPlayback    = false;
  g_aiStopRequested = false;
  Serial.println("[AI-SPK] Hoan tat phat phan hoi.");
  return true;
}

static bool spk_play_wav_buffer_44100(const uint8_t* wavBuf, size_t wavLen) {
  if (!g_speakerReady || wavBuf == nullptr || wavLen < 44U) return false;
  wav_info_t info;
  if (!wav_parse_header_buffer(wavBuf, wavLen, &info)) {
    Serial.println("[AI-SPK] Header WAV tra ve khong hop le.");
    return false;
  }
  return spk_play_wav_core_44100(wavBuf, wavLen, info, nullptr);
}

static bool spk_play_ai_audio(uint8_t* audio, size_t length, String contentType) {
  if (!g_speakerReady || audio == nullptr || length < 44U) {
    Serial.println("[AI-SPK] Du lieu audio khong hop le.");
    return false;
  }

  contentType.toLowerCase();
  bool isWavSig = (memcmp(audio, "RIFF", 4) == 0 && memcmp(audio + 8, "WAVE", 4) == 0);
  bool isMp3Sig = ((length >= 3U && memcmp(audio, "ID3", 3) == 0) ||
                   (audio[0] == 0xFFU && (audio[1] & 0xE0U) == 0xE0U));

  if (isWavSig) {
    return spk_play_wav_buffer_44100(audio, length);
  }
  if (isMp3Sig || (!isWavSig && (contentType.indexOf("audio/mpeg") >= 0 || contentType.indexOf("audio/mp3") >= 0))) {
#if defined(ARDUINO_HAS_MP3_DECODER)
    Serial.println("[AI-SPK] Dang phat phan hoi MP3...");
    spk_flush_silence();
    bool ok = g_speakerI2s.playMP3(audio, length);
    spk_flush_silence();
    g_speakerRateHz = 0U;
    spk_set_sample_rate(PCM_DEFAULT_RATE_HZ);
    Serial.println(ok ? "[AI-SPK] MP3 DONE." : "[AI-SPK] Loi giai ma MP3.");
    return ok;
#else
    Serial.println("[AI-SPK] Core khong co MP3 decoder (hay tra ve audio/wav tu server).");
    return false;
#endif
  }

  Serial.print("[AI-SPK] Khong ro dinh dang audio: ");
  Serial.println(contentType);
  size_t dumpLen = (length > 400U) ? 400U : length;
  Serial.write(audio, dumpLen);
  Serial.println();
  return false;
}

static bool mic_init_pins(int bclkPin, int wsPin, int sdPin) {
  g_micI2s.end();
  delay(20);
  pinMode(sdPin, INPUT_PULLDOWN);
  g_micI2s.setPins(bclkPin, wsPin, -1, sdPin);

  bool ok = g_micI2s.begin(
    I2S_MODE_STD,
    MIC_SAMPLE_RATE_HZ,
    I2S_DATA_BIT_WIDTH_32BIT,
    I2S_SLOT_MODE_STEREO
  );
  if (ok) {
    g_micBclkPin = bclkPin;
    g_micWsPin   = wsPin;
    g_micSdPin   = sdPin;
  }
  return ok;
}

static size_t mic_read_mono_samples(int32_t* monoOut, size_t maxMonoSamples) {
  size_t framesToRead = (maxMonoSamples > 256U) ? 256U : maxMonoSamples;

  size_t bytes = g_micI2s.readBytes((char*)g_micDmaStereoBuf, framesToRead * 2U * sizeof(int32_t));
  size_t stereoFrames = bytes / (2U * sizeof(int32_t));
  if (stereoFrames == 0U) return 0U;

  int64_t sumL = 0, sumR = 0;
  for (size_t i = 0U; i < stereoFrames; i++) {
    sumL += (g_micDmaStereoBuf[i * 2U] >> 8);
    sumR += (g_micDmaStereoBuf[i * 2U + 1U] >> 8);
  }
  int32_t avgL = (int32_t)(sumL / (int64_t)stereoFrames);
  int32_t avgR = (int32_t)(sumR / (int64_t)stereoFrames);

  int64_t energyL = 0, energyR = 0;
  for (size_t i = 0U; i < stereoFrames; i++) {
    int64_t acL = (g_micDmaStereoBuf[i * 2U] >> 8) - avgL;
    int64_t acR = (g_micDmaStereoBuf[i * 2U + 1U] >> 8) - avgR;
    energyL += (acL < 0) ? -acL : acL;
    energyR += (acR < 0) ? -acR : acR;
  }

  const int chosenSlot = 0; // Fixed LEFT channel, matching L/R=GND.

  for (size_t i = 0U; i < stereoFrames; i++) {
    monoOut[i] = g_micDmaStereoBuf[i * 2U + (size_t)chosenSlot];
  }
  return stereoFrames;
}

static long mic_probe_pins(int bclkPin, int wsPin, int sdPin, int* detectedSlotOut) {
  if (!mic_init_pins(bclkPin, wsPin, sdPin)) return 0;

  const size_t probeBytes = 256U * sizeof(int32_t);
  for (int discard = 0; discard < 2; discard++) {
    g_micI2s.readBytes((char*)g_micDmaStereoBuf, probeBytes);
  }

  int64_t maxAcL = 0, maxAcR = 0;
  int32_t nonZeroL = 0, nonZeroR = 0;
  for (int block = 0; block < 4; block++) {
    size_t bytes = g_micI2s.readBytes((char*)g_micDmaStereoBuf, probeBytes);
    size_t frames = bytes / (2U * sizeof(int32_t));
    if (frames == 0U) continue;

    int64_t sumL = 0, sumR = 0;
    for (size_t i = 0U; i < frames; i++) {
      int32_t rawL = g_micDmaStereoBuf[i * 2U];
      int32_t rawR = g_micDmaStereoBuf[i * 2U + 1U];
      if (rawL != 0 && rawL != -1) nonZeroL++;
      if (rawR != 0 && rawR != -1) nonZeroR++;
      sumL += (rawL >> 8);
      sumR += (rawR >> 8);
    }
    int32_t avgL = (int32_t)(sumL / (int64_t)frames);
    int32_t avgR = (int32_t)(sumR / (int64_t)frames);

    for (size_t i = 0U; i < frames; i++) {
      int64_t acL = (g_micDmaStereoBuf[i * 2U] >> 8) - avgL;
      int64_t acR = (g_micDmaStereoBuf[i * 2U + 1U] >> 8) - avgR;
      if (acL < 0) acL = -acL;
      if (acR < 0) acR = -acR;
      if (acL > maxAcL) maxAcL = acL;
      if (acR > maxAcR) maxAcR = acR;
    }
  }

  long peak16L = (nonZeroL > 10) ? (long)(maxAcL >> 8) : 0;
  long peak16R = (nonZeroR > 10) ? (long)(maxAcR >> 8) : 0;
  if (peak16R > peak16L) {
    if (detectedSlotOut) *detectedSlotOut = 1;
    return (peak16R > 0) ? peak16R : (nonZeroR > 10 ? 1 : 0);
  } else {
    if (detectedSlotOut) *detectedSlotOut = 0;
    return (peak16L > 0) ? peak16L : (nonZeroL > 10 ? 1 : 0);
  }
}

static void mic_auto_detect(void) {
  // Wiring is known. Never try permutations which could drive the mic SD output.
  g_micReady = mic_init_pins(MIC_PIN_BCLK, MIC_PIN_WS, MIC_PIN_SD);
  g_activeMicSlot = 0; // INMP441 L/R is grounded.
  Serial.println(g_micReady ? "[MIC] I2S0 ready: SCK=14 WS=15 SD=16 LEFT" : "[MIC] I2S0 init failed");
}

static void mic_write_wav_header_16k(uint8_t* buffer, uint32_t dataSize) {
  uint32_t fileSize    = (dataSize == 0xFFFFFFFFUL) ? 0xFFFFFFFFUL : (dataSize + 36U);
  uint32_t sampleRate  = MIC_SAMPLE_RATE_HZ;
  uint32_t byteRate    = MIC_SAMPLE_RATE_HZ * 2U;
  uint32_t fmtSize     = 16U;
  uint16_t audioFormat = 1U;
  uint16_t channels    = 1U;
  uint16_t blockAlign  = 2U;
  uint16_t bits        = 16U;

  memcpy(buffer,      "RIFF",       4);
  memcpy(buffer + 4,  &fileSize,    4);
  memcpy(buffer + 8,  "WAVE",       4);
  memcpy(buffer + 12, "fmt ",       4);
  memcpy(buffer + 16, &fmtSize,     4);
  memcpy(buffer + 20, &audioFormat, 2);
  memcpy(buffer + 22, &channels,    2);
  memcpy(buffer + 24, &sampleRate,  4);
  memcpy(buffer + 28, &byteRate,    4);
  memcpy(buffer + 32, &blockAlign,  2);
  memcpy(buffer + 34, &bits,        2);
  memcpy(buffer + 36, "data",       4);
  memcpy(buffer + 40, &dataSize,    4);
}

static void mic_test_vu(void) {
  if (!mic_switch_enabled()) { Serial.println("[MIC] Turn switch ON first."); return; }
  mic_auto_detect();
  if (!g_micReady) {
    Serial.println("[MIC] LOI: Khong khoi tao duoc I2S0!");
    return;
  }

  Serial.println("[MIC] Do VU Meter trong 6 giay (noi hoac vo tay gan INMP441)...");
  uint32_t startMs = millis();
  uint32_t lastPrintMs = 0U;
  int64_t winPeak = 0;

  while ((millis() - startMs) < 6000UL && mic_switch_enabled()) {
    size_t n = mic_read_mono_samples(g_micMonoScratch, 256U);
    if (n > 0U) {
      int64_t sum = 0;
      for (size_t i = 0U; i < n; i++) sum += (g_micMonoScratch[i] >> 8);
      int32_t avg = (int32_t)(sum / (int64_t)n);
      for (size_t i = 0U; i < n; i++) {
        int64_t v = (g_micMonoScratch[i] >> 8) - avg;
        if (v < 0) v = -v;
        if (v > winPeak) winPeak = v;
      }
    }
    if ((millis() - lastPrintMs) >= 200UL) {
      lastPrintMs = millis();
      long p16 = (long)(winPeak >> 8);
      Serial.print("[MIC] PEAK=");
      Serial.println(p16);
      winPeak = 0;
    }
  }
}

static long mic_measure_block_and_dc(const int32_t* samples, size_t n, uint32_t blockIdx,
                                     int32_t* dcOffset24, int32_t* acPeak24Out) {
  int64_t blockSum24 = 0;
  for (size_t i = 0U; i < n; i++) {
    blockSum24 += (int64_t)(samples[i] >> 8);
  }
  int32_t blockAvg24 = (int32_t)(blockSum24 / (int64_t)n);
  if (blockIdx == 0U) {
    *dcOffset24 = blockAvg24;
  } else if (blockIdx < 3U) {
    *dcOffset24 = (*dcOffset24 + blockAvg24) / 2;
  } else {
    *dcOffset24 += (blockAvg24 - *dcOffset24) >> 5;
  }

  int32_t blockPeak24 = 0;
  int32_t acPeak24    = 0;
  for (size_t i = 0U; i < n; i++) {
    int32_t s24    = (samples[i] >> 8);
    int32_t diff24 = s24 - blockAvg24;
    if (diff24 < 0) diff24 = -diff24;
    if (diff24 > blockPeak24) blockPeak24 = diff24;

    int32_t ac = s24 - *dcOffset24;
    if (ac < 0) ac = -ac;
    if (ac > acPeak24) acPeak24 = ac;
  }
  if (acPeak24Out != nullptr) *acPeak24Out = acPeak24;
  return (long)(blockPeak24 >> 8);
}

static size_t mic_convert_block_pcm16(const int32_t* samples, size_t n, int32_t dcOffset24,
                                      int32_t acPeak24, bool allowBoost, float* agcGain24,
                                      int16_t* dstPcm16, size_t maxDst) {
  if (acPeak24 > 0 && ((float)acPeak24 * (*agcGain24)) > 27000.0f) {
    *agcGain24 = 27000.0f / (float)acPeak24;
    if (*agcGain24 < (1.0f / 256.0f)) *agcGain24 = 1.0f / 256.0f;
  } else if (allowBoost && acPeak24 > 0 && ((float)acPeak24 * (*agcGain24)) < 14000.0f) {
    float desired = 18000.0f / (float)acPeak24;
    const float maxGain = 16.0f / 256.0f;
    if (desired > maxGain) desired = maxGain;
    if (desired > *agcGain24) {
      *agcGain24 = (*agcGain24) * 0.85f + desired * 0.15f;
    }
  }

  size_t count = (n < maxDst) ? n : maxDst;
  for (size_t i = 0U; i < count; i++) {
    int32_t s24 = (samples[i] >> 8) - dcOffset24;
    int32_t out = (int32_t)((float)s24 * (*agcGain24));
    if (out > 32767) out = 32767; else if (out < -32768) out = -32768;
    dstPcm16[i] = (int16_t)out;
  }
  return count;
}

static void mic_loopback_5s(void) {
  if (!mic_switch_enabled()) { Serial.println("[MIC] Turn switch ON first."); return; }
  if (!g_micReady || !g_speakerReady || !psramFound()) {
    Serial.println("[LOOPBACK] Can bat OPI PSRAM + Mic + PCM5102A de thu 5s phat lai!");
    return;
  }
  player_stop();

  const uint32_t count5s = MIC_SAMPLE_RATE_HZ * 5U;
  const uint32_t data5s  = count5s * 2U;
  const uint32_t total5s = 44U + data5s;
  uint8_t* wav = (uint8_t*)ps_malloc(total5s);
  if (!wav) {
    Serial.println("[LOOPBACK] Thieu PSRAM!");
    return;
  }

  for (int i = 0; i < 3; i++) mic_read_mono_samples(g_micMonoScratch, 256U);

  mic_write_wav_header_16k(wav, data5s);
  int16_t* pcm16  = (int16_t*)(wav + 44U);
  uint32_t rec    = 0U;
  uint32_t blkIdx = 0U;
  int32_t  dc24   = 0;
  float    gain24 = 4.0f / 256.0f;

  Serial.println("[LOOPBACK] Dang thu am 5 giay (noi vao INMP441)...");
  uint32_t loopbackStart = millis();
  while (rec < count5s && mic_switch_enabled() && (millis() - loopbackStart) < 6500U) {
    size_t n = mic_read_mono_samples(g_micMonoScratch, 256U);
    if (n == 0U) { delay(1); continue; }
    int32_t acPeak24 = 0;
    long peak16 = mic_measure_block_and_dc(g_micMonoScratch, n, blkIdx++, &dc24, &acPeak24);
    rec += (uint32_t)mic_convert_block_pcm16(g_micMonoScratch, n, dc24, acPeak24,
                                            (peak16 >= 80L), &gain24, pcm16 + rec, count5s - rec);
  }

  Serial.println("[LOOPBACK] Phat lai ban thu qua PCM5102A...");
  mic_write_wav_header_16k(wav, rec * 2U);
  spk_play_wav_buffer_44100(wav, 44U + rec * 2U);
  free(wav);
}

static void server_verify_and_telemetry(void) {
  if (!LEGACY_DEVICE_API_ENABLED) {
    Serial.println("[SERVER] Raw-WAV API enabled; legacy verify/telemetry disabled.");
    return;
  }
  if (WiFi.status() != WL_CONNECTED) return;

  IPAddress serverIp;
  if (!WiFi.hostByName(SERVER_HOST_STR, serverIp)) {
    Serial.print("[VERIFY] LOI DNS: khong phan giai duoc ");
    Serial.println(SERVER_HOST_STR);
    return;
  }

  WiFiClientSecure client;
  configure_tls(client);

  HTTPClient http;
  http.setReuse(true);
  http.setTimeout(15000);
  if (!http.begin(client, SERVER_VERIFY_URL)) {
    Serial.println("[VERIFY] Khong mo duoc HTTPS ket noi toi server.");
    return;
  }

  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Secret", DEVICE_SECRET_KEY);
  http.addHeader("X-Pinggy-No-Screen", "true");
  http.addHeader("User-Agent", "ESP32S3-2GUIDE/1.0");

  String verifyBody = "{\"secretKey\":\"";
  verifyBody += DEVICE_SECRET_KEY;
  verifyBody += "\"}";

  int code = http.POST(verifyBody);
  Serial.print("[VERIFY] ");
  Serial.print(SERVER_HOST_STR);
  Serial.print(" (");
  Serial.print(serverIp);
  Serial.print(") -> HTTP=");
  Serial.println(code);
  if (code <= 0) {
    Serial.print("[VERIFY] Chi tiet loi: ");
    Serial.println(http.errorToString(code));
  } else if (code != 200) {
    Serial.print("[VERIFY] Phan hoi loi: ");
    Serial.println(http.getString());
  }
  http.end();

  if (code != 200) return;

  http.setTimeout(10000);
  if (!http.begin(client, SERVER_TELEMETRY_URL)) return;

  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Secret", DEVICE_SECRET_KEY);
  http.addHeader("X-Pinggy-No-Screen", "true");
  http.addHeader("User-Agent", "ESP32S3-2GUIDE/1.0");

  char json[256];
  snprintf(json, sizeof(json),
           "{\"hubId\":\"%s\",\"lat\":0.000000,\"lng\":0.000000,\"alt\":0.00,"
           "\"yaw\":0.00,\"pitch\":0.00,\"roll\":0.00,\"battery\":100,"
           "\"isCharging\":false,\"secretKey\":\"%s\"}",
           DEVICE_HUB_ID, DEVICE_SECRET_KEY);

  int telCode = http.POST((uint8_t*)json, strlen(json));
  Serial.print("[TEL] ");
  Serial.print(DEVICE_HUB_ID);
  Serial.print(" -> HTTP=");
  Serial.println(telCode);
  http.end();
}

static const char* wifi_status_label(void) {
  switch (WiFi.status()) {
    case WL_CONNECTED: return "CONNECTED";
    case WL_NO_SSID_AVAIL: return "SSID_NOT_FOUND";
    case WL_CONNECT_FAILED: return "CONNECT_FAILED";
    case WL_CONNECTION_LOST: return "CONNECTION_LOST";
    case WL_IDLE_STATUS: return "WAITING_IP";
    default: return "DISCONNECTED";
  }
}

static void wifi_connect(void) {
  Serial.printf("[WIFI] SSID=\"%s\" (2.4 GHz). Connection runs in background.\n", WIFI_SSID_STR);
  if (!g_wifiConfigured) {
    if (strlen(WIFI_SSID_STR) == 0 || strcmp(WIFI_SSID_STR, "CHANGE_ME") == 0 ||
        strcmp(WIFI_SSID_STR, "YOUR_2_4_GHZ_WIFI") == 0) {
      Serial.println("[WIFI] Missing configuration: edit secrets.h, not secrets.example.h.");
      return;
    }
    WiFi.setAutoReconnect(false); // One retry owner; the core can still retry its first failure once.
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(true);
    WiFi.setTxPower(WIFI_POWER_15dBm);
    // Configure once without starting a connection. Retry never reconfigures STA.
    const wl_status_t configured = WiFi.begin(WIFI_SSID_STR, WIFI_PASS_STR, 0, nullptr, false);
    if (configured == WL_CONNECT_FAILED) { Serial.println("[WIFI] Failed configuring STA; use W to retry."); return; }
    g_wifiConfigured = true;
    g_wifiRetry.started(millis());
    if (!WiFi.reconnect()) g_wifiRetry.failed(millis());
  } else {
    WiFi.disconnect(false, false);
    g_wifiRetry.manual(millis());
  }
}

static void wifi_poll_connection(void) {
  if (!g_wifiConfigured) return;
  const bool online = WiFi.status() == WL_CONNECTED;
  if (online && !g_wifiWasOnline) {
    Serial.printf("[WIFI] OK | SSID=%s | IP=%s | RSSI=%d | channel=%d\n", WIFI_SSID_STR,
      WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    if (LEGACY_DEVICE_API_ENABLED) server_verify_and_telemetry();
  } else if (!online && g_wifiWasOnline) Serial.println("[WIFI] Link lost; SD continues, retry uses backoff.");
  g_wifiWasOnline = online;
  const auto action = g_wifiRetry.poll(millis(), online, WiFi.status() == WL_IDLE_STATUS);
  if (action == twoguide::WifiRetryAction::Disconnect) {
    WiFi.disconnect(false, false);
    Serial.printf("[WIFI] Attempt timed out (%s). Waiting before retry.\n", wifi_status_label());
  } else if (action == twoguide::WifiRetryAction::Reconnect) {
    if (!WiFi.reconnect()) g_wifiRetry.failed(millis());
    Serial.println("[WIFI] Retrying existing STA configuration.");
  }
}

static void hub_status_task(void*) {
  uint32_t lastAttempt = 0, sentRevision = UINT32_MAX;
  bool attempted = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    if (WiFi.status() != WL_CONNECTED || g_hubVoicePhase == HubVoicePhase::Sending ||
        (g_isUploadingAudio && g_hubVoicePhase != HubVoicePhase::Recording)) continue;
    HubSnapshot snapshot;
    uint32_t revision;
    taskENTER_CRITICAL(&g_hubMux);
    snapshot = g_hubSnapshot; revision = g_hubRevision;
    taskEXIT_CRITICAL(&g_hubMux);
    const uint32_t now = millis();
    if (attempted && (uint32_t)(now - lastAttempt) < 2000U) continue;
    if (attempted && revision == sentRevision && (uint32_t)(now - lastAttempt) < HUB_HEARTBEAT_MS) continue;
    if (xSemaphoreTake(g_hubNetworkMutex, 0) != pdTRUE) continue;
    if (g_hubVoicePhase == HubVoicePhase::Sending) { xSemaphoreGive(g_hubNetworkMutex); continue; }
    if ((g_hubVoicePhase == HubVoicePhase::Recording && strcmp(snapshot.state, "recording") != 0) ||
        (g_hubVoicePhase == HubVoicePhase::None && (strcmp(snapshot.state, "recording") == 0 || strcmp(snapshot.state, "asking_ai") == 0))) {
      xSemaphoreGive(g_hubNetworkMutex); continue;
    }
    lastAttempt = now; attempted = true; sentRevision = revision;
    {
      String body;
      body.reserve(1300);
      body = "{\"device_id\":\"" DEVICE_HUB_ID "\",\"firmware_version\":\"" HUB_FIRMWARE_VERSION "\",\"current_code\":\"";
      body += snapshot.code; body += "\",\"playback_state\":\""; body += snapshot.state;
      body += "\",\"sd_ready\":"; body += snapshot.sdReady ? "true" : "false";
      body += ",\"wifi_rssi\":"; body += WiFi.RSSI();
      body += ",\"replay_policy\":\"once_per_round\",\"narration_started_mask\":";
      body += snapshot.narrationStartedMask;
      body += ",\"free_heap\":"; body += ESP.getFreeHeap();
      body += ",\"last_error\":\"";
      for (const char* p = snapshot.error; *p != '\0'; ++p) {
        if (*p == '"' || *p == '\\') body += '\\';
        else if ((uint8_t)*p < 0x20) continue;
        body += *p;
      }
      body += "\",\"content_versions\":[";
      for (uint8_t i = 0; i < snapshot.contentCount; ++i) {
        const auto& entry = snapshot.content[i];
        char item[160];
        snprintf(item, sizeof(item), "%s{\"code\":\"%s\",\"version\":\"%s\",\"declared_size\":%lu,\"file_size\":%lu}",
          i ? "," : "", entry.code, entry.version, (unsigned long)entry.declaredSize, (unsigned long)entry.fileSize);
        body += item;
      }
      body += "]}";
      WiFiClientSecure client;
      configure_tls(client);
      client.setHandshakeTimeout(2);
      HTTPClient http;
      http.setConnectTimeout(1200); http.setTimeout(1200);
      int status = -1;
      if (http.begin(client, String("https://") + SERVER_HOST_STR + ":" + String(SERVER_PORT_NUM) + "/api/devices/heartbeat")) {
        http.addHeader("Content-Type", "application/json");
        http.addHeader("X-Device-Id", DEVICE_HUB_ID);
        if (strlen(DEVICE_AUTH_TOKEN)) http.addHeader("X-Device-Token", DEVICE_AUTH_TOKEN);
        status = http.POST(body);
        if (status == 200) {
          String resp = http.getString();
          if (resp.indexOf("\"rearm_beacons\":true") >= 0) {
            uint8_t mask = 0x0F;
            int mPos = resp.indexOf("\"mask\":");
            if (mPos >= 0) {
              long parsed = strtol(resp.c_str() + mPos + 7, nullptr, 10);
              if (parsed > 0 && parsed <= 0x0F) mask = (uint8_t)parsed;
            }
            g_hubHeartbeatRearmMask = mask;
            g_hubHeartbeatRearmPending = true;
          }
        }
        http.end();
      }
      if (status != g_hubLastHttp) Serial.printf("[HUB] Heartbeat HTTP=%d\n", status);
      g_hubLastHttp = status;
    } // Destroy TLS transport before voice code can acquire the mutex.
    xSemaphoreGive(g_hubNetworkMutex);
  }
}

static void hub_start_status_task(void) {
  if (!HUB_HEARTBEAT_ENABLED) return;
  g_hubNetworkMutex = xSemaphoreCreateMutex();
  if (!g_hubNetworkMutex || xTaskCreatePinnedToCore(hub_status_task, "hub_status", 8192, nullptr, 1, &g_hubTaskHandle, 0) != pdPASS) {
    Serial.println("[HUB] Could not start status task; local audio remains available.");
  }
}

static bool ws_make_key(char* output, size_t outputSize) {
  uint8_t randomBytes[16];
  for (int i = 0; i < 16; i += 4) {
    uint32_t r = esp_random();
    randomBytes[i]     = (uint8_t)(r >> 24);
    randomBytes[i + 1] = (uint8_t)(r >> 16);
    randomBytes[i + 2] = (uint8_t)(r >> 8);
    randomBytes[i + 3] = (uint8_t)r;
  }
  size_t outLen = 0U;
  if (mbedtls_base64_encode((unsigned char*)output, outputSize - 1U, &outLen, randomBytes, sizeof(randomBytes)) != 0) {
    return false;
  }
  output[outLen] = '\0';
  return true;
}

static bool ws_read_exact(uint8_t* data, size_t length, uint32_t timeoutMs) {
  size_t received = 0U;
  uint32_t lastMs = millis();
  while (received < length) {
    if (g_wsClient.available()) {
      data[received++] = (uint8_t)g_wsClient.read();
      lastMs = millis();
    } else {
      if (!g_wsClient.connected() || (millis() - lastMs) > timeoutMs) return false;
      vTaskDelay(1);
    }
  }
  return true;
}

static bool ws_send_frame(uint8_t opcode, const uint8_t* data, size_t len) {
  if (!g_wsClient.connected() || len > 65535U) return false;
  uint8_t header[14];
  size_t h = 0U;
  header[h++] = (uint8_t)(0x80U | opcode);
  if (len < 126U) {
    header[h++] = (uint8_t)(0x80U | len);
  } else {
    header[h++] = (uint8_t)(0x80U | 126U);
    header[h++] = (uint8_t)((len >> 8) & 0xFFU);
    header[h++] = (uint8_t)(len & 0xFFU);
  }
  uint32_t r = esp_random();
  uint8_t mask[4] = { (uint8_t)(r >> 24), (uint8_t)(r >> 16), (uint8_t)(r >> 8), (uint8_t)r };
  for (int i = 0; i < 4; i++) header[h++] = mask[i];
  if (g_wsClient.write(header, h) != h) return false;

  uint8_t temp[128];
  size_t offset = 0U;
  while (offset < len) {
    size_t n = len - offset;
    if (n > sizeof(temp)) n = sizeof(temp);
    for (size_t i = 0U; i < n; i++) temp[i] = data[offset + i] ^ mask[(offset + i) % 4U];
    if (g_wsClient.write(temp, n) != n) return false;
    offset += n;
  }
  return true;
}

static bool ws_send_text(const char* text) {
  return ws_send_frame(0x01U, (const uint8_t*)text, strlen(text));
}

static void ws_register_device(void) {
  char json[256];
  snprintf(json, sizeof(json),
           "{\"type\":\"REGISTER_DEVICE\",\"hubId\":\"%s\",\"secretKey\":\"%s\"}",
           DEVICE_HUB_ID, DEVICE_SECRET_KEY);
  Serial.print("[WS] REGISTER=");
  Serial.println(ws_send_text(json) ? "SENT" : "FAIL");
}

static void ws_send_imu_stream(void) {
  if (!g_wsConnected || !g_wsRegistered) return;
  char json[256];
  snprintf(json, sizeof(json),
           "{\"type\":\"DEVICE_IMU_STREAM\",\"hubId\":\"%s\","
           "\"yaw\":0.00,\"pitch\":0.00,\"roll\":0.00,\"secretKey\":\"%s\"}",
           DEVICE_HUB_ID, DEVICE_SECRET_KEY);
  if (!ws_send_text(json)) {
    g_wsConnected  = false;
    g_wsRegistered = false;
  }
}

static bool ws_connect(void) {
  if (WiFi.status() != WL_CONNECTED || g_isUploadingAudio) return false;

  g_wsClient.stop();
  g_wsConnected  = false;
  g_wsRegistered = false;

  IPAddress serverIp;
  if (!WiFi.hostByName(SERVER_HOST_STR, serverIp)) {
    Serial.print("[WS] LOI DNS: khong phan giai duoc ");
    Serial.println(SERVER_HOST_STR);
    return false;
  }

  configure_tls(g_wsClient);
  g_wsClient.setTimeout(8000);
  if (!g_wsClient.connect(SERVER_HOST_STR, SERVER_PORT_NUM)) {
    Serial.print("[WS] Ket noi TLS that bai -> ");
    Serial.print(SERVER_HOST_STR);
    Serial.print(" (");
    Serial.print(serverIp);
    Serial.print(") | FreeHeap=");
    Serial.println(ESP.getFreeHeap());
    return false;
  }

  char key[40];
  if (!ws_make_key(key, sizeof(key))) {
    g_wsClient.stop();
    return false;
  }

  g_wsClient.print("GET / HTTP/1.1\r\n");
  g_wsClient.print("Host: ");
  g_wsClient.print(SERVER_HOST_STR);
  g_wsClient.print("\r\n");
  g_wsClient.print("Upgrade: websocket\r\n");
  g_wsClient.print("Connection: Upgrade\r\n");
  g_wsClient.print("Sec-WebSocket-Version: 13\r\n");
  g_wsClient.print("Sec-WebSocket-Key: ");
  g_wsClient.print(key);
  g_wsClient.print("\r\n");
  g_wsClient.print("X-Pinggy-No-Screen: true\r\n");
  g_wsClient.print("User-Agent: ESP32S3-2GUIDE/1.0\r\n\r\n");

  uint32_t startMs = millis();
  while (!g_wsClient.available() && (millis() - startMs) < 10000UL) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (!g_wsClient.available()) {
    Serial.println("[WS] Handshake timeout.");
    g_wsClient.stop();
    return false;
  }

  String status = g_wsClient.readStringUntil('\n');
  status.trim();
  if (status.indexOf("101") < 0) {
    Serial.print("[WS] Handshake fail: ");
    Serial.println(status);
    g_wsClient.stop();
    return false;
  }

  while (g_wsClient.connected()) {
    String line = g_wsClient.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) break;
  }

  g_wsConnected = true;
  Serial.println("[WS] CONNECTED OK -> Pinggy");
  ws_register_device();
  return true;
}

static void ws_handle_text(const char* text) {
  Serial.print("[WS RX] ");
  Serial.println(text);

  if (strstr(text, "DEVICE_REGISTERED") != nullptr) {
    g_wsRegistered = true;
    Serial.println("[WS] DEVICE VERIFIED");
  }
  if (strstr(text, "DEVICE_AUTH_FAILED") != nullptr) {
    g_wsRegistered = false;
    Serial.println("[WS] AUTH FAILED");
  }
  if (strstr(text, "START_RECORD") != nullptr ||
      strstr(text, "RECORD_AUDIO") != nullptr ||
      strstr(text, "TRIGGER_MIC") != nullptr ||
      strstr(text, "ASK_AI") != nullptr ||
      strstr(text, "VOICE_START") != nullptr) {
    Serial.println("[WEB -> ESP32] Nhan lenh thu am tu Web!");
    g_wsTriggerRecord = true;
  }
}

static void ws_process(void) {
  if (!g_wsClient.connected()) {
    g_wsConnected  = false;
    g_wsRegistered = false;
    return;
  }
  if (g_wsClient.available() < 2) return;

  uint8_t first[2];
  if (!ws_read_exact(first, 2U, 500U)) return;

  uint8_t  opcode = first[0] & 0x0FU;
  bool     masked = (first[1] & 0x80U) != 0U;
  uint64_t length = first[1] & 0x7FU;

  if (length == 126U) {
    uint8_t ext[2];
    if (!ws_read_exact(ext, 2U, 500U)) return;
    length = ((uint64_t)ext[0] << 8) | ext[1];
  } else if (length == 127U) {
    uint8_t ext[8];
    if (!ws_read_exact(ext, 8U, 500U)) return;
    length = 0U;
    for (int i = 0; i < 8; i++) length = (length << 8) | ext[i];
  }

  if (length > 4096U) {
    g_wsClient.stop();
    g_wsConnected  = false;
    g_wsRegistered = false;
    return;
  }

  uint8_t mask[4] = { 0U, 0U, 0U, 0U };
  if (masked && !ws_read_exact(mask, 4U, 500U)) return;
  if (!ws_read_exact(g_wsPayload, (size_t)length, 3000U)) return;
  if (masked) {
    for (size_t i = 0U; i < (size_t)length; i++) g_wsPayload[i] ^= mask[i % 4U];
  }
  g_wsPayload[length] = '\0';

  if (opcode == 0x01U) {
    ws_handle_text((const char*)g_wsPayload);
  } else if (opcode == 0x08U) {
    g_wsClient.stop();
    g_wsConnected  = false;
    g_wsRegistered = false;
  } else if (opcode == 0x09U) {
    ws_send_frame(0x0AU, g_wsPayload, (size_t)length);
  }
}

static void ws_bg_task(void* arg) {
  (void)arg;
  uint32_t lastReconnectMs = 0U;
  uint32_t lastHeartbeatMs = 0U;
  uint32_t lastImuStreamMs = 0U;

  for (;;) {
    if (g_isUploadingAudio) {
      if (g_wsClient.connected() || g_wsConnected || g_wsRegistered) {
        g_wsClient.stop();
        g_wsConnected  = false;
        g_wsRegistered = false;
      }
      vTaskDelay(pdMS_TO_TICKS(25));
      continue;
    }

    if (WiFi.status() == WL_CONNECTED) {
      uint32_t nowMs = millis();
      g_wsTaskInNetCall = true;
      if (!g_wsClient.connected()) {
        g_wsConnected  = false;
        g_wsRegistered = false;
        if ((nowMs - lastReconnectMs) >= WS_RECONNECT_INTERVAL_MS) {
          lastReconnectMs = nowMs;
          ws_connect();
        }
      } else {
        g_wsConnected = true;
        ws_process();
        if (g_wsRegistered && (nowMs - lastImuStreamMs) >= 3000UL) {
          lastImuStreamMs = nowMs;
          ws_send_imu_stream();
        }
        if (g_wsRegistered && (nowMs - lastHeartbeatMs) >= WS_HEARTBEAT_INTERVAL_MS) {
          lastHeartbeatMs = nowMs;
          ws_send_frame(0x09U, (const uint8_t*)"ping", 4U);
        }
      }
      g_wsTaskInNetCall = false;
    } else {
      g_wsClient.stop();
      g_wsConnected  = false;
      g_wsRegistered = false;
    }

    vTaskDelay(pdMS_TO_TICKS(15));
  }
}

static void ws_start_bg_task(void) {
  if (!LEGACY_WEBSOCKET_ENABLED) return;
  if (g_wsTaskHandle == nullptr) {
    xTaskCreatePinnedToCore(ws_bg_task, "ws_bg_task", WS_TASK_STACK_BYTES, nullptr, 1, &g_wsTaskHandle, 0);
  }
}

static bool net_write_all(WiFiClient& client, const uint8_t* data, size_t length) {
  size_t sent = 0U;
  uint32_t lastProgressMs = millis();
  while (sent < length) {
    if (!client.connected() || g_aiStopRequested) return false;
    size_t amount = length - sent;
    if (amount > 16384U) amount = 16384U;
    size_t written = client.write(data + sent, amount);
    if (written > 0U) {
      sent += written;
      lastProgressMs = millis();
      yield();
    } else {
      if ((millis() - lastProgressMs) > 15000UL) return false;
      delay(2);
    }
  }
  return true;
}

static bool net_write_http_chunk(WiFiClient& client, const uint8_t* data, size_t length) {
  if (length == 0U) return true;
  char hexHdr[16];
  int hdrLen = snprintf(hexHdr, sizeof(hexHdr), "%X\r\n", (unsigned int)length);
  if (hdrLen <= 0) return false;
  return net_write_all(client, (const uint8_t*)hexHdr, (size_t)hdrLen) &&
         net_write_all(client, data, length) &&
         net_write_all(client, (const uint8_t*)"\r\n", 2U);
}

static bool net_read_exact(WiFiClient& client, uint8_t* data, size_t length, uint32_t timeoutMs) {
  size_t received = 0U;
  uint32_t lastMs = millis();
  while (received < length) {
    if (client.available()) {
      int n = client.read(data + received, length - received);
      if (n > 0) {
        received += (size_t)n;
        lastMs = millis();
      }
    } else {
      if (!client.connected() || (millis() - lastMs) > timeoutMs) return false;
      delay(1);
    }
  }
  return true;
}

static size_t net_read_chunked_audio(WiFiClient& client, uint8_t* output, size_t maxSize) {
  size_t total = 0U;
  while (client.connected() || client.available()) {
    String line = client.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;
    size_t chunkSize = 0;
    if (!twoguide::parseChunkSize(line.c_str(), line.length(), chunkSize)) return 0U;
    if (chunkSize == 0U) {
      // Tieu thu CRLF/trailer cuoi chunked de tai su dung socket keep-alive
      uint32_t tailMs = millis();
      while (client.available() == 0 && client.connected() && (millis() - tailMs) < 100UL) delay(1);
      if (client.available() > 0) {
        String trailer = client.readStringUntil('\n');
        trailer.trim();
        while (trailer.length() > 0 && (client.available() > 0 || client.connected())) {
          trailer = client.readStringUntil('\n');
          trailer.trim();
        }
      }
      break;
    }
    if (chunkSize > maxSize - total) return 0U;
    if (!net_read_exact(client, output + total, chunkSize, 30000UL)) return 0U;
    total += chunkSize;
    uint8_t crlf[2];
    if (!net_read_exact(client, crlf, 2U, 5000UL)) return 0U;
    if (crlf[0] != '\r' || crlf[1] != '\n') return 0U;
  }
  return total;
}

static uint8_t* net_read_http_body(WiFiClient& client, int contentLength, bool chunked,
                                   size_t maxBytes, size_t* outSize) {
  if (outSize != nullptr) *outSize = 0U;
  uint8_t* buf = nullptr;
  size_t size  = 0U;

  if (contentLength > 0 && (size_t)contentLength <= maxBytes) {
    buf = (uint8_t*)ps_malloc((size_t)contentLength + 1U);
    if (buf != nullptr && net_read_exact(client, buf, (size_t)contentLength, 60000UL)) {
      size = (size_t)contentLength;
    }
  } else if (chunked) {
    buf = (uint8_t*)ps_malloc(maxBytes + 1U);
    if (buf != nullptr) {
      size = net_read_chunked_audio(client, buf, maxBytes);
    }
  } else if (contentLength <= 0) {
    buf = (uint8_t*)ps_malloc(maxBytes + 1U);
    if (buf != nullptr) {
      uint32_t idleMs = millis();
      while ((client.connected() || client.available()) && size < maxBytes) {
        int avail = client.available();
        if (avail > 0) {
          size_t take = (size_t)avail;
          if (take > (maxBytes - size)) take = maxBytes - size;
          int n = client.read(buf + size, take);
          if (n > 0) {
            size += (size_t)n;
            idleMs = millis();
          }
        } else {
          if (!client.connected() || (millis() - idleMs) > 15000UL) break;
          delay(5);
        }
      }
    }
  }

  if (buf != nullptr) {
    buf[size] = '\0';
  }
  if (outSize != nullptr) *outSize = size;
  return buf;
}

static String url_decode_str(const String& input) {
  String output;
  output.reserve(input.length());
  for (size_t i = 0U; i < input.length(); i++) {
    char c = input[i];
    if (c == '%' && (i + 2U) < input.length()) {
      char hex[3] = { input[i + 1U], input[i + 2U], '\0' };
      output += (char)strtol(hex, nullptr, 16);
      i += 2U;
    } else if (c == '+') {
      output += ' ';
    } else {
      output += c;
    }
  }
  return output;
}



struct VoiceWifiSleepGuard {
  VoiceWifiSleepGuard() {
    WiFi.setSleep(false);
    WiFi.setTxPower((WiFi.RSSI() < -70) ? WIFI_POWER_19_5dBm : WIFI_POWER_17dBm);
  }
  ~VoiceWifiSleepGuard() {
    WiFi.setTxPower(WIFI_POWER_15dBm);
    WiFi.setSleep(true);
  }
};

static bool voice_is_json_response(const uint8_t* buf, size_t len, const String& contentType) {
  String ct = contentType;
  ct.toLowerCase();
  if (ct.indexOf("application/json") >= 0 || ct.indexOf("+json") >= 0) return true;
  for (size_t i = 0U; i < len && i < 32U; i++) {
    char c = (char)buf[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    return (c == '{' || c == '[');
  }
  return false;
}

static bool json_read_quoted_token(const char* buf, size_t len, size_t openQuoteIdx,
                                   size_t* closeQuoteIdxOut, String* unescapedOut,
                                   size_t maxCaptureBytes) {
  if (openQuoteIdx >= len || buf[openQuoteIdx] != '"') return false;
  if (unescapedOut != nullptr) *unescapedOut = "";
  size_t i = openQuoteIdx + 1U;
  while (i < len) {
    char c = buf[i];
    if (c == '"') {
      if (closeQuoteIdxOut != nullptr) *closeQuoteIdxOut = i;
      return true;
    }
    bool keep = (unescapedOut != nullptr) &&
                (maxCaptureBytes == 0U || unescapedOut->length() < maxCaptureBytes);
    if (c == '\\' && (i + 1U) < len) {
      char esc = buf[i + 1U];
      if (esc == 'u' && (i + 5U) < len) {
        if (keep) {
          char hex[5] = { buf[i + 2U], buf[i + 3U], buf[i + 4U], buf[i + 5U], '\0' };
          uint32_t cp = (uint32_t)strtoul(hex, nullptr, 16);
          if (cp < 0x80U) {
            *unescapedOut += (char)cp;
          } else if (cp < 0x800U) {
            *unescapedOut += (char)(0xC0U | (cp >> 6));
            *unescapedOut += (char)(0x80U | (cp & 0x3FU));
          } else {
            *unescapedOut += (char)(0xE0U | (cp >> 12));
            *unescapedOut += (char)(0x80U | ((cp >> 6) & 0x3FU));
            *unescapedOut += (char)(0x80U | (cp & 0x3FU));
          }
        }
        i += 6U;
        continue;
      }
      if (keep) {
        if (esc == '"' || esc == '\\' || esc == '/') *unescapedOut += esc;
        else if (esc == 'n') *unescapedOut += '\n';
        else if (esc == 'r') *unescapedOut += '\r';
        else if (esc == 't') *unescapedOut += '\t';
        else                 *unescapedOut += esc;
      }
      i += 2U;
      continue;
    }
    if (keep) *unescapedOut += c;
    i++;
  }
  return false;
}

static bool json_scan_key_strings(const char* json, size_t jsonLen, const char* targetKey,
                                  size_t* valStartOut, size_t* valRawLenOut, String* shortValOut,
                                  char multiOut[][256], size_t maxMulti, size_t* multiCountOut) {
  if (json == nullptr || targetKey == nullptr) return false;
  size_t i = 0U;
  size_t multiCount = (multiCountOut != nullptr) ? *multiCountOut : 0U;
  if (multiCount > maxMulti) multiCount = maxMulti;
  bool foundAny = false;

  while (i < jsonLen) {
    if (json[i] != '"') {
      i++;
      continue;
    }
    size_t keyEnd = i;
    String keyStr;
    if (!json_read_quoted_token(json, jsonLen, i, &keyEnd, &keyStr, 64U)) break;

    size_t j = keyEnd + 1U;
    while (j < jsonLen && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;

    if (j < jsonLen && json[j] == ':') {
      j++;
      while (j < jsonLen && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;
      if (j < jsonLen && json[j] == '"') {
        size_t valEnd = j;
        bool match = (keyStr.length() < 64U && keyStr.equals(targetKey));
        String captured;
        if (!json_read_quoted_token(json, jsonLen, j, &valEnd,
                                    match ? &captured : nullptr,
                                    match ? 2048U : 0U)) {
          break;
        }
        if (match) {
          if (multiOut != nullptr) {
            captured.trim();
            if (captured.length() > 0 && captured.length() < 255U && multiCount < maxMulti) {
              bool dup = false;
              for (size_t k = 0U; k < multiCount; k++) {
                if (strcmp(multiOut[k], captured.c_str()) == 0) {
                  dup = true;
                  break;
                }
              }
              if (!dup) {
                snprintf(multiOut[multiCount++], 256U, "%s", captured.c_str());
              }
            }
            foundAny = (multiCount > 0U);
          } else {
            if (valStartOut != nullptr)  *valStartOut  = j + 1U;
            if (valRawLenOut != nullptr) *valRawLenOut = valEnd - (j + 1U);
            if (shortValOut != nullptr)  *shortValOut  = captured;
            return true;
          }
        }
        i = valEnd + 1U;
        continue;
      }
    }
    i = keyEnd + 1U;
  }
  if (multiCountOut != nullptr) *multiCountOut = multiCount;
  return foundAny;
}

static bool json_find_string_span(const char* json, size_t jsonLen, const char* targetKey,
                                  size_t* valStartOut, size_t* valRawLenOut, String* shortValOut) {
  return json_scan_key_strings(json, jsonLen, targetKey,
                               valStartOut, valRawLenOut, shortValOut,
                               nullptr, 0U, nullptr);
}

static int32_t json_find_int_field(const char* json, size_t jsonLen, const char* targetKey, int32_t defaultVal) {
  if (json == nullptr || targetKey == nullptr) return defaultVal;
  size_t i = 0U;
  while (i < jsonLen) {
    if (json[i] != '"') {
      i++;
      continue;
    }
    size_t keyEnd = i;
    String keyStr;
    if (!json_read_quoted_token(json, jsonLen, i, &keyEnd, &keyStr, 64U)) break;

    size_t j = keyEnd + 1U;
    while (j < jsonLen && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;
    if (j < jsonLen && json[j] == ':') {
      j++;
      while (j < jsonLen && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;
      if (j < jsonLen && json[j] == '"') {
        size_t valEnd = j;
        if (!json_read_quoted_token(json, jsonLen, j, &valEnd, nullptr, 0U)) break;
        i = valEnd + 1U;
        continue;
      }
      if (keyStr.length() < 64U && keyStr.equals(targetKey) && j < jsonLen &&
          ((json[j] >= '0' && json[j] <= '9') || json[j] == '-')) {
        return (int32_t)strtol(json + j, nullptr, 10);
      }
    }
    i = keyEnd + 1U;
  }
  return defaultVal;
}

static bool json_find_bool_field(const char* json, size_t jsonLen, const char* targetKey, bool defaultVal) {
  if (json == nullptr || targetKey == nullptr) return defaultVal;
  size_t i = 0U;
  while (i < jsonLen) {
    if (json[i] != '"') { i++; continue; }
    size_t keyEnd = i;
    String keyStr;
    if (!json_read_quoted_token(json, jsonLen, i, &keyEnd, &keyStr, 64U)) break;
    size_t j = keyEnd + 1U;
    while (j < jsonLen && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;
    if (j < jsonLen && json[j] == ':') {
      j++;
      while (j < jsonLen && (json[j] == ' ' || json[j] == '\t' || json[j] == '\r' || json[j] == '\n')) j++;
      if (j < jsonLen && json[j] == '"') {
        size_t valEnd = j;
        if (!json_read_quoted_token(json, jsonLen, j, &valEnd, nullptr, 0U)) break;
        i = valEnd + 1U;
        continue;
      }
      if (keyStr.length() < 64U && keyStr.equals(targetKey)) {
        if (j + 4U <= jsonLen && memcmp(json + j, "true", 4U) == 0) return true;
        if (j + 5U <= jsonLen && memcmp(json + j, "false", 5U) == 0) return false;
      }
    }
    i = keyEnd + 1U;
  }
  return defaultVal;
}

static void voice_dump_json_summary(const char* json, size_t jsonLen) {
  Serial.println("[AI-JSON] Phan hoi JSON tu server:");
  size_t i = 0U;
  size_t printed = 0U;
  const size_t maxPrint = 1800U;
  while (i < jsonLen && printed < maxPrint) {
    if (json[i] == '"') {
      size_t endQ = i;
      if (!json_read_quoted_token(json, jsonLen, i, &endQ, nullptr, 0U)) break;
      size_t tokenBytes = (endQ - i) + 1U;
      if (tokenBytes > 220U) {
        size_t preview = 80U;
        Serial.write((const uint8_t*)(json + i), preview);
        Serial.print("...<");
        Serial.print((unsigned long)(tokenBytes - 2U));
        Serial.print("B>\"");
        printed += preview + 16U;
      } else {
        Serial.write((const uint8_t*)(json + i), tokenBytes);
        printed += tokenBytes;
      }
      i = endQ + 1U;
    } else {
      Serial.write((uint8_t)json[i]);
      printed++;
      i++;
    }
  }
  Serial.println();

  String qText, rText, latSummary;
  if (json_find_string_span(json, jsonLen, "transcribed_question", nullptr, nullptr, &qText) ||
      json_find_string_span(json, jsonLen, "question", nullptr, nullptr, &qText)) {
    if (qText.length() > 0) { Serial.print("[BAN NOI] "); Serial.println(qText); }
  }
  if (json_find_string_span(json, jsonLen, "reply_text", nullptr, nullptr, &rText) ||
      json_find_string_span(json, jsonLen, "answer", nullptr, nullptr, &rText) ||
      json_find_string_span(json, jsonLen, "reply", nullptr, nullptr, &rText)) {
    if (rText.length() > 0) { Serial.print("[AI TRA LOI] "); Serial.println(rText); }
  }
  if (json_find_string_span(json, jsonLen, "summary_text", nullptr, nullptr, &latSummary) && latSummary.length() > 0) {
    Serial.print("[AI-SERVER] ");
    Serial.println(latSummary);
  }
}

static bool voice_decode_base64_and_play(const char* rawSpan, size_t rawLen) {
  if (rawSpan == nullptr || rawLen < 32U) return false;

  // Bo qua tien to "data:audio/...;base64," neu co
  size_t startOff = 0U;
  size_t probeLimit = (rawLen < 72U) ? rawLen : 72U;
  for (size_t i = 0U; (i + 7U) <= probeLimit; i++) {
    if (memcmp(rawSpan + i, "base64,", 7) == 0) {
      startOff = i + 7U;
      break;
    }
  }

  size_t srcLen = rawLen - startOff;
  uint8_t* cleanB64 = (uint8_t*)ps_malloc(srcLen + 8U);
  if (cleanB64 == nullptr) {
    Serial.println("[AI] Thieu PSRAM de giai ma Base64 audio!");
    return false;
  }

  size_t cleanLen = 0U;
  const char* p = rawSpan + startOff;
  for (size_t i = 0U; i < srcLen; i++) {
    char c = p[i];
    if (c == '\\' && (i + 1U) < srcLen && p[i + 1U] == '/') {
      cleanB64[cleanLen++] = '/';
      i++;
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (c == '-') c = '+';
    else if (c == '_') c = '/';
    cleanB64[cleanLen++] = (uint8_t)c;
  }
  while ((cleanLen % 4U) != 0U) {
    cleanB64[cleanLen++] = '=';
  }

  size_t outCap = (cleanLen * 3U) / 4U + 16U;
  uint8_t* outBuf = (uint8_t*)ps_malloc(outCap);
  if (outBuf == nullptr) {
    free(cleanB64);
    Serial.println("[AI] Thieu PSRAM cho bo dem WAV giai ma!");
    return false;
  }

  size_t outLen = 0U;
  int rc = mbedtls_base64_decode(outBuf, outCap, &outLen, cleanB64, cleanLen);
  free(cleanB64);

  if (rc != 0 || outLen < 44U) {
    free(outBuf);
    Serial.print("[AI] Giai ma Base64 that bai (rc=");
    Serial.print(rc);
    Serial.print(", bytes=");
    Serial.print((unsigned long)outLen);
    Serial.println(").");
    return false;
  }

  Serial.print("[AI] Da giai ma Base64 audio: ");
  Serial.print((unsigned long)outLen);
  Serial.println(" bytes.");
  bool ok = spk_play_ai_audio(outBuf, outLen, "");
  free(outBuf);
  return ok;
}

static bool voice_parse_http_url(const String& url, bool* isHttpsOut, String* hostOut,
                                 uint16_t* portOut, String* pathOut) {
  String s = url;
  s.trim();
  bool isHttps = false;
  int schemeLen = 0;
  if (s.startsWith("https://")) {
    isHttps = true;
    schemeLen = 8;
  } else if (s.startsWith("http://")) {
    isHttps = false;
    schemeLen = 7;
  } else {
    return false;
  }

  String rest = s.substring(schemeLen);
  int slashPos = rest.indexOf('/');
  String hostPort = (slashPos >= 0) ? rest.substring(0, slashPos) : rest;
  String path     = (slashPos >= 0) ? rest.substring(slashPos) : "/";
  if (hostPort.length() == 0) return false;

  uint16_t port = isHttps ? 443U : 80U;
  String host   = hostPort;
  int colonPos  = hostPort.indexOf(':');
  if (colonPos > 0) {
    host = hostPort.substring(0, colonPos);
    int parsedPort = hostPort.substring(colonPos + 1).toInt();
    if (parsedPort > 0 && parsedPort <= 65535) port = (uint16_t)parsedPort;
  }

  if (isHttpsOut != nullptr) *isHttpsOut = isHttps;
  if (hostOut != nullptr)    *hostOut    = host;
  if (portOut != nullptr)    *portOut    = port;
  if (pathOut != nullptr)    *pathOut    = path;
  return true;
}

static bool voice_http_send_get_and_read_headers(WiFiClient& cli, const String& host, uint16_t port,
                                                   bool isHttps, const String& path, bool requestKeepAlive,
                                                   int* httpCodeOut, String* redirectOut, bool* serverClosedOut,
                                                   int* contentLengthOut, bool* chunkedOut, String* contentTypeOut) {
  if (httpCodeOut != nullptr)     *httpCodeOut     = 0;
  if (redirectOut != nullptr)     *redirectOut     = "";
  if (serverClosedOut != nullptr) *serverClosedOut = true;
  if (contentLengthOut != nullptr)*contentLengthOut = -1;
  if (chunkedOut != nullptr)      *chunkedOut      = false;
  if (contentTypeOut != nullptr)  *contentTypeOut  = "";

  cli.print("GET "); cli.print(path); cli.print(" HTTP/1.1\r\n");
  cli.print("Host: "); cli.print(host);
  if ((isHttps && port != 443U) || (!isHttps && port != 80U)) {
    cli.print(":"); cli.print(port);
  }
  cli.print("\r\n");
  cli.print("User-Agent: ESP32S3-2GUIDE/1.0\r\n");
  cli.print("Accept: audio/wav, audio/x-wav, audio/mpeg, */*\r\n");
  cli.print(requestKeepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");

  uint32_t waitMs = millis();
  while (!cli.available() && cli.connected() && (millis() - waitMs) < 25000UL) {
    delay(2);
  }
  if (!cli.available()) {
    cli.stop();
    return false;
  }

  String status = cli.readStringUntil('\n');
  status.trim();
  int httpCode = 0;
  int sp = status.indexOf(' ');
  if (sp >= 0) httpCode = status.substring(sp + 1, sp + 4).toInt();
  if (httpCodeOut != nullptr) *httpCodeOut = httpCode;

  String contentType = "";
  String location    = "";
  int contentLength  = -1;
  bool chunked       = false;
  bool srvClose      = !requestKeepAlive;

  while (cli.connected() || cli.available()) {
    String line = cli.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) break;

    String lower = line;
    lower.toLowerCase();
    if (lower.startsWith("content-type:")) {
      contentType = line.substring(line.indexOf(':') + 1);
      contentType.trim();
    } else if (lower.startsWith("content-length:")) {
      contentLength = line.substring(line.indexOf(':') + 1).toInt();
    } else if (lower.indexOf("transfer-encoding: chunked") >= 0) {
      chunked = true;
    } else if (lower.startsWith("connection:")) {
      if (lower.indexOf("close") >= 0) srvClose = true;
      else if (lower.indexOf("keep-alive") >= 0) srvClose = false;
    } else if (lower.startsWith("location:")) {
      location = line.substring(line.indexOf(':') + 1);
      location.trim();
    }
  }

  if (contentLength < 0 && !chunked) {
    srvClose = true;
  }
  if (serverClosedOut != nullptr)  *serverClosedOut  = srvClose;
  if (contentLengthOut != nullptr) *contentLengthOut = contentLength;
  if (chunkedOut != nullptr)       *chunkedOut       = chunked;
  if (contentTypeOut != nullptr)   *contentTypeOut   = contentType;

  if (httpCode == 301 || httpCode == 302 || httpCode == 303 || httpCode == 307 || httpCode == 308) {
    if (redirectOut != nullptr) *redirectOut = location;
    cli.stop();
    if (serverClosedOut != nullptr) *serverClosedOut = true;
    return false;
  }

  if (httpCode != 200) {
    cli.stop();
    if (serverClosedOut != nullptr) *serverClosedOut = true;
    return false;
  }
  return true;
}

static bool voice_http_fetch_on_client(WiFiClient& cli, const String& host, uint16_t port,
                                       bool isHttps, const String& path, bool requestKeepAlive,
                                       int* httpCodeOut, String* redirectOut, bool* serverClosedOut,
                                       uint8_t** bodyOut, size_t* bodySizeOut, String* contentTypeOut) {
  if (bodyOut != nullptr)     *bodyOut     = nullptr;
  if (bodySizeOut != nullptr) *bodySizeOut = 0U;

  int contentLength = -1;
  bool chunked      = false;
  bool srvClose     = true;
  if (!voice_http_send_get_and_read_headers(cli, host, port, isHttps, path, requestKeepAlive,
                                            httpCodeOut, redirectOut, &srvClose,
                                            &contentLength, &chunked, contentTypeOut)) {
    if (serverClosedOut != nullptr) *serverClosedOut = srvClose;
    return false;
  }

  size_t dlSize  = 0U;
  uint8_t* dlBuf = net_read_http_body(cli, contentLength, chunked, MAX_AI_AUDIO_BYTES, &dlSize);
  if (srvClose || dlBuf == nullptr || dlSize < 44U) {
    cli.stop();
    srvClose = true;
  }
  if (serverClosedOut != nullptr) *serverClosedOut = srvClose;

  if (dlBuf == nullptr || dlSize < 44U) {
    if (dlBuf != nullptr) free(dlBuf);
    return false;
  }

  if (bodyOut != nullptr)     *bodyOut     = dlBuf;
  else                        free(dlBuf);
  if (bodySizeOut != nullptr) *bodySizeOut = dlSize;
  return true;
}

static bool wav_rx_read_line_abortable(WiFiClient& cli, wav_stream_rx_ctx_t* ctx, String* out) {
  *out = "";
  uint32_t idleMs = millis();
  while (!ctx->abortRequested) {
    if (cli.available() > 0) {
      int ch = cli.read();
      if (ch < 0) continue;
      idleMs = millis();
      if (ch == '\n') {
        out->trim();
        return true;
      }
      if (ch != '\r' && out->length() < 64U) {
        *out += (char)ch;
      }
      continue;
    }
    if (!cli.connected() || (millis() - idleMs) > 25000UL) return false;
    vTaskDelay(pdMS_TO_TICKS(1));
  }
  return false;
}

static void wav_rx_commit(wav_stream_rx_ctx_t* ctx, size_t totalBytes) {
  taskENTER_CRITICAL(&g_wavStreamRxMux);
  ctx->bytesReady = totalBytes;
  taskEXIT_CRITICAL(&g_wavStreamRxMux);
}

static void voice_wav_rx_task(void* arg) {
  wav_stream_rx_ctx_t* ctx = (wav_stream_rx_ctx_t*)arg;
  WiFiClient* cli = ctx->client;
  size_t total    = 0U;
  bool ok         = false;

  if (cli != nullptr && ctx->buf != nullptr) {
    if (ctx->contentLength > 0 && (size_t)ctx->contentLength <= MAX_AI_AUDIO_BYTES) {
      size_t target = (size_t)ctx->contentLength;
      uint32_t idleMs = millis();
      while (total < target && !ctx->abortRequested) {
        int avail = cli->available();
        if (avail > 0) {
          size_t take = (size_t)avail;
          if (take > (target - total)) take = target - total;
          if (take > 8192U) take = 8192U;
          int n = cli->read(ctx->buf + total, take);
          if (n > 0) {
            total += (size_t)n;
            wav_rx_commit(ctx, total);
            idleMs = millis();
          }
        } else {
          if (!cli->connected() || (millis() - idleMs) > 25000UL) break;
          vTaskDelay(pdMS_TO_TICKS(1));
        }
      }
      ok = (total == target);
    } else if (ctx->chunked) {
      ok = true;
      bool sawTerminator = false;
      while (!ctx->abortRequested && (cli->connected() || cli->available())) {
        String line;
        if (!wav_rx_read_line_abortable(*cli, ctx, &line)) { ok = false; break; }
        if (line.length() == 0) continue;
        size_t chunkSize = 0;
        if (!twoguide::parseChunkSize(line.c_str(), line.length(), chunkSize)) { ok = false; break; }
        if (chunkSize == 0U) { sawTerminator = true; break; }
        if (chunkSize > MAX_AI_AUDIO_BYTES - total) { ok = false; break; }

        size_t chunkGot = 0U;
        uint32_t idleMs = millis();
        while (chunkGot < chunkSize && !ctx->abortRequested) {
          int avail = cli->available();
          if (avail > 0) {
            size_t take = (size_t)avail;
            if (take > (chunkSize - chunkGot)) take = chunkSize - chunkGot;
            if (take > 8192U) take = 8192U;
            int n = cli->read(ctx->buf + total, take);
            if (n > 0) {
              total    += (size_t)n;
              chunkGot += (size_t)n;
              wav_rx_commit(ctx, total);
              idleMs = millis();
            }
          } else {
            if (!cli->connected() || (millis() - idleMs) > 25000UL) { ok = false; break; }
            vTaskDelay(pdMS_TO_TICKS(1));
          }
        }
        if (!ok || ctx->abortRequested) { ok = false; break; }

        uint8_t crlf[2];
        size_t crGot = 0U;
        uint32_t crMs = millis();
        while (crGot < 2U && !ctx->abortRequested) {
          if (cli->available() > 0) {
            int n = cli->read(crlf + crGot, 2U - crGot);
            if (n > 0) crGot += (size_t)n;
          } else {
            if (!cli->connected() || (millis() - crMs) > 5000UL) { ok = false; break; }
            vTaskDelay(pdMS_TO_TICKS(1));
          }
        }
        if (crGot < 2U) { ok = false; break; }
        if (crlf[0] != '\r' || crlf[1] != '\n') { ok = false; break; }
      }
      ok = ok && sawTerminator && !ctx->abortRequested;
    } else {
      uint32_t idleMs = millis();
      while ((cli->connected() || cli->available()) && total < MAX_AI_AUDIO_BYTES && !ctx->abortRequested) {
        int avail = cli->available();
        if (avail > 0) {
          size_t take = (size_t)avail;
          if (take > (MAX_AI_AUDIO_BYTES - total)) take = MAX_AI_AUDIO_BYTES - total;
          if (take > 8192U) take = 8192U;
          int n = cli->read(ctx->buf + total, take);
          if (n > 0) {
            total += (size_t)n;
            wav_rx_commit(ctx, total);
            idleMs = millis();
          }
        } else {
          if (!cli->connected() || (millis() - idleMs) > 15000UL) break;
          vTaskDelay(pdMS_TO_TICKS(2));
        }
      }
      ok = (total >= 44U);
    }

    if (total <= MAX_AI_AUDIO_BYTES) {
      ctx->buf[total] = '\0';
    }
    cli->stop();
  }

  taskENTER_CRITICAL(&g_wavStreamRxMux);
  ctx->bytesReady = total;
  ctx->rxOk       = ok;
  ctx->rxDone     = true;
  taskEXIT_CRITICAL(&g_wavStreamRxMux);

  ctx->taskDone = true;
  vTaskDelete(nullptr);
}

static bool voice_http_get_on_client(WiFiClient& cli, const String& host, uint16_t port,
                                     bool isHttps, const String& path,
                                     int* httpCodeOut, String* redirectOut) {
  uint32_t dlStartMs = millis();
  String contentType;
  int contentLength = -1;
  bool chunked      = false;
  bool srvClose     = true;

  if (!voice_http_send_get_and_read_headers(cli, host, port, isHttps, path, false,
                                            httpCodeOut, redirectOut, &srvClose,
                                            &contentLength, &chunked, &contentType)) {
    if (httpCodeOut != nullptr && *httpCodeOut != 0 && *httpCodeOut != 200 &&
        *httpCodeOut != 301 && *httpCodeOut != 302 && *httpCodeOut != 303 &&
        *httpCodeOut != 307 && *httpCodeOut != 308) {
      Serial.print("[AI-DL] HTTP=");
      Serial.println(*httpCodeOut);
    }
    return false;
  }

  String ctLower = contentType;
  ctLower.toLowerCase();
  String pathLower = path;
  pathLower.toLowerCase();
  bool mayBeWav = (ctLower.indexOf("wav") >= 0 || pathLower.indexOf(".wav") >= 0);
  if (contentLength > (int)MAX_AI_AUDIO_BYTES) {
    Serial.println("[AI-DL] Audio exceeds the 4 MB limit."); cli.stop(); return false;
  }

  if (g_speakerReady && psramFound() && mayBeWav) {
    size_t allocBytes = (contentLength > 0 && (size_t)contentLength <= MAX_AI_AUDIO_BYTES)
                          ? ((size_t)contentLength + 1U)
                          : (MAX_AI_AUDIO_BYTES + 1U);
    uint8_t* dlBuf = (uint8_t*)ps_malloc(allocBytes);
    wav_stream_rx_ctx_t* rxCtx = (wav_stream_rx_ctx_t*)calloc(1U, sizeof(wav_stream_rx_ctx_t));

    if (dlBuf != nullptr && rxCtx != nullptr) {
      rxCtx->buf           = dlBuf;
      rxCtx->client        = &cli;
      rxCtx->contentLength = contentLength;
      rxCtx->chunked       = chunked;

      if (xTaskCreatePinnedToCore(voice_wav_rx_task, "wav_rx", 10240U, rxCtx, 1, nullptr, 0) == pdPASS) {
        size_t curBytes = 0U;
        bool curDone    = false;
        uint32_t waitMs = millis();

        while ((millis() - waitMs) < 15000UL) {
          cli_poll_serial();
          if (g_aiStopRequested) {
            rxCtx->abortRequested = true;
            break;
          }
          taskENTER_CRITICAL(&g_wavStreamRxMux);
          curBytes = rxCtx->bytesReady;
          curDone  = rxCtx->rxDone;
          taskEXIT_CRITICAL(&g_wavStreamRxMux);
          if (curBytes >= 512U || curDone) break;
          delay(2);
        }

        bool playOk = false;
        wav_info_t info;
        bool isValidWav = (curBytes >= 44U &&
                           memcmp(dlBuf, "RIFF", 4) == 0 &&
                           memcmp(dlBuf + 8, "WAVE", 4) == 0 &&
                           wav_parse_header_buffer_ex(dlBuf, curBytes, &info, false));

        if (isValidWav && !rxCtx->abortRequested) {
          size_t preBufTarget = (size_t)info.dataOffset + 10240U;
          while ((millis() - waitMs) < 15000UL && !curDone && curBytes < preBufTarget) {
            cli_poll_serial();
            if (g_aiStopRequested) {
              rxCtx->abortRequested = true;
              break;
            }
            taskENTER_CRITICAL(&g_wavStreamRxMux);
            curBytes = rxCtx->bytesReady;
            curDone  = rxCtx->rxDone;
            taskEXIT_CRITICAL(&g_wavStreamRxMux);
            delay(2);
          }

          Serial.print("[AI-DL] Stream WAV truoc ");
          Serial.print((unsigned long)curBytes);
          Serial.print(" B sau ");
          Serial.print(millis() - dlStartMs);
          Serial.print("ms | Tong=");
          if (contentLength > 0) Serial.print((long)contentLength); else Serial.print("?");
          Serial.println(" B");

          if (!rxCtx->abortRequested) {
            playOk = spk_play_wav_core_44100(dlBuf, curBytes, info, rxCtx);
          }
        } else if (!rxCtx->abortRequested) {
          while (!curDone && (millis() - waitMs) < 30000UL) {
            cli_poll_serial();
            if (g_aiStopRequested) {
              rxCtx->abortRequested = true;
              break;
            }
            taskENTER_CRITICAL(&g_wavStreamRxMux);
            curBytes = rxCtx->bytesReady;
            curDone  = rxCtx->rxDone;
            taskEXIT_CRITICAL(&g_wavStreamRxMux);
            delay(5);
          }
          if (curBytes >= 44U && !rxCtx->abortRequested) {
            playOk = spk_play_ai_audio(dlBuf, curBytes, contentType);
          }
        }

        rxCtx->abortRequested = true;
        while (!rxCtx->taskDone) {
          delay(5);
        }
        Serial.print("[AI-DL] Hoan tat nhan ");
        Serial.print((unsigned long)rxCtx->bytesReady);
        Serial.print(" bytes trong ");
        Serial.print(millis() - dlStartMs);
        Serial.println("ms");

        const bool receivedOk = rxCtx->rxOk;
        free(rxCtx);
        free(dlBuf);
        return playOk && receivedOk && !g_aiUserAborted;
      }
    }

    if (rxCtx != nullptr) free(rxCtx);
    if (dlBuf != nullptr) free(dlBuf);
  }

  size_t dlSize  = 0U;
  uint8_t* dlBuf = net_read_http_body(cli, contentLength, chunked, MAX_AI_AUDIO_BYTES, &dlSize);
  cli.stop();

  if (dlBuf == nullptr || dlSize < 44U) {
    if (dlBuf != nullptr) free(dlBuf);
    return false;
  }

  Serial.print("[AI-DL] Da tai ");
  Serial.print((unsigned long)dlSize);
  Serial.print(" bytes trong ");
  Serial.print(millis() - dlStartMs);
  Serial.print("ms | Type=");
  Serial.println(contentType);

  bool playOk = spk_play_ai_audio(dlBuf, dlSize, contentType);
  free(dlBuf);
  return playOk;
}

static bool voice_http_get_and_play_once(const String& fullUrl, int* httpCodeOut, String* redirectOut) {
  if (httpCodeOut != nullptr) *httpCodeOut = 0;
  if (redirectOut != nullptr) *redirectOut = "";

  bool isHttps = true;
  String host, path;
  uint16_t port = 443U;
  if (!voice_parse_http_url(fullUrl, &isHttps, &host, &port, &path)) {
    Serial.print("[AI-DL] URL khong hop le: ");
    Serial.println(fullUrl);
    return false;
  }

  Serial.print("[AI-DL] GET ");
  Serial.println(fullUrl);

  WiFiClient       plainClient;
  WiFiClientSecure secureClient;
  WiFiClient*      netPtr = nullptr;

  if (isHttps) {
    configure_tls(secureClient);
    secureClient.setNoDelay(true);
    secureClient.setTimeout(30000);
    if (!secureClient.connect(host.c_str(), port)) {
      Serial.println("[AI-DL] Ket noi TLS tai audio that bai!");
      return false;
    }
    netPtr = &secureClient;
  } else {
    plainClient.setNoDelay(true);
    plainClient.setTimeout(30000);
    if (!plainClient.connect(host.c_str(), port)) {
      Serial.println("[AI-DL] Ket noi HTTP tai audio that bai!");
      return false;
    }
    netPtr = &plainClient;
  }

  return voice_http_get_on_client(*netPtr, host, port, isHttps, path, httpCodeOut, redirectOut);
}

static bool voice_download_with_redirects(const String& initialUrl, int* finalHttpOut) {
  String curUrl = initialUrl;
  String base   = String("https://") + SERVER_HOST_STR;
  if (SERVER_PORT_NUM != 443U) {
    base += ":";
    base += String((unsigned long)SERVER_PORT_NUM);
  }

  for (int hop = 0; hop < 3; hop++) {
    int code = 0;
    String redir;
    if (voice_http_get_and_play_once(curUrl, &code, &redir)) {
      if (finalHttpOut != nullptr) *finalHttpOut = code;
      return true;
    }
    if (finalHttpOut != nullptr) *finalHttpOut = code;
    if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) && redir.length() > 0) {
      if (redir.startsWith("/")) curUrl = base + redir;
      else                         curUrl = redir;
      continue;
    }
    return false;
  }
  return false;
}

static bool voice_download_and_play_url(const String& rawAudioRef) {
  String ref = rawAudioRef;
  ref.trim();
  if (ref.length() == 0) return false;

  String base = String("https://") + SERVER_HOST_STR;
  if (SERVER_PORT_NUM != 443U) {
    base += ":";
    base += String((unsigned long)SERVER_PORT_NUM);
  }

  int httpCode = 0;
  if (ref.startsWith("http://") || ref.startsWith("https://")) {
    return voice_download_with_redirects(ref, &httpCode);
  }
  if (ref.startsWith("/")) {
    return voice_download_with_redirects(base + ref, &httpCode);
  }

  // Ten file don le (vd "reply_123.wav") -> thu root, /uploads/, /audio/ neu 404
  static const char* const kPrefixes[3] = { "/", "/uploads/", "/audio/" };
  for (size_t i = 0U; i < 3U; i++) {
    httpCode = 0;
    if (voice_download_with_redirects(base + kPrefixes[i] + ref, &httpCode)) return true;
    if (httpCode != 404) break;
  }
  return false;
}

typedef enum {
  CHUNK_SLOT_EMPTY = 0,
  CHUNK_SLOT_READY,
  CHUNK_SLOT_FAIL
} chunk_slot_state_t;

typedef struct {
  char               urls[VOICE_MAX_PROGRESSIVE_CHUNKS][256];
  size_t             count;
  uint8_t*           bufs[VOICE_MAX_PROGRESSIVE_CHUNKS];
  size_t             sizes[VOICE_MAX_PROGRESSIVE_CHUNKS];
  char               mimeTypes[VOICE_MAX_PROGRESSIVE_CHUNKS][48];
  chunk_slot_state_t states[VOICE_MAX_PROGRESSIVE_CHUNKS];
  volatile bool      abortRequested;
  volatile bool      taskDone;
} chunk_prefetch_ctx_t;

static void voice_prefetch_resolve_abs(const String& rawRef, String& outUrl) {
  String base = String("https://") + SERVER_HOST_STR;
  if (SERVER_PORT_NUM != 443U) {
    base += ":";
    base += String((unsigned long)SERVER_PORT_NUM);
  }
  if (rawRef.startsWith("http://") || rawRef.startsWith("https://")) {
    outUrl = rawRef;
  } else if (rawRef.startsWith("/")) {
    outUrl = base + rawRef;
  } else {
    outUrl = base + "/" + rawRef;
  }
}

static void voice_chunk_prefetch_task(void* arg) {
  chunk_prefetch_ctx_t* ctx = (chunk_prefetch_ctx_t*)arg;
  WiFiClientSecure* secCli  = new WiFiClientSecure();
  WiFiClient*       plnCli  = new WiFiClient();
  String curHost            = "";
  uint16_t curPort          = 0U;
  bool curHttps             = true;

  for (size_t idx = 0U; idx < ctx->count && !ctx->abortRequested; idx++) {
    String url;
    voice_prefetch_resolve_abs(String(ctx->urls[idx]), url);

    uint8_t* dlBuf = nullptr;
    size_t dlSize  = 0U;
    String dlType;
    uint32_t maxRetryMs = (idx > 0U) ? 18000UL : 4000UL;
    uint32_t waitStart  = millis();
    int redirectHops    = 0;

    while (!ctx->abortRequested) {
      bool isHttps = true;
      String host, path;
      uint16_t port = 443U;
      if (!voice_parse_http_url(url, &isHttps, &host, &port, &path)) break;

      WiFiClient* activeCli = isHttps ? (WiFiClient*)secCli : (WiFiClient*)plnCli;
      bool needConnect = (!activeCli->connected() || curHttps != isHttps ||
                          curPort != port || !curHost.equalsIgnoreCase(host));
      if (needConnect) {
        activeCli->stop();
        if (isHttps) {
          configure_tls(*secCli);
          secCli->setNoDelay(true);
          secCli->setTimeout(25000);
          if (!secCli->connect(host.c_str(), port)) {
            if ((millis() - waitStart) >= maxRetryMs) break;
            vTaskDelay(pdMS_TO_TICKS(180));
            continue;
          }
        } else {
          plnCli->setNoDelay(true);
          plnCli->setTimeout(25000);
          if (!plnCli->connect(host.c_str(), port)) {
            if ((millis() - waitStart) >= maxRetryMs) break;
            vTaskDelay(pdMS_TO_TICKS(180));
            continue;
          }
        }
        curHost  = host;
        curPort  = port;
        curHttps = isHttps;
      }

      int httpCode   = 0;
      bool srvClose  = true;
      String redir;
      bool ok = voice_http_fetch_on_client(*activeCli, host, port, isHttps, path, true,
                                           &httpCode, &redir, &srvClose,
                                           &dlBuf, &dlSize, &dlType);
      if (srvClose) {
        activeCli->stop();
      }
      if (ok && dlBuf != nullptr && dlSize >= 44U) {
        break;
      }
      if (dlBuf != nullptr) { free(dlBuf); dlBuf = nullptr; dlSize = 0U; }

      if ((httpCode == 301 || httpCode == 302 || httpCode == 303 || httpCode == 307 || httpCode == 308) &&
          redir.length() > 0 && redirectHops < 3) {
        redirectHops++;
        voice_prefetch_resolve_abs(redir, url);
        continue;
      }

      // Cho server dang sinh TTS chunk tiep theo (202/404/425/503 hoac 0 khi socket cu het han)
      if ((httpCode == 0 || httpCode == 202 || httpCode == 404 || httpCode == 425 || httpCode == 503) &&
          (millis() - waitStart) < maxRetryMs) {
        vTaskDelay(pdMS_TO_TICKS(180));
        continue;
      }
      break;
    }

    taskENTER_CRITICAL(&g_chunkMux);
    if (!ctx->abortRequested && dlBuf != nullptr && dlSize >= 44U) {
      ctx->bufs[idx]   = dlBuf;
      ctx->sizes[idx]  = dlSize;
      snprintf(ctx->mimeTypes[idx], sizeof(ctx->mimeTypes[idx]), "%s", dlType.c_str());
      ctx->states[idx] = CHUNK_SLOT_READY;
      dlBuf            = nullptr;
    } else {
      ctx->states[idx] = CHUNK_SLOT_FAIL;
    }
    taskEXIT_CRITICAL(&g_chunkMux);

    if (dlBuf != nullptr) free(dlBuf);
  }

  secCli->stop();
  plnCli->stop();
  delete secCli;
  delete plnCli;
  ctx->taskDone = true;
  vTaskDelete(nullptr);
}

static voice_url_list_t* voice_alloc_url_list(void) {
  void* p = psramFound() ? ps_malloc(sizeof(voice_url_list_t)) : malloc(sizeof(voice_url_list_t));
  if (p != nullptr) {
    memset(p, 0, sizeof(voice_url_list_t));
  }
  return (voice_url_list_t*)p;
}

__attribute__((noinline)) static bool voice_play_progressive_chunks(const voice_url_list_t* urlList, uint32_t tNetStartMs) {
  if (urlList == nullptr || urlList->count == 0U) return false;
  size_t count = urlList->count;
  if (count == 1U) {
    return voice_download_and_play_url(String(urlList->urls[0]));
  }

  chunk_prefetch_ctx_t* ctx = (chunk_prefetch_ctx_t*)calloc(1U, sizeof(chunk_prefetch_ctx_t));
  if (ctx == nullptr) {
    return voice_download_and_play_url(String(urlList->urls[0]));
  }

  if (count > VOICE_MAX_PROGRESSIVE_CHUNKS) count = VOICE_MAX_PROGRESSIVE_CHUNKS;
  ctx->count = count;
  for (size_t i = 0U; i < count; i++) {
    snprintf(ctx->urls[i], sizeof(ctx->urls[i]), "%s", urlList->urls[i]);
    ctx->states[i] = CHUNK_SLOT_EMPTY;
  }

  g_aiUserAborted = false;
  Serial.print("[AI-CHUNK] Tai song song ");
  Serial.print((unsigned long)count);
  Serial.println(" phan (Keep-Alive Core 0 + Phat Core 1)...");

  if (xTaskCreatePinnedToCore(voice_chunk_prefetch_task, "chunk_dl", 12288U, ctx, 1, nullptr, 0) != pdPASS) {
    free(ctx);
    return voice_download_and_play_url(String(urlList->urls[0]));
  }

  bool anyPlayed = false;
  for (size_t idx = 0U; idx < count; idx++) {
    uint32_t waitMs = millis();
    chunk_slot_state_t st = CHUNK_SLOT_EMPTY;

    while ((millis() - waitMs) < 26000UL) {
      cli_poll_serial();
      if (g_aiUserAborted || g_aiStopRequested) {
        ctx->abortRequested = true;
        break;
      }
      taskENTER_CRITICAL(&g_chunkMux);
      st = ctx->states[idx];
      taskEXIT_CRITICAL(&g_chunkMux);
      if (st != CHUNK_SLOT_EMPTY) break;
      delay(8);
    }

    if (ctx->abortRequested || st != CHUNK_SLOT_READY) {
      if (st == CHUNK_SLOT_FAIL) {
        Serial.print("[AI-CHUNK] Bo qua phan ");
        Serial.println((unsigned long)(idx + 1U));
      }
      break;
    }

    uint8_t* playBuf = nullptr;
    size_t playSz    = 0U;
    char mimeBuf[48] = "";
    taskENTER_CRITICAL(&g_chunkMux);
    playBuf = ctx->bufs[idx];
    playSz  = ctx->sizes[idx];
    snprintf(mimeBuf, sizeof(mimeBuf), "%s", ctx->mimeTypes[idx]);
    ctx->bufs[idx] = nullptr;
    taskEXIT_CRITICAL(&g_chunkMux);

    if (playBuf != nullptr && playSz >= 44U) {
      if (idx == 0U && tNetStartMs > 0U) {
        Serial.print("[AI-TIMER] First-Sound ESP=");
        Serial.print(millis() - tNetStartMs);
        Serial.println("ms");
      }
      Serial.print("[AI-CHUNK] Phat phan ");
      Serial.print((unsigned long)(idx + 1U));
      Serial.print("/");
      Serial.print((unsigned long)count);
      Serial.print(" (");
      Serial.print((unsigned long)playSz);
      Serial.println(" B)");

      if (spk_play_ai_audio(playBuf, playSz, String(mimeBuf))) {
        anyPlayed = true;
      }
      free(playBuf);
    }

    if (g_aiUserAborted || g_aiStopRequested) {
      ctx->abortRequested = true;
      break;
    }
  }

  ctx->abortRequested = true;
  while (!ctx->taskDone) {
    delay(15);
  }

  taskENTER_CRITICAL(&g_chunkMux);
  for (size_t i = 0U; i < count; i++) {
    if (ctx->bufs[i] != nullptr) {
      free(ctx->bufs[i]);
      ctx->bufs[i] = nullptr;
    }
  }
  taskEXIT_CRITICAL(&g_chunkMux);
  free(ctx);

  return anyPlayed;
}

static void voice_append_unique_url(const String& candidate, voice_url_list_t* listOut) {
  if (listOut == nullptr) return;
  String c = candidate;
  c.trim();
  if (c.length() == 0 || c.length() >= 255 || listOut->count >= VOICE_MAX_PROGRESSIVE_CHUNKS) return;
  for (size_t i = 0U; i < listOut->count; i++) {
    if (strcmp(listOut->urls[i], c.c_str()) == 0) return;
  }
  snprintf(listOut->urls[listOut->count], 256U, "%s", c.c_str());
  listOut->count++;
}

static size_t voice_extract_progressive_chunks(const uint8_t* jsonBytes, size_t jsonLen,
                                               voice_url_list_t* listOut, bool resetList) {
  if (listOut == nullptr) return 0U;
  if (resetList) {
    listOut->count = 0U;
  }
  const char* json = (const char*)jsonBytes;
  size_t startCount = listOut->count;

  String primaryUrl;
  if (json_find_string_span(json, jsonLen, "audio_wav_url", nullptr, nullptr, &primaryUrl)) {
    voice_append_unique_url(primaryUrl, listOut);
  }

  json_scan_key_strings(json, jsonLen, "wav_url", nullptr, nullptr, nullptr,
                        listOut->urls, VOICE_MAX_PROGRESSIVE_CHUNKS, &listOut->count);

  String nextUrl;
  if (json_find_string_span(json, jsonLen, "next_chunk_url", nullptr, nullptr, &nextUrl)) {
    voice_append_unique_url(nextUrl, listOut);
  }

  // Neu server khai bao total_chunks > so URL liet ke va URL dau co dang *_p1.wav -> tao tiep _p2.._pN
  size_t added = listOut->count - startCount;
  int32_t totalChunks = json_find_int_field(json, jsonLen, "total_chunks", (int32_t)added);
  if (totalChunks > (int32_t)added && added > 0U && totalChunks <= (int32_t)VOICE_MAX_PROGRESSIVE_CHUNKS) {
    String first = String(listOut->urls[startCount]);
    int pIdx = first.lastIndexOf("_p1.wav");
    if (pIdx >= 0) {
      String prefix = first.substring(0, pIdx);
      String suffix = first.substring(pIdx + 3); // ".wav..."
      for (int32_t n = 2; n <= totalChunks; n++) {
        voice_append_unique_url(prefix + "_p" + String(n) + suffix, listOut);
      }
    }
  }
  return listOut->count;
}

static bool voice_extract_json_audio_target(const uint8_t* jsonBytes, size_t jsonLen,
                                            size_t* b64StartOut, size_t* b64LenOut,
                                            String* urlOut) {
  const char* json = (const char*)jsonBytes;
  if (b64StartOut != nullptr) *b64StartOut = 0U;
  if (b64LenOut != nullptr)   *b64LenOut   = 0U;
  if (urlOut != nullptr)      *urlOut      = "";

  static const char* const kBase64Keys[] = {
    "audio_base64", "wav_base64", "mp3_base64", "reply_audio_base64",
    "audioBase64", "wavBase64", "mp3Base64", "replyAudioBase64",
    "tts_base64", "ttsBase64", "audio_data", "audioData"
  };
  for (size_t i = 0U; i < (sizeof(kBase64Keys) / sizeof(kBase64Keys[0])); i++) {
    size_t sp = 0U, sl = 0U;
    if (json_find_string_span(json, jsonLen, kBase64Keys[i], &sp, &sl, nullptr) && sl >= 32U) {
      if (b64StartOut != nullptr) *b64StartOut = sp;
      if (b64LenOut != nullptr)   *b64LenOut   = sl;
      return true;
    }
  }

  static const char* const kUrlKeys[] = {
    "audio_wav_url", "wav_url", "next_chunk_url",
    "audio_url", "audioUrl", "reply_audio_url", "replyAudioUrl",
    "wavUrl", "tts_url", "ttsUrl",
    "output_audio_url", "outputAudioUrl", "voice_url", "voiceUrl",
    "audio_file_url", "audioFileUrl", "media_url", "mediaUrl",
    "mp3_url", "mp3Url", "file_url", "fileUrl",
    "audio_path", "audioPath", "reply_audio_file", "output_audio_file",
    "audio_file", "reply_audio", "replyAudio", "url"
  };
  for (size_t i = 0U; i < (sizeof(kUrlKeys) / sizeof(kUrlKeys[0])); i++) {
    String val;
    if (json_find_string_span(json, jsonLen, kUrlKeys[i], nullptr, nullptr, &val)) {
      val.trim();
      if (val.length() > 0) {
        if (urlOut != nullptr) *urlOut = val;
        return true;
      }
    }
  }

  static const char* const kAmbiguousKeys[] = { "audio", "wav" };
  for (size_t i = 0U; i < (sizeof(kAmbiguousKeys) / sizeof(kAmbiguousKeys[0])); i++) {
    size_t sp = 0U, sl = 0U;
    String shortPreview;
    if (json_find_string_span(json, jsonLen, kAmbiguousKeys[i], &sp, &sl, &shortPreview)) {
      shortPreview.trim();
      if (shortPreview.startsWith("http://") || shortPreview.startsWith("https://") ||
          shortPreview.startsWith("/") || shortPreview.endsWith(".wav") ||
          shortPreview.endsWith(".wave") || shortPreview.endsWith(".mp3")) {
        if (urlOut != nullptr) *urlOut = shortPreview;
        return true;
      }
      if (sl >= 64U) {
        if (b64StartOut != nullptr) *b64StartOut = sp;
        if (b64LenOut != nullptr)   *b64LenOut   = sl;
        return true;
      }
    }
  }
  return false;
}

static bool voice_is_text_stream_response(const String& contentType) {
  String ct = contentType;
  ct.toLowerCase();
  return (ct.indexOf("text/event-stream") >= 0 ||
          ct.indexOf("ndjson") >= 0 ||
          ct.indexOf("text/plain") >= 0);
}

static void voice_process_stream_line(const String& rawLine, voice_url_list_t* urlList,
                                      bool* streamAudioPlayedInOut) {
  String line = rawLine;
  line.trim();
  if (line.length() == 0 || line.startsWith(":")) return;
  if (line.startsWith("data:")) {
    line = line.substring(5);
    line.trim();
  }
  if (line.length() == 0 || line == "[DONE]") return;

  if (line.startsWith("{")) {
    const char* jPtr = line.c_str();
    size_t jLen      = line.length();
    String tok;
    if (json_find_string_span(jPtr, jLen, "delta", nullptr, nullptr, &tok) ||
        json_find_string_span(jPtr, jLen, "token", nullptr, nullptr, &tok) ||
        json_find_string_span(jPtr, jLen, "text_chunk", nullptr, nullptr, &tok) ||
        json_find_string_span(jPtr, jLen, "content", nullptr, nullptr, &tok)) {
      Serial.print(tok);
    } else {
      String rText;
      if (json_find_string_span(jPtr, jLen, "reply_text", nullptr, nullptr, &rText) ||
          json_find_string_span(jPtr, jLen, "text", nullptr, nullptr, &rText)) {
        Serial.print("[AI-STREAM] ");
        Serial.println(rText);
      }
    }

    voice_extract_progressive_chunks((const uint8_t*)jPtr, jLen, urlList, false);

    size_t b64Start = 0U, b64Len = 0U;
    String singleUrl;
    if (voice_extract_json_audio_target((const uint8_t*)jPtr, jLen, &b64Start, &b64Len, &singleUrl)) {
      if (singleUrl.length() > 0) {
        voice_append_unique_url(singleUrl, urlList);
      } else if (b64Len >= 32U && voice_decode_base64_and_play(jPtr + b64Start, b64Len)) {
        if (streamAudioPlayedInOut != nullptr) *streamAudioPlayedInOut = true;
      }
    }
  } else {
    Serial.print(line);
    Serial.print(" ");
  }
}

__attribute__((noinline)) static bool voice_handle_text_stream_and_play(WiFiClient& cli, bool chunked, uint32_t tNetStartMs) {
  Serial.println("[AI-STREAM] Dang nhan stream text tu server...");
  voice_url_list_t* urlList = voice_alloc_url_list();
  if (urlList == nullptr) {
    cli.stop();
    Serial.println("[AI-STREAM] Thieu bo nho cho danh sach chunk!");
    return false;
  }

  bool audioPlayed   = false;
  size_t chunkRemain = 0U;
  String lineAccum;
  lineAccum.reserve(512);
  uint32_t idleMs = millis();

  while (cli.connected() || cli.available()) {
    if (!cli.available()) {
      if ((millis() - idleMs) > 20000UL) break;
      delay(2);
      continue;
    }
    idleMs = millis();

    if (chunked && chunkRemain == 0U) {
      String hdr = cli.readStringUntil('\n');
      hdr.trim();
      if (hdr.length() == 0) continue;
      int semi = hdr.indexOf(';');
      if (semi >= 0) hdr = hdr.substring(0, semi);
      chunkRemain = (size_t)strtoul(hdr.c_str(), nullptr, 16);
      if (chunkRemain == 0U) break;
    }

    while (cli.available() && (!chunked || chunkRemain > 0U)) {
      int ch = cli.read();
      if (ch < 0) break;
      if (chunked) chunkRemain--;
      char c = (char)ch;
      if (c == '\n') {
        voice_process_stream_line(lineAccum, urlList, &audioPlayed);
        lineAccum = "";
      } else if (c != '\r' && lineAccum.length() < 8192U) {
        lineAccum += c;
      }
    }
    if (chunked && chunkRemain == 0U && cli.available() >= 2) {
      uint8_t crlf[2];
      cli.read(crlf, 2U);
    }
  }

  if (lineAccum.length() > 0) {
    voice_process_stream_line(lineAccum, urlList, &audioPlayed);
  }
  Serial.println();
  cli.stop();

  bool ok = true;
  if (urlList->count > 0U) {
    ok = voice_play_progressive_chunks(urlList, tNetStartMs);
  } else {
    Serial.println(audioPlayed ? "[AI-STREAM] Hoan tat phat audio tu stream." : "[AI-STREAM] Da nhan xong stream text (khong kem file audio).");
  }
  free(urlList);
  return ok;
}

struct SecureClientPtrGuard {
  WiFiClientSecure* ptr;
  explicit SecureClientPtrGuard(WiFiClientSecure* p) : ptr(p) {}
  void releaseAndFree(void) {
    if (ptr != nullptr) {
      ptr->stop();
      delete ptr;
      ptr = nullptr;
    }
  }
  ~SecureClientPtrGuard() {
    releaseAndFree();
  }
};



__attribute__((noinline)) static bool voice_read_response_and_play(WiFiClientSecure& client,
                                                                   SecureClientPtrGuard& clientGuard,
                                                                   uint32_t tNetStartMs,
                                                                   uint32_t tSentMs) {
  if (!client.available()) {
    if (!client.connected()) {
      Serial.println("[AI] Server dong ket noi khong gui phan hoi (0 byte) -> Kiem tra tunnel / port server!");
    } else {
      Serial.println("[AI] Het thoi gian cho phan hoi tu server (120s)!");
    }
    return false;
  }

  String status = client.readStringUntil('\n');
  status.trim();
  Serial.print("[AI] ");
  Serial.print(status);
  Serial.print(" (");
  Serial.print(millis() - tSentMs);
  Serial.println("ms)");
  int httpCode = 0;
  int pos = status.indexOf(' ');
  if (pos >= 0) httpCode = status.substring(pos + 1, pos + 4).toInt();

  String contentType = "";
  int contentLength  = -1;
  bool chunked       = false;
  bool serverClose   = false;
  String recognized  = "";
  String aiReply     = "";

  while (client.connected() || client.available()) {
    String line = client.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) break;

    String lower = line;
    lower.toLowerCase();
    if (lower.startsWith("content-type:")) {
      contentType = line.substring(line.indexOf(':') + 1);
      contentType.trim();
    } else if (lower.startsWith("content-length:")) {
      contentLength = line.substring(line.indexOf(':') + 1).toInt();
    } else if (lower.indexOf("transfer-encoding: chunked") >= 0) {
      chunked = true;
    } else if (lower.startsWith("connection:") && lower.indexOf("close") >= 0) {
      serverClose = true;
    } else if (lower.startsWith("x-recognized-text:")) {
      recognized = url_decode_str(line.substring(line.indexOf(':') + 1));
      recognized.trim();
    } else if (lower.startsWith("x-ai-reply:")) {
      aiReply = url_decode_str(line.substring(line.indexOf(':') + 1));
      aiReply.trim();
    }
  }

  if (contentLength <= 0 && !chunked) {
    serverClose = true;
  }

  Serial.print("[AI] HTTP=");
  Serial.print(httpCode);
  Serial.print(" | Type=");
  Serial.println(contentType);
  if (recognized.length() > 0) { Serial.print("[BAN NOI] "); Serial.println(recognized); }
  if (aiReply.length() > 0)    { Serial.print("[AI TRA LOI] "); Serial.println(aiReply); }

  if (httpCode != 200) {
    Serial.println("[AI] Server bao loi:");
    uint32_t errMs = millis();
    while ((client.connected() || client.available()) && (millis() - errMs) < 2000UL) {
      if (client.available()) Serial.write(client.read());
      else delay(5);
    }
    Serial.println();
    return false;
  }

  if (voice_is_text_stream_response(contentType)) {
    return voice_handle_text_stream_and_play(client, chunked, tNetStartMs);
  }

  size_t aiAudioSize = 0U;
  uint8_t* aiAudio   = net_read_http_body(client, contentLength, chunked, MAX_AI_AUDIO_BYTES, &aiAudioSize);
  if (serverClose) {
    client.stop();
  }

  if (aiAudio == nullptr || aiAudioSize == 0U) {
    if (aiAudio != nullptr) free(aiAudio);
    Serial.println("[AI] Tai phan hoi tu server that bai hoac qua lon.");
    return false;
  }

  if (voice_is_json_response(aiAudio, aiAudioSize, contentType)) {
    voice_dump_json_summary((const char*)aiAudio, aiAudioSize);

    String action, statusValue, device;
    json_find_string_span((const char*)aiAudio, aiAudioSize, "action", nullptr, nullptr, &action);
    json_find_string_span((const char*)aiAudio, aiAudioSize, "status", nullptr, nullptr, &statusValue);
    json_find_string_span((const char*)aiAudio, aiAudioSize, "device_id", nullptr, nullptr, &device);
    const int32_t ctrlVersion = json_find_int_field((const char*)aiAudio, aiAudioSize, "control_version", 0);
    const int32_t maskVal = json_find_int_field((const char*)aiAudio, aiAudioSize, "rearm_mask", 0x0F);
    const uint8_t rearmMask = (maskVal > 0 && maskVal <= 0x0F) ? (uint8_t)maskVal : 0x0F;

    if (action == "REARM_NARRATION") {
      String policy, scope;
      json_find_string_span((const char*)aiAudio, aiAudioSize, "replay_policy", nullptr, nullptr, &policy);
      json_find_string_span((const char*)aiAudio, aiAudioSize, "replay_scope", nullptr, nullptr, &scope);
      const bool valid = twoguide::validReplayCommand(statusValue.c_str(), action.c_str(), device.c_str(),
        DEVICE_HUB_ID, policy.c_str(), scope.c_str(), ctrlVersion);
      free(aiAudio);
      if (!valid) { Serial.println("[ROUND] Invalid/foreign replay command ignored."); return false; }
      g_narrationRearmMask = rearmMask;
      g_narrationReplayPending = true;
      return true; // Apply after releasing the voice session and TLS transport.
    }

    // Ho tro mo khoa beacon kem giong AI chi duong (PLAY_VOICE_REPLY + beacon_rearmed: true):
    // Phat het cau huong dan du khach di lai diem truoc, sau do moi ap dung mo khoa dung mask!
    const bool beaconRearmed = json_find_bool_field((const char*)aiAudio, aiAudioSize, "beacon_rearmed", false);
    if (twoguide::validVoiceReplayRearm(statusValue.c_str(), action.c_str(), device.c_str(),
                                        DEVICE_HUB_ID, beaconRearmed, ctrlVersion)) {
      g_narrationRearmMask = rearmMask;
      g_narrationReplayPending = true;
      Serial.printf("[ROUND] Voice AI rearm queued (mask=0x%02X); playing guidance audio first.\n", (unsigned)rearmMask);
    }

    voice_url_list_t* urlList = voice_alloc_url_list();
    size_t chunkCount = 0U;
    if (urlList != nullptr) {
      chunkCount = voice_extract_progressive_chunks(aiAudio, aiAudioSize, urlList, true);
    }
    if (chunkCount >= 2U) {
      free(aiAudio);
      clientGuard.releaseAndFree(); // Giai phong SSL truoc khi Core 0 prefetch chunk tai song song
      delay(15);
      bool ok = voice_play_progressive_chunks(urlList, tNetStartMs);
      free(urlList);
      return ok;
    }

    size_t b64Start = 0U, b64Len = 0U;
    String audioUrl;
    if (chunkCount == 1U && urlList != nullptr) {
      audioUrl = String(urlList->urls[0]);
      free(urlList);
      urlList = nullptr;
    } else {
      if (urlList != nullptr) {
        free(urlList);
        urlList = nullptr;
      }
      if (!voice_extract_json_audio_target(aiAudio, aiAudioSize, &b64Start, &b64Len, &audioUrl)) {
        free(aiAudio);
        Serial.println("[AI] JSON chua thay URL/Base64 audio trong cac truong pho bien.");
        return false;
      }
    }

    if (b64Len >= 32U) {
      clientGuard.releaseAndFree();
      bool ok = voice_decode_base64_and_play((const char*)(aiAudio + b64Start), b64Len);
      free(aiAudio);
      return ok;
    }

    free(aiAudio);
    audioUrl.trim();

    // Tai su dung ket noi TLS keep-alive neu URL nam tren cung server (tiet kiem 1 lan TLS handshake)
    String reusePath = "";
    if (!serverClose && client.connected()) {
      if (audioUrl.startsWith("/")) {
        reusePath = audioUrl;
      } else {
        bool dlHttps = false;
        String dlHost, dlPath;
        uint16_t dlPort = 443U;
        if (voice_parse_http_url(audioUrl, &dlHttps, &dlHost, &dlPort, &dlPath) &&
            dlHttps && dlPort == SERVER_PORT_NUM && dlHost.equalsIgnoreCase(SERVER_HOST_STR)) {
          reusePath = dlPath;
        }
      }
    }

    if (reusePath.length() > 0) {
      Serial.print("[AI-DL] KEEP-ALIVE GET ");
      Serial.println(reusePath);
      int kaCode = 0;
      String kaRedir;
      if (voice_http_get_on_client(client, SERVER_HOST_STR, SERVER_PORT_NUM, true, reusePath, &kaCode, &kaRedir)) {
        return true;
      }
      clientGuard.releaseAndFree();
      if ((kaCode == 301 || kaCode == 302 || kaCode == 303 || kaCode == 307 || kaCode == 308) && kaRedir.length() > 0) {
        return voice_download_and_play_url(kaRedir);
      }
      if (kaCode != 0) {
        return false;
      }
    } else {
      clientGuard.releaseAndFree();
    }

    return voice_download_and_play_url(audioUrl);
  }

  clientGuard.releaseAndFree();
  if (aiAudioSize < 44U) {
    free(aiAudio);
    Serial.println("[AI] Du lieu am thanh qua ngan (< 44 bytes).");
    return false;
  }

  bool ok = spk_play_ai_audio(aiAudio, aiAudioSize, contentType);
  free(aiAudio);
  return ok;
}

__attribute__((noinline)) static bool voice_upload_and_play(const uint8_t* wav, size_t wavSize) {
  // Serialize TLS allocation with telemetry. Recording itself starts immediately;
  // only the upload waits for an already-running bounded heartbeat to finish.
  if (g_hubNetworkMutex && xSemaphoreTake(g_hubNetworkMutex, pdMS_TO_TICKS(6000)) != pdTRUE) {
    Serial.println("[AI] Status transport busy; retry this question."); return false;
  }
  struct TransportGuard {
    SemaphoreHandle_t mutex;
    ~TransportGuard() { if (mutex) xSemaphoreGive(mutex); }
  } transportGuard{g_hubNetworkMutex};
  if (!wav || wavSize < 44U || WiFi.status() != WL_CONNECTED) return false;
  uint32_t tNetStartMs = millis();
  WiFiClientSecure* rawClient = new WiFiClientSecure();
  if (!rawClient) return false;
  SecureClientPtrGuard clientGuard(rawClient);
  WiFiClientSecure& client = *rawClient;
  configure_tls(client);
  client.setNoDelay(true);
  client.setTimeout(10000);
  client.setHandshakeTimeout(10);
  if (!client.connect(SERVER_HOST_STR, SERVER_PORT_NUM)) {
    Serial.println("[AI] TLS connection failed; local SD audio remains available.");
    return false;
  }
  char code[12];
  snprintf(code, sizeof(code), "%03ld", (long)g_currentArtifactNum);
  String path = String(SERVER_ASK_PATH) + "?code=" + code + "&lang=" VOICE_LANGUAGE;
  String headers = "POST " + path + " HTTP/1.1\r\nHost: " SERVER_HOST_STR
                   "\r\nContent-Type: audio/wav\r\nAccept: application/json, audio/wav\r\n";
  headers += "X-Artifact-Code: "; headers += code;
  headers += "\r\nX-Language: " VOICE_LANGUAGE "\r\nX-Device-Id: " DEVICE_HUB_ID;
  if (strlen(DEVICE_AUTH_TOKEN)) { headers += "\r\nX-Device-Token: "; headers += DEVICE_AUTH_TOKEN; }
  if (g_speechEndEpochText.length()) {
    headers += "\r\nX-End-Speech-Time: "; headers += g_speechEndEpochText;
  }
  headers += "\r\nContent-Length: "; headers += String((unsigned long)wavSize);
  headers += "\r\nConnection: close\r\n\r\n";
  Serial.print("[AI] Raw WAV -> "); Serial.print(path);
  Serial.print(" | bytes="); Serial.println((unsigned long)wavSize);
  if (!net_write_all(client, (const uint8_t*)headers.c_str(), headers.length()) ||
      !net_write_all(client, wav, wavSize)) {
    Serial.println("[AI] Upload failed/cancelled; no automatic duplicate request.");
    return false;
  }
  uint32_t tSentMs = millis();
  while (!client.available() && client.connected() &&
         (millis() - tSentMs) < AI_RESPONSE_TIMEOUT_MS) {
    cli_poll_serial();
    if (g_aiStopRequested) return false;
    delay(2);
  }
  return voice_read_response_and_play(client, clientGuard, tNetStartMs, tSentMs);
}

struct VoiceSessionGuard {
  bool previousBle;
  audio_state_t paused;
  VoiceSessionGuard() : previousBle(g_bleAutoScan), paused(g_audioState) {
    g_handover.resetCandidate();
    player_discard_prepared();
    g_switchFadeActive = false;
    g_pendingSwitchBeaconNum = -1;
    g_bleAutoScan = false;
    g_isUploadingAudio = true;
    g_hubVoicePhase = HubVoicePhase::Recording;
    g_aiStopRequested = false;
    g_aiUserAborted = false;
    // Preserve SD file, read-ahead buffer and resampler position for resume.
    if (paused == AUDIO_STATE_PLAYING_WAV) g_audioState = AUDIO_STATE_IDLE;
    hub_publish_status();
    spk_flush_silence();
  }
  ~VoiceSessionGuard() {
    if (g_narrationReplayPending) {
      g_narrationReplayPending = false;
      narration_begin_round(g_narrationRearmMask);
      g_narrationRearmMask = 0x0F;
    } else if (paused == AUDIO_STATE_PLAYING_WAV && g_playFile && g_audioState == AUDIO_STATE_IDLE) {
      g_audioState = AUDIO_STATE_PLAYING_WAV;
      g_playFadeFrameIdx = 0;
    }
    ble_restart_evidence();
    taskENTER_CRITICAL(&g_bleMux);
    for (size_t i = 0; i < BLE_MAX_TRACKED_DEVICES; ++i) {
      g_bleTrackers[i].seenThisScan = false;
      g_bleTrackers[i].lastSampleCount = 0;
    }
    g_bleNewScanReady = false;
    taskEXIT_CRITICAL(&g_bleMux);
    g_bleAutoScan = previousBle;
    g_isUploadingAudio = false;
    g_hubVoicePhase = HubVoicePhase::None;
    hub_publish_status();
    g_voicePostRecStartMs = 0;
    g_aiStopRequested = false;
  }
};

__attribute__((noinline)) static void voice_run_ask_ai_session(void) {
  if (g_isUploadingAudio || !mic_switch_enabled()) {
    Serial.println("[MIC] Switch must be ON; only one voice session is allowed.");
    return;
  }
  if (!g_micReady || !g_speakerReady || !psramFound()) {
    Serial.println("[MIC] Need mic, DAC and OPI PSRAM before recording.");
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[AI] Wi-Fi offline. Toggle OFF/ON after reconnect; SD audio continues.");
    return;
  }
  VoiceSessionGuard session;
  uint8_t* wav = (uint8_t*)ps_malloc(MIC_WAV_TOTAL_BYTES);
  if (!wav) { Serial.println("[MIC] PSRAM allocation failed."); return; }
  for (int i = 0; i < 3 && mic_switch_enabled(); ++i)
    mic_read_mono_samples(g_micMonoScratch, 256U); // Drain stale DMA data.
  int16_t* pcm = (int16_t*)(wav + 44U);
  uint32_t recorded = 0U, block = 0U, speechBlocks = 0U;
  int32_t dc = 0;
  float gain = 4.0f / 256.0f;
  bool cancelled = false;
  uint32_t started = millis();
  uint32_t lastSamples = started;
  Serial.println("[MIC] ON -> recording. OFF -> send; S -> cancel. Limit 15 s.");
  while (recorded < MIC_SAMPLE_COUNT && (millis() - started) < MIC_RECORD_TIMEOUT_MS) {
    if (mic_switch_poll() == twoguide::SwitchEvent::Stop) break;
    if (digitalRead(MIC_SWITCH_PIN) == HIGH) { delay(1); continue; }
    while (Serial.available()) {
      char c = (char)Serial.read();
      if (c == 's' || c == 'S') cancelled = true;
    }
    if (cancelled) break;
    size_t n = mic_read_mono_samples(g_micMonoScratch, 256U);
    if (!n) {
      if ((millis() - lastSamples) > 1500U) { cancelled = true; break; }
      delay(1); continue;
    }
    lastSamples = millis();
    int32_t peak24 = 0;
    long peak16 = mic_measure_block_and_dc(g_micMonoScratch, n, block++, &dc, &peak24);
    if (block > 4U && peak16 >= 115L) ++speechBlocks;
    recorded += mic_convert_block_pcm16(g_micMonoScratch, n, dc, peak24,
                                        peak16 >= 115L, &gain, pcm + recorded,
                                        MIC_SAMPLE_COUNT - recorded);
  }
  const uint32_t ended = millis();
  g_voicePostRecStartMs = ended;
  // Omit epoch header until SNTP is valid; local First-Sound timing is authoritative.
  time_t wallTime = time(nullptr);
  g_speechEndEpochText = "";
  if (wallTime > 1700000000) {
    struct timeval now;
    gettimeofday(&now, nullptr);
    char epoch[24];
    snprintf(epoch, sizeof(epoch), "%llu", (unsigned long long)now.tv_sec * 1000ULL + now.tv_usec / 1000U);
    g_speechEndEpochText = epoch;
  }
  if (twoguide::shouldSendRecording(recorded, MIC_SAMPLE_RATE_HZ, MIC_MIN_RECORD_MS,
                                    speechBlocks >= 2U, cancelled)) {
    mic_write_wav_header_16k(wav, recorded * 2U);
    g_hubVoicePhase = HubVoicePhase::Sending;
    hub_publish_status();
    const bool ok = voice_upload_and_play(wav, 44U + recorded * 2U);
    snprintf(g_hubError, sizeof(g_hubError), "%s", ok ? (g_sdMounted ? "" : "SD_NOT_READY") : "AI_REQUEST_FAILED");
    Serial.println(ok ? "[AI] Voice session complete." : "[AI] Voice session failed/cancelled; SD resumes.");
  } else {
    Serial.println("[MIC] Cancelled, silent or too short: nothing uploaded.");
  }
  free(wav);
  Serial.println("[MIC] Toggle OFF then ON for the next question.");
}

__attribute__((noinline)) static void voice_record_and_ask_ai(void) {
  voice_run_ask_ai_session();
}

static void net_print_status(void) {
  Serial.print("[SYS] HUB=");
  Serial.print(DEVICE_HUB_ID);
  Serial.print(" | WIFI=");
  Serial.print(WiFi.status() == WL_CONNECTED ? "OK" : "NO");
  Serial.print(" | SSID=" WIFI_SSID_STR " | WIFI_STATUS=");
  Serial.print(wifi_status_label());
  Serial.print(" | HUB_HTTP=");
  Serial.print(g_hubLastHttp);
  Serial.print(" | API=RAW_WAV | SWITCH=");
  Serial.print(mic_switch_enabled() ? "ON" : "OFF");
  Serial.print(" | CODE=");
  Serial.print(g_currentArtifactNum);
  Serial.print(" | MIC=");
  Serial.print(g_micReady ? "OK" : "ERR");
  Serial.print(" | SPK=");
  Serial.print(g_speakerReady ? "OK" : "NO");
  Serial.print(" | BLE=");
  Serial.print(g_bleAutoScan ? "ON" : "OFF");
  Serial.print(" | HEAP=");
  Serial.print(ESP.getFreeHeap());
  Serial.print(" | MAXBLK=");
  Serial.print(ESP.getMaxAllocHeap());
  Serial.print(" | PSRAM=");
  Serial.println(ESP.getFreePsram());
}

// ============================================================================
// 8. DINH VI BLE: LOC TEN, LOC NHIU DA TANG & TU DONG PHAT TRONG 2M / 5 GIAY
// ============================================================================

/**
 * @brief Nhan dien ten "Moc Beacon 1", "Moc Beacon 2", ..., hoac "N" (tinh la Moc 2) -> tra ve so N >= 1
 */
static bool ble_parse_moc_beacon_number(const char* rawName, int32_t* outNum) {
  if (rawName == nullptr || rawName[0] == '\0') return false;

  char upper[36];
  size_t len = 0U;
  for (size_t i = 0U; rawName[i] != '\0' && (i + 1U) < sizeof(upper); i++) {
    char c = rawName[i];
    if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
    upper[len++] = c;
  }
  while (len > 0U && (upper[len - 1U] == ' ' || upper[len - 1U] == '\t')) len--;
  upper[len] = '\0';

  const char* trimmed = upper;
  while (*trimmed == ' ' || *trimmed == '\t') trimmed++;

  if (strcmp(trimmed, "N") == 0) {
    if (outNum != nullptr) *outNum = 2;
    return true;
  }

  const char* rest = nullptr;
  if (strncmp(trimmed, "MOC BEACON", 10) == 0 ||
      strncmp(trimmed, "MOC_BEACON", 10) == 0 ||
      strncmp(trimmed, "MOC-BEACON", 10) == 0) {
    rest = trimmed + 10;
  } else {
    return false;
  }

  while (*rest == ' ' || *rest == '_' || *rest == '-' || *rest == '#' || *rest == ':') rest++;
  if (*rest < '0' || *rest > '9') return false;

  int32_t num = 0;
  while (*rest >= '0' && *rest <= '9') {
    num = (num * 10) + (int32_t)(*rest - '0');
    if (num > 9999) return false;
    rest++;
  }
  while (*rest == ' ' || *rest == '\t') rest++;
  if (*rest != '\0' || num <= 0) return false;

  if (outNum != nullptr) *outNum = num;
  return true;
}

/**
 * @brief Kiem tra ten file trong thu muc co khop "Beacon[_/-/' ']N" (ke ca duoi kep .mp3.mp3)
 */
static bool sd_scan_beacon_in_dir(const char* dirPath, int32_t beaconNum, char* outPath, size_t outLen) {
  File dir = SD.open(dirPath);
  if (!dir || !dir.isDirectory()) {
    if (dir) dir.close();
    return false;
  }
  File entry = dir.openNextFile();
  while (entry) {
    if (!entry.isDirectory()) {
      const char* rawName = entry.name();
      const char* base = rawName;
      for (const char* p = rawName; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
      }
      char upper[64];
      size_t ulen = 0U;
      for (size_t i = 0U; base[i] != '\0' && (i + 1U) < sizeof(upper); i++) {
        char c = base[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
        upper[ulen++] = c;
      }
      upper[ulen] = '\0';

      if (strncmp(upper, "BEACON", 6) == 0) {
        const char* p = upper + 6;
        while (*p == '_' || *p == ' ' || *p == '-' || *p == '#') p++;
        int32_t parsed = 0;
        bool hasDigit = false;
        while (*p >= '0' && *p <= '9') {
          hasDigit = true;
          parsed = parsed * 10 + (int32_t)(*p - '0');
          p++;
        }
        if (hasDigit && parsed == beaconNum && (*p == '.' || *p == '\0')) {
          if (strcmp(dirPath, "/") == 0) snprintf(outPath, outLen, "/%s", base);
          else                            snprintf(outPath, outLen, "%s/%s", dirPath, base);
          entry.close();
          dir.close();
          return true;
        }
      }
    }
    entry.close();
    entry = dir.openNextFile();
  }
  dir.close();
  return false;
}

/**
 * @brief Tim file Beacon_<N> trong SD (uu tien .wav / .wave de chinh +/- volume va fade chuyen bai)
 */
static void ble_resolve_beacon_audio_path(int32_t beaconNum, char* outPath, size_t outLen, bool* outExists) {
  snprintf(outPath, outLen, "/Beacon_%ld.wav", (long)beaconNum);
  bool exists = false;

  if (g_sdMounted && beaconNum > 0) {
    char cands[11][SD_MAX_PATH_LEN];
    snprintf(cands[0],  sizeof(cands[0]),  "/Beacon_%ld.wav", (long)beaconNum);
    snprintf(cands[1],  sizeof(cands[1]),  "/Beacon_%ld.wave", (long)beaconNum);
    snprintf(cands[2],  sizeof(cands[2]),  "/Beacon %ld.wav", (long)beaconNum);
    snprintf(cands[3],  sizeof(cands[3]),  "/Beacon %ld.wave", (long)beaconNum);
    snprintf(cands[4],  sizeof(cands[4]),  "/audio/Beacon_%ld.wav", (long)beaconNum);
    snprintf(cands[5],  sizeof(cands[5]),  "/audio/Beacon_%ld.wave", (long)beaconNum);
    snprintf(cands[6],  sizeof(cands[6]),  "/Beacon_%ld.mp3", (long)beaconNum);
    snprintf(cands[7],  sizeof(cands[7]),  "/Beacon %ld.mp3", (long)beaconNum);
    snprintf(cands[8],  sizeof(cands[8]),  "/audio/Beacon_%ld.mp3", (long)beaconNum);
    snprintf(cands[9],  sizeof(cands[9]),  "/Beacon_%ld", (long)beaconNum);
    snprintf(cands[10], sizeof(cands[10]), "/audio/Beacon_%ld", (long)beaconNum);

    for (size_t i = 0U; i < 11U; i++) {
      if (SD.exists(cands[i])) {
        snprintf(outPath, outLen, "%s", cands[i]);
        exists = true;
        break;
      }
    }
    if (!exists) {
      exists = sd_scan_beacon_in_dir("/", beaconNum, outPath, outLen) ||
               sd_scan_beacon_in_dir("/audio", beaconNum, outPath, outLen);
    }
  }
  if (outExists != nullptr) *outExists = exists;
}

static float ble_estimate_distance_m(float rssiDbm, float tx1mDbm) {
  if (rssiDbm >= 0.0f || rssiDbm < -120.0f) return -1.0f;
  float dist = powf(10.0f, (tx1mDbm - rssiDbm) / (10.0f * g_blePathLossN));
  return clampf(dist, 0.05f, 100.0f);
}

static const char* ble_zone_label(float distM) {
  if (distM < 0.0f) return "N/A";
  if (distM < 1.0f) return "RAT GAN";
  if (distM < 2.0f) return "TRONG 2M";
  if (distM < 5.0f) return "GAN";
  if (distM < 9.0f) return "VUA";
  return                   "XA";
}

/**
 * @brief Symmetric trimmed mean and median absolute deviation (no strong-signal bias)
 */
static float ble_compute_filtered_scan_rssi(const int8_t* rawSamples, uint8_t count) {
  return twoguide::robustRssi(rawSamples, count);
}

/**
 * @brief Loc nhieu Tang 2: Kalman 1D thich ung + Chong che chan nguoi (Shadow Hold)
 */
static void ble_update_kalman(ble_tracker_t& b, float measuredRssi, uint32_t nowMs) {
  b.lastRawRssi = measuredRssi;
  b.lastSeenMs  = nowMs;

  if (!b.kalmanInit) {
    b.kalmanRssi      = measuredRssi;
    b.kalmanP         = 3.5f;
    b.kalmanInit      = true;
    b.dropStreak      = 0U;
    b.shadowSuspected = false;
    b.prevUpdateMs    = nowMs;
    b.lastDistanceM   = ble_estimate_distance_m(b.kalmanRssi, b.txPower1m);
    return;
  }

  float dtSec = clampf((float)(nowMs - b.prevUpdateMs) / 1000.0f, 0.4f, 10.0f);
  b.prevUpdateMs = nowMs;

  float diff = measuredRssi - b.kalmanRssi;
  float q = BLE_KALMAN_Q_SLOW;
  float r = BLE_KALMAN_R;

  if (diff > 0.0f) {
    b.dropStreak      = 0U;
    b.shadowSuspected = false;
    q = (diff >= BLE_KALMAN_JUMP_THRESH) ? BLE_KALMAN_Q_FAST : 0.70f;
  } else if (-diff < BLE_SHADOW_DROP_THRESH) {
    b.dropStreak      = 0U;
    b.shadowSuspected = false;
    q = BLE_KALMAN_Q_SLOW;
  } else {
    if (b.dropStreak < 255U) b.dropStreak++;
    if (b.dropStreak < BLE_SHADOW_CONFIRM_SCANS) {
      b.shadowSuspected = true;
      q = BLE_KALMAN_Q_SHADOW_HOLD;
      r = BLE_KALMAN_R_SHADOW;
    } else {
      b.shadowSuspected = false;
      q = 1.25f;
      r = BLE_KALMAN_R;
    }
  }

  if (!b.shadowSuspected && b.lastSampleCount >= 6U) {
    r *= 0.80f;
  }

  b.kalmanP += q;
  float gain = b.kalmanP / (b.kalmanP + r);
  b.kalmanRssi += gain * (measuredRssi - b.kalmanRssi);
  b.kalmanP *= (1.0f - gain);

  float rawDist        = ble_estimate_distance_m(b.kalmanRssi, b.txPower1m);
  float maxStepAway    = (b.dropStreak >= BLE_SHADOW_CONFIRM_SCANS) ? 4.5f : BLE_MAX_AWAY_SPEED_MPS;
  float maxAllowedDist = b.lastDistanceM + (maxStepAway * dtSec);
  b.lastDistanceM      = (rawDist > maxAllowedDist) ? maxAllowedDist : rawDist;
}

static const uint8_t* ble_calibration_family(const char* identity) {
  static const uint8_t legacy[16] = {};
  if (strncmp(identity, "SV:", 3) == 0) return g_nrfServiceBase;
  if (strncmp(identity, "IB:", 3) == 0) return g_ibeaconUuid;
  return legacy;
}

static bool ble_calibration_matches(const BeaconCalibration& entry, const char* identity) {
  return twoguide::calibrationMatches(entry, identity, ble_calibration_family(identity));
}

static float ble_calibration_power(const char* identity) {
  for (const auto& entry : g_beaconCalibrations) {
    if (ble_calibration_matches(entry, identity)) return entry.powerAtOneMetre;
  }
  return BLE_DEFAULT_TX_POWER_1M;
}

static void ble_record_packet(const char* macStr, const char* rawNameStr, int32_t rssi) {
  if (macStr == nullptr || macStr[0] == '\0') return;
  if (rssi >= 0 || rssi < -120) return;

  char cleanName[36];
  copy_clean_name(cleanName, sizeof(cleanName), rawNameStr);
  bool hasValidName = (cleanName[0] != '\0');

  taskENTER_CRITICAL(&g_bleMux);

  int32_t foundIdx = -1, emptyIdx = -1, lruIdx = -1;
  uint32_t oldestMs = UINT32_MAX;

  for (size_t i = 0U; i < BLE_MAX_TRACKED_DEVICES; i++) {
    if (g_bleTrackers[i].active) {
      if (strncmp(g_bleTrackers[i].mac, macStr, sizeof(g_bleTrackers[i].mac) - 1U) == 0) {
        foundIdx = (int32_t)i;
        break;
      }
      if (!g_bleTrackers[i].seenThisScan && g_bleTrackers[i].lastSeenMs < oldestMs) {
        oldestMs = g_bleTrackers[i].lastSeenMs;
        lruIdx   = (int32_t)i;
      }
    } else if (emptyIdx == -1) {
      emptyIdx = (int32_t)i;
    }
  }

  if (foundIdx == -1) {
    if (!hasValidName) {
      taskEXIT_CRITICAL(&g_bleMux);
      return;
    }
    int32_t idx = (emptyIdx != -1) ? emptyIdx : lruIdx;
    if (idx == -1) {
      taskEXIT_CRITICAL(&g_bleMux);
      return;
    }

    ble_tracker_t& b = g_bleTrackers[idx];
    memset(&b, 0, sizeof(ble_tracker_t));
    b.active      = true;
    snprintf(b.mac, sizeof(b.mac), "%s", macStr);
    snprintf(b.name, sizeof(b.name), "%s", cleanName);
    b.isMocBeacon = ble_parse_moc_beacon_number(cleanName, &b.beaconNumber);
    if (!b.isMocBeacon) b.beaconNumber = -1;
    uint32_t nowRecMs = millis();
    b.txPower1m       = ble_calibration_power(macStr);
    b.scanSamples[0]  = (int8_t)rssi;
    b.scanSampleCount = 1U;
    b.seenThisScan    = true;
    b.lastSeenMs      = nowRecMs;
  } else {
    ble_tracker_t& b = g_bleTrackers[foundIdx];
    uint32_t nowRecMs = millis();
    if (hasValidName) {
      snprintf(b.name, sizeof(b.name), "%s", cleanName);
      b.isMocBeacon = ble_parse_moc_beacon_number(cleanName, &b.beaconNumber);
      if (!b.isMocBeacon) b.beaconNumber = -1;
    }
    if (b.scanSampleCount < BLE_MAX_SCAN_SAMPLES) {
      b.scanSamples[b.scanSampleCount++] = (int8_t)rssi;
    }
    b.seenThisScan = true;
    b.lastSeenMs   = nowRecMs;
  }

  taskEXIT_CRITICAL(&g_bleMux);
}

static void ble_record_advertisement(BLEAdvertisedDevice& dev) {
  int serviceArtifact = -1;
  for (int i = 0; g_nrfServiceReady && i < dev.getServiceUUIDCount(); ++i) {
    const String service = dev.getServiceUUID(i).toString();
    uint8_t uuid[16];
    if (!twoguide::parseUuid(service.c_str(), service.length(), uuid)) continue;
    serviceArtifact = twoguide::mergeServiceArtifact(serviceArtifact,
        twoguide::artifactForServiceUuid(uuid, g_nrfServiceBase));
  }
  // Multiple configured artifact services on one advertiser are ambiguous.
  if (serviceArtifact == -2) return;
  if (serviceArtifact > 0) {
    char identity[18], name[36];
    snprintf(identity, sizeof(identity), "SV:%04X", serviceArtifact);
    snprintf(name, sizeof(name), "Moc Beacon %d", serviceArtifact);
    // Identity survives iPhone address rotation and changes to its local name.
    ble_record_packet(identity, name, dev.getRSSI());
    return;
  }
  if (dev.haveManufacturerData()) {
    String manufacturer = dev.getManufacturerData();
    twoguide::IBeacon beacon;
    if (twoguide::parseIBeacon((const uint8_t*)manufacturer.c_str(), manufacturer.length(), beacon)) {
      uint8_t uuid[16];
      taskENTER_CRITICAL(&g_bleMux);
      memcpy(uuid, g_ibeaconUuid, sizeof(uuid));
      taskEXIT_CRITICAL(&g_bleMux);
      int artifact = twoguide::artifactFor(beacon, uuid, IPHONE_IBEACON_MAJOR);
      if (artifact < 0) return;
      char identity[18], name[36];
      snprintf(identity, sizeof(identity), "IB:%04X:%04X", beacon.major, beacon.minor);
      snprintf(name, sizeof(name), "Moc Beacon %d", artifact);
      ble_record_packet(identity, name, dev.getRSSI());
      return;
    }
  }
  // Continue supporting the existing named BLE beacons as a fallback.
  if (dev.haveName()) ble_record_packet(dev.getAddress().toString().c_str(),
                                       dev.getName().c_str(), dev.getRSSI());
}

class BleScanCallbackHandler : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    if (g_bleScanRunning) ble_record_advertisement(dev);
  }
};

static BleScanCallbackHandler g_bleCallbacks;

static void ble_init(void) {
  g_nrfServiceReady = twoguide::parseUuid(NRF_SERVICE_UUID_BASE, strlen(NRF_SERVICE_UUID_BASE), g_nrfServiceBase);
  if (!g_nrfServiceReady) {
    Serial.println("[BLE] Invalid NRF_SERVICE_UUID_BASE in config.h; service routes disabled.");
  }
  Serial.println("[NRF] Service base=" NRF_SERVICE_UUID_BASE " -> route byte 1..4");
  g_prefs.begin(NVS_NAMESPACE, true);
  String savedUuid = g_prefs.getString("iphone_uuid", IPHONE_IBEACON_UUID);
  g_prefs.end();
  if (!twoguide::parseUuid(savedUuid.c_str(), savedUuid.length(), g_ibeaconUuid)) {
    savedUuid = IPHONE_IBEACON_UUID;
    twoguide::parseUuid(savedUuid.c_str(), savedUuid.length(), g_ibeaconUuid);
  }
  snprintf(g_ibeaconUuidText, sizeof(g_ibeaconUuidText), "%s", savedUuid.c_str());
  Serial.print("[IBEACON] UUID="); Serial.print(g_ibeaconUuidText);
  Serial.println(" Major=1 Minor=1..4 -> Beacon_1.wav..Beacon_4.wav");
  memset(g_bleTrackers, 0, sizeof(g_bleTrackers));
  g_prefs.begin(NVS_NAMESPACE, true);
  // Ignore the old shared tx1m: each stable identity now has its own value.
  if (g_prefs.getBytesLength("beacon_cal_v1") == sizeof(g_beaconCalibrations)) {
    g_prefs.getBytes("beacon_cal_v1", g_beaconCalibrations, sizeof(g_beaconCalibrations));
    for (auto& entry : g_beaconCalibrations) {
      if (entry.identity[17] != '\0' || !isfinite(entry.powerAtOneMetre) ||
          entry.powerAtOneMetre < -95 || entry.powerAtOneMetre > -25) memset(&entry, 0, sizeof(entry));
    }
  }
  g_blePathLossN = clampf(g_prefs.getFloat("lossn", BLE_DEFAULT_PATH_LOSS_N), 1.2f, 4.5f);
  g_prefs.end();

  BLEDevice::init("ESP32S3-BLE-GUIDE");
  BLEScan* pScan = BLEDevice::getScan();
  pScan->setAdvertisedDeviceCallbacks(&g_bleCallbacks, true);
  pScan->setActiveScan(true);
  pScan->setInterval(BLE_SCAN_INTERVAL_MS);
  pScan->setWindow(BLE_SCAN_WINDOW_MS);
  Serial.println("[BLE] OK | San sang quet Moc Beacon (<= 2.0m trong 5s tu dong phat nhac)");
}

static void ble_print_scan_table(void) {
  Serial.print("\n========== [BLE #");
  Serial.print(g_bleScanCounter);
  Serial.print(" | ");
  Serial.print((unsigned long)g_sortedSnapCount);
  Serial.print(" THIET BI BLE | Vol=");
  Serial.print(g_volumePct);
  Serial.println("%] ==========");

  if (g_sortedSnapCount == 0U) {
    Serial.println("  (Chua bat duoc thiet bi BLE phu hop)");
    return;
  }

  Serial.println("  # | Ten thiet bi         | MAC               | Raw | Loc   | Cach   | Vung     | Trang thai");
  uint32_t nowMs = millis();
  for (size_t i = 0U; i < g_sortedSnapCount; i++) {
    const ble_tracker_t& b = g_bleSnapTrackers[g_sortedSnapOrder[i]];
    char statusStr[32];
    if (b.isMocBeacon && b.beaconNumber > 0 && b.beaconNumber == g_handover.candidate()) {
      const float sec = (float)(nowMs - g_handover.candidateSince()) / 1000.0f;
      snprintf(statusStr, sizeof(statusStr), "CONFIRM %.1fs", sec);
    } else if (b.isMocBeacon && b.beaconNumber > 0 && b.beaconNumber == g_handover.anchor()) {
      snprintf(statusStr, sizeof(statusStr), "ANCHOR");
    } else {
      snprintf(statusStr, sizeof(statusStr), "%s (%ug)",
               !b.isMocBeacon ? "OTHER" : (b.shadowSuspected ? "SHADOW" : "OK"),
               (unsigned int)b.lastSampleCount);
    }

    char line[136];
    snprintf(
      line, sizeof(line),
      " %2u | %-20.20s | %-17.17s | %3d | %5.1f | %5.2fm | %-8s | %s",
      (unsigned int)(i + 1U),
      b.name,
      b.mac,
      (int)b.lastRawRssi,
      b.kalmanRssi,
      b.lastDistanceM,
      ble_zone_label(b.lastDistanceM),
      statusStr
    );
    Serial.println(line);
  }
}

/**
 * @brief Select the nearest fresh 001/002 beacon; consumed tracks never auto-repeat.
 */
static void ble_check_auto_play_trigger(uint32_t nowMs) {
  if (g_switchFadeActive || !g_bleAutoScan || g_isUploadingAudio) return;
  twoguide::BeaconObservation observations[BLE_MAX_TRACKED_DEVICES];
  size_t count = 0;
  const bool timely = (uint32_t)(nowMs - g_bleSnapshotMs) <= BEACON_MISSING_MS &&
      g_bleSnapshotGeneration == g_bleEvidenceGeneration;
  taskENTER_CRITICAL(&g_bleMux);
  for (size_t i = 0; i < g_sortedSnapCount; ++i) {
    const ble_tracker_t& b = g_bleSnapTrackers[g_sortedSnapOrder[i]];
    if (!b.active || !b.isMocBeacon || !b.kalmanInit || b.beaconNumber < 1 || b.beaconNumber > 2) continue;
    auto& observation = observations[count++];
    observation.artifact = b.beaconNumber;
    observation.fresh = timely && b.seenThisScan && b.lastSampleCount >= BEACON_MIN_SAMPLES;
    observation.samples = b.lastSampleCount;
    observation.score = twoguide::normalizedRssi(b.kalmanRssi, b.txPower1m);
    observation.distance = b.lastDistanceM;
    observation.blocked = !g_narrationRound.canStart(b.beaconNumber) ||
      ble_cooldown_lookup_locked(b.beaconNumber, nullptr, nowMs) != 0;
  }
  taskEXIT_CRITICAL(&g_bleMux);
  const int32_t proposal = g_handover.poll(observations, count, nowMs, g_audioState != AUDIO_STATE_IDLE);
  if (proposal <= 0 || !g_sdMounted || !g_speakerReady) return;

  char path[SD_MAX_PATH_LEN];
  bool exists = false;
  ble_resolve_beacon_audio_path(proposal, path, sizeof(path), &exists);
  taskENTER_CRITICAL(&g_bleMux);
  const bool blocked = ble_cooldown_lookup_locked(proposal, path, nowMs) != 0;
  taskEXIT_CRITICAL(&g_bleMux);
  if (blocked || !g_narrationRound.canStart(proposal)) { g_handover.resetCandidate(); return; }
  Serial.printf("[BEACON] Confirmed artifact %ld; preparing %s\n", (long)proposal, path);
  if (!exists || !player_request_switch(path, proposal)) {
    taskENTER_CRITICAL(&g_bleMux);
    ble_cooldown_store_locked(proposal, path, twoguide::deadlineAfter(millis(), BEACON_FILE_RETRY_MS));
    taskEXIT_CRITICAL(&g_bleMux);
    g_handover.resetCandidate();
    Serial.println("[BEACON] File unavailable; current narration preserved. Retry after 10s.");
  }
}

static void ble_scan_and_process(void) {
  uint32_t nowMs = millis();
  uint32_t generation;

  taskENTER_CRITICAL(&g_bleMux);
  generation = g_bleEvidenceGeneration;
  for (size_t i = 0U; i < BLE_MAX_TRACKED_DEVICES; i++) {
    if (g_bleTrackers[i].active && (nowMs - g_bleTrackers[i].lastSeenMs) > BLE_DEVICE_STALE_MS) {
      g_bleTrackers[i].active = false;
    }
    g_bleTrackers[i].scanSampleCount = 0U;
    g_bleTrackers[i].seenThisScan    = false;
  }
  taskEXIT_CRITICAL(&g_bleMux);

  BLEScan* pScan = BLEDevice::getScan();
  if (!g_bleScanRunning || !pScan->isScanning()) {
    g_bleScanRunning = true;
    // Use the non-blocking overload: duration 0 means continuous scanning.
    // Core 3.3.12 deletes callback-only duplicate results; no unbounded result map.
    if (!pScan->start(0, static_cast<void (*)(BLEScanResults)>(nullptr), false)) {
      g_bleScanRunning = false;
      vTaskDelay(pdMS_TO_TICKS(BEACON_OBSERVATION_MS));
      return;
    }
  }
  const uint32_t windowStart = millis();
  while (g_bleAutoScan && (uint32_t)(millis() - windowStart) < BEACON_OBSERVATION_MS)
    vTaskDelay(pdMS_TO_TICKS(10));
  if (!g_bleAutoScan) {
    g_bleScanRunning = false;
    pScan->stop();
    return; // An interrupted window cannot confirm a switch.
  }

  uint32_t doneMs = millis();
  taskENTER_CRITICAL(&g_bleMux);
  g_sortedBleCount = 0U;
  for (size_t i = 0U; i < BLE_MAX_TRACKED_DEVICES; i++) {
    ble_tracker_t& b = g_bleTrackers[i];
    if (!b.active) continue;
    if (b.seenThisScan && b.scanSampleCount > 0U) {
      b.lastSampleCount = b.scanSampleCount;
      float filteredRssi = ble_compute_filtered_scan_rssi(b.scanSamples, b.scanSampleCount);
      ble_update_kalman(b, filteredRssi, doneMs);
    } else {
      b.lastSampleCount = 0U;
    }
    if (b.kalmanInit) {
      g_sortedBleOrder[g_sortedBleCount++] = (int32_t)i;
    }
  }

  for (size_t i = 1U; i < g_sortedBleCount; i++) {
    int32_t key = g_sortedBleOrder[i];
    float keyDist = g_bleTrackers[key].lastDistanceM;
    int32_t j = (int32_t)i - 1;
    while (j >= 0 && g_bleTrackers[g_sortedBleOrder[j]].lastDistanceM > keyDist) {
      g_sortedBleOrder[j + 1] = g_sortedBleOrder[j];
      j--;
    }
    g_sortedBleOrder[j + 1] = key;
  }

  g_bleScanCounter++;
  g_lastBleScanEndMs = doneMs;
  memcpy(g_blePublishedTrackers, g_bleTrackers, sizeof(g_blePublishedTrackers));
  memcpy(g_blePublishedOrder, g_sortedBleOrder, sizeof(g_blePublishedOrder));
  g_blePublishedCount = g_sortedBleCount;
  g_blePublishedMs = doneMs;
  g_blePublishedGeneration = generation;
  g_bleNewScanReady  = true;
  taskEXIT_CRITICAL(&g_bleMux);
}

static void ble_bg_task(void* arg) {
  (void)arg;
  for (;;) {
    if (g_bleAutoScan) {
      ble_scan_and_process();
      vTaskDelay(pdMS_TO_TICKS(BLE_LOOP_PAUSE_MS));
    } else {
      if (g_bleScanRunning) {
        g_bleScanRunning = false;
        BLEDevice::getScan()->stop();
      }
      vTaskDelay(pdMS_TO_TICKS(40));
    }
  }
}

static void ble_start_bg_task(void) {
  if (g_bleTaskHandle == nullptr) {
    xTaskCreatePinnedToCore(ble_bg_task, "ble_bg_task", BLE_TASK_STACK_BYTES, nullptr, 1, &g_bleTaskHandle, 0);
  }
}

static void ble_poll_core1_updates(void) {
  if (!g_bleNewScanReady) return;

  taskENTER_CRITICAL(&g_bleMux);
  g_bleNewScanReady = false;
  memcpy(g_bleSnapTrackers, g_blePublishedTrackers, sizeof(g_bleSnapTrackers));
  memcpy(g_sortedSnapOrder, g_blePublishedOrder, sizeof(g_sortedSnapOrder));
  g_sortedSnapCount = g_blePublishedCount;
  g_bleSnapshotMs = g_blePublishedMs;
  g_bleSnapshotGeneration = g_blePublishedGeneration;
  taskEXIT_CRITICAL(&g_bleMux);

  uint32_t nowMs = millis();
  ble_check_auto_play_trigger(nowMs);
  static uint32_t lastTableMs = 0;
  // A large Serial table must not delay the second fast confirmation window.
  if (g_audioState == AUDIO_STATE_IDLE && g_handover.candidate() <= 0 &&
      (uint32_t)(nowMs - lastTableMs) >= 1000U) {
    lastTableMs = nowMs;
    ble_print_scan_table();
  }
}

static void ble_calibrate_1m(int32_t artifact) {
  // Use a completed, recent scan, never an in-progress packet window.
  ble_tracker_t chosen = {};
  const uint32_t now = millis();
  taskENTER_CRITICAL(&g_bleMux);
  if (g_blePublishedGeneration == g_bleEvidenceGeneration &&
      (uint32_t)(now - g_blePublishedMs) <= BEACON_MISSING_MS) {
    for (size_t i = 0; i < g_blePublishedCount; ++i) {
      const auto& b = g_blePublishedTrackers[g_blePublishedOrder[i]];
      if (!b.active || !b.isMocBeacon || !b.kalmanInit || !b.seenThisScan || b.lastDistanceM <= 0 ||
          b.lastSampleCount < BEACON_MIN_SAMPLES || (artifact > 0 && b.beaconNumber != artifact)) continue;
      if (!chosen.active || b.lastDistanceM < chosen.lastDistanceM) chosen = b;
    }
  }
  if (!chosen.active) {
    taskEXIT_CRITICAL(&g_bleMux);
    Serial.println("[CAL] No fresh recognized beacon. Place it at 1m, wait for scans, then M <number>.");
    return;
  }
  const float power = clampf(chosen.lastRawRssi, -95.0f, -25.0f);
  int slot = -1;
  int empty = -1;
  for (size_t i = 0; i < 16; ++i) {
    if (ble_calibration_matches(g_beaconCalibrations[i], chosen.mac)) { slot = (int)i; break; }
    if (empty < 0 && g_beaconCalibrations[i].identity[0] == '\0') empty = (int)i;
  }
  if (slot < 0) slot = empty >= 0 ? empty : 0;
  auto& calibration = g_beaconCalibrations[slot];
  memset(&calibration, 0, sizeof(calibration));
  snprintf(calibration.identity, sizeof(calibration.identity), "%s", chosen.mac);
  memcpy(calibration.family, ble_calibration_family(chosen.mac), 16);
  calibration.powerAtOneMetre = power;
  for (size_t i = 0; i < BLE_MAX_TRACKED_DEVICES; ++i) {
    auto& b = g_bleTrackers[i];
    if (b.active && strcmp(b.mac, chosen.mac) == 0) {
      b.txPower1m = power;
      if (b.kalmanInit) b.lastDistanceM = ble_estimate_distance_m(b.kalmanRssi, power);
    }
  }
  BeaconCalibration saved[16];
  memcpy(saved, g_beaconCalibrations, sizeof(saved));
  taskEXIT_CRITICAL(&g_bleMux);
  ble_restart_evidence();
  // Flash writes stay outside the BLE lock and callback.
  const bool opened = g_prefs.begin(NVS_NAMESPACE, false);
  const size_t written = opened ? g_prefs.putBytes("beacon_cal_v1", saved, sizeof(saved)) : 0;
  if (opened) g_prefs.end();
  Serial.printf("[CAL] Artifact %ld (%s): %.1f dBm at 1m; %s\n", (long)chosen.beaconNumber,
                chosen.mac, power, written == sizeof(saved) ? "saved in NVS" : "RAM only: NVS write failed");
}

// ============================================================================
// 9. SERIAL MONITOR CLI (+, - CHINH VOLUME NGAY LAP TUC)
// ============================================================================

static void cli_print_help(void) {
  Serial.println("\n================ LENH SERIAL MONITOR (115200) ================");
  Serial.println("  T                 : Phat am test ra PCM5102A Jack 3.5mm ngay lap tuc");
  Serial.println("  PIN1              : Fixed DAC pins 6/5/13 (PIN2 disabled)");
  Serial.println("  + / -             : Tang / Giam am luong tai nghe (+/-10%)");
  Serial.println("  VOL <0..100>      : Dat muc am luong cu the (vd: VOL 70)");
  Serial.println("  S / STOP          : Dung phat nhac / phan hoi AI hien tai");
  Serial.println("  PLAY <ten_file>   : Phat thu file trong SD (vd: PLAY /Beacon_1.wav)");
  Serial.println("  REPLAY            : Mo luot moi 001/002; doi beacon gan nhat moi phat");
  Serial.println("  R                 : Record only when switch GPIO17 is ON; OFF submits");
  Serial.println("  S                 : Cancel recording/upload/playback");
  Serial.println("  UUID <uuid>       : Save iPhone beacon UUID; Major=1, Minor=1..4");
  Serial.println("  CODE <1..4>       : Set voice artifact context for testing");
  Serial.println("  MIC / L           : Test mic INMP441 (VU Meter) / Thu 5s phat lai offline");
  Serial.println("  W / SYS           : Ket noi lai Wi-Fi & Server / Xem trang thai he thong");
  Serial.println("  LS                : Liet ke cac file trong the MicroSD");
  Serial.println("  RM <ten_file>     : Xoa file trong SD (vd: RM /Beacon_1.mp3)");
  Serial.println("  SD                : Mount lai the MicroSD");
  Serial.println("  B / B0 / B1       : Bat/Tat quet BLE");
  Serial.println("  M [moc]           : Calibrate this beacon at 1m, e.g. M 1 / M 2; saves per identity");
  Serial.println("  N <he_so>         : Doi he so moi truong (vd: N 2.2)");
  Serial.println("  H                 : Xem lai menu nay");
  Serial.println("==============================================================\n");
}

static void cli_execute_line(char* line) {
  while (*line == ' ' || *line == '\t') line++;
  size_t len = strlen(line);
  while (len > 0U && (line[len - 1U] == ' ' || line[len - 1U] == '\r' || line[len - 1U] == '\n')) {
    line[--len] = '\0';
  }
  if (len == 0U) return;

  char* arg1 = nullptr;
  char* sp1 = strchr(line, ' ');
  if (sp1 != nullptr) {
    *sp1 = '\0';
    arg1 = sp1 + 1;
    while (*arg1 == ' ') arg1++;
    if (*arg1 == '\0') arg1 = nullptr;
  }

  if (g_isUploadingAudio && !(str_eq_ci(line,"S") || str_eq_ci(line,"STOP") ||
      str_eq_ci(line,"VOL") || str_eq_ci(line,"SYS") || str_eq_ci(line,"H"))) {
    Serial.println("[CLI] Voice session busy; use S to cancel or VOL to adjust volume.");
    return;
  }
  if (str_eq_ci(line, "UUID") && arg1 != nullptr) {
    uint8_t parsed[16];
    if (!twoguide::parseUuid(arg1, strlen(arg1), parsed)) {
      Serial.println("[IBEACON] Invalid UUID; use 36 hexadecimal/hyphen characters.");
      return;
    }
    taskENTER_CRITICAL(&g_bleMux);
    memcpy(g_ibeaconUuid, parsed, sizeof(parsed));
    snprintf(g_ibeaconUuidText, sizeof(g_ibeaconUuidText), "%s", arg1);
    memset(g_bleTrackers, 0, sizeof(g_bleTrackers));
    memset(g_bleCooldownHistory, 0, sizeof(g_bleCooldownHistory));
    g_sortedBleCount = 0;
    taskEXIT_CRITICAL(&g_bleMux);
    g_prefs.begin(NVS_NAMESPACE, false);
    g_prefs.putString("iphone_uuid", arg1);
    g_prefs.end();
    g_handover.reset();
    if (g_playingBeaconNum > 0) g_handover.commit(g_playingBeaconNum, millis());
    ble_restart_evidence();
    Serial.print("[IBEACON] UUID saved: "); Serial.println(arg1);
  } else if (str_eq_ci(line, "CODE") && arg1 != nullptr) {
    char* end = nullptr;
    long code = strtol(arg1, &end, 10);
    if (end == arg1 || *end != '\0' || code < 1 || code > 4) {
      Serial.println("[CODE] Expected 1..4."); return;
    }
    g_currentArtifactNum = code;
    Serial.print("[CODE] Voice context = "); Serial.println(code);
  } else if (str_eq_ci(line, "H") || strcmp(line, "?") == 0) {
    cli_print_help();
  } else if (str_eq_ci(line, "T")) {
    spk_run_test();
  } else if (str_eq_ci(line, "PIN1")) {
    spk_reconfigure_pins(6, 5, 13);
    spk_run_test();
  } else if (str_eq_ci(line, "PIN2")) {
    Serial.println("[PIN2] Disabled: GPIO14/15 are INMP441 clocks. Use PIN1.");
  } else if (str_eq_ci(line, "VOL") && arg1 != nullptr) {
    spk_set_volume_pct((uint8_t)atoi(arg1), true);
  } else if (str_eq_ci(line, "S") || str_eq_ci(line, "STOP")) {
    g_aiStopRequested = true;
    player_stop();
  } else if (str_eq_ci(line, "R") || str_eq_ci(line, "REC")) {
    if (g_inAiPlayback) {
      Serial.println("[AI] Dang phat phan hoi AI (bam 'S' de dung truoc).");
    } else {
      voice_record_and_ask_ai();
    }
  } else if (str_eq_ci(line, "G") || str_eq_ci(line, "SEND")) {
    Serial.println("[CLI] Use switch ON to record, OFF to submit.");
  } else if (str_eq_ci(line, "A")) {
    Serial.println("[MIC] Auto-voice disabled: use GPIO17 switch.");
  } else if (str_eq_ci(line, "MIC")) {
    if (!g_inAiPlayback) mic_test_vu();
  } else if (str_eq_ci(line, "L")) {
    if (!g_inAiPlayback) mic_loopback_5s();
  } else if (str_eq_ci(line, "W")) {
    if (!g_inAiPlayback) wifi_connect();
  } else if (str_eq_ci(line, "SYS")) {
    net_print_status();
  } else if (str_eq_ci(line, "REPLAY")) {
    narration_begin_round();
  } else if (str_eq_ci(line, "PLAY") && arg1 != nullptr) {
    if (g_inAiPlayback) {
      Serial.println("[AI] Dang phat phan hoi AI (bam 'S' de dung truoc).");
    } else {
      player_start_file(arg1);
    }
  } else if (str_eq_ci(line, "PING")) {
    Serial.println("PONG");
  } else if (str_eq_ci(line, "RM") && arg1 != nullptr) {
    sd_remove_file(arg1);
  } else if (str_eq_ci(line, "RX") && arg1 != nullptr) {
    char* lastSp = strrchr(arg1, ' ');
    if (lastSp != nullptr) {
      *lastSp = '\0';
      uint32_t sz = (uint32_t)strtoul(lastSp + 1, nullptr, 10);
      sd_receive_over_serial(arg1, sz);
    } else {
      Serial.println("RX_ERR_ARG");
    }
  } else if (str_eq_ci(line, "LS")) {
    sd_list_files();
  } else if (str_eq_ci(line, "SD")) {
    sd_init();
  } else if (str_eq_ci(line, "B")) {
    ble_restart_evidence();
    g_bleAutoScan = !g_bleAutoScan;
    Serial.println(g_bleAutoScan ? "[BLE] BAT quet tu dong." : "[BLE] TAM DUNG quet BLE.");
  } else if (str_eq_ci(line, "B0")) {
    ble_restart_evidence();
    g_bleAutoScan = false;
    Serial.println("[BLE] TAM DUNG quet BLE.");
  } else if (str_eq_ci(line, "B1")) {
    ble_restart_evidence();
    g_bleAutoScan = true;
    Serial.println("[BLE] BAT quet tu dong.");
  } else if (str_eq_ci(line, "M")) {
    int32_t artifact = -1;
    if (arg1) {
      char* end = nullptr;
      const long parsed = strtol(arg1, &end, 10);
      if (end == arg1 || *end != '\0' || parsed < 1 || parsed > 9999) {
        Serial.println("[CAL] Expected M or M <beacon number 1..9999>."); return;
      }
      artifact = (int32_t)parsed;
    }
    ble_calibrate_1m(artifact);
  } else if (str_eq_ci(line, "N") && arg1 != nullptr) {
    float n = (float)atof(arg1);
    if (n >= 1.2f && n <= 4.5f) {
      taskENTER_CRITICAL(&g_bleMux);
      g_blePathLossN = n;
      for (auto& b : g_bleTrackers) {
        if (b.active && b.kalmanInit) b.lastDistanceM = ble_estimate_distance_m(b.kalmanRssi, b.txPower1m);
      }
      taskEXIT_CRITICAL(&g_bleMux);
      ble_restart_evidence();
      g_prefs.begin(NVS_NAMESPACE, false);
      g_prefs.putFloat("lossn", g_blePathLossN);
      g_prefs.end();
      Serial.print("[BLE] He so n = ");
      Serial.println(g_blePathLossN, 2);
    }
  } else {
    Serial.print("[CLI] Khong ro lenh: ");
    Serial.println(line);
  }
}

static void cli_poll_serial(void) {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();

    // Xu ly '+', '-' ngay lap tuc (ke ca khong bam Enter hoac go nhieu dau +++ / ---)
    if (g_serialCmdLen == 0U && c == '+') {
      spk_adjust_volume((int8_t)HP_VOL_STEP_PCT);
      continue;
    }
    if (g_serialCmdLen == 0U && c == '-') {
      spk_adjust_volume(-(int8_t)HP_VOL_STEP_PCT);
      continue;
    }

    if (c == '\r' || c == '\n') {
      if (g_serialCmdLen > 0U) {
        g_serialCmdBuf[g_serialCmdLen] = '\0';
        cli_execute_line(g_serialCmdBuf);
        g_serialCmdLen = 0U;
      }
    } else if ((g_serialCmdLen + 1U) < sizeof(g_serialCmdBuf)) {
      g_serialCmdBuf[g_serialCmdLen++] = c;
    }
  }
}

// ============================================================================
// 10. SETUP & LOOP
// ============================================================================

void setup(void) {
  Serial.begin(SERIAL_BAUD_RATE);
  delay(1500);
  pinMode(VOICE_BOOT_BTN_PIN, INPUT_PULLUP);
  pinMode(MIC_SWITCH_PIN, INPUT_PULLUP);
  g_micSwitch.begin(digitalRead(MIC_SWITCH_PIN) == LOW, millis());
  Serial.println("[MIC] Switch GPIO17 <-> GND. Boot ON requires OFF then ON.");

  Serial.println("\n=====================================================================");
  Serial.println("  ESP32-S3: BLE AUTO-SWITCH AUDIO + MIC INMP441 -> AI SERVER (HL-18)");
  Serial.println("=====================================================================");

  if (psramFound()) {
    Serial.print("[PSRAM] OK | ");
    Serial.print((unsigned long)(ESP.getPsramSize() / (1024UL * 1024UL)));
    Serial.println(" MB");
  } else {
    Serial.println("[PSRAM] CANH BAO: Chua bat PSRAM! Hay chon Tools -> PSRAM -> OPI PSRAM.");
  }

  sd_init();
  sd_list_files();

  spk_init();
  spk_play_startup_chime();

  mic_auto_detect();
  wifi_connect();

  ble_init();
  ble_start_bg_task();
  ws_start_bg_task();
  hub_publish_status();
  hub_start_status_task();
  cli_print_help();
}

void loop(void) {
  const twoguide::SwitchEvent event = mic_switch_poll();
  if (event == twoguide::SwitchEvent::Start) voice_record_and_ask_ai();
  if (g_hubHeartbeatRearmPending && !g_isUploadingAudio) {
    uint8_t mask = g_hubHeartbeatRearmMask;
    g_hubHeartbeatRearmPending = false;
    narration_begin_round(mask);
  }
  cli_poll_serial();
  ble_poll_core1_updates();
  if (g_audioState == AUDIO_STATE_PLAYING_WAV) player_step();
  wifi_poll_connection();
  hub_publish_status();
  delay(4);


}
