//
// RESONIK R6: My Locator page (Menu -> Ham & SWL -> Locator, and the setup
// wizard). Six boxes: turn to change the character in the box, click for
// the next box, a short press leaves without saving. After the fourth box
// a blank fifth one saves a four-character locator.
//
#include "Common.h"
#include "Themes.h"
#include "Menu.h"
#include "Draw.h"
#include "Utils.h"
#include "Storage.h"
#include "Locator.h"
#include "WifiSetup.h"
#include <mutex>

char qthLocator[7] = "";

static char edit[7];
static int pos = 0;
static bool wifiAfter = false;
static std::mutex webMutex;
static char webQth[7];
static bool webPending = false;

// Characters each box offers; ' ' is "none" (the last two boxes only)
static const char *boxChars(int i)
{
  if(i < 2) return("ABCDEFGHIJKLMNOPQR");
  if(i < 4) return("0123456789");
  return(" abcdefghijklmnopqrstuvwx");
}

void locatorOpen(bool thenWifi)
{
  wifiAfter = thenWifi;
  if(locValid(qthLocator)) { strncpy(edit, qthLocator, sizeof(edit)); edit[6] = 0; }
  else strcpy(edit, "LL58");      // A starting point to turn from
  while(strlen(edit) < 6) strcat(edit, " ");
  pos = 0;
  currentCmd = CMD_LOCATOR;
}

void locatorTurn(int enc)
{
  const char *set = boxChars(pos);
  int n = strlen(set);
  const char *p = strchr(set, edit[pos]);
  int i = p ? p - set : 0;
  i = ((i + enc) % n + n) % n;
  edit[pos] = set[i];
  // A blank fifth box clears the sixth; a letter in the sixth needs the fifth
  if(pos == 4 && edit[4] == ' ') edit[5] = ' ';
  if(pos == 5 && edit[4] == ' ' && edit[5] != ' ') edit[4] = 'a';
}

static void finish(bool save)
{
  if(save)
  {
    char s[7];
    memcpy(s, edit, 6); s[6] = 0;
    char *sp = strchr(s, ' ');
    if(sp) *sp = 0;
    if(locValid(s)) { locNormalize(s); strcpy(qthLocator, s); prefsRequestSave(SAVE_SETTINGS); }
  }
  currentCmd = CMD_NONE;
  if(wifiAfter) { wifiAfter = false; wifiSetupOpen(); }
}

void locatorClick(bool shortPress)
{
  if(shortPress) { finish(false); return; }
  // Next box; the end, or a blank fifth box, saves
  if(pos == 4 && edit[4] == ' ') { finish(true); return; }
  if(++pos >= 6) finish(true);
}

void locatorSetFromWeb(const char *s)
{
  std::lock_guard<std::mutex> lock(webMutex);
  strncpy(webQth, s, sizeof(webQth) - 1);
  webQth[sizeof(webQth) - 1] = 0;
  webPending = true;
}

bool locatorTick()
{
  char s[7];
  {
    std::lock_guard<std::mutex> lock(webMutex);
    if(!webPending) return(false);
    webPending = false;
    strcpy(s, webQth);
  }
  if(!s[0]) qthLocator[0] = 0;
  else if(locValid(s)) { locNormalize(s); strcpy(qthLocator, s); }
  else return(false);
  prefsRequestSave(SAVE_SETTINGS);
  return(currentCmd == CMD_LOCATOR);
}

void drawLocator()
{
  char line[48];
  spr.fillSprite(TH.bg);
  spr.fillRoundRect(4, 3, 312, 24, 6, TH.menu_bg);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(TH.menu_hdr);
  spr.drawString("My Locator", 12, 15, uiFont(false));
  spr.setTextDatum(MR_DATUM);
  spr.drawString(qthLocator[0] ? qthLocator : "not set", 308, 15, uiFont(true));

  // Six boxes, the one being changed highlighted
  const int bw = 40, gap = 6, x0 = (320 - 6 * bw - 5 * gap) / 2, y0 = 44, bh = 46;
  spr.setTextDatum(MC_DATUM);
  for(int i = 0 ; i < 6 ; i++)
  {
    int x = x0 + i * (bw + gap);
    bool sel = i == pos;
    spr.fillRoundRect(x, y0, bw, bh, 6, sel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawRoundRect(x, y0, bw, bh, 6, sel ? TH.menu_hl_text : TH.menu_border);
    char c[2] = { edit[i] == ' ' ? '-' : edit[i], 0 };
    spr.setTextColor(sel ? TH.menu_hl_text : (edit[i] == ' ' ? TH.text_muted : TH.text));
    spr.drawString(c, x + bw / 2, y0 + bh / 2 + 1, &lgfx::fonts::FreeSansBold18pt7b);
  }

  // Where that is
  char s[7];
  memcpy(s, edit, 6); s[6] = 0;
  char *sp = strchr(s, ' ');
  if(sp) *sp = 0;
  float lat, lon;
  spr.setTextColor(TH.text_muted);
  if(locToLatLon(s, &lat, &lon))
    snprintf(line, sizeof(line), "%.2f%c  %.2f%c", fabsf(lat), lat < 0 ? 'S' : 'N', fabsf(lon), lon < 0 ? 'W' : 'E');
  else snprintf(line, sizeof(line), " ");
  spr.drawString(line, 160, 112, uiFont(true));
  spr.drawString(pos < 2 ? "Field (letters A-R)" : pos < 4 ? "Square (digits)" : "Subsquare (a-x, or - to end)", 160, 132, uiFont(true));

  spr.setTextDatum(BC_DATUM);
  spr.drawString(pos >= 4 ? "Turn: change  Click: next/save  Press: cancel" : "Turn: change  Click: next  Press: cancel", 160, 169, uiFont(true));
}
