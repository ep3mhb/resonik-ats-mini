//
// RESONIK R5: Band View (Menu -> Tuning -> Band View): the band around the
// frequency swept again and again and drawn as a waterfall, newest sweep on
// top, weak blue to strong yellow. The sound is off while it sweeps. Turn to
// move the cursor, click to tune there and leave, a short press to leave.
//
// Auto-Store (Menu -> Memory -> Auto-Store): one sweep around the frequency,
// then the strongest stations go into free memory slots.
//
#include "Common.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Draw.h"
#include "Memories.h"
#include "Storage.h"
#include "Resonik.h"
#include "BandView.h"
#include <esp_heap_caps.h>

#define BV_POINTS  160               // Points per sweep, 2 px each
#define BV_ROWS    22                // Sweeps kept in the waterfall
#define BV_RGB(c)  ((uint16_t)((((c) >> 8) & 0xF800) | (((c) >> 5) & 0x07E0) | (((c) >> 3) & 0x001F)))

// Screen: the spectrum of the sweep on top (bars, filled in as the sweep
// goes), the sweeps before it as a waterfall under it. Until 21 Nov only
// the waterfall, one 3 px line per finished sweep: nothing moved for the
// 10 to 20 s a sweep took (Mohammad: very slow). Over the spectrum, the
// frequencies the view starts and ends at (his request).
#define BV_EDGE_Y  26                // Start and end of the view, one line of text
#define BV_SPEC_Y  46
#define BV_SPEC_H  32
#define BV_FALL_Y  81                // 22 lines of 3 px end at 147, over the foot line

// Readings are kept as dBuV + 1: 0 is "not measured" (past the band edge)
static uint8_t *rows = nullptr;      // BV_ROWS x BV_POINTS
static uint8_t live[BV_POINTS];      // The sweep in progress; beyond liveCount, the one before
static int liveCount = 0;
static int rowCount = 0, rowHead = 0;
static uint32_t sweepStart = 0, sweepStep = 0;
static int cursor = BV_POINTS / 2;
static bool active = false, sweeping = false;
static uint32_t centreFreq = 0;
static uint32_t webChanges = 0;      // For the browser: something new to show
static uint32_t sweepsDone = 0;      // ...and how many sweeps are complete

static uint32_t viewStep()
{
  if(currentMode == FM) return(100000);
  if(currentMode == AM) return(getCurrentBand()->bandType == MW_BAND_TYPE ? 9000 : 5000);
  return(1000);
}

void bandViewOpen()
{
  if(!rows) rows = (uint8_t *)heap_caps_calloc(BV_ROWS * BV_POINTS, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!rows) { statusShow("Band View", "Not enough memory"); return; }
  // The sweep has the receiver to itself
  beaconEndHere();
  memScanStop();
  bandScanStop();
  rowCount = rowHead = 0;
  liveCount = 0;
  memset(live, 0, sizeof(live));
  cursor = BV_POINTS / 2;
  sweepStep = 0;
  centreFreq = currentFrequency;
  currentCmd = CMD_BANDVIEW;
}

void bandViewTurn(int enc)
{
  cursor += enc;
  if(cursor < 0) cursor = 0;
  if(cursor >= BV_POINTS) cursor = BV_POINTS - 1;
}

static uint32_t cursorFreq()
{
  return(sweepStart + sweepStep * cursor);
}

// Points of the view inside the band: fewer than BV_POINTS on a short band
static int pointsInBand()
{
  if(!sweepStep) return(BV_POINTS);
  const Band *band = getCurrentBand();
  if(sweepStart + sweepStep * (uint32_t)(BV_POINTS - 1) <= band->maximumFreq) return(BV_POINTS);
  return((int)((band->maximumFreq - sweepStart) / sweepStep) + 1);
}

void bandViewClick(bool shortPress)
{
  uint32_t f = sweepStep ? cursorFreq() : 0;
  currentCmd = CMD_NONE;   // bandViewTick stops the sweep and restores the sound
  if(!shortPress && f) { bandViewTick(); resonikTuneHz(f); }
}

// Web Control: leave the page and tune to a frequency (0: only leave)
void bandViewLeaveTo(uint32_t hz)
{
  if(currentCmd != CMD_BANDVIEW) return;
  currentCmd = CMD_NONE;
  bandViewTick();
  if(hz) resonikTuneHz(hz);
}

// Web Control: the sweep in progress, and each finished sweep once.
// {"bv":{"f0":Hz,"st":Hz,"fm":0|1,"pts":points in the band,"n":points of
// this sweep so far,"v":[dBuV + 1, 0 = not measured],"row":[finished sweep]}}
bool bandViewWebState(uint32_t *seen, uint32_t *seenSweep, String &j)
{
  if(!active || !sweepStep || *seen == webChanges) return(false);
  *seen = webChanges;
  j = "{\"bv\":{\"f0\":"; j += (unsigned long)sweepStart;
  j += ",\"st\":"; j += (unsigned long)sweepStep;
  j += ",\"fm\":"; j += currentMode == FM ? 1 : 0;
  j += ",\"pts\":"; j += pointsInBand();
  j += ",\"n\":"; j += liveCount;
  j += ",\"v\":[";
  for(int x = 0; x < BV_POINTS; x++) { if(x) j += ','; j += live[x]; }
  j += ']';
  if(*seenSweep != sweepsDone && rowCount)
  {
    *seenSweep = sweepsDone;
    const uint8_t *row = rows + ((rowHead - 1 + BV_ROWS) % BV_ROWS) * BV_POINTS;
    j += ",\"row\":[";
    for(int x = 0; x < BV_POINTS; x++) { if(x) j += ','; j += row[x]; }
    j += ']';
  }
  j += "}}";
  return(true);
}

bool bandViewTick()
{
  static uint32_t lastDraw = 0;
  bool want = currentCmd == CMD_BANDVIEW && !sleepOn();
  if(!want)
  {
    if(active) { active = sweeping = false; scanAsyncStop(); if(currentMode == CW) bandwidthReapply(); return(true); }
    return(false);
  }
  if(!active) { active = true; sweeping = false; }
  if(!sweeping)
  {
    sweeping = scanAsyncStart(centreFreq, viewStep(), BV_POINTS);
    // R6: in CW the points are 1 kHz apart; with the 0.5k filter half of the
    // band fell between them, so the sweep listens through 1.0k: the whole CW
    // segment at one look (Mohammad, 2 Dec: "I need to see the band at one
    // shot to know where to tune for CW"). The filter comes back on leaving.
    if(sweeping && currentMode == CW && getCurrentBandwidth()->hz < 1000) rx.setSSBAudioBandwidth(5);
    if(!sweeping) { currentCmd = CMD_NONE; return(true); }
    liveCount = 0;
  }
  // Up to 15 ms of each pass of the main loop: a tune is complete within a
  // few questions, and the knob and the screen still answer at once
  bool done = false;
  uint32_t t0 = millis();
  do
  {
    if(!scanAsyncTick()) { done = true; break; }
    delay(1);
  }
  while(millis() - t0 < 15);

  // The points measured since the last pass replace those of the sweep before
  static uint8_t pts[BV_POINTS];
  int n = scanLastSweep(&sweepStart, &sweepStep, pts, BV_POINTS);
  bool grew = n > liveCount;
  for(int i = liveCount; i < n; i++) live[i] = pts[i] < 255 ? pts[i] + 1 : 255;
  // R6: a single point far under both its neighbours is a reading taken too
  // soon, not a hole in the band (they came at regular places and showed as
  // dark stripes): it takes the lower neighbour's value
  for(int i = liveCount > 1 ? liveCount - 1 : 1; i < n - 1; i++)
  {
    int m = live[i - 1] < live[i + 1] ? live[i - 1] : live[i + 1];
    if(live[i] && live[i] + 4 < m) live[i] = m;
  }
  liveCount = n;

  if(done)
  {
    // Past the band edge nothing was measured
    for(int i = n; i < BV_POINTS; i++) live[i] = 0;
    memcpy(rows + rowHead * BV_POINTS, live, BV_POINTS);
    rowHead = (rowHead + 1) % BV_ROWS;
    if(rowCount < BV_ROWS) rowCount++;
    sweeping = false;
    lastDraw = millis();
    sweepsDone++;
    webChanges++;
    return(true);
  }
  if(grew) webChanges++;
  // The bars grow five times a second
  if(grew && millis() - lastDraw >= 200) { lastDraw = millis(); return(true); }
  return(false);
}

// R6: the colours of the Web Control waterfalls: dark blue (the noise)
// through teal and green to yellow and white (strong); dim for the sweep
// before. lo is the noise floor, hi the strongest reading.
static uint16_t colour(int v, int lo, int hi, bool dim = false)
{
  static const uint8_t st[6][4] = { { 0, 4, 31, 41 }, { 89, 7, 58, 75 }, { 153, 16, 138, 177 },
                                    { 191, 6, 215, 160 }, { 230, 255, 209, 103 }, { 255, 255, 255, 255 } };
  int t = hi > lo ? (v - lo) * 255 / (hi - lo) : 0;
  if(t < 0) t = 0;
  if(t > 255) t = 255;
  int a = 0;
  while(a < 4 && t > st[a + 1][0]) a++;
  int span = st[a + 1][0] - st[a][0], f = span ? (t - st[a][0]) * 256 / span : 0;
  int c[3];
  for(int m = 0; m < 3; m++) c[m] = st[a][m + 1] + ((st[a + 1][m + 1] - st[a][m + 1]) * f >> 8);
  if(dim) for(int m = 0; m < 3; m++) c[m] = c[m] * 2 / 5;
  return(spr.color565(c[0], c[1], c[2]));
}

static void freqText(char *text, size_t size, uint32_t hz)
{
  if(currentMode == FM) snprintf(text, size, "%.1f MHz", hz / 1e6);
  else snprintf(text, size, "%.0f kHz", hz / 1e3);
}

void drawBandView()
{
  char line[40];
  spr.fillSprite(BV_RGB(0x041F29));
  spr.fillRoundRect(4, 3, 312, 22, 6, BV_RGB(0x073A4B));
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(BV_RGB(0xFFD167));
  spr.drawString("Band View", 10, 14, uiFont(false));
  spr.setTextDatum(MR_DATUM);
  spr.setTextColor(BV_RGB(0xEEF5F7));
  if(sweepStep) freqText(line, sizeof(line), cursorFreq());
  else snprintf(line, sizeof(line), "Sweeping...");
  spr.drawString(line, 310, 14, uiFont(true));

  // The band in view: where it starts, at the left, and where it ends. On a
  // band shorter than the view the end stands where the band ends.
  if(sweepStep)
  {
    int points = pointsInBand();
    int endX = points * 2 > 316 ? 316 : points * 2 < 170 ? 170 : points * 2;
    spr.setTextColor(BV_RGB(0x8FB3C0));
    spr.setTextDatum(TL_DATUM);
    freqText(line, sizeof(line), sweepStart);
    spr.drawString(line, 4, BV_EDGE_Y, uiFont(true));
    spr.setTextDatum(TR_DATUM);
    freqText(line, sizeof(line), sweepStart + sweepStep * (uint32_t)(points - 1));
    spr.drawString(line, endX, BV_EDGE_Y, uiFont(true));
  }

  // R6: one scale for the bars and the waterfall, from the band's noise
  // floor (a low reading of this sweep, not the lowest: a few low points
  // turned everything else yellow, Mohammad, 2 Dec) to the strongest reading,
  // at least 12 dB over the floor
  int hist[256] = { 0 }, count = 0, hi = 0;
  for(int x = 0; x < BV_POINTS; x++) if(live[x]) { hist[live[x]]++; count++; if(live[x] > hi) hi = live[x]; }
  int lo = 0;
  for(int v = 0, seen = 0; v < 256; v++) { seen += hist[v]; if(seen > count / 5) { lo = v; break; } }
  if(hi < lo + 12) hi = lo + 12;

  // Spectrum: this sweep bright up to where it has come, the one before dim
  spr.drawFastHLine(0, BV_SPEC_Y + BV_SPEC_H, 320, BV_RGB(0x0E4A5E));
  for(int x = 0; x < BV_POINTS; x++)
  {
    int v = live[x];
    if(!v) continue;
    int h = 1 + (v - lo) * (BV_SPEC_H - 1) / (hi - lo);
    if(h < 1) h = 1;
    if(h > BV_SPEC_H) h = BV_SPEC_H;
    spr.fillRect(x * 2, BV_SPEC_Y + BV_SPEC_H - h, 2, h, colour(lo + (v - lo) * 140 / 255 + (hi - lo) * 115 / 255, lo, hi, x >= liveCount));
  }
  // Where the sweep is
  if(sweeping && liveCount < BV_POINTS) spr.fillRect(liveCount * 2, BV_SPEC_Y + BV_SPEC_H + 1, 4, 2, BV_RGB(0xFFD167));

  // Waterfall, newest on top, each sweep 3 px
  for(int r = 0; r < rowCount; r++)
  {
    const uint8_t *row = rows + ((rowHead - 1 - r + BV_ROWS) % BV_ROWS) * BV_POINTS;
    for(int x = 0; x < BV_POINTS; x++) if(row[x]) spr.fillRect(x * 2, BV_FALL_Y + r * 3, 2, 3, colour(row[x], lo, hi));
  }
  spr.drawFastVLine(cursor * 2, BV_SPEC_Y, BV_FALL_Y + BV_ROWS * 3 - BV_SPEC_Y, BV_RGB(0xF04770));
  spr.setTextDatum(BC_DATUM);
  spr.setTextColor(BV_RGB(0x8FB3C0));
  spr.drawString("Turn: cursor  Click: tune there  Press: leave", 160, 169, uiFont(true));
}

//
// Auto-Store
//
void autoStoreRun()
{
  drawMessage("Auto-Store: scanning...");
  scanRun(currentFrequency, viewStep());
  uint32_t found[20];
  int n = scanPeaks(found, 20);
  int stored = 0, first = -1, last = -1;
  for(int i = 0; i < n; i++)
  {
    // Not twice: skip stations already in memory (within one step)
    bool known = false;
    for(int s = 0; s < getTotalMemories() && !known; s++)
    {
      Memory m = getMemory(s);
      if(m.freq && (m.freq > found[i] ? m.freq - found[i] : found[i] - m.freq) < viewStep()) known = true;
    }
    if(known) continue;
    int slot = -1;
    for(int s = 0; s < getTotalMemories(); s++) if(!getMemory(s).freq) { slot = s; break; }
    if(slot < 0) break;
    Memory m = {};
    m.freq = found[i];
    m.band = bandIdx;
    m.mode = currentMode;
    strncpy(m.name, "Auto", sizeof(m.name));
    setMemory(slot, m);
    if(first < 0) first = slot;
    last = slot;
    stored++;
  }
  char line[40];
  if(stored) { snprintf(line, sizeof(line), "%d stations, slots %d-%d", stored, first + 1, last + 1); prefsRequestSave(SAVE_MEMORIES); }
  else snprintf(line, sizeof(line), n ? "Already in memory" : "No strong stations found");
  statusShow("Auto-Store", line, 4000);
}
