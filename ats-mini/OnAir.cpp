//
// RESONIK R6: On Air (Menu -> Ham & SWL -> On Air). The EiBi stations that
// broadcast now in the current band (all of LW, MW and shortwave on FM or on
// a wide band), in frequency order. Turn to choose, click to tune there in
// AM (the list stays), a short press leaves. Refreshed every minute.
//
#include "Common.h"
#include "Themes.h"
#include "Menu.h"
#include "Draw.h"
#include "Utils.h"
#include "EIBI.h"
#include "Resonik.h"
#include "OnAir.h"
#include <esp_heap_caps.h>

// GitHub #8 (Meino, 4 Dec): 300 stopped near 5.5 MHz in the evening; the whole
// LW-SW list fits easily (about 52 bytes a station, in PSRAM)
#define OA_MAX 4000
// GitHub #7: the SI4732 tunes AM from 150 kHz; EiBi also lists lower stations
#define OA_MIN_KHZ 150
#define OA_MAX_KHZ 30000

static StationSchedule *list = nullptr;
static int count = 0, sel = 0;
static uint32_t loadedAt = 0;
static uint16_t fromK = 0, toK = 0;
static char bandName[12];

static void load()
{
  if(!list) list = (StationSchedule *)heap_caps_malloc(OA_MAX * sizeof(StationSchedule), MALLOC_CAP_SPIRAM);
  count = list ? eibiOnAir(fromK, toK, list, OA_MAX) : 0;
  loadedAt = millis();
  if(sel >= count) sel = count ? count - 1 : 0;
}

void onAirOpen()
{
  const Band *b = getCurrentBand();
  uint32_t lo = b->minimumFreq / 1000, hi = b->maximumFreq / 1000;
  // FM, or a band reaching past shortwave: everything EiBi lists below 30 MHz
  if(currentMode == FM || hi > OA_MAX_KHZ || hi - lo > 5000) { lo = OA_MIN_KHZ; hi = OA_MAX_KHZ; strlcpy(bandName, "LW-SW", sizeof(bandName)); }
  else strlcpy(bandName, b->bandName, sizeof(bandName));
  // Only frequencies the radio can tune
  lo = max(lo, (uint32_t)OA_MIN_KHZ);
  hi = min(hi, (uint32_t)OA_MAX_KHZ);
  fromK = lo; toK = hi;
  load();
  // Start on the station nearest the frequency in use
  sel = 0;
  uint32_t k = currentFrequency / 1000;
  for(int i = 0 ; i < count ; i++) if(list[i].freq <= k) sel = i;
  currentCmd = CMD_ONAIR;
}

void onAirTurn(int enc)
{
  if(!count) return;
  sel = ((sel + enc) % count + count) % count;
}

void onAirClick(bool shortPress)
{
  if(shortPress || !count) { currentCmd = CMD_NONE; return; }
  tuneToFrequency((uint32_t)list[sel].freq * 1000, AM);
}

bool onAirTick()
{
  if(currentCmd != CMD_ONAIR) return(false);
  if(millis() - loadedAt < 60000) return(false);
  load();
  return(true);
}

void drawOnAir()
{
  char line[48];
  spr.fillSprite(TH.bg);
  spr.fillRoundRect(4, 3, 312, 24, 6, TH.menu_bg);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(TH.menu_hdr);
  spr.drawString("On Air", 12, 15, uiFont(false));
  spr.setTextDatum(MR_DATUM);
  const char *clk = clockGet();
  snprintf(line, sizeof(line), "%s  %d on air%s%s", bandName, count, clk ? "  " : "", clk ? clk : "");
  spr.drawString(line, 308, 15, uiFont(true));

  if(!count)
  {
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(TH.text);
    if(!eibiAvailable())
    {
      spr.drawString("No EiBi schedule on the radio", 160, 72, uiFont(false));
      spr.setTextColor(TH.text_muted);
      spr.drawString("Menu > Ham & SWL > Load EiBi (needs Wi-Fi)", 160, 98, uiFont(true));
    }
    else if(!clockAvailable())
    {
      spr.drawString("The clock is not set", 160, 72, uiFont(false));
      spr.setTextColor(TH.text_muted);
      spr.drawString("Wi-Fi or RDS sets it; then the list appears", 160, 98, uiFont(true));
    }
    else
    {
      spr.drawString("Nothing on air in this band now", 160, 72, uiFont(false));
      spr.setTextColor(TH.text_muted);
      spr.drawString("Try another band, or FM for all of them", 160, 98, uiFont(true));
    }
  }
  else
  {
    // Five rows, the chosen one in the middle where possible
    const int top = 32, rh = 21, vis = 5;
    int first = sel - vis / 2;
    if(first > count - vis) first = count - vis;
    if(first < 0) first = 0;
    for(int k = 0 ; k < vis && first + k < count ; k++)
    {
      int i = first + k, y = top + k * (rh + 1);
      const StationSchedule &e = list[i];
      bool hl = i == sel;
      bool tuned = currentFrequency / 1000 == e.freq && currentMode == AM;
      if(hl) spr.fillRoundRect(4, y, 312, rh, 5, TH.menu_hl_bg);
      spr.setTextDatum(ML_DATUM);
      spr.setTextColor(hl ? TH.menu_hl_text : (tuned ? TH.freq_text : TH.rds_text));
      snprintf(line, sizeof(line), "%u", e.freq);
      spr.drawString(line, 10, y + rh / 2, uiFont(true));
      // Name, cut to leave room for the details on the right
      char right[16];
      snprintf(right, sizeof(right), "%s%s%s", e.lang, e.itu[0] ? " " : "", e.itu);
      int rw = spr.textWidth(right, uiFont(true));
      char name[33];
      strlcpy(name, e.name, sizeof(name));
      int maxW = 308 - rw - 8 - 58;
      while(strlen(name) > 1 && spr.textWidth(name, uiFont(true)) > maxW) name[strlen(name) - 1] = '\0';
      spr.setTextColor(hl ? TH.menu_hl_text : TH.text);
      spr.drawString(name, 58, y + rh / 2, uiFont(true));
      spr.setTextDatum(MR_DATUM);
      spr.setTextColor(hl ? TH.menu_hl_text : TH.text_muted);
      spr.drawString(right, 308, y + rh / 2, uiFont(true));
    }
  }
  // Footer: the chosen station's hours and target, and the controls
  spr.setTextColor(TH.text_muted);
  if(count)
  {
    const StationSchedule &e = list[sel];
    snprintf(line, sizeof(line), "%02d%02d-%02d%02d UTC  to %s", e.start_h, e.start_m, e.end_h, e.end_m, e.target[0] ? e.target : "all");
    spr.setTextDatum(BL_DATUM);
    spr.drawString(line, 8, 169, uiFont(true));
    spr.setTextDatum(BR_DATUM);
    spr.drawString("Click: tune", 312, 169, uiFont(true));
  }
  else
  {
    spr.setTextDatum(BC_DATUM);
    spr.drawString("Press: back", 160, 169, uiFont(true));
  }
}
