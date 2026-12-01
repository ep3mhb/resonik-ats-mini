#ifndef LOCATOR_H
#define LOCATOR_H

// RESONIK R6: the station's Maidenhead locator (QTH), for maps, distances
// and bearings on the radio and in Web Control. Pure helpers here (host
// tested); the editor page is in Locator.cpp.

#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

extern char qthLocator[7];   // "" (not set), "LL58" or "LL58qd"

// Valid 4- or 6-character locator (any letter case)
static inline bool locValid(const char *s)
{
  size_t n = strlen(s);
  if(n != 4 && n != 6) return(false);
  for(int i = 0 ; i < 2 ; i++) { char c = toupper((unsigned char)s[i]); if(c < 'A' || c > 'R') return(false); }
  for(int i = 2 ; i < 4 ; i++) if(!isdigit((unsigned char)s[i])) return(false);
  for(int i = 4 ; i < (int)n ; i++) { char c = tolower((unsigned char)s[i]); if(c < 'a' || c > 'x') return(false); }
  return(true);
}

// Written the usual way: "LL58qd"
static inline void locNormalize(char *s)
{
  for(int i = 0 ; s[i] ; i++) s[i] = i < 2 ? toupper((unsigned char)s[i]) : i >= 4 ? tolower((unsigned char)s[i]) : s[i];
}

// Centre of the square, degrees
static inline bool locToLatLon(const char *s, float *lat, float *lon)
{
  if(!locValid(s)) return(false);
  float lo = (toupper((unsigned char)s[0]) - 'A') * 20.0f - 180.0f + (s[2] - '0') * 2.0f;
  float la = (toupper((unsigned char)s[1]) - 'A') * 10.0f - 90.0f + (s[3] - '0') * 1.0f;
  if(strlen(s) == 6)
  {
    lo += (tolower((unsigned char)s[4]) - 'a') * (5.0f / 60.0f) + 2.5f / 60.0f;
    la += (tolower((unsigned char)s[5]) - 'a') * (2.5f / 60.0f) + 1.25f / 60.0f;
  }
  else { lo += 1.0f; la += 0.5f; }
  *lat = la; *lon = lo;
  return(true);
}

// Great-circle distance (km) and initial bearing (degrees from north)
static inline void locDistBearing(float lat1, float lon1, float lat2, float lon2, float *km, float *deg)
{
  const float r = 0.017453293f;
  float p1 = lat1 * r, p2 = lat2 * r, dl = (lon2 - lon1) * r;
  float a = sinf((p2 - p1) / 2) * sinf((p2 - p1) / 2) + cosf(p1) * cosf(p2) * sinf(dl / 2) * sinf(dl / 2);
  *km = 6371.0f * 2 * atan2f(sqrtf(a), sqrtf(1 - a));
  float b = atan2f(sinf(dl) * cosf(p2), cosf(p1) * sinf(p2) - sinf(p1) * cosf(p2) * cosf(dl)) / r;
  *deg = b < 0 ? b + 360 : b;
}

void locatorOpen(bool thenWifi = false);
void locatorTurn(int enc);
void locatorClick(bool shortPress);
void drawLocator();
void locatorSetFromWeb(const char *s);   // Any task; applied in locatorTick()
bool locatorTick();

#endif // LOCATOR_H
