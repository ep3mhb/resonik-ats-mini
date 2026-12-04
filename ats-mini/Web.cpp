#include "WebControl.h"
#include "Web.h"
#include "Common.h"
#include "WifiSetup.h"
#include "Storage.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Memories.h"
#include "Draw.h"
#include "Splash.h"
#include "Screenshot.h"
#include "BleMode.h"
#include "Ota.h"
#include "Patches.h"
#include "PageTemplate.h"
#include "UpdateNotice.h"
#include "Backup.h"
#include "Ft8.h"
#include "BatteryTime.h"
#include "PageCommon.h"
#include "PageStatus.h"
#include "PageMemory.h"
#include "PageConfig.h"
#include "PageWiFi.h"
#include "PageUpdate.h"
#include "Resonik.h"
#include "PagePatches.h"
#include "PageLog.h"
#include "Diag.h"
#include "DigiPage.h"

#include <new>
#include <mutex>
#include <atomic>
#include <cerrno>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <time.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#define SPLASH_MAX_FILE_SIZE (512U * 1024U)

static String loginUsername = "";
static String loginPassword = "";
static AsyncWebServer server(80);

static void webSetConfig(AsyncWebServerRequest *request);
static void webSetWiFi(AsyncWebServerRequest *request);
static void webSetMemories(AsyncWebServerRequest *request);
static void webUploadSplash(AsyncWebServerRequest *request, const String &filename,
                            size_t index, uint8_t *data, size_t len, bool final);
static bool webIsAuthenticated(AsyncWebServerRequest *request);
static void webUploadFirmwareComplete(AsyncWebServerRequest *request);
static void webUpdatePage(AsyncWebServerRequest *request, const OtaStatus &status = otaStatus(), int code = 0);
static void webUploadFirmware(AsyncWebServerRequest *request, const String &filename,
                              size_t index, uint8_t *data, size_t len, bool final);
static void webPatchesPage(AsyncWebServerRequest *request);
static void webPatchesComplete(AsyncWebServerRequest *request);
static void webUploadPatch(AsyncWebServerRequest *request, const String &filename,
                           size_t index, uint8_t *data, size_t len, bool final);
static bool webParseUTCDateTime(const String &text, uint32_t *epoch);

// "Dubai (UTC+4)", "London (UTC+0, summer time)", or a plain "UTC+5:30"
static String webTimeZoneLabel(int i)
{
  const TimeZone &tz = timeZones[i];
  if(!tz.iana || i == 0) return(tz.desc);
  int m = abs(tz.stdMinutes);
  char text[48];
  snprintf(text, sizeof(text), "%s (UTC%c%d%s%s)", tz.desc, tz.stdMinutes < 0 ? '-' : '+', m / 60,
    m % 60 ? (m % 60 == 30 ? ":30" : ":45") : "", tz.rule != TZ_NONE ? ", summer time" : "");
  return(String(text));
}

// RESONIK R5: the Firmware row of the Status page. The row names itself, so
// no "F/W:" in front; the version as in the page header and the release
// names (v2.46-r5), then the day it was built, as "21 Nov 2026"
static String webFirmwareText()
{
  const char *d = __DATE__;   // "Nov 21 2026", the day space-padded
  char text[64];
  // R5: and the commit it was built from, so a radio can be matched with its build
  snprintf(text, sizeof(text), "v%d.%02d-r%d, built %d %.3s %s%s%s%s",
           VER_APP / 100, VER_APP % 100, VER_RESONIK, atoi(d + 4), d, d + 7,
           VER_BUILD[0] ? " (" : "", VER_BUILD, VER_BUILD[0] ? ")" : "");
  return(String(text));
}

static String webPage(const char *active, const char *body, const char *title, std::initializer_list<PageValue> values,
                      std::initializer_list<PageFragment> fragments = {});
static const String webRadioPage();
static const String webLogPage();
static const String webMemoryPage();
static const String webConfigPage();
static const String webWiFiPage();

// Apply Config settings on the main task, alongside receiver controls.
static struct
{
  std::mutex mutex;
  bool pending = false;
  int layout, region, stereo, brightness, sleepTimer, sleepMode, offTimer;
  int usbMode, tcpMode, bleMode, rds, wifiPowerDbm, blePowerDbm;
  int utcOffset, themeIndex;
  bool clamp, reverseScroll, halfStep, acceleration, zoom, autoCapacitor;
  int pendingAmpClass = -1; // A form may omit the amplifier setting.
  float pendingBatteryFactor = 0; // Zero until a calibration or reset is requested.
  bool setClock;
  uint32_t epoch;
} configSettings;

static std::atomic<int> pendingWiFiMode{-1};

struct SplashUploadState
{
  bool incomplete;
  bool tooLarge;
};

static bool webIsAuthenticated(AsyncWebServerRequest *request)
{
  return(loginUsername == "" || loginPassword == "" ||
         request->authenticate(loginUsername.c_str(), loginPassword.c_str()));
}

// One download owns the PSRAM buffer until completion, disconnect, or failure.
static struct
{
  enum State { Pending, Ready, Failed } state = Pending;
  std::mutex mutex;
  uint8_t *bmp = nullptr;
  char filename[sizeof("screenshot-yyyy-mm-dd-hh-mm-ss.bmp")];

  // Caller holds mutex, including on capture timeout or failure.
  void release()
  {
    free(bmp);
    bmp = nullptr;
  }
} screenshot;

static const char *webScreenshotAcquire()
{
  std::unique_lock<std::mutex> lock(screenshot.mutex);
  if(screenshot.bmp) return "A screenshot download is already in progress.";
  screenshot.bmp = (uint8_t *)heap_caps_malloc(BMP_FILE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!screenshot.bmp) return "Unable to allocate screenshot buffer.";
  screenshot.state = screenshot.Pending;

  // Yield to the main loop, but do not hold up the async web task indefinitely.
  uint32_t started = millis();
  while(screenshot.state == screenshot.Pending && millis() - started < 1000)
  {
    lock.unlock();
    delay(1);
    lock.lock();
  }
  if(screenshot.state == screenshot.Ready) return nullptr;
  screenshot.release();
  return screenshot.state == screenshot.Pending ? "Receiver is busy. Try again." : "Unable to capture screenshot.";
}

static void webScreenshotRelease()
{
  std::lock_guard<std::mutex> lock(screenshot.mutex);
  screenshot.release();
}

void webScreenshotTick()
{
  // Capture between redraws. A timeout cancels pending work; once ready,
  // the buffer stays unchanged until the download ends.
  std::lock_guard<std::mutex> lock(screenshot.mutex);
  if(screenshot.bmp && screenshot.state == screenshot.Pending)
  {
    strcpy(screenshot.filename, "screenshot.bmp");
    if(clockGetDate(nullptr, nullptr, nullptr, nullptr))
    {
      time_t now = time(NULL) + getCurrentUTCOffset() * 15 * 60;
      struct tm fields;
      gmtime_r(&now, &fields);
      strftime(screenshot.filename, sizeof(screenshot.filename), "screenshot-%Y-%m-%d-%H-%M-%S.bmp", &fields);
    }
    screenshot.state = screenshotCaptureBmp(screenshot.bmp) ? screenshot.Ready : screenshot.Failed;
  }
}

// Apply queued web operations on the main task. Screenshot capture runs earlier
// in the loop so these potentially blocking operations cannot delay it.
bool webTick()
{
  otaTick();
  bool redraw = patchesTick();
  std::unique_lock<std::mutex> lock(configSettings.mutex);
  if(configSettings.pending)
  {
    utcOffsetIdx = configSettings.utcOffset;
    if(rdsModeIdx != configSettings.rds)
      doRDSMode(configSettings.rds - rdsModeIdx);
    if(configSettings.setClock) clockSetEpoch(configSettings.epoch);
    themeIdx = configSettings.themeIndex;
    scrollDirection = configSettings.reverseScroll? -1 : 1;
    zoomMenu = configSettings.zoom;
    setEncoderHalfStep(configSettings.halfStep);
    encoderAcceleration = configSettings.acceleration;
    uiLayoutIdx = configSettings.layout;
    if(FmRegionIdx != configSettings.region)
      doFmRegion(configSettings.region - FmRegionIdx);
    if(fmStereoIdx != configSettings.stereo)
      doFmStereo(configSettings.stereo - fmStereoIdx);
    if(configSettings.pendingBatteryFactor)
    {
      batteryFactor = configSettings.pendingBatteryFactor;
      configSettings.pendingBatteryFactor = 0;
    }
    currentBrt = configSettings.brightness;
    doBrt(0);
    currentSleep = configSettings.sleepTimer;
    sleepModeIdx = configSettings.sleepMode;
    if(offTimerMinutes != configSettings.offTimer)
    {
      offTimerMinutes = configSettings.offTimer;
      offTimerRestart();
    }
    if(wifiPowerDbm != configSettings.wifiPowerDbm)
    {
      int8_t previousPowerDbm = wifiPowerDbm.load();
      wifiPowerDbm = configSettings.wifiPowerDbm;
      if(!wifiApplyPower())
      {
        wifiPowerDbm = previousPowerDbm;
        wifiApplyPower();
        statusShow("Wi-Fi power failed", "Previous setting kept");
      }
    }
    if(blePowerDbm != configSettings.blePowerDbm)
    {
      blePowerDbm = configSettings.blePowerDbm;
      bleApplyPower();
    }
    usbModeIdx = configSettings.usbMode;
    tcpModeIdx = configSettings.tcpMode;
    if(configSettings.bleMode == BLE_UNPAIR_ALL || bleModeIdx != configSettings.bleMode)
    {
      bleModeIdx = configSettings.bleMode;
      bleInit(bleModeIdx);
    }
    if(audioClamp != configSettings.clamp)
    {
      audioClamp = configSettings.clamp;
      // Switch hardware mute methods if the receiver is currently muted.
      if(AUDIO_MUTE >= 0 && muteOn(MUTE_FORCE)) muteOn(MUTE_FORCE, true);
    }
    if(configSettings.pendingAmpClass >= 0)
      setAmpClassD(configSettings.pendingAmpClass == 1);
    configSettings.pendingAmpClass = -1;
    if(autoAntennaCapacitor != configSettings.autoCapacitor)
    {
      autoAntennaCapacitor = configSettings.autoCapacitor;
      if(currentMode != FM) selectBand(bandIdx, false);
    }
    prefsRequestSave(SAVE_SETTINGS, true);
    configSettings.pending = false;
    redraw = true;
  }
  lock.unlock();

  int wifiMode = pendingWiFiMode.exchange(-1);
  if(wifiMode >= 0)
  {
    wifiModeIdx = wifiMode;
    prefsRequestSave(SAVE_SETTINGS, true);
    wifiPopupRearm();
    netInit(wifiModeIdx);
    redraw = true;
  }
  return redraw;
}

//
// Initialize internal web server
//
void webInit()
{
  // Reload authentication on each network initialization, but register routes once.
  prefs.begin("network", true, STORAGE_PARTITION);
  loginUsername = prefs.getString("loginusername", "");
  loginPassword = prefs.getString("loginpassword", "");
  prefs.end();

  static bool initialized = false;
  if(initialized) return;
  initialized = true;

  // RESONIK R4 (test): live screen, controls and audio at /control
  webControlInit(server, webIsAuthenticated);

  server.on("/", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    request->send(200, "text/html", webRadioPage());
  });

  server.on("/memory", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    request->send(200, "text/html", webMemoryPage());
  });
  server.on("/memory", HTTP_POST, webSetMemories);

  server.on("/config", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    request->send(200, "text/html", webConfigPage());
  });

  server.on("/wifi", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    request->send(200, "text/html", webWiFiPage());
  });
  server.on("/wifi", HTTP_POST, webSetWiFi);

  server.on("/screenshot.bmp", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    if(const char *error = webScreenshotAcquire())
      return request->send(503, "text/plain", error);
    AsyncWebServerResponse *response = request->beginResponse(200, "image/bmp", screenshot.bmp, BMP_FILE_SIZE);
    if(!response)
    {
      webScreenshotRelease();
      return request->send(503, "text/plain", "Unable to start screenshot download.");
    }
    // The server closes the connection after the response; aborts release it too.
    request->onDisconnect(webScreenshotRelease);
    response->addHeader("Content-Disposition", String("attachment; filename=\"") + screenshot.filename + "\"");
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });

  // RESONIK R5: the Log page (logger on or off, the latest lines, download,
  // delete) and the log itself as a CSV file
  server.on("/log", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    request->send(200, "text/html", webLogPage());
  });
  server.on("/log", HTTP_POST, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    if(request->hasParam("clear", true)) loggerClear();
    else if(request->hasParam("interval", true))
    {
      int v = request->getParam("interval", true)->value().toInt();
      if(v >= 0 && v < LOG_CLEAR && v != loggerIdx)
      {
        loggerIdx = v;
        prefsRequestSave(SAVE_SETTINGS, true);
      }
    }
    request->redirect("/log");
  });
  server.on("/log.csv", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    if(!LittleFS.exists(LOG_PATH)) return request->redirect("/log");
    AsyncWebServerResponse *response = request->beginResponse(LittleFS, LOG_PATH, "text/csv", true);
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });

  // RESONIK R5: the Digital page's sound since its last change of mode or
  // channel, the last minute of it, as a WAV file (Web Control: Save audio)
  server.on("/digi.wav", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    static const int16_t *data;
    static uint32_t n, rate;
    static char info[96];
    static uint8_t hdr[44];
    if(!digiCaptureGet(&data, &n, &rate, info, sizeof(info)))
      return request->send(404, "text/plain", "No sound kept yet: open the Digital page, wait a few seconds, then try again.");
    uint32_t bytes = n * 2;
    auto le32 = [](uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; };
    memcpy(hdr, "RIFF", 4); le32(hdr + 4, 36 + bytes); memcpy(hdr + 8, "WAVEfmt ", 8);
    le32(hdr + 16, 16); hdr[20] = 1; hdr[21] = 0; hdr[22] = 1; hdr[23] = 0;
    le32(hdr + 24, rate); le32(hdr + 28, rate * 2);
    hdr[32] = 2; hdr[33] = 0; hdr[34] = 16; hdr[35] = 0;
    memcpy(hdr + 36, "data", 4); le32(hdr + 40, bytes);
    AsyncWebServerResponse *response = request->beginResponse("audio/wav", 44 + bytes,
      [](uint8_t *buf, size_t maxLen, size_t index) -> size_t {
        size_t total = 44 + n * 2, done = 0;
        if(index >= total) return 0;
        while(done < maxLen && index + done < total)
        {
          size_t i = index + done;
          if(i < 44) buf[done++] = hdr[i];
          else
          {
            // What the decoder hears (the ADC's level already off), louder
            uint32_t k = (i - 44) / 2;
            int32_t w = (int32_t)data[k] * 8;
            int16_t v = (int16_t)(w > 32767 ? 32767 : w < -32767 ? -32767 : w);
            buf[done++] = ((i - 44) & 1) ? (uint8_t)(v >> 8) : (uint8_t)v;
          }
        }
        return done;
      });
    response->addHeader("Content-Disposition", "attachment; filename=\"resonik-digital.wav\"");
    response->addHeader("X-Resonik-Info", info);
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });

  // RESONIK test builds: the audio of the last FT8/FT4 slot as a WAV file
  server.on("/ft8.wav", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    extern bool ft8CaptureGet(const int16_t **data, uint32_t *n, char *info, size_t infoSize);
    static const int16_t *data;
    static uint32_t n;
    static char info[160];
    static uint8_t hdr[44];
    if(!ft8CaptureGet(&data, &n, info, sizeof(info)))
      return request->send(404, "text/plain", "No slot kept. Test builds only: open FT8, wait for two slots, close the page, then try again.");
    uint32_t bytes = n * 2;
    auto le32 = [](uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; };
    memcpy(hdr, "RIFF", 4); le32(hdr + 4, 36 + bytes); memcpy(hdr + 8, "WAVEfmt ", 8);
    le32(hdr + 16, 16); hdr[20] = 1; hdr[21] = 0; hdr[22] = 1; hdr[23] = 0;
    le32(hdr + 24, ft8SampleRate()); le32(hdr + 28, ft8SampleRate() * 2);   // R5: 6 or 12 kHz
    hdr[32] = 2; hdr[33] = 0; hdr[34] = 16; hdr[35] = 0;
    memcpy(hdr + 36, "data", 4); le32(hdr + 40, bytes);
    AsyncWebServerResponse *response = request->beginResponse("audio/wav", 44 + bytes,
      [](uint8_t *buf, size_t maxLen, size_t index) -> size_t {
        size_t total = 44 + n * 2, done = 0;
        if(index >= total) return 0;
        while(done < maxLen && index + done < total)
        {
          size_t i = index + done;
          if(i < 44) buf[done++] = hdr[i];
          else
          {
            // Raw ADC counts around 2048: centred and scaled for listening
            uint32_t k = (i - 44) / 2;
            int16_t v = (int16_t)((data[k] - 2048) * 8);
            buf[done++] = ((i - 44) & 1) ? (uint8_t)(v >> 8) : (uint8_t)v;
          }
        }
        return done;
      });
    response->addHeader("Content-Disposition", "attachment; filename=\"resonik-ft8-slot.wav\"");
    response->addHeader("X-Resonik-Info", info);
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });
  server.on("/ft8.txt", HTTP_GET, [] (AsyncWebServerRequest *request) {
    extern bool ft8CaptureGet(const int16_t **data, uint32_t *n, char *info, size_t infoSize);
    const int16_t *d; uint32_t n; char info[160];
    if(!ft8CaptureGet(&d, &n, info, sizeof(info))) return request->send(404, "text/plain", "No slot kept");
    request->send(200, "text/plain", String(info) + "\n");
  });

  // RESONIK test builds: slow-loop log
  server.on("/diag.txt", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    extern void diagDump(String &out);
    String out;
    diagDump(out);
    AsyncWebServerResponse *response = request->beginResponse(200, "text/plain", out);
    response->addHeader("Content-Disposition", "attachment; filename=\"resonik-diag.txt\"");
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });

  server.on("/splash.png", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!LittleFS.exists(SPLASH_PATH))
      return request->send(404, "text/plain", "Not found");
    request->send(LittleFS, SPLASH_PATH, "image/png");
  });

  server.onNotFound([] (AsyncWebServerRequest *request) {
    request->send(404, "text/plain", "Not found");
  });

  // RESONIK R5: backup and restore of all settings
  server.on("/backup.txt", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    AsyncWebServerResponse *response = request->beginResponse(200, "text/plain", backupMake());
    response->addHeader("Content-Disposition", "attachment; filename=\"resonik-backup.txt\"");
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });
  server.on("/restore", HTTP_POST, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    const char *error = backupCheck();
    // R5: in the same frame as every page
    request->send(error ? 400 : 200, "text/html", webPage("/config", pageRestoreResult, pageConfigTitle, {
      {"message", error ? error : "Backup accepted. The radio restarts with the restored settings."}
    }));
  }, [] (AsyncWebServerRequest *request, const String &filename, size_t index, uint8_t *data, size_t len, bool final) {
    if(!webIsAuthenticated(request)) return;
    backupUpload(index, data, len, final);
  });

  // This method saves configuration form contents
  server.on("/setconfig", HTTP_POST, webSetConfig, webUploadSplash);

  // Register subpaths first: the server also matches /update to /update/... .
  server.on("/update/upload", HTTP_POST, webUploadFirmwareComplete, webUploadFirmware);
  server.on("/update", HTTP_GET, [](AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    webUpdatePage(request, otaStatus(), 200);
  });
  server.on("/update", HTTP_POST, [](AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    if(!otaRequestLatest(request->hasParam("action", true) && request->getParam("action", true)->value() == "install"))
      return webUpdatePage(request, {OTA_FAILED, "An update is already in progress."}, 409);
    request->redirect("/update");
  });

  server.on("/patches", HTTP_GET, webPatchesPage);
  server.on("/patches", HTTP_POST, webPatchesComplete, webUploadPatch);

  // Start web server
  server.begin();
}

static void webUploadFirmware(AsyncWebServerRequest *request, const String &filename,
                              size_t index, uint8_t *data, size_t len, bool)
{
  if(!webIsAuthenticated(request) || request->getResponse()) return;

  if(!index)
  {
    if(!filename.endsWith(".bin"))
      return webUpdatePage(request, {OTA_FAILED, "Select a firmware .bin file."});
    const auto *param = request->getParam("size", true);
    if(!param) return webUpdatePage(request, {OTA_FAILED, "Invalid firmware size."});
    size_t imageSize = strtoul(param->value().c_str(), nullptr, 10);
    // Round-trip the number to reject signs, whitespace, suffixes, and overflow.
    if(!imageSize || imageSize > request->contentLength() || String(imageSize) != param->value())
      return webUpdatePage(request, {OTA_FAILED, "Invalid firmware size."});
    if(!otaBegin(imageSize))
      return webUpdatePage(request, {OTA_FAILED, "An update is already in progress."}, 409);
    request->client()->setRxTimeout(15);
    request->onDisconnect([]() { otaEndUpload(); });
  }

  if(!otaWrite(data, len)) return webUpdatePage(request);
}

static void webUploadFirmwareComplete(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();
  if(request->getResponse()) return; // Preserve an upload error queued above.
  if(!request->hasParam("firmware", true, true))
    return webUpdatePage(request, {OTA_FAILED, "No complete firmware uploaded."});
  otaFinish();
  webUpdatePage(request);
}

static void webUploadSplash(AsyncWebServerRequest *request, const String &filename,
                            size_t index, uint8_t *data, size_t len, bool final)
{
  if(!webIsAuthenticated(request)) return;

  if(index == 0)
  {
    LittleFS.remove(SPLASH_TEMP_PATH);

    SplashUploadState *state = static_cast<SplashUploadState *>(calloc(1, sizeof(SplashUploadState)));
    if(!state) return;

    request->_tempObject = state;
    request->onDisconnect([request, state]() {
      if(state->incomplete)
        request->_tempFile.close();

      // Discard an upload that was not installed by webSetConfig().
      LittleFS.remove(SPLASH_TEMP_PATH);
    });

    // The browser filter is only advisory, so enforce the extension here too.
    if(filename.endsWith(".png"))
    {
      request->_tempFile = LittleFS.open(SPLASH_TEMP_PATH, "w");
      state->incomplete = request->_tempFile;
    }
  }

  SplashUploadState *state = static_cast<SplashUploadState *>(request->_tempObject);

  if(request->_tempFile && len)
  {
    if((index + len) > SPLASH_MAX_FILE_SIZE)
    {
      state->tooLarge = true;
      state->incomplete = false;
      request->_tempFile.close();
      LittleFS.remove(SPLASH_TEMP_PATH);
    }
    else if(request->_tempFile.write(data, len) != len)
    {
      state->incomplete = false;
      request->_tempFile.close();
      LittleFS.remove(SPLASH_TEMP_PATH);
    }
  }

  if(final && request->_tempFile)
    request->_tempFile.close();

  if(final && state)
    state->incomplete = false;
}

static bool webConfigNumber(AsyncWebServerRequest *request, const char *name, int &value,
                            int minimum, int maximum, int step = 1)
{
  if(!request->hasParam(name, true)) return false;
  const String &text = request->getParam(name, true)->value();
  if(!text.length()) return false;
  int number = 0;
  for(size_t i = 0; i < text.length(); i++)
  {
    if(text[i] < '0' || text[i] > '9') return false;
    number = number * 10 + text[i] - '0';
    if(number > maximum) return false;
  }
  if(number < minimum || (number - minimum) % step) return false;
  value = number;
  return true;
}

// Accept only canonical integer strings and supported power values.
static bool webConfigPower(AsyncWebServerRequest *request, const char *name, int &value,
                           bool (*isValid)(int))
{
  if(!request->hasParam(name, true)) return false;
  const String &text = request->getParam(name, true)->value();
  if(!text.length() || text.length() > 4) return false;
  int power = text.toInt();
  if(text != String(power) || !isValid(power)) return false;
  value = power;
  return true;
}

void webSetConfig(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();

  int layout, region, stereo, brightness, sleepTimer, sleepMode, offTimer;
  int usbMode, tcpMode, bleMode, rds, wifiPowerDbm, blePowerDbm;
  int utcOffset, themeIndex;
  int ampClass = -1;
  if(request->hasParam("ampclass", true) && !webConfigNumber(request, "ampclass", ampClass, ampClassFixedD ? 1 : 0, 1))
    return request->send(400, "text/plain", "Invalid amplifier class.");

  if(!webConfigNumber(request, "uilayout", layout, 0, getTotalUILayouts() - 1) ||
     !webConfigNumber(request, "fmregion", region, 0, getTotalFMRegions() - 1) ||
     !webConfigNumber(request, "fmstereo", stereo, 0, getTotalFMStereoModes() - 1) ||
     !webConfigNumber(request, "brightness", brightness, 10, 255, 5) ||
     !webConfigNumber(request, "sleeptimer", sleepTimer, 0, 255, 5) ||
     !webConfigNumber(request, "sleepmode", sleepMode, 0, getTotalSleepModes() - 1) ||
     !webConfigNumber(request, "offtimer", offTimer, 0, 240, 5) ||
     !webConfigNumber(request, "usbmode", usbMode, 0, getTotalUSBModes() - 1) ||
     !webConfigNumber(request, "tcpmode", tcpMode, 0, getTotalTCPModes() - 1) ||
     !webConfigPower(request, "wifipower", wifiPowerDbm, wifiPowerValid) ||
     !webConfigPower(request, "blepower", blePowerDbm, blePowerValid) ||
     !webConfigNumber(request, "blemode", bleMode, 0, getTotalBluetoothModes() - 1) ||
     !webConfigNumber(request, "rds", rds, 0, getTotalRDSModes() - 1) ||
     !webConfigNumber(request, "utcoffset", utcOffset, 0, getTotalUTCOffsets() - 1) ||
     !webConfigNumber(request, "theme", themeIndex, 0, getTotalThemes() - 1))
    return request->send(400, "text/plain", "Invalid configuration value. Reload the Config page and try again.");

  auto *nameParam = request->getParam("receivername", true);
  if(nameParam && !receiverNameValid(nameParam->value()))
    return request->send(400, "text/plain", "Use up to 16 ASCII letters, digits, spaces or hyphens for the receiver name. Start and end with a letter or digit.");

  float factor = 0; // Preserve the current or pending factor on an ordinary save.
  if(request->hasParam("batteryvoltage", true))
  {
    const String &value = request->getParam("batteryvoltage", true)->value();
    if(value.length())
    {
      char *end;
      errno = 0;
      double volts = strtod(value.c_str(), &end);
      if(errno == ERANGE || end != value.c_str() + value.length() ||
         !(volts == 0 || (volts >= 3.0 && volts <= 4.2)))
        return request->send(400, "text/plain", "Enter 3.00 to 4.20 V to calibrate or 0 to restore the default.");
      factor = volts == 0 ? DEFAULT_BATTERY_FACTOR : batteryCalibrationFactor(volts);
      if(!factor)
        return request->send(400, "text/plain", "Battery ADC reading is out of range.");
    }
  }

  uint32_t epoch;
  bool setClock = false;

  if(request->hasParam("datetime", true))
  {
    String dateTime = request->getParam("datetime", true)->value();
    if(dateTime != "")
    {
      if(!webParseUTCDateTime(dateTime, &epoch))
        return request->send(400, "text/plain", "Date/time must use the YYYY-mm-dd HH:MM:SS format and contain a valid UTC date and time.");
      setClock = true;
    }
  }

  bool deleteSplash = request->hasParam("deletesplash", true);
  auto *upload = request->getParam("splash", true, true);
  bool installSplash = !deleteSplash && upload && !upload->value().isEmpty();
  if(installSplash)
  {
    SplashUploadState *state = static_cast<SplashUploadState *>(request->_tempObject);
    if(state && state->tooLarge)
      return request->send(413, "text/plain", "The splash image must not exceed 512 KB.");

    if(!upload->value().endsWith(".png"))
      return request->send(400, "text/plain", "The splash image filename must end in .png.");

    if(!LittleFS.exists(SPLASH_TEMP_PATH))
      return request->send(500, "text/plain", "The splash image could not be stored.");

    String error = splashValidate();
    if(!error.isEmpty())
      return request->send(400, "text/plain", error);
  }

  if(nameParam && !prefsSaveReceiverName(nameParam->value()))
    return request->send(500, "text/plain", "Could not save the receiver name.");

  if((deleteSplash && LittleFS.exists(SPLASH_PATH) && !LittleFS.remove(SPLASH_PATH)) ||
     (installSplash && !LittleFS.rename(SPLASH_TEMP_PATH, SPLASH_PATH)))
  {
    String error = deleteSplash? "The splash image could not be deleted." : "The splash image could not be installed.";
    if(nameParam) error += " The receiver name was saved.";
    error += " Other settings were not applied.";
    return request->send(500, "text/plain", error);
  }

  {
    std::lock_guard<std::mutex> lock(configSettings.mutex);
    configSettings.utcOffset = utcOffset;
    configSettings.themeIndex = themeIndex;
    configSettings.reverseScroll = request->hasParam("scroll", true);
    configSettings.zoom = request->hasParam("zoom", true);
    configSettings.halfStep = request->hasParam("encoderhalfstep", true);
    configSettings.acceleration = request->hasParam("encoderacceleration", true);
    configSettings.rds = rds;
    configSettings.setClock = setClock;
    configSettings.epoch = setClock? epoch : 0;
    configSettings.layout = layout;
    configSettings.region = region;
    configSettings.stereo = stereo;
    if(factor) configSettings.pendingBatteryFactor = factor;
    configSettings.brightness = brightness;
    configSettings.sleepTimer = sleepTimer;
    configSettings.sleepMode = sleepMode;
    configSettings.offTimer = offTimer;
    configSettings.usbMode = usbMode;
    configSettings.tcpMode = tcpMode;
    configSettings.bleMode = bleMode;
    configSettings.wifiPowerDbm = wifiPowerDbm;
    configSettings.blePowerDbm = blePowerDbm;
    if(ampClass >= 0) configSettings.pendingAmpClass = ampClass;
    configSettings.clamp = request->hasParam("audioclamp", true);
    configSettings.autoCapacitor = request->hasParam("autoantcap", true);
    configSettings.pending = true;
  }

  // Show config page again
  request->redirect("/config");
}

static void webSetWiFi(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();

  int wifiMode;
  if(!webConfigNumber(request, "wifimode", wifiMode, 0, getTotalWiFiModes() - 1))
    return request->send(400, "text/plain", "Invalid Wi-Fi mode.");

  prefs.begin("network", false, STORAGE_PARTITION);

  // Save user name and password
  if(request->hasParam("username", true) && request->hasParam("password", true))
  {
    loginUsername = request->getParam("username", true)->value();
    loginPassword = request->getParam("password", true)->value();

    prefs.putString("loginusername", loginUsername);
    prefs.putString("loginpassword", loginPassword);
  }

  // Save SSIDs and their passwords
  bool haveSSID = false;
  for(int j=0 ; j<3 ; j++)
  {
    char nameSSID[16], namePASS[16];

    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    if(request->hasParam(nameSSID, true) && request->hasParam(namePASS, true))
    {
      String ssid = request->getParam(nameSSID, true)->value();
      String pass = request->getParam(namePASS, true)->value();
      prefs.putString(nameSSID, ssid);
      prefs.putString(namePASS, pass);
      haveSSID |= ssid != "" && pass != "";
    }
  }

  // Save hidden SSID scanning preference
  bool wifiScanHidden = request->hasParam("wifiscanhidden", true);
  netSetScanHidden(wifiScanHidden);
  prefs.putBool("wifiscanhidden", wifiScanHidden);

  prefs.end();

  if(wifiMode != wifiModeIdx)
  {
    // Finish the response before switching off or reconfiguring its network.
    AsyncWebServerResponse *response = request->beginResponse(200, "text/plain",
      "Settings saved. Wi-Fi mode is changing. Reconnect to the receiver if needed. "
      "Off and Sync Only do not provide a web interface.");
    response->addHeader("Connection", "close");
    request->onDisconnect([wifiMode]() { pendingWiFiMode.store(wifiMode); });
    request->send(response);
    return;
  }

  request->redirect("/wifi");

  // If we are currently in AP mode, and infrastructure mode requested,
  // and there is at least one SSID / PASS pair, request network connection
  if(haveSSID && (wifiModeIdx>NET_AP_ONLY) && (WiFi.status()!=WL_CONNECTED))
    netRequestConnect();
}

static bool webParseUTCDateTime(const String &text, uint32_t *epoch)
{
  int year, month, day, hour, minute, second;
  return(epoch && text.length() == 19 &&
         sscanf(text.c_str(), "%4d-%2d-%2d %2d:%2d:%2d",
                &year, &month, &day, &hour, &minute, &second) == 6 &&
         clockUTCDateTimeToEpoch(year, month, day, hour, minute, second, epoch));
}

// Every page: the shared frame (PageCommon.h), the page itself, the footer.
// active: the page's path, lit in the menu
static String webPage(const char *active, const char *body, const char *title, std::initializer_list<PageValue> values,
                      std::initializer_list<PageFragment> fragments)
{
  String page;
  pageReserve(page, sizeof(pageStart) + sizeof(pageFrameBrand) + 1024 + strlen(body) + sizeof(pageEnd) + 64);
  pageAppend(page, pageStart, {{"title", title}});
  webFrameTop(page, active);
  // RESONIK R5: a newer release is out
  if(updNoticeWaiting())
  {
    char v[16];
    updNoticeVersionText(v, sizeof(v), updNoticeVersion());
    page += "<p style=\"max-width:768px;box-sizing:border-box;margin:0 auto 12px;background:#06D7A0;color:#041F29;padding:.5em 1em;border-radius:8px;font-weight:600\">New firmware RESONIK ";
    page += v;
    page += " is available. <a href=\"/update\" style=\"color:#041F29\">Update over Wi-Fi</a></p>";
  }
  pageAppend(page, body, values, fragments);
  page += pageEnd;
  return page;
}

static float webBatteryVoltage()
{
  float factor;
  {
    std::lock_guard<std::mutex> lock(configSettings.mutex);
    factor = configSettings.pendingBatteryFactor ? configSettings.pendingBatteryFactor : batteryFactor;
  }
  return batteryMonitor(factor);
}

static const String webRadioPage()
{
  String ip = "";
  String ssid = "";
  String receiverTime = "Not synchronized";
  int offsetMinutes = getCurrentUTCOffset() * 15;
  int offsetMagnitude = abs(offsetMinutes);
  char utcOffset[10];
  snprintf(utcOffset, sizeof(utcOffset), "UTC%c%02d:%02d",
           offsetMinutes < 0? '-' : '+', offsetMagnitude / 60, offsetMagnitude % 60);
  String freq = currentMode == FM?
    String(currentFrequency / 1000000.0) + "MHz "
  : String(currentFrequency / 1000.0) + "kHz ";

  if(clockAvailable())
  {
    time_t localTime = time(NULL) + offsetMinutes * 60;
    struct tm fields;
    gmtime_r(&localTime, &fields);
    char text[20];

    strftime(text, sizeof(text),
             clockGetDate(NULL, NULL, NULL, NULL)? "%Y-%m-%d %H:%M:%S" : "%H:%M:%S",
             &fields);

    receiverTime = text;
  }

  receiverTime += " " + String(getCurrentTimeZoneAbbr()) + " (" + String(utcOffset) + ")";

  if(WiFi.status()==WL_CONNECTED)
  {
    ip = WiFi.localIP().toString();
    ssid = WiFi.SSID();
  }
  else
  {
    ip = WiFi.softAPIP().toString();
    ssid = receiverName;
  }

  // RESONIK R5: uptime, last restart, temperature, memory, Wi-Fi signal
  uint32_t up = millis() / 1000;
  char uptime[24];
  if(up >= 86400) snprintf(uptime, sizeof(uptime), "%ud %uh %02um", (unsigned)(up / 86400), (unsigned)(up / 3600 % 24), (unsigned)(up / 60 % 60));
  else snprintf(uptime, sizeof(uptime), "%uh %02um %02us", (unsigned)(up / 3600), (unsigned)(up / 60 % 60), (unsigned)(up % 60));
  const char *reset;
  switch(esp_reset_reason())
  {
    case ESP_RST_POWERON:  reset = "Switched on"; break;
    case ESP_RST_SW:       reset = "Restarted by the firmware (update, settings)"; break;
    case ESP_RST_PANIC:    reset = "Crash (software error)"; break;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      reset = "Watchdog (the firmware hung)"; break;
    case ESP_RST_BROWNOUT: reset = "Low voltage (brownout)"; break;
    case ESP_RST_DEEPSLEEP: reset = "Woke from sleep"; break;
    case ESP_RST_EXT:      reset = "Reset button"; break;
    case ESP_RST_USB:      reset = "USB"; break;
    default:               reset = "Unknown"; break;
  }
  String wrssi = WiFi.status() == WL_CONNECTED ? String(WiFi.RSSI()) + " dBm" : String("Not connected");

  // RESONIK R5: a word on each figure, with a colour: good, fair or bad
  auto grade = [](int v, int good, int fair) { return(v >= good ? "good" : v >= fair ? "fair" : "bad"); };
  bool fm = currentMode == FM;
  const char *rssiC = grade(rssi, fm ? 25 : 20, fm ? 12 : 8);
  const char *rssiV = rssi >= 40 ? "strong signal" : rssi >= (fm ? 25 : 20) ? "good signal" : rssi >= (fm ? 12 : 8) ? "fair, may be noisy" : "weak";
  const char *snrC = grade(snr, 15, 8);
  const char *snrV = snr >= 25 ? "excellent, clean sound" : snr >= 15 ? "good" : snr >= 8 ? "fair, some noise" : "poor, noisy";
  float bv = batteryMonitor();
  int soc = (int)(batterySocFromVolts(bv) + 0.5f);
  char batV[40];
  const char *batC;
  if(bv > 4.3f) { snprintf(batV, sizeof(batV), "on USB power"); batC = "good"; }
  else { snprintf(batV, sizeof(batV), "about %d%%%s", soc, soc < 20 ? ", charge soon" : ""); batC = grade(soc, 50, 20); }
  bool badReset = false;
  switch(esp_reset_reason())
  {
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: case ESP_RST_BROWNOUT: badReset = true; break;
    default: break;
  }
  const char *rstV = !badReset ? "normal" : esp_reset_reason() == ESP_RST_BROWNOUT ? "battery too low" : "should not happen: please report it";
  int tempC = (int)temperatureRead();
  const char *tmpC = tempC < 60 ? "good" : tempC < 75 ? "fair" : "bad";
  const char *tmpV = tempC < 60 ? "normal" : tempC < 75 ? "warm" : "hot";
  int heapLow = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024;
  const char *memC = grade(heapLow, 40, 20);
  const char *memV = heapLow >= 40 ? "plenty" : heapLow >= 20 ? "tight" : "low: please report it";
  int wr = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : -200;
  const char *wifiC = wr == -200 ? "fair" : grade(wr, -70, -80);
  const char *wifiV = wr == -200 ? "off" : wr >= -60 ? "excellent" : wr >= -70 ? "good" : wr >= -80 ? "weak, pages may be slow" : "poor, may drop";
  // R5: the Processor line gives the CPU setting, the figure the menu and
  // the Web Control settings show. The speed of the moment differs from it
  // while a browser has Web Control open (240 MHz), and the Status page is
  // nearly always asked for from that page: it showed 240 MHz whatever was
  // set (Mohammad, 21 Nov). Only a decoder page open on the radio is said.
  char cpuNote[80] = "";
  if((currentCmd == CMD_FT8 || currentCmd == CMD_DIGI) && perfSetMhz() < 240)
    strlcpy(cpuNote, "Running at 240 MHz while the FT8 or Digital page is open.", sizeof(cpuNote));
  // The memory line under the table (it was at the foot of every page)
  multi_heap_info_t heap, psram;
  heap_caps_get_info(&heap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return webPage("/", pageStatus, pageStatusTitle, {
    {"cpu_note", String(cpuNote)},
    {"uptime", String(uptime)}, {"reset", diagLastText()[0] ? String(reset) + ". For a report: " + diagLastText() : String(reset)},
    {"temp", String(temperatureRead(), 0)}, {"cpu", String(perfSetMhz())},
    {"heap", String(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024)},
    {"psram", String(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)},
    {"heapmin", String(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024)},
    {"wrssi", wrssi},
    {"rssi_c", String(rssiC)}, {"rssi_v", String(rssiV)}, {"snr_c", String(snrC)}, {"snr_v", String(snrV)},
    {"bat_c", String(batC)}, {"bat_v", String(batV)}, {"rst_c", String(badReset ? "bad" : "good")}, {"rst_v", String(rstV)},
    {"tmp_c", String(tmpC)}, {"tmp_v", String(tmpV)}, {"mem_c", String(memC)}, {"mem_v", String(memV)},
    {"wifi_c", String(wifiC)}, {"wifi_v", String(wifiV)},
    {"ip", ip}, {"ssid", ssid},
    {"mac", String(getMACAddress())}, {"version", webFirmwareText()},
    {"time", receiverTime}, {"band", getCurrentBand()->bandName},
    {"frequency", freq}, {"mode", bandModeDesc[currentMode]},
    {"rssi", String(rssi)}, {"snr", String(snr)}, {"battery", String(webBatteryVoltage())},
    {"heap_used", String(heap.total_allocated_bytes / 1024.0, 1)}, {"heap_free", String(heap.total_free_bytes / 1024.0, 1)},
    {"psram_used", String(psram.total_allocated_bytes / 1024.0, 1)}, {"psram_free", String(psram.total_free_bytes / 1024.0, 1)}
  });
}

static void webSetMemories(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();

  // Validate a complete replacement before modifying any live slots.
  Memory *pending = static_cast<Memory *>(ps_calloc(getTotalMemories(), sizeof(Memory)));
  if(!pending) return request->send(503, "text/plain", "Not enough memory to save the slots.");
  const char *error = nullptr;
  int slot = 0;
  for(; slot<getTotalMemories() ; slot++)
  {
    String suffix(slot);
    const auto *name = request->getParam("name" + suffix, true);
    const auto *band = request->getParam("band" + suffix, true);
    const auto *freq = request->getParam("freq" + suffix, true);
    const auto *mode = request->getParam("mode" + suffix, true);
    if(!name || !band || !freq || !mode)
    {
      error = "Missing slot fields.";
      break;
    }

    Memory &mem = pending[slot];
    const String &label = name->value();
    if(label.length() >= sizeof(mem.name)) error = "Names must be at most 9 characters.";
    for(size_t i=0 ; !error && i<label.length() ; i++)
      if((uint8_t)label[i]<0x20 || (uint8_t)label[i]>0x7e)
        error = "Names must contain printable ASCII characters.";
    if(error) break;
    memcpy(mem.name, label.c_str(), label.length());

    const String &number = freq->value();
    if(!number.length() || number.length()>10) error = "Invalid frequency in Hz.";
    uint64_t hz = 0;
    for(size_t i=0 ; !error && i<number.length() ; i++)
    {
      if(number[i]<'0' || number[i]>'9') error = "Invalid frequency in Hz.";
      else hz = hz * 10 + number[i] - '0';
    }
    if(hz>UINT32_MAX) error = "Frequency is out of range.";
    if(error) break;
    mem.freq = hz;

    mem.mode = AM;
    if(mode->value().length() || mem.freq)
    {
      mem.mode = 0xff;
      for(int i=0 ; i<getTotalModes() ; i++)
        if(mode->value() == bandModeDesc[i]) mem.mode = i;
      if(mem.mode == 0xff)
      {
        error = "Unknown mode.";
        break;
      }
    }

    mem.band = 0xff;
    for(int i=0 ; i<getTotalBands() ; i++)
    {
      if(band->value() != bands[i].bandName) continue;
      // Resolve duplicate band names using the frequency and mode.
      if(mem.freq && !isMemoryInBand(&bands[i], &mem)) continue;
      mem.band = i;
      break;
    }
    if(mem.band == 0xff)
    {
      if(!mem.freq && !band->value().length()) mem.band = 0;
      else
      {
        error = "Frequency or mode does not match the band.";
        break;
      }
    }
  }

  if(error)
  {
    free(pending);
    return request->send(400, "text/html", webPage("/memory", pageMemoryError, pageMemoryTitle, {
      {"slot", String(slot + 1)}, {"error", error}
    }));
  }

  setMemories(pending);
  free(pending);
  prefsRequestSave(SAVE_MEMORIES, true);
  request->redirect("/memory");
}

// RESONIK R5: the Log page
static const String webLogPage()
{
  // The end of the file, for the latest lines (in PSRAM; up to PAGE_LOG_TAIL bytes)
  fs::File f = LittleFS.open(LOG_PATH, "r");
  size_t size = f ? f.size() : 0;
  size_t from = size > PAGE_LOG_TAIL ? size - PAGE_LOG_TAIL : 0;
  char *buf = size ? (char *)ps_malloc(size - from + 1) : nullptr;
  size_t n = 0;
  if(buf)
  {
    if(f.seek(from)) n = f.read((uint8_t *)buf, size - from);
    buf[n] = '\0';
  }
  if(f) f.close();

  String state;
  if(!size)
    state = loggerIdx && loggerIdx < LOG_CLEAR ? "Empty: the first line is written in a moment." : "Empty: the logger is off.";
  else
  {
    char text[48];
    snprintf(text, sizeof(text), "%u KB of %u KB", (unsigned)((size + 1023) / 1024), (unsigned)(LOG_MAX_BYTES / 1024));
    state = text;
    if(size >= LOG_MAX_BYTES) state += ". Full: the logger has stopped. Download the log, then delete it to start again.";
  }

  String page = webPage("/log", pageLog, pageLogTitle, {
    {"file_state", state},
    {"disabled", size ? "" : "disabled"},
  }, {
    {"interval_options", [] (String &out) {
      static const char *const names[LOG_CLEAR] = { "Off", "Every 10 seconds", "Every minute", "Every 5 minutes" };
      for(int i = 0 ; i < LOG_CLEAR ; i++)
      {
        char option[80];
        snprintf(option, sizeof(option), "<OPTION VALUE=\"%d\"%s>%s</OPTION>", i, i == loggerIdx ? " SELECTED" : "", names[i]);
        out += option;
      }
    }},
    {"lines", [&] (String &out) {
      if(buf && n) pageLogRows(out, buf, n, from > 0);
      else out += "<P CLASS=\"CENTER\"><SMALL>No lines yet.</SMALL></P>";
    }},
  });
  free(buf);
  return page;
}

static const String webMemoryPage()
{
  return webPage("/memory", pageMemory, pageMemoryTitle, {
    {"toolbar", pageMemoryToolbar}
  }, {
    {"rows", [](String &out) {
      for(int j=0 ; j<MEMORY_COUNT ; j++)
      {
        const Memory mem = getMemory(j);
        const char *band = mem.freq && mem.band<getTotalBands()? bands[mem.band].bandName : "";
        char slot[4];
        snprintf(slot, sizeof(slot), "%02d", j+1);
        pageAppend(out, pageMemoryRow, {
          {"index", String(j)}, {"slot", slot}, {"name", mem.name}, {"frequency", String(mem.freq)},
          {"up_disabled", j==0? "DISABLED" : ""},
          {"down_disabled", j==getTotalMemories()-1? "DISABLED" : ""}
        }, {
          {"bands", [&](String &out) {
            for(int i=0 ; i<getTotalBands() ; i++)
            {
              bool duplicate = false;
              for(int k=0 ; k<i ; k++)
                if(!strcmp(bands[k].bandName, bands[i].bandName)) duplicate = true;
              if(duplicate) continue;
              pageAppend(out, pageMemoryOption, {
                {"value", bands[i].bandName}, {"selected", !strcmp(band, bands[i].bandName)? "SELECTED" : ""}
              });
            }
          }},
          {"modes", [&](String &out) {
            for(int i=0 ; i<getTotalModes() ; i++)
              pageAppend(out, pageMemoryOption, {
                {"value", bandModeDesc[i]}, {"selected", mem.freq && mem.mode==i? "SELECTED" : ""}
              });
          }}
        });
      }
    }}
  });
}

static void webConfigOptions(String &out, const char *const *labels, int count, int selected)
{
  for(int index = 0; index < count; index++)
  {
    pageAppend(out, pageConfigThemeOption, {
      {"value", String(index)}, {"selected", index==selected? "SELECTED" : ""}, {"label", labels[index]}
    });
  }
}

const String webConfigPage()
{
  int layout, region, stereo, brightness, sleepTimer, sleepMode, offTimer;
  int usbMode, tcpMode, bleMode, rds, wifiPowerDbm, blePowerDbm;
  int utcOffset, themeIndex;
  bool clamp, classD, reverseScroll, halfStep, acceleration, zoom, autoCapacitor;
  {
    // A redirect may arrive before the main task has applied the saved values.
    std::lock_guard<std::mutex> lock(configSettings.mutex);
    utcOffset = configSettings.pending ? configSettings.utcOffset : utcOffsetIdx;
    themeIndex = configSettings.pending ? configSettings.themeIndex : themeIdx;
    reverseScroll = configSettings.pending ? configSettings.reverseScroll : scrollDirection < 0;
    zoom = configSettings.pending ? configSettings.zoom : zoomMenu;
    halfStep = configSettings.pending ? configSettings.halfStep : encoderHalfStep;
    acceleration = configSettings.pending ? configSettings.acceleration : encoderAcceleration;
    rds = configSettings.pending ? configSettings.rds : rdsModeIdx;
    layout = configSettings.pending ? configSettings.layout : uiLayoutIdx;
    region = configSettings.pending ? configSettings.region : FmRegionIdx;
    stereo = configSettings.pending ? configSettings.stereo : fmStereoIdx;
    brightness = configSettings.pending ? configSettings.brightness : currentBrt;
    sleepTimer = configSettings.pending ? configSettings.sleepTimer : currentSleep;
    sleepMode = configSettings.pending ? configSettings.sleepMode : sleepModeIdx;
    offTimer = configSettings.pending ? configSettings.offTimer : offTimerMinutes;
    usbMode = configSettings.pending ? configSettings.usbMode : usbModeIdx;
    tcpMode = configSettings.pending ? configSettings.tcpMode : tcpModeIdx;
    bleMode = configSettings.pending ? configSettings.bleMode : bleModeIdx;
    if(bleMode == BLE_UNPAIR_ALL) bleMode = BLE_OFF;
    wifiPowerDbm = configSettings.pending ? configSettings.wifiPowerDbm : ::wifiPowerDbm.load();
    blePowerDbm = configSettings.pending ? configSettings.blePowerDbm : ::blePowerDbm;
    classD = configSettings.pendingAmpClass >= 0 ? configSettings.pendingAmpClass == 1 : ampClassD.load();
    clamp = configSettings.pending ? configSettings.clamp : audioClamp;
    autoCapacitor = configSettings.pending ? configSettings.autoCapacitor : autoAntennaCapacitor;
  }
  String splashResolution = String(spr.width()) + "x" + String(spr.height());

  String savedName = prefsReceiverName();
  String nextName = savedName.isEmpty()? String(RECEIVER_NAME) : savedName;
  String nameNotice;
  if(nextName != receiverName)
  {
    nameNotice = "After restart, open " + receiverHostname(nextName) + ".local.";
    if(wifiModeIdx == NET_AP_ONLY || wifiModeIdx == NET_AP_CONNECT)
      nameNotice += " Wi-Fi access point: " + nextName + ".";
  }

  return webPage("/config", pageConfig, pageConfigTitle, {
    {"receiver_name", savedName}, {"name_notice", nameNotice},
    {"default_name", RECEIVER_NAME}, {"name_max", String(RECEIVER_NAME_MAX)},
    {"battery_voltage", String(webBatteryVoltage(), 2)},
    {"brightness", String(brightness)}, {"sleep_timer", String(sleepTimer)},
    {"off_timer", String(offTimer)}, {"audio_clamp", clamp? "CHECKED" : ""},
    {"amp_disabled", ampClassFixedD? "DISABLED" : ""},
    {"amp_d", classD? "SELECTED" : ""},
    {"auto_ant_cap", autoCapacitor? "CHECKED" : ""},
    {"scroll", reverseScroll? "CHECKED" : ""},
    {"encoder_acceleration", acceleration? "CHECKED" : ""},
    {"half_step", halfStep? "CHECKED" : ""}, {"zoom", zoom? "CHECKED" : ""},
    {"resolution", splashResolution}
  }, {
    {"usb_options", [&](String &out) { webConfigOptions(out, usbModeDesc, getTotalUSBModes(), usbMode); }},
    {"tcp_options", [&](String &out) { webConfigOptions(out, tcpModeDesc, getTotalTCPModes(), tcpMode); }},
    {"wifi_power_options", [&](String &out) {
      for(size_t i = 0; i < wifiPowerCount; i++)
      {
        int8_t powerDbm = wifiPowerOptions[i];
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(powerDbm)}, {"selected", wifiPowerDbm==powerDbm? "SELECTED" : ""},
          {"label", String(powerDbm) + " dBm"}
        });
      }
    }},
    {"ble_power_options", [&](String &out) {
      for(size_t i = 0; i < blePowerCount; i++)
      {
        int8_t powerDbm = blePowerOptions[i].dbm;
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(powerDbm)}, {"selected", blePowerDbm==powerDbm? "SELECTED" : ""},
          {"label", String(powerDbm) + " dBm"}
        });
      }
    }},
    {"ble_options", [&](String &out) { webConfigOptions(out, bleModeDesc, getTotalBluetoothModes(), bleMode); }},
    {"layout_options", [&](String &out) { webConfigOptions(out, uiLayoutDesc, getTotalUILayouts(), layout); }},
    {"rds_options", [&](String &out) {
      for(int i=0 ; i<getTotalRDSModes(); i++)
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(i)}, {"selected", rds==i? "SELECTED" : ""}, {"label", rdsMode[i].desc}
        });
    }},
    {"region_options", [&](String &out) {
      for(int i=0 ; i<getTotalFMRegions(); i++)
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(i)}, {"selected", region==i? "SELECTED" : ""}, {"label", fmRegions[i].desc}
        });
    }},
    {"stereo_options", [&](String &out) { webConfigOptions(out, fmStereoDesc, getTotalFMStereoModes(), stereo); }},
    {"sleep_options", [&](String &out) { webConfigOptions(out, sleepModeDesc, getTotalSleepModes(), sleepMode); }},
    {"utc_options", [&](String &out) {
      for(int i=0 ; i<getTotalUTCOffsets(); i++)
        pageAppend(out, pageConfigUtcOption, {
          {"value", String(i)}, {"minutes", String(timeZones[i].stdMinutes)},
          {"tz", timeZones[i].iana ? timeZones[i].iana : ""},
          {"selected", utcOffset==i? "SELECTED" : ""}, {"label", webTimeZoneLabel(i)}
        });
    }},
    {"theme_options", [&](String &out) {
      for(int i=0 ; i<getTotalThemes(); i++)
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(i)}, {"selected", themeIndex==i? "SELECTED" : ""}, {"label", theme[i].name}
        });
    }},
    {"splash", [](String &out) {
      if(LittleFS.exists(SPLASH_PATH)) pageAppend(out, pageSplash, {{"version", String(millis())}});
      else out += "Not installed";
    }}
  });
}

static const String webWiFiPage()
{
  prefs.begin("network", true, STORAGE_PARTITION);
  String ssid1 = prefs.getString("wifissid1", "");
  String pass1 = prefs.getString("wifipass1", "");
  String ssid2 = prefs.getString("wifissid2", "");
  String pass2 = prefs.getString("wifipass2", "");
  String ssid3 = prefs.getString("wifissid3", "");
  String pass3 = prefs.getString("wifipass3", "");
  bool scanHidden = prefs.getBool("wifiscanhidden", false);
  prefs.end();

  return webPage("/wifi", pageWiFi, pageWiFiTitle, {
    {"username", loginUsername}, {"password", loginPassword},
    {"ssid1", ssid1}, {"pass1", pass1}, {"ssid2", ssid2}, {"pass2", pass2},
    {"ssid3", ssid3}, {"pass3", pass3}, {"scan_hidden", scanHidden? "CHECKED" : ""}
  }, {
    {"wifi_options", [](String &out) {
      webConfigOptions(out, wifiModeDesc, getTotalWiFiModes(), wifiModeIdx);
    }}
  });
}

// Explicit request errors leave the active operation's status unchanged.
static void webUpdatePage(AsyncWebServerRequest *request, const OtaStatus &status, int code)
{
  const bool busy = status.phase == OTA_CHECK_QUEUED || status.phase == OTA_QUEUED ||
                    status.phase == OTA_CONNECTING || status.phase == OTA_WRITING;
  const bool complete = status.phase == OTA_COMPLETE || status.phase == OTA_REBOOT_PENDING;
  const bool available = status.phase == OTA_AVAILABLE;
  const char *refresh = complete? pageUpdateComplete : busy? pageUpdateBusy : "";
  const String page = webPage("/update", pageUpdate, pageUpdateTitle, {
    {"message", status.message},
    {"action", available? "install" : "check"}, {"disabled", busy || complete? "DISABLED" : ""},
    {"button", available? "Update" : "Check for updates"}, {"refresh", refresh}
  });
  if(!code) code = status.phase == OTA_FAILED? 400 : 200;
  AsyncWebServerResponse *response = request->beginResponse(code, "text/html", page);
  response->addHeader("Cache-Control", "no-store");
  response->addHeader("Connection", "close");
  request->send(response);
}

static PatchUpload *webPatchBegin(AsyncWebServerRequest *request)
{
  if(request->_tempObject) return static_cast<PatchUpload *>(request->_tempObject);
  PatchUpload *state = new(std::nothrow) PatchUpload();
  if(!state) return nullptr;
  request->_tempObject = state;
  request->onDisconnect([request, state]() {
    // Destroy the C++ upload context before the server frees _tempObject.
    request->_tempObject = nullptr;
    delete state;
  });
  if(!request->hasParam("slot", true) || !request->hasParam("action", true))
  {
    state->error = "Missing patch slot or action.";
    return state;
  }
  String slot = request->getParam("slot", true)->value();
  String action = request->getParam("action", true)->value();
  if(slot.length() != 1 || slot[0] < '0' || slot[0] > '3' ||
     action != "upload")
  {
    state->error = "Invalid patch slot or action.";
    return state;
  }
  uint8_t mode = PATCH_MODE_COUNT;
  if(request->hasParam("mode", true))
    for(uint8_t i = 0; i < PATCH_MODE_COUNT; i++)
      if(request->getParam("mode", true)->value() == patchModeNames[i]) mode = i;
  state->begin(slot[0] - '0', static_cast<PatchMode>(mode));
  return state;
}

static void webUploadPatch(AsyncWebServerRequest *request, const String &filename,
                           size_t index, uint8_t *data, size_t len, bool final)
{
  if(!webIsAuthenticated(request) || request->getResponse()) return;
  if(filename.isEmpty() && index == 0 && len == 0 && final) return;
  PatchUpload *state = webPatchBegin(request);
  if(!state) return request->send(503, "text/plain", "Not enough memory to process the patch set.");
  if(state->error) return;
  if(index == 0)
  {
    String extension = filename;
    extension.toLowerCase();
    if(!extension.endsWith(".bin"))
    {
      state->error = "Upload exactly one .bin patch file.";
      return;
    }
  }

  state->write(index, data, len, final);
}

static void webPatchesComplete(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();
  if(request->getResponse()) return;
  if(request->hasParam("delete", true))
  {
    PatchUpload *state = static_cast<PatchUpload *>(request->_tempObject);
    if(state)
    {
      // Discard any uploaded file and release its reservation before deletion.
      state->error = "Upload discarded.";
      state->finish();
    }
    const char *error = nullptr;
    String slot = request->hasParam("slot", true)? request->getParam("slot", true)->value() : "";
    if(slot.length() != 1 || slot[0] < '1' || slot[0] > '3') error = "Invalid patch slot.";
    else patchesDelete(slot[0] - '0', error);
    if(error) return request->send(400, "text/plain", error);
    return request->redirect("/patches");
  }
  if(!request->_tempObject)
  {
    if(!request->hasParam("slot", true) || !request->hasParam("action", true))
      return request->send(400, "text/plain", "Missing patch slot or action.");
    String slot = request->getParam("slot", true)->value();
    String action = request->getParam("action", true)->value();
    const char *error = nullptr;
    if(slot.length() != 1 || slot[0] < '0' || slot[0] > '3') error = "Invalid patch slot.";
    else if(action == "select") patchesRequestSelection(slot[0] - '0', error);
    // RESONIK R7: Save without a file only renames the set
    else if(action == "upload" && request->hasParam("name", true))
      patchesRename(slot[0] - '0', request->getParam("name", true)->value(), error);
    else error = "Upload one complete .bin patch.";
    if(error) return request->send(400, "text/plain", error);
    return request->redirect("/patches");
  }
  PatchUpload *state = static_cast<PatchUpload *>(request->_tempObject);
  state->finish();
  if(state->error)
    return request->send(400, "text/plain", state->error);
  // RESONIK R7: the name is saved with the uploaded patch
  String slot = request->hasParam("slot", true)? request->getParam("slot", true)->value() : "";
  if(request->hasParam("name", true) && slot.length() == 1 && slot[0] >= '1' && slot[0] <= '3')
  {
    const char *error = nullptr;
    if(!patchesRename(slot[0] - '0', request->getParam("name", true)->value(), error))
      return request->send(400, "text/plain", error);
  }
  request->redirect("/patches");
}

static void webPatchesPage(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();
  bool busy;
  uint8_t selected;
  patchesSnapshot(selected, busy);
  const String page = webPage("/patches", pagePatches, pagePatchesTitle, {
    {"busy", busy? pagePatchesBusy : ""},
    {"disabled", busy? "DISABLED" : ""}
  }, {
    {"options", [&](String &out) {
      for(uint8_t slot = 0; slot <= PATCH_SET_COUNT; slot++)
      {
        if(slot && !patchesModes(slot)) continue;
        pageAppend(out, pagePatchOption, {
          {"value", String(slot)}, {"selected", slot == selected? "SELECTED" : ""}, {"label", patchSetName(slot)}
        });
      }
    }},
    {"sets", [&](String &out) {
      for(uint8_t slot = 1; slot <= PATCH_SET_COUNT; slot++)
      {
        const char *disabled = busy || selected == slot? "DISABLED" : "";
        uint8_t modes = patchesModes(slot);
        String installed;
        for(uint8_t mode = 0; mode < PATCH_MODE_COUNT; mode++)
        {
          if(mode) installed += " · ";
          installed += patchModeNames[mode];
          installed += (modes & (1U << mode))? ": uploaded" : ": Default";
        }
        const char *name = patchSetName(slot);
        bool custom = strcmp(name, patchSetNames[slot]);
        String heading = custom? String(name) + " (" + patchSetNames[slot] + ")" : String(name);
        pageAppend(out, pagePatchSet, {
          {"slot", String(slot)}, {"name", heading}, {"installed", installed}, {"disabled", disabled},
          {"custom", custom? name : ""}, {"default", patchSetNames[slot]}, {"namedisabled", busy? "DISABLED" : ""}
        }, {
          {"options", [](String &out) {
            for(uint8_t mode = 0; mode < PATCH_MODE_COUNT; mode++)
              pageAppend(out, pagePatchOption, {
                {"value", patchModeNames[mode]}, {"selected", ""}, {"label", patchModeNames[mode]}
              });
          }},
          {"delete", [&](String &out) {
            if(modes) pageAppend(out, pagePatchDelete, {{"slot", String(slot)}, {"disabled", disabled}});
          }}
        });
      }
    }}
  });
  AsyncWebServerResponse *response = request->beginResponse(200, "text/html", page);
  response->addHeader("Cache-Control", "no-store");
  if(busy) response->addHeader("Refresh", "2; url=/patches");
  request->send(response);
}
