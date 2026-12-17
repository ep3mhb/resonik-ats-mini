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
#include "EibiNames.h"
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

enum OaPage : uint8_t { OA_HUB, OA_LIST, OA_SEARCH, OA_KEYS, OA_PICK };
enum OaHub : uint8_t { H_ONAIR, H_FULL, H_SEARCH, H_REFRESH, H_TIMES, H_RANGE, H_LOAD, H_COUNT };
static const char *const hubLabel[H_COUNT] = { "On Air", "Full schedule", "Search", "Refresh", "Times", "Range", "Load EiBi" };
// The Search menu: criteria that combine, then Start search
enum OaSearch : uint8_t { S_STATION, S_LANG, S_CTY, S_FREQ, S_TGT, S_HOUR, S_LOOK, S_START, S_CLEAR, S_COUNT };
static const char *const searchLabel[S_COUNT] = { "Station", "Language", "Country", "Frequency", "Target", "On air at", "Look in", "Start search", "Clear all" };

static OaPage page = OA_HUB;
static int hubSel = H_ONAIR;
static int searchSel = S_STATION;
static bool full = false;                // The list shown: Full schedule or On Air

static StationSchedule *list = nullptr;  // The lines of the list (PSRAM)
static uint16_t *match = nullptr;        // Indexes of the lines that match the search
static int count = 0, total = 0, mcount = 0;
static int sel = 0;                      // 0 = the Search row, 1.. = matches
static bool loadedFull = false;          // Which list is in memory
static uint16_t fromK = OA_MIN_KHZ, toK = OA_MAX_KHZ;
static char rangeName[12];

// Search criteria ("" or -1 = any)
static char qName[24];                   // Part of the station name
static uint8_t qNameLen = 0;
static char qFreq[8];                    // Start of the frequency in kHz
static uint8_t qFreqLen = 0;
static char qLang[6];                    // Language code (a line in "A,F" counts for A and for F)
static char qCty[32];                    // Country name (codes with the same name together)
static char qTgt[8];                     // Target area code
static int8_t qHour = -1;                // On air some time in this hour (local or UTC as Times says)
static bool lookFull = true;             // Look in: Full schedule (or On Air)

// Choosing from a list: language, country, target or hour
enum OaPick : uint8_t { P_LANG, P_CTY, P_TGT, P_HOUR };
struct OaOpt { char key[32]; const char *label; };
#define OA_OPTS 700
static OaOpt *opts = nullptr;
static int optCount = 0, optSel = 0;
static OaPick pickKind = P_LANG;

// Refresh: when the On Air list was read, and when it is read next
static uint32_t loadedAt = 0;
static int lastQuarter = -1;
static uint32_t nextChangeAt = 0;

//
// Keyboard: four rows of ten characters, then four action keys; types the
// station name or the frequency
//
static const char *const keyRows[4] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM./'" };
enum { K_SPACE = 40, K_DEL, K_CLEAR, K_DONE, K_COUNT };
static int keySel = 0;
static bool keyFreq = false;             // Typing the frequency (else the station name)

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

#define NAMES(t) t, sizeof(t) / sizeof(t[0])
static const char *langName(const char *code) { return(eibiNameOf(NAMES(eibiLangNames), code)); }
static const char *tgtName(const char *code)  { return(eibiNameOf(NAMES(eibiTargetNames), code)); }
// A country's name, or its code when the table has none
static const char *ctyName(const char *code)
{
  const char *n = code[0] ? eibiNameOf(NAMES(eibiCountryNames), code) : nullptr;
  return(n ? n : code);
}

// Does the line's language field ("A", "A,F", "E/R") hold this code?
static bool hasLang(const char *field, const char *code)
{
  char b[8];
  strlcpy(b, field, sizeof(b));
  for(char *t = strtok(b, ",/") ; t ; t = strtok(nullptr, ",/")) if(!strcmp(t, code)) return(true);
  return(false);
}

// On air some time in this hour (local time or UTC, as Times says)
static bool inHour(const StationSchedule &e, int h)
{
  if(e.start_h < 0 || e.end_h < 0) return(true);
  int off = eibiTimesIdx ? 0 : getCurrentUTCOffset() * 15;
  int a = ((e.start_h * 60 + e.start_m + off) % 1440 + 1440) % 1440;
  int b = ((e.end_h * 60 + e.end_m + off) % 1440 + 1440) % 1440;
  int s0 = h * 60, s1 = h * 60 + 59;
  return(a <= b ? (a <= s1 && b >= s0) : (a <= s1 || b >= s0));
}

static int criteria()
{
  return((qNameLen > 0) + (qLang[0] != 0) + (qCty[0] != 0) + (qFreqLen > 0) + (qTgt[0] != 0) + (qHour >= 0));
}

static bool matches(const StationSchedule &e)
{
  if(qNameLen && !hasCi(e.name, qName)) return(false);
  if(qLang[0] && !hasLang(e.lang, qLang)) return(false);
  if(qCty[0] && strcmp(ctyName(e.itu), qCty)) return(false);
  if(qFreqLen)
  {
    char f[8];
    snprintf(f, sizeof(f), "%u", e.freq);
    if(strncmp(f, qFreq, qFreqLen)) return(false);
  }
  if(qTgt[0] && strcmp(e.target, qTgt)) return(false);
  if(qHour >= 0 && !inHour(e, qHour)) return(false);
  return(true);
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
  loadedFull = full;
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
  if(opts) { heap_caps_free(opts); opts = nullptr; }
  count = total = mcount = 0;
}

// The list the search looks in, in memory
static void ensureData(bool fullSchedule)
{
  if(list && match && loadedFull == fullSchedule && count) { full = fullSchedule; filter(); return; }
  full = fullSchedule;
  setRange();
  load();
}

static void openList(bool fullSchedule)
{
  ensureData(fullSchedule);
  // Start on the station nearest the frequency in use
  sel = mcount ? 1 : 0;
  uint32_t k = currentFrequency / 1000;
  for(int i = 0 ; i < mcount ; i++) if(list[match[i]].freq <= k) sel = i + 1;
  page = OA_LIST;
}

static void openSearch()
{
  ensureData(lookFull);
  page = OA_SEARCH;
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

//
// Choosing a language, country, target area or hour from a list
//
static int optCmp(const void *a, const void *b)
{
  const OaOpt *x = (const OaOpt *)a, *y = (const OaOpt *)b;
  return(strcasecmp(x->label ? x->label : x->key, y->label ? y->label : y->key));
}

static void addOpt(const char *key, const char *label)
{
  if(!key[0] || optCount >= OA_OPTS) return;
  for(int i = 1 ; i < optCount ; i++) if(!strcmp(opts[i].key, key)) return;
  strlcpy(opts[optCount].key, key, sizeof(opts[optCount].key));
  opts[optCount++].label = label;
}

static void openPick(OaPick kind)
{
  if(!opts) opts = (OaOpt *)heap_caps_malloc(OA_OPTS * sizeof(OaOpt), MALLOC_CAP_SPIRAM);
  if(!opts) return;
  pickKind = kind;
  optCount = 0;
  addOpt("*", "Any");        // Option 0
  if(kind == P_HOUR)
  {
    static char hours[24][16];
    for(int h = 0 ; h < 24 ; h++)
    {
      snprintf(hours[h], sizeof(hours[h]), "%02d:00-%02d:59", h, h);
      char k[4];
      snprintf(k, sizeof(k), "%d", h);
      addOpt(k, hours[h]);
    }
  }
  else
  {
    for(int i = 0 ; i < count ; i++)
    {
      const StationSchedule &e = list[i];
      if(kind == P_LANG)
      {
        char b[8];
        strlcpy(b, e.lang, sizeof(b));
        for(char *t = strtok(b, ",/") ; t ; t = strtok(nullptr, ",/")) addOpt(t, langName(t));
      }
      else if(kind == P_CTY) { if(e.itu[0]) addOpt(ctyName(e.itu), nullptr); }
      else if(e.target[0]) addOpt(e.target, tgtName(e.target));
    }
    if(optCount > 2) qsort(opts + 1, optCount - 1, sizeof(OaOpt), optCmp);
  }
  // Start on the current choice
  const char *cur = kind == P_LANG ? qLang : kind == P_CTY ? qCty : kind == P_TGT ? qTgt : nullptr;
  char hk[4];
  if(kind == P_HOUR && qHour >= 0) { snprintf(hk, sizeof(hk), "%d", qHour); cur = hk; }
  optSel = 0;
  if(cur && cur[0]) for(int i = 1 ; i < optCount ; i++) if(!strcmp(opts[i].key, cur)) { optSel = i; break; }
  page = OA_PICK;
}

static void choosePick()
{
  const char *k = optSel ? opts[optSel].key : "";
  switch(pickKind)
  {
    case P_LANG: strlcpy(qLang, k, sizeof(qLang)); break;
    case P_CTY:  strlcpy(qCty, k, sizeof(qCty)); break;
    case P_TGT:  strlcpy(qTgt, k, sizeof(qTgt)); break;
    case P_HOUR: qHour = optSel ? (int8_t)atoi(k) : -1; break;
  }
  filter();
  page = OA_SEARCH;
}

// r10 (GitHub #19): the mode a list click tunes in
static uint8_t listMode()
{
  return((currentMode == USB || currentMode == LSB || currentMode == CW) ? currentMode : AM);
}

// r10 (GitHub #18): push and turn in a list jumps to the first station of
// the next (or this, then the previous) MHz; the lists are sorted by kHz
void onAirTurnFast(int enc)
{
  if(page != OA_LIST || !mcount) { onAirTurn(enc); return; }
  for(; enc > 0; enc--)
  {
    if(!sel) { sel = 1; continue; }
    uint16_t mhz = list[match[sel - 1]].freq / 1000;
    int s = sel;
    while(s < mcount && list[match[s]].freq / 1000 == mhz) s++;
    sel = s < mcount ? s + 1 : 0;   // Past the end: back to the top
  }
  for(; enc < 0; enc++)
  {
    uint16_t mhz;
    int s;
    if(!sel)
    {
      // From the Search line up: the start of the last MHz in the list
      s = mcount;
      mhz = list[match[s - 1]].freq / 1000;
      while(s > 1 && list[match[s - 2]].freq / 1000 == mhz) s--;
      sel = s;
      continue;
    }
    mhz = list[match[sel - 1]].freq / 1000;
    s = sel;
    // To the start of this MHz, or of the one before when already there
    while(s > 1 && list[match[s - 2]].freq / 1000 == mhz) s--;
    if(s == sel && s > 1)
    {
      mhz = list[match[s - 2]].freq / 1000;
      s--;
      while(s > 1 && list[match[s - 2]].freq / 1000 == mhz) s--;
    }
    else if(s == sel) s = 0;   // At the very top: the Search line
    sel = s;
  }
}

void onAirTurn(int enc)
{
  if(!enc) return;
  switch(page)
  {
    case OA_HUB:    hubSel = ((hubSel + enc) % H_COUNT + H_COUNT) % H_COUNT; break;
    case OA_LIST:   sel = ((sel + enc) % (mcount + 1) + (mcount + 1)) % (mcount + 1); break;
    case OA_SEARCH: searchSel = ((searchSel + enc) % S_COUNT + S_COUNT) % S_COUNT; break;
    case OA_KEYS:   keySel = ((keySel + enc) % K_COUNT + K_COUNT) % K_COUNT; break;
    case OA_PICK:   if(optCount) optSel = ((optSel + enc) % optCount + optCount) % optCount; break;
  }
}

static void typeKey(int k)
{
  char *buf = keyFreq ? qFreq : qName;
  uint8_t &len = keyFreq ? qFreqLen : qNameLen;
  size_t cap = keyFreq ? sizeof(qFreq) : sizeof(qName);
  if(k < 40)
  {
    char c = keyRows[k / 10][k % 10];
    if(keyFreq && !isdigit((unsigned char)c)) return;     // Frequency: digits only
    if(len + 1 < cap) { buf[len++] = c; buf[len] = 0; filter(); }
    return;
  }
  switch(k)
  {
    case K_SPACE: if(!keyFreq && len && len + 1 < cap) { buf[len++] = ' '; buf[len] = 0; filter(); } break;
    case K_DEL:   if(len) { buf[--len] = 0; filter(); } break;
    case K_CLEAR: len = 0; buf[0] = 0; filter(); break;
    case K_DONE:  page = OA_SEARCH; break;
  }
}

static void clearAll()
{
  qName[0] = qFreq[0] = qLang[0] = qCty[0] = qTgt[0] = 0;
  qNameLen = qFreqLen = 0;
  qHour = -1;
  filter();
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
        case H_SEARCH:  searchSel = S_STATION; openSearch(); break;
        case H_REFRESH: eibiRefreshIdx = (eibiRefreshIdx + 1) % EIBI_REFRESH_COUNT; prefsRequestSave(SAVE_SETTINGS); break;
        case H_TIMES:   eibiTimesIdx = !eibiTimesIdx; prefsRequestSave(SAVE_SETTINGS); break;
        case H_RANGE:   eibiRangeIdx = !eibiRangeIdx; freeLists(); prefsRequestSave(SAVE_SETTINGS); break;
        case H_LOAD:    freeLists(); eibiLoadSchedule(); break;
      }
      break;
    case OA_LIST:
      if(shortPress) { page = OA_HUB; return; }
      if(!sel) { lookFull = full; searchSel = S_STATION; openSearch(); return; }
      // r10 (GitHub #19): EiBi has no mode for us, so USB, LSB and CW stay
      // (utility stations such as Shannon Volmet); AM from AM or FM
      tuneToFrequency((uint32_t)list[match[sel - 1]].freq * 1000, listMode());
      break;
    case OA_SEARCH:
      if(shortPress) { page = OA_HUB; return; }
      switch(searchSel)
      {
        case S_STATION: keyFreq = false; keySel = 11; page = OA_KEYS; break;
        case S_FREQ:    keyFreq = true;  keySel = 0;  page = OA_KEYS; break;
        case S_LANG:    openPick(P_LANG); break;
        case S_CTY:     openPick(P_CTY); break;
        case S_TGT:     openPick(P_TGT); break;
        case S_HOUR:    openPick(P_HOUR); break;
        case S_LOOK:    lookFull = !lookFull; ensureData(lookFull); break;
        case S_START:   ensureData(lookFull); sel = mcount ? 1 : 0; page = OA_LIST; break;
        case S_CLEAR:   clearAll(); break;
      }
      break;
    case OA_KEYS:
      if(shortPress) { page = OA_SEARCH; return; }
      typeKey(keySel);
      break;
    case OA_PICK:
      if(shortPress) { page = OA_SEARCH; return; }
      choosePick();
      break;
  }
}

bool onAirTick()
{
  if(currentCmd != CMD_ONAIR || page != OA_LIST || full) return(false);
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

// Rows of a menu: label left, value right; seven fit, the chosen one kept in view
static void menuRows(int n, int chosen, const char *(*label)(int), const char *(*value)(int, char *, size_t), bool (*isSetting)(int))
{
  const int top = 29, rh = 19, vis = 7;
  int first = chosen - vis / 2;
  if(first > n - vis) first = n - vis;
  if(first < 0) first = 0;
  char v[40];
  for(int k = 0 ; k < vis && first + k < n ; k++)
  {
    int i = first + k, y = top + k * (rh + 1);
    bool hl = i == chosen;
    if(hl) spr.fillRoundRect(4, y, 312, rh, 5, TH.menu_hl_bg);
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.menu_item);
    spr.drawString(label(i), 12, y + rh / 2, uiFont(false));
    const char *t = value(i, v, sizeof(v));
    if(!t) continue;
    char cut[40];
    strlcpy(cut, t, sizeof(cut));
    int maxW = 296 - spr.textWidth(label(i), uiFont(false)) - 16;
    while(strlen(cut) > 1 && spr.textWidth(cut, uiFont(true)) > maxW) cut[strlen(cut) - 1] = '\0';
    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : (isSetting(i) ? TH.freq_text : TH.text_muted));
    spr.drawString(cut, 308, y + rh / 2, uiFont(true));
  }
}

static const char *hubLabelOf(int i) { return(hubLabel[i]); }
static bool hubIsSetting(int i) { return(i == H_SEARCH ? criteria() > 0 : (i >= H_REFRESH && i <= H_RANGE)); }
static const char *hubValueOf(int i, char *b, size_t n)
{
  switch(i)
  {
    case H_ONAIR: case H_FULL: return(">");
    case H_SEARCH:  if(!criteria()) return("Any >"); snprintf(b, n, "%d set >", criteria()); return(b);
    case H_REFRESH: return(eibiRefreshDesc[eibiRefreshIdx]);
    case H_TIMES:   return(eibiTimesDesc[eibiTimesIdx]);
    case H_RANGE:   return(eibiRangeDesc[eibiRangeIdx]);
    case H_LOAD:    return("needs Wi-Fi");
  }
  return(nullptr);
}

static const char *searchLabelOf(int i) { return(searchLabel[i]); }
static bool searchIsSetting(int i)
{
  switch(i)
  {
    case S_STATION: return(qNameLen > 0);
    case S_LANG:    return(qLang[0] != 0);
    case S_CTY:     return(qCty[0] != 0);
    case S_FREQ:    return(qFreqLen > 0);
    case S_TGT:     return(qTgt[0] != 0);
    case S_HOUR:    return(qHour >= 0);
    case S_LOOK: case S_START: return(true);
  }
  return(false);
}
static const char *searchValueOf(int i, char *b, size_t n)
{
  switch(i)
  {
    case S_STATION: return(qNameLen ? qName : "Any");
    case S_LANG:    { const char *l = langName(qLang); return(qLang[0] ? (l ? l : qLang) : "Any"); }
    case S_CTY:     return(qCty[0] ? qCty : "Any");
    case S_FREQ:    if(!qFreqLen) return("Any"); snprintf(b, n, "%s... kHz", qFreq); return(b);
    case S_TGT:     { const char *t = tgtName(qTgt); return(qTgt[0] ? (t ? t : qTgt) : "Any"); }
    case S_HOUR:    if(qHour < 0) return("Any time"); snprintf(b, n, "%02d:00-%02d:59 %s", qHour, qHour, eibiTimesIdx ? "UTC" : "local"); return(b);
    case S_LOOK:    return(lookFull ? "Full schedule" : "On Air");
    case S_START:   snprintf(b, n, "%d found", mcount); return(b);
    case S_CLEAR:   return(nullptr);
  }
  return(nullptr);
}

static void drawHub()
{
  header("EiBi", eibiAvailable() ? "Ham & SWL" : "No schedule yet");
  menuRows(H_COUNT, hubSel, hubLabelOf, hubValueOf, hubIsSetting);
}

static void drawSearch()
{
  char right[24];
  snprintf(right, sizeof(right), "%s  %d", lookFull ? "Full schedule" : "On Air", count);
  header("Search", right);
  menuRows(S_COUNT, searchSel, searchLabelOf, searchValueOf, searchIsSetting);
}

static void drawPick()
{
  static const char *const title[4] = { "Language", "Country", "Target", "On air at" };
  char right[16];
  snprintf(right, sizeof(right), "%d", optCount - 1);
  header(title[pickKind], right);
  const int top = 29, rh = 19, vis = 7;
  int first = optSel - vis / 2;
  if(first > optCount - vis) first = optCount - vis;
  if(first < 0) first = 0;
  for(int k = 0 ; k < vis && first + k < optCount ; k++)
  {
    int i = first + k, y = top + k * (rh + 1);
    bool hl = i == optSel;
    if(hl) spr.fillRoundRect(4, y, 312, rh, 5, TH.menu_hl_bg);
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.menu_item);
    spr.drawString(opts[i].label ? opts[i].label : opts[i].key, 12, y + rh / 2, uiFont(true));
    if(i && opts[i].label && pickKind != P_HOUR)
    {
      spr.setTextDatum(MR_DATUM);
      spr.setTextColor(hl ? TH.menu_hl_text : TH.text_muted);
      spr.drawString(opts[i].key, 308, y + rh / 2, uiFont(true));
    }
  }
}

static void drawEmpty()
{
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.text);
  const char *a, *b;
  if(!eibiAvailable()) { a = "No EiBi schedule on the radio"; b = "EiBi > Load EiBi (needs Wi-Fi)"; }
  else if(!full && !clockAvailable()) { a = "The clock is not set"; b = "Wi-Fi or RDS sets it; then the list appears"; }
  else if(criteria()) { a = "No station matches"; b = "Click Search to change the search"; }
  else if(full) { a = "No schedule in this band"; b = "EiBi > Range: All LW-SW"; }
  else { a = "Nothing on air in this band now"; b = "EiBi > Range: All LW-SW, or the Full schedule"; }
  spr.drawString(a, 160, 92, uiFont(false));
  spr.setTextColor(TH.text_muted);
  spr.drawString(b, 160, 116, uiFont(true));
}

static void drawList()
{
  char right[40], line[48];
  const char *clk = clockGet();
  if(criteria()) snprintf(right, sizeof(right), "%d of %d", mcount, total);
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
      spr.drawString("Search", 12, y + rh / 2, uiFont(true));
      spr.setTextDatum(MR_DATUM);
      spr.setTextColor(hl ? TH.menu_hl_text : TH.text_muted);
      if(criteria()) snprintf(line, sizeof(line), "%d set, %d found", criteria(), mcount);
      else strlcpy(line, "station, language, country...", sizeof(line));
      spr.drawString(line, 308, y + rh / 2, uiFont(true));
      continue;
    }
    const StationSchedule &e = list[match[r - 1]];
    bool tuned = currentFrequency / 1000 == e.freq && currentMode == listMode();
    int x = 8;
    if(full)
    {
      // Green dot: on air now
      bool on = now >= 0 && eibiIsNow(&e, now);
      spr.fillCircle(6, y + rh / 2, 3, on ? TH.smeter_bar : TH.smeter_bar_empty);
      x += 6;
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

  // Footer: the chosen station's language, country and target in words
  spr.setTextColor(TH.text_muted);
  spr.setTextDatum(BL_DATUM);
  if(sel && mcount)
  {
    const StationSchedule &e = list[match[sel - 1]];
    char lb[8];
    strlcpy(lb, e.lang, sizeof(lb));
    char *t = strtok(lb, ",/");
    const char *ln = t ? langName(t) : nullptr;
    const char *tn = e.target[0] ? tgtName(e.target) : nullptr;
    snprintf(line, sizeof(line), "%s, %s > %s", ln ? ln : e.lang, ctyName(e.itu), tn ? tn : (e.target[0] ? e.target : "all"));
    char cut[48];
    strlcpy(cut, line, sizeof(cut));
    while(strlen(cut) > 1 && spr.textWidth(cut, uiFont(true)) > 200) cut[strlen(cut) - 1] = '\0';
    spr.drawString(cut, 8, 169, uiFont(true));
  }
  else spr.drawString(full ? "Green dot: on air now" : "Click: search", 8, 169, uiFont(true));
  spr.setTextDatum(BR_DATUM);
  spr.drawString(sel ? "Click: tune" : "Press: back", 312, 169, uiFont(true));
}

static void drawKeys()
{
  char right[24];
  snprintf(right, sizeof(right), "%d found", mcount);
  header(keyFreq ? "Frequency" : "Station", right);
  const char *buf = keyFreq ? qFreq : qName;
  uint8_t len = keyFreq ? qFreqLen : qNameLen;
  spr.fillRoundRect(4, 30, 312, 22, 5, TH.menu_bg);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(len ? TH.text : TH.text_muted);
  spr.drawString(len ? buf : (keyFreq ? "Start of the frequency, kHz" : "Part of the station name"), 10, 41, uiFont(true));
  int cx = 10 + (len ? spr.textWidth(buf, uiFont(true)) : 0);
  spr.fillRect(cx + 1, 33, 2, 16, TH.freq_text);

  const int kx = 4, ky = 56, kw = 31, kh = 20;
  for(int k = 0 ; k < 40 ; k++)
  {
    int r = k / 10, c = k % 10, x = kx + c * kw, y = ky + r * (kh + 2);
    bool hl = k == keySel;
    char ch = keyRows[r][c];
    bool off = keyFreq && !isdigit((unsigned char)ch);
    spr.fillRoundRect(x, y, kw - 2, kh, 4, hl ? TH.menu_hl_bg : TH.menu_bg);
    char t[2] = { ch, 0 };
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : (off ? TH.menu_border : TH.text));
    spr.drawString(t, x + (kw - 2) / 2, y + kh / 2 + 1, uiFont(false));
  }
  static const char *const act[4] = { "Space", "Del", "Clear", "Done" };
  const int ay = ky + 4 * (kh + 2), aw = 78;
  for(int a = 0 ; a < 4 ; a++)
  {
    int k = K_SPACE + a, x = kx + a * aw;
    bool hl = k == keySel;
    spr.fillRoundRect(x, ay, aw - 2, kh, 4, hl ? TH.menu_hl_bg : (a == 3 ? TH.menu_border : TH.menu_bg));
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(hl ? TH.menu_hl_text : TH.text);
    spr.drawString(act[a], x + (aw - 2) / 2, ay + kh / 2 + 1, uiFont(true));
  }
}

void drawOnAir()
{
  switch(page)
  {
    case OA_HUB:    drawHub(); break;
    case OA_LIST:   drawList(); break;
    case OA_SEARCH: drawSearch(); break;
    case OA_KEYS:   drawKeys(); break;
    case OA_PICK:   drawPick(); break;
  }
}
