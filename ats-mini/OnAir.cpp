//
// RESONIK R8: the EiBi page (Menu -> Ham & SWL -> EiBi; was On Air in R6/R7).
// A small menu: On Air (stations broadcasting now), Full schedule (every
// schedule line), Refresh, Times, Range and Load EiBi. Both lists start with
// a Search row that opens a keyboard: part of a station name, a country
// code, a language code or a frequency ("BBC", "IRN", "9580"). Turn to
// choose, click to tune there in AM, a press goes back one step.
//
// GitHub #7: the lists start at 150 kHz, the lowest the SI4732 tunes in AM.
// GitHub #8: no more 300-station limit (it stopped near 5.5 MHz).
//
#include "Common.h"
#include "Themes.h"
#include "Menu.h"
#include "Draw.h"
#include "Utils.h"
#include "Storage.h"
#include "EIBI.h"
#include "Resonik.h"
#include "OnAir.h"
#include <esp_heap_caps.h>

#define OA_MIN_KHZ 150
#define OA_MAX_KHZ 30000
#define OA_MAX     20000   // Lines kept (as many as an EiBi file holds), in PSRAM

// Settings (saved): Refresh, Times, Range
uint8_t eibiRefreshIdx = 0;   // 0 When opened, 1 Quarter hour, 2 At schedule changes, 3 Every minute
uint8_t eibiTimesIdx   = 0;   // 0 Local (the radio's time zone), 1 UTC
uint8_t eibiRangeIdx   = 0;   // 0 All LW-SW, 1 Current band
const char *const eibiRefreshDesc[EIBI_REFRESH_COUNT] = { "When opened", "Quarter hour", "At changes", "Every minute" };
const char *const eibiTimesDesc[2] = { "Local", "UTC" };
const char *const eibiRangeDesc[2] = { "All LW-SW", "Current band" };

enum OaPage : uint8_t { OA_HUB, OA_LIST, OA_KEYS };
enum OaHub : uint8_t { H_ONAIR, H_FULL, H_SEARCH, H_REFRESH, H_TIMES, H_RANGE, H_LOAD, H_COUNT };
static const char *const hubLabel[H_COUNT] = { "On Air", "Full schedule", "Search", "Refresh", "Times", "Range", "Load EiBi" };

static OaPage page = OA_HUB;
static int hubSel = H_ONAIR;
static bool full = false;                // The list shown: Full schedule or On Air

static StationSchedule *list = nullptr;  // The lines of the list (PSRAM)
static uint16_t *match = nullptr;        // Indexes of the lines that match the search
static int count = 0, total = 0, mcount = 0;
static int sel = 0;                      // 0 = the Search row, 1.. = matches
static uint16_t fromK = OA_MIN_KHZ, toK = OA_MAX_KHZ;
static char rangeName[12];
static char query[24];
static uint8_t qlen = 0;

// Refresh: when the On Air list was read, and when it is read next
static uint32_t loadedAt = 0;
static int lastQuarter = -1;
static uint32_t nextChangeAt = 0;

//
// Keyboard: four rows of ten characters, then five action keys
//
static const char *const keyRows[4] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM./'" };
enum { K_SPACE = 40, K_DEL, K_CLEAR, K_SHOW, K_BACK, K_COUNT };
static int keySel = 0;

static int nowUtcMin()
{
  time_t t = time(NULL);
  struct tm tm;
  gmtime_r(&t, &tm);
  return(tm.tm_hour * 60 + tm.tm_min);
}

// "HH:MM" of a UTC hour and minute, in local time or UTC as the setting says
static void hm(char *out, size_t n, int h, int m)
{
  if(h < 0) { strlcpy(out, "--:--", n); return; }
  int t = h * 60 + m;
  if(!eibiTimesIdx) t = ((t + getCurrentUTCOffset() * 15) % 1440 + 1440) % 1440;
  snprintf(out, n, "%02d:%02d", t / 60, t % 60);
}

// Days on air, short: "" for every day, "Mo-Fr", or the days' first letters
static void daysText(char *out, size_t n, uint8_t days)
{
  days &= EIBI_ALL_DAYS;
  if(days == EIBI_ALL_DAYS || !days) { out[0] = 0; return; }
  if(days == 0x1F) { strlcpy(out, "Mo-Fr", n); return; }
  if(days == 0x60) { strlcpy(out, "Sa-Su", n); return; }
  static const char d[7] = { 'M', 'T', 'W', 'T', 'F', 'S', 'S' };
  size_t k = 0;
  for(int i = 0 ; i < 7 && k + 1 < n ; i++) out[k++] = (days & (1 << i)) ? d[i] : '.';
  out[k] = 0;
}

static bool hasCi(const char *s, const char *q)
{
  size_t lq = strlen(q);
  for(; *s ; s++)
  {
    size_t i = 0;
    while(i < lq && s[i] && toupper((unsigned char)s[i]) == q[i]) i++;
    if(i == lq) return(true);
  }
  return(false);
}

// Station name (any part), country code (its start), language code (all of
// it) or frequency (its start)
static bool matches(const StationSchedule &e)
{
  if(!qlen) return(true);
  bool digits = true;
  for(uint8_t i = 0 ; i < qlen ; i++) if(!isdigit((unsigned char)query[i])) digits = false;
  if(digits)
  {
    char f[8];
    snprintf(f, sizeof(f), "%u", e.freq);
    return(!strncmp(f, query, qlen));
  }
  if(hasCi(e.name, query)) return(true);
  if(e.itu[0] && !strncasecmp(e.itu, query, qlen)) return(true);
  if(e.lang[0] && !strcasecmp(e.lang, query)) return(true);
  return(false);
}

static void filter()
{
  mcount = 0;
  if(!match) return;
  for(int i = 0 ; i < count ; i++) if(matches(list[i])) match[mcount++] = (uint16_t)i;
  if(sel > mcount) sel = mcount;
}

// The range the Range setting gives now (also for Web Control)
void eibiRangeNow(uint16_t *from, uint16_t *to, char *name, size_t n)
{
  const Band *b = getCurrentBand();
  uint32_t lo = b->minimumFreq / 1000, hi = b->maximumFreq / 1000;
  if(eibiRangeIdx == 0 || currentMode == FM || hi > OA_MAX_KHZ || hi - lo > 5000)
  {
    lo = OA_MIN_KHZ; hi = OA_MAX_KHZ;
    if(name) strlcpy(name, "LW-SW", n);
  }
  else if(name) strlcpy(name, b->bandName, n);
  *from = max(lo, (uint32_t)OA_MIN_KHZ);
  *to = min(hi, (uint32_t)OA_MAX_KHZ);
}

static void setRange()
{
  eibiRangeNow(&fromK, &toK, rangeName, sizeof(rangeName));
}

static void load()
{
  if(!list) list = (StationSchedule *)heap_caps_malloc(OA_MAX * sizeof(StationSchedule), MALLOC_CAP_SPIRAM);
  if(!match) match = (uint16_t *)heap_caps_malloc(OA_MAX * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
  if(!list || !match) { count = total = mcount = 0; return; }
  if(full) count = eibiRange(fromK, toK, list, OA_MAX, &total);
  else total = count = eibiOnAir(fromK, toK, list, OA_MAX);
  filter();
  loadedAt = millis();
  lastQuarter = nowUtcMin() / 15;
  int d = (!full && eibiRefreshIdx == 2) ? eibiNextChange(fromK, toK) : 0;
  nextChangeAt = d ? millis() + (uint32_t)d * 60000 - (uint32_t)(time(NULL) % 60) * 1000 + 1000 : 0;
}

static void freeLists()
{
  if(list) { heap_caps_free(list); list = nullptr; }
  if(match) { heap_caps_free(match); match = nullptr; }
  count = total = mcount = 0;
}

static void openList(bool fullSchedule)
{
  full = fullSchedule;
  setRange();
  load();
  // Start on the station nearest the frequency in use
  sel = mcount ? 1 : 0;
  uint32_t k = currentFrequency / 1000;
  for(int i = 0 ; i < mcount ; i++) if(list[match[i]].freq <= k) sel = i + 1;
  page = OA_LIST;
}

void onAirOpen()
{
  page = OA_HUB;
  hubSel = H_ONAIR;
  currentCmd = CMD_ONAIR;
}

static void leave()
{
  freeLists();
  currentCmd = CMD_NONE;
}

void onAirTurn(int enc)
{
  if(!enc) return;
  switch(page)
  {
    case OA_HUB:  hubSel = ((hubSel + enc) % H_COUNT + H_COUNT) % H_COUNT; break;
    case OA_LIST: sel = ((sel + enc) % (mcount + 1) + (mcount + 1)) % (mcount + 1); break;
    case OA_KEYS: keySel = ((keySel + enc) % K_COUNT + K_COUNT) % K_COUNT; break;
  }
}

static void typeKey(int k)
{
  if(k < 40)
  {
    if(qlen + 1 < sizeof(query)) { query[qlen++] = keyRows[k / 10][k % 10]; query[qlen] = 0; filter(); }
    return;
  }
  switch(k)
  {
    case K_SPACE: if(qlen && qlen + 1 < sizeof(query)) { query[qlen++] = ' '; query[qlen] = 0; filter(); } break;
    case K_DEL:   if(qlen) { query[--qlen] = 0; filter(); } break;
    case K_CLEAR: qlen = 0; query[0] = 0; filter(); break;
    case K_SHOW:  sel = mcount ? 1 : 0; page = OA_LIST; break;
    case K_BACK:  page = OA_LIST; break;
  }
}

void onAirClick(bool shortPress)
{
  switch(page)
  {
    case OA_HUB:
      if(shortPress) { leave(); return; }
      switch(hubSel)
      {
        case H_ONAIR:   openList(false); break;
        case H_FULL:    openList(true); break;
        // Search from the menu: the keyboard at once, over the Full schedule
        case H_SEARCH:  openList(true); keySel = qlen ? K_SHOW : 0; page = OA_KEYS; break;
        case H_REFRESH: eibiRefreshIdx = (eibiRefreshIdx + 1) % EIBI_REFRESH_COUNT; prefsRequestSave(SAVE_SETTINGS); break;
        case H_TIMES:   eibiTimesIdx = !eibiTimesIdx; prefsRequestSave(SAVE_SETTINGS); break;
        case H_RANGE:   eibiRangeIdx = !eibiRangeIdx; prefsRequestSave(SAVE_SETTINGS); break;
        case H_LOAD:    freeLists(); eibiLoadSchedule(); break;
      }
      break;
    case OA_LIST:
      if(shortPress) { freeLists(); page = OA_HUB; return; }
      if(!sel) { keySel = qlen ? K_SHOW : 0; page = OA_KEYS; return; }
      tuneToFrequency((uint32_t)list[match[sel - 1]].freq * 1000, AM);
      break;
    case OA_KEYS:
      if(shortPress) { page = OA_LIST; return; }
      typeKey(keySel);
      break;
  }
}

bool onAirTick()
{
  if(currentCmd != CMD_ONAIR || page == OA_HUB || full) return(false);
  bool again = false;
  switch(eibiRefreshIdx)
  {
    case 1: again = nowUtcMin() / 15 != lastQuarter; break;
    case 2: again = nextChangeAt && (int32_t)(millis() - nextChangeAt) >= 0; break;
    case 3: again = millis() - loadedAt >= 60000; break;
    default: break;
  }
  if(!again) return(false);
  // Keep the chosen station chosen when the list changes
  uint16_t f = sel && mcount ? list[match[sel - 1]].freq : 0;
  load();
  if(f) for(int i = 0 ; i < mcount ; i++) if(list[match[i]].freq == f) { sel = i + 1; break; }
  return(true);
}

//
// Drawing
//

static void header(const char *title, const char *right)
{
  spr.fillSprite(TH.bg);
  spr.fillRoundRect(4, 3, 312, 24, 6, TH.menu_bg);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(TH.menu_hdr);
  spr.drawString(title, 12, 15, uiFont(false));
  if(right)
  {
    spr.setTextDatum(MR_DATUM);
    spr.drawString(right, 308, 15, uiFont(true));
  }
}

static void drawHub()
{
  char right[24];
  snprintf(right, sizeof(right), "%s", eibiAvailable() ? "Ham & SWL" : "No schedule yet");
  header("EiBi", right);
  const int top = 29, rh = 19;
  for(int i = 0 ; i < H_COUNT ; i++)
  {
    int y = top + i * (rh + 1);
    bool hl = i == hubSel;
    if(hl) spr.fillRoundRect(4, y, 312, rh, 5, TH.menu_hl_bg);
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.menu_item);
    spr.drawString(hubLabel[i], 12, y + rh / 2, uiFont(false));
    const char *v = nullptr;
    switch(i)
    {
      case H_ONAIR: case H_FULL: v = ">"; break;
      case H_SEARCH: v = qlen ? query : "station, country, kHz"; break;
      case H_REFRESH: v = eibiRefreshDesc[eibiRefreshIdx]; break;
      case H_TIMES:   v = eibiTimesDesc[eibiTimesIdx]; break;
      case H_RANGE:   v = eibiRangeDesc[eibiRangeIdx]; break;
      case H_LOAD:    v = "needs Wi-Fi"; break;
    }
    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : (i >= H_REFRESH && i <= H_RANGE ? TH.freq_text : TH.text_muted));
    spr.drawString(v, 308, y + rh / 2, uiFont(true));
  }
}

static void drawEmpty()
{
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.text);
  const char *a, *b;
  if(!eibiAvailable()) { a = "No EiBi schedule on the radio"; b = "EiBi > Load EiBi (needs Wi-Fi)"; }
  else if(!full && !clockAvailable()) { a = "The clock is not set"; b = "Wi-Fi or RDS sets it; then the list appears"; }
  else if(qlen) { a = "No station matches"; b = "Click Search to change or clear it"; }
  else if(full) { a = "No schedule in this band"; b = "EiBi > Range: All LW-SW"; }
  else { a = "Nothing on air in this band now"; b = "EiBi > Range: All LW-SW, or the Full schedule"; }
  spr.drawString(a, 160, 92, uiFont(false));
  spr.setTextColor(TH.text_muted);
  spr.drawString(b, 160, 116, uiFont(true));
}

static void drawList()
{
  char right[40], line[40];
  const char *clk = clockGet();
  if(qlen) snprintf(right, sizeof(right), "\"%s\" %d of %d", query, mcount, total);
  else if(full) snprintf(right, sizeof(right), "%s  %d", rangeName, total);
  else snprintf(right, sizeof(right), "%s  %d on air%s%s", rangeName, total, clk ? "  " : "", clk ? clk : "");
  header(full ? "Full schedule" : "On Air", right);

  // Six rows (the Search row first), the chosen one in the middle where possible
  const int top = 29, rh = 19, vis = 6, rows = mcount + 1;
  int first = sel - vis / 2;
  if(first > rows - vis) first = rows - vis;
  if(first < 0) first = 0;
  int now = clockAvailable() ? nowUtcMin() : -1;
  for(int k = 0 ; k < vis && first + k < rows ; k++)
  {
    int r = first + k, y = top + k * (rh + 1);
    bool hl = r == sel;
    if(hl) spr.fillRoundRect(4, y, 312, rh, 5, TH.menu_hl_bg);
    spr.setTextDatum(ML_DATUM);
    if(!r)
    {
      spr.setTextColor(hl ? TH.menu_hl_text : TH.freq_text);
      spr.drawString(qlen ? query : "Search", 12, y + rh / 2, uiFont(true));
      spr.setTextDatum(MR_DATUM);
      spr.setTextColor(hl ? TH.menu_hl_text : TH.text_muted);
      if(qlen) snprintf(line, sizeof(line), "%d found", mcount);
      else strlcpy(line, "station, country, kHz", sizeof(line));
      spr.drawString(line, 308, y + rh / 2, uiFont(true));
      continue;
    }
    const StationSchedule &e = list[match[r - 1]];
    bool tuned = currentFrequency / 1000 == e.freq && currentMode == AM;
    int x = 8;
    if(full)
    {
      // Green dot: on air now
      bool on = now >= 0 && eibiIsNow(&e, now);
      spr.fillCircle(x + 3, y + rh / 2, 3, on ? TH.freq_text : TH.menu_border);
      x += 10;
    }
    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : (tuned ? TH.freq_text : TH.rds_text));
    snprintf(line, sizeof(line), "%u", e.freq);
    spr.drawString(line, x + 38, y + rh / 2, uiFont(true));
    // Right side: language, country and times (Full: days or times)
    char t1[8], t2[8], dd[10];
    hm(t1, sizeof(t1), e.start_h, e.start_m);
    hm(t2, sizeof(t2), e.end_h, e.end_m);
    daysText(dd, sizeof(dd), e.days);
    if(e.start_h < 0) snprintf(line, sizeof(line), "%s %s %s", e.lang, e.itu, dd[0] ? dd : "24 h");
    else if(full && dd[0]) snprintf(line, sizeof(line), "%s %s %s %s", e.lang, e.itu, dd, t1);
    else snprintf(line, sizeof(line), "%s %s %s-%s", e.lang, e.itu, t1, t2);
    int rw = spr.textWidth(line, uiFont(true));
    spr.setTextColor(hl ? TH.menu_hl_text : TH.text_muted);
    spr.drawString(line, 308, y + rh / 2, uiFont(true));
    // Name, cut to leave room for the right side
    char name[33];
    strlcpy(name, e.name, sizeof(name));
    int nx = x + 44, maxW = 308 - rw - 6 - nx;
    while(strlen(name) > 1 && spr.textWidth(name, uiFont(true)) > maxW) name[strlen(name) - 1] = '\0';
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.text);
    spr.drawString(name, nx, y + rh / 2, uiFont(true));
  }
  if(!mcount && sel == 0) drawEmpty();

  // Footer
  spr.setTextColor(TH.text_muted);
  spr.setTextDatum(BL_DATUM);
  if(sel && mcount)
  {
    const StationSchedule &e = list[match[sel - 1]];
    snprintf(line, sizeof(line), "%s to %s", eibiTimesIdx ? "UTC" : "Local", e.target[0] ? e.target : "all");
    spr.drawString(line, 8, 169, uiFont(true));
  }
  else spr.drawString(full ? "Green dot: on air now" : "Click: search", 8, 169, uiFont(true));
  spr.setTextDatum(BR_DATUM);
  spr.drawString(sel ? "Click: tune  Press: back" : "Press: back", 312, 169, uiFont(true));
}

static void drawKeys()
{
  char right[24];
  snprintf(right, sizeof(right), "%d found", mcount);
  header("Search", right);
  // The text typed
  spr.fillRoundRect(4, 30, 312, 22, 5, TH.menu_bg);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(qlen ? TH.text : TH.text_muted);
  spr.drawString(qlen ? query : "Station, country or kHz", 10, 41, uiFont(true));
  int cx = 10 + (qlen ? spr.textWidth(query, uiFont(true)) : 0);
  spr.fillRect(cx + 1, 33, 2, 16, TH.freq_text);

  const int kx = 4, ky = 56, kw = 31, kh = 20;
  for(int k = 0 ; k < 40 ; k++)
  {
    int r = k / 10, c = k % 10, x = kx + c * kw, y = ky + r * (kh + 2);
    bool hl = k == keySel;
    spr.fillRoundRect(x, y, kw - 2, kh, 4, hl ? TH.menu_hl_bg : TH.menu_bg);
    char t[2] = { keyRows[r][c], 0 };
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.text);
    spr.drawString(t, x + (kw - 2) / 2, y + kh / 2 + 1, uiFont(false));
  }
  static const char *const act[5] = { "Space", "Del", "Clear", nullptr, "Back" };
  const int ay = ky + 4 * (kh + 2), aw = 62;
  for(int a = 0 ; a < 5 ; a++)
  {
    int k = K_SPACE + a, x = kx + a * aw;
    bool hl = k == keySel;
    char t[16];
    if(a == 3) snprintf(t, sizeof(t), "Show %d", mcount); else strlcpy(t, act[a], sizeof(t));
    spr.fillRoundRect(x, ay, aw - 2, kh, 4, hl ? TH.menu_hl_bg : (a == 3 ? TH.menu_border : TH.menu_bg));
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.text);
    spr.drawString(t, x + (aw - 2) / 2, ay + kh / 2 + 1, uiFont(true));
  }
}

void drawOnAir()
{
  switch(page)
  {
    case OA_HUB:  drawHub(); break;
    case OA_LIST: drawList(); break;
    case OA_KEYS: drawKeys(); break;
  }
}
