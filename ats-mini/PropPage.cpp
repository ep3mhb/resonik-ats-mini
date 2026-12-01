//
// RESONIK R6: propagation page.
//
// Data: N0NBH's hamqsl.com feed (solar figures, band conditions, noise) and
// NOAA SWPC's planetary Kp forecast (next three days). Both are fetched in
// the network task (Network.cpp), never in the main loop. The page keeps the
// last good data with its age, says why a fetch failed, falls back to plain
// http for hamqsl.com when the secure connection fails, and retries on a click.
//
#include "Common.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Draw.h"
#include "Resonik.h"

#include <time.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <freertos/semphr.h>

extern const uint8_t caBundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t caBundleEnd[] asm("_binary_x509_crt_bundle_end");

#define PROP_REFRESH_MS (15UL * 60UL * 1000UL)  // The feeds update hourly or less
#define KP_REFRESH_MS   (3UL * 60UL * 60UL * 1000UL)

// Shared between the network task (writer) and the main task (reader)
static SemaphoreHandle_t propLock = nullptr;
static PropData propData = {};
static KpForecast kpData = {};
static uint32_t propFetched = 0;     // millis() of the last good hamqsl.com fetch
static uint32_t kpFetched = 0;       // millis() of the last good NOAA fetch
static PropError propErr = PROP_OK;  // Result of the last hamqsl.com attempt
static int16_t propErrCode = 0;      // HTTP status or TLS error, for the message
static bool propPlain = false;       // Last good data came over plain http
static std::atomic<bool> propBusy{false};
static std::atomic<bool> propChanged{false};
static std::atomic<bool> propForce{false};

static void lockInit()
{
  if(!propLock) propLock = xSemaphoreCreateMutex();
}

const PropData *propagationData() { return(&propData); }

void propagationRequest(bool force)
{
  if(force) propForce = true;
  netRequestPropagation();
}

bool propagationBusy() { return(propBusy); }

// One GET into body. Returns the HTTP status, or a negative HTTPClient error.
static int propGet(const char *url, bool secure, String &body, int16_t *tlsErr)
{
  NetworkClientSecure sclient;
  NetworkClient pclient;
  HTTPClient http;
  http.setTimeout(8000);
  http.setConnectTimeout(8000);
  bool ok;
  if(secure)
  {
    sclient.setCACertBundle(caBundleStart, caBundleEnd - caBundleStart);
    ok = http.begin(sclient, url);
  }
  else ok = http.begin(pclient, url);
  if(!ok) return(HTTPC_ERROR_CONNECTION_REFUSED);
  http.setUserAgent(getUserAgent());
  int code = http.GET();
  if(code == HTTP_CODE_OK) body = http.getString();
  if(secure && code < 0 && tlsErr)
  {
    char msg[8];
    *tlsErr = (int16_t)sclient.lastError(msg, sizeof(msg));
  }
  http.end();
  return(code);
}

// Network task: hamqsl.com, then NOAA (each only when due)
bool propagationFetch()
{
  lockInit();
  bool force = propForce.exchange(false);
  uint32_t now = millis();
  bool propDue = force || !propData.valid || now - propFetched >= PROP_REFRESH_MS;
  bool kpDue = force || !kpData.valid || now - kpFetched >= KP_REFRESH_MS;
  if(!propDue && !kpDue) return(true);

  propBusy = true;
  propChanged = true;

  PropError err = PROP_OK;
  int16_t errCode = 0;
  bool plain = false;
  PropData d;
  bool gotProp = false;

  if(getWiFiStatus() < 2) err = PROP_E_WIFI;
  else
  {
    IPAddress ip;
    if(!WiFi.hostByName("www.hamqsl.com", ip)) err = PROP_E_DNS;
  }

  if(err == PROP_OK && propDue)
  {
    String body;
    int16_t tls = 0;
    int code = propGet(PROP_URL, true, body, &tls);
    if(code < 0)
    {
      // Secure connection failed: plain http carries the same public data
      String body2;
      int code2 = propGet(PROP_URL_PLAIN, false, body2, nullptr);
      if(code2 == HTTP_CODE_OK) { body = body2; code = code2; plain = true; }
      else
      {
        err = code == HTTPC_ERROR_READ_TIMEOUT ? PROP_E_TIMEOUT : (!clockAvailable() ? PROP_E_CLOCK : PROP_E_TLS);
        errCode = tls ? tls : (int16_t)code;
      }
    }
    if(code == HTTP_CODE_OK)
    {
      if(propParse(body.c_str(), &d)) gotProp = true;
      else err = PROP_E_DATA;
    }
    else if(code > 0) { err = PROP_E_HTTP; errCode = (int16_t)code; }
  }

  KpForecast k;
  bool gotKp = false;
  if(err != PROP_E_WIFI && err != PROP_E_DNS && kpDue)
  {
    String body;
    if(propGet(KP_URL, true, body, nullptr) == HTTP_CODE_OK && kpParse(body.c_str(), &k)) gotKp = true;
  }

  xSemaphoreTake(propLock, portMAX_DELAY);
  if(gotProp) { propData = d; propFetched = millis(); propPlain = plain; }
  if(gotKp) { kpData = k; kpFetched = millis(); }
  if(propDue) { propErr = err; propErrCode = errCode; }
  xSemaphoreGive(propLock);

  propBusy = false;
  propChanged = true;
  return(gotProp || (!propDue && err == PROP_OK));
}

// Main loop: redraw the page when a fetch starts or ends, and once a minute
// for the age of the data
bool propagationTick()
{
  static uint32_t lastAge = 0;
  if(currentCmd != CMD_PROPAG) return(false);
  if(propChanged.exchange(false)) return(true);
  if(millis() - lastAge >= 60000) { lastAge = millis(); return(true); }
  return(false);
}

// Click on the page: fetch again now
void propagationClick()
{
  if(!propBusy) propagationRequest(true);
}

void propagationOpen()
{
  lockInit();
  propagationRequest(false);   // Fetches only what is out of date
}

// R6: the data as JSON for Web Control ("!prop"); asks for a refresh when old
void propagationJson(String &j)
{
  lockInit();
  xSemaphoreTake(propLock, portMAX_DELAY);
  PropData d = propData;
  KpForecast k = kpData;
  uint32_t age = propFetched ? (millis() - propFetched) / 60000 : 0;
  PropError err = propErr;
  xSemaphoreGive(propLock);
  propagationRequest(false);
  static const char *const cond[] = { "", "Poor", "Fair", "Good" };
  j = "{\"prop\":{\"ok\":"; j += d.valid ? 1 : 0;
  j += ",\"err\":"; j += (int)err;
  j += ",\"age\":"; j += age;
  if(d.valid)
  {
    j += ",\"sfi\":"; j += d.sfi; j += ",\"ssn\":"; j += d.ssn; j += ",\"a\":"; j += d.aIndex; j += ",\"k\":"; j += d.kIndex;
    j += ",\"xray\":\""; j += d.xray; j += "\",\"noise\":\""; j += d.noise; j += "\",\"upd\":\""; j += d.updated; j += '"';
    j += ",\"bands\":[";
    for(int i = 0 ; i < 4 ; i++)
    {
      if(i) j += ',';
      j += "[\""; j += propBandNames[i]; j += "\",\""; j += cond[d.day[i]]; j += "\",\""; j += cond[d.night[i]]; j += "\"]";
    }
    j += ']';
  }
  if(k.valid)
  {
    j += ",\"kp\":{\"d0\":\""; j += k.firstDay; j += "\",\"h0\":"; j += k.firstHour; j += ",\"v\":[";
    for(int i = 0 ; i < k.count ; i++) { if(i) j += ','; j += k.kp10[i]; }
    j += "]}";
  }
  j += "}}";
}

//
// Drawing
//
static uint16_t condColor(PropCond c)
{
  switch(c)
  {
    case PROP_GOOD: return(0x07E0);   // Green
    case PROP_FAIR: return(0xFFE0);   // Yellow
    case PROP_POOR: return(0xF800);   // Red
    default:        return(TH.text_muted);
  }
}

static const char *condText(PropCond c)
{
  switch(c)
  {
    case PROP_GOOD: return("Good");
    case PROP_FAIR: return("Fair");
    case PROP_POOR: return("Poor");
    default:        return("-");
  }
}

static uint16_t kpColor(uint8_t kp10)
{
  if(kp10 >= 60) return(0xF800);   // Storm G2+
  if(kp10 >= 50) return(0xFC00);   // G1
  if(kp10 >= 40) return(0xFFE0);   // Unsettled/active
  return(0x07E0);
}

// "YYYY-MM-DD" to a weekday name
static const char *weekday(const char *date)
{
  static const char *const names[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
  int y = atoi(date), m = atoi(date + 5), d = atoi(date + 8);
  if(y < 2000 || m < 1 || m > 12 || d < 1) return("");
  static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
  if(m < 3) y--;
  return(names[(y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7]);
}

static void ageText(char *out, size_t size, uint32_t fetched)
{
  uint32_t min = (millis() - fetched) / 60000;
  if(min < 1) snprintf(out, size, "just now");
  else if(min < 120) snprintf(out, size, "%lu min ago", (unsigned long)min);
  else snprintf(out, size, "%lu h ago", (unsigned long)(min / 60));
}

static const char *errText(PropError e)
{
  switch(e)
  {
    case PROP_E_WIFI:    return("No internet: set Wi-Fi to Connect");
    case PROP_E_DNS:     return("No internet (name lookup failed)");
    case PROP_E_CLOCK:   return("Clock not set: secure sites need it");
    case PROP_E_TLS:     return("Secure connection failed");
    case PROP_E_TIMEOUT: return("hamqsl.com did not answer in time");
    case PROP_E_HTTP:    return("hamqsl.com answered with an error");
    case PROP_E_DATA:    return("hamqsl.com sent unreadable data");
    default:             return("");
  }
}

void drawPropagation()
{
  lockInit();
  char text[48];

  xSemaphoreTake(propLock, portMAX_DELAY);
  PropData d = propData;
  KpForecast k = kpData;
  uint32_t fetched = propFetched;
  PropError err = propErr;
  int16_t errCode = propErrCode;
  bool plain = propPlain;
  xSemaphoreGive(propLock);
  bool busy = propBusy;

  spr.fillSprite(TH.bg);

  // Header: title, and the age of the data (or what is going on)
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(TH.text);
  spr.drawString("Propagation", 4, 3, FONT_SMALL);
  spr.setTextDatum(TR_DATUM);
  spr.setTextColor(TH.text_muted);
  if(busy) spr.drawString("Updating...", 316, 3, FONT_SMALL);
  else if(d.valid) { ageText(text, sizeof(text), fetched); spr.drawString(text, 316, 3, FONT_SMALL); }
  spr.drawLine(0, 21, 319, 21, TH.text_muted);

  if(!d.valid)
  {
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(TH.text);
    if(busy) spr.drawString("Loading from hamqsl.com...", 160, 70, FONT_SMALL);
    else
    {
      spr.drawString("No data yet.", 160, 56, FONT_SMALL);
      spr.setTextColor(TH.text_warn);
      spr.drawString(err != PROP_OK ? errText(err) : "Needs Wi-Fi set to Connect", 160, 78, FONT_SMALL);
      if(err == PROP_E_TLS && errCode)
      {
        spr.setTextColor(TH.text_muted);
        snprintf(text, sizeof(text), "Error %d", errCode);
        spr.drawString(text, 160, 98, FONT_SMALL);
      }
    }
    spr.setTextColor(TH.text_muted);
    spr.drawString("Click: try again   Press: back", 160, 150, FONT_SMALL);
    spr.pushSprite(0, 0);
    return;
  }

  // Solar figures; K coloured by level
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(TH.text);
  snprintf(text, sizeof(text), "SFI %d  SSN %d  A %d", d.sfi, d.ssn, d.aIndex);
  spr.drawString(text, 4, 26, FONT_SMALL);
  int kx = 4 + spr.textWidth(text, FONT_SMALL) + 8;
  spr.setTextColor(kpColor(d.kIndex * 10));
  snprintf(text, sizeof(text), "K %d", d.kIndex);
  spr.drawString(text, kx, 26, FONT_SMALL);

  spr.setTextColor(TH.text_muted);
  int n = snprintf(text, sizeof(text), "X-ray %s", d.xray[0] ? d.xray : "-");
  if(d.noise[0]) n += snprintf(text + n, sizeof(text) - n, "  Noise %s", d.noise);
  if(d.muf[0])   n += snprintf(text + n, sizeof(text) - n, "  MUF %s", d.muf);
  spr.drawString(text, 4, 44, FONT_SMALL);

  // Band table, left: band group, then day and night with a coloured dot
  spr.drawString("Band", 4, 64, FONT_SMALL);
  spr.drawString("Day", 82, 64, FONT_SMALL);
  spr.drawString("Night", 140, 64, FONT_SMALL);
  for(int i = 0 ; i < 4 ; i++)
  {
    int y = 82 + i * 17;
    spr.setTextColor(TH.text);
    spr.drawString(propBandNames[i], 4, y, FONT_SMALL);
    spr.fillCircle(74, y + 7, 3, condColor(d.day[i]));
    spr.setTextColor(condColor(d.day[i]));
    spr.drawString(condText(d.day[i]), 82, y, FONT_SMALL);
    spr.fillCircle(132, y + 7, 3, condColor(d.night[i]));
    spr.setTextColor(condColor(d.night[i]));
    spr.drawString(condText(d.night[i]), 140, y, FONT_SMALL);
  }

  // Kp forecast, right: one bar per three hours, the next three days
  const int bx = 196, by = 64, bh = 52, bw = 4, gap = 1;
  spr.setTextColor(TH.text_muted);
  spr.drawString("Kp forecast", bx, by, FONT_SMALL);
  if(k.valid)
  {
    int base = by + 18 + bh;   // Bars stand on this line
    // Kp 5 (storm) guide line
    int y5 = base - (50 * bh) / 90;
    for(int x = bx ; x < bx + KP_SLOTS * (bw + gap) ; x += 4) spr.drawPixel(x, y5, TH.text_muted);
    for(int i = 0 ; i < k.count ; i++)
    {
      int h = (k.kp10[i] * bh) / 90;
      if(h < 1) h = 1;
      spr.fillRect(bx + i * (bw + gap), base - h, bw, h, kpColor(k.kp10[i]));
    }
    // Day names under the bars, at midnight boundaries
    spr.setTextDatum(TC_DATUM);
    for(int dIdx = 0 ; dIdx < 3 ; dIdx++)
    {
      if(!k.dayDate[dIdx][0]) break;
      int startSlot = dIdx == 0 ? 0 : (8 - k.firstHour / 3) + (dIdx - 1) * 8;
      int endSlot = dIdx == 0 ? 8 - k.firstHour / 3 : startSlot + 8;
      if(endSlot > k.count) endSlot = k.count;
      if(endSlot - startSlot < 5) continue;   // Too narrow for a name
      int cx = bx + ((startSlot + endSlot) * (bw + gap)) / 2;
      spr.setTextColor(kpColor(k.dayMax10[dIdx]));
      spr.drawString(weekday(k.dayDate[dIdx]), cx, base + 2, FONT_SMALL);
      if(dIdx > 0) spr.drawLine(bx + startSlot * (bw + gap) - 1, base - bh, bx + startSlot * (bw + gap) - 1, base, TH.text_muted);
    }
  }
  else
  {
    spr.drawString(busy ? "Loading..." : "No forecast", bx, by + 40, FONT_SMALL);
  }

  // Footer: source, or why the last update failed (the data above is older)
  spr.setTextDatum(BL_DATUM);
  if(err != PROP_OK)
  {
    spr.setTextColor(TH.text_warn);
    spr.drawString(errText(err), 4, 169, FONT_SMALL);
  }
  else
  {
    spr.setTextColor(TH.text_muted);
    spr.drawString(plain ? "hamqsl.com (http) - NOAA" : "hamqsl.com (N0NBH) - NOAA", 4, 169, FONT_SMALL);
  }
  spr.pushSprite(0, 0);
}
