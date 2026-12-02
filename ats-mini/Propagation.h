#ifndef PROPAGATION_H
#define PROPAGATION_H

// Solar and HF propagation data from N0NBH's hamqsl.com feed (RESONIK).
// Pure parser with host tests; fetching and drawing are in Propagation.cpp.

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#define PROP_URL      "https://www.hamqsl.com/solarxml.php"
#define PROP_URL_PLAIN "http://www.hamqsl.com/solarxml.php"   // Fallback when TLS fails
#define KP_URL        "https://services.swpc.noaa.gov/products/noaa-planetary-k-index-forecast.json"
#define KP_SLOTS      24   // Three days of three-hour Kp periods

enum PropCond : uint8_t { PROP_UNKNOWN = 0, PROP_POOR, PROP_FAIR, PROP_GOOD };

// Band groups as published: 80m-40m, 30m-20m, 17m-15m, 12m-10m
static const char *const propBandNames[4] = { "80m-40m", "30m-20m", "17m-15m", "12m-10m" };

typedef struct
{
  bool     valid;
  int16_t  sfi;            // Solar flux index
  int16_t  ssn;            // Sunspot number
  int16_t  aIndex;
  int16_t  kIndex;
  char     xray[8];        // e.g. "B5.6"
  char     updated[24];    // As published, e.g. "07 Nov 2026 0745 GMT"
  char     geomag[16];     // e.g. "Quiet"
  char     noise[12];      // Band noise, e.g. "S1-S2"
  char     muf[10];        // Maximum usable frequency, if published
  int16_t  wind;           // Solar wind speed km/s (0 = unknown)
  PropCond day[4];
  PropCond night[4];
} PropData;

// NOAA SWPC planetary Kp forecast: the next 24 three-hour periods (R6)
typedef struct
{
  bool    valid;
  uint8_t count;              // Periods filled (up to KP_SLOTS)
  uint8_t kp10[KP_SLOTS];     // Kp x 10 (0..90)
  char    firstDay[11];       // "YYYY-MM-DD" of the first period
  uint8_t firstHour;          // UTC hour of the first period (0, 3, ... 21)
  uint8_t dayMax10[3];        // Highest Kp x 10 for each of the next 3 UTC days
  char    dayDate[3][11];     // Those days, "YYYY-MM-DD"
} KpForecast;

// Copy the text of <tag>...</tag> (first occurrence) into out; trims spaces
static inline bool propTag(const char *xml, const char *tag, char *out, size_t size)
{
  char open[24];
  size_t tl = strlen(tag);
  if(tl + 3 > sizeof(open)) return(false);
  open[0] = '<'; memcpy(open + 1, tag, tl); open[tl + 1] = '>'; open[tl + 2] = '\0';
  const char *p = strstr(xml, open);
  if(!p) return(false);
  p += tl + 2;
  const char *e = strchr(p, '<');
  if(!e) return(false);
  while(p < e && isspace((unsigned char)*p)) p++;
  while(e > p && isspace((unsigned char)e[-1])) e--;
  size_t n = (size_t)(e - p);
  if(n >= size) n = size - 1;
  memcpy(out, p, n);
  out[n] = '\0';
  return(true);
}

static inline PropCond propCondFrom(const char *s)
{
  while(isspace((unsigned char)*s)) s++;
  if(!strncmp(s, "Good", 4)) return(PROP_GOOD);
  if(!strncmp(s, "Fair", 4)) return(PROP_FAIR);
  if(!strncmp(s, "Poor", 4)) return(PROP_POOR);
  return(PROP_UNKNOWN);
}

static inline bool propParse(const char *xml, PropData *d)
{
  char buf[32];
  memset(d, 0, sizeof(*d));
  if(!strstr(xml, "<solardata>")) return(false);

  if(propTag(xml, "solarflux", buf, sizeof(buf))) d->sfi = (int16_t)atoi(buf); else return(false);
  if(propTag(xml, "sunspots", buf, sizeof(buf)))  d->ssn = (int16_t)atoi(buf);
  if(propTag(xml, "aindex", buf, sizeof(buf)))    d->aIndex = (int16_t)atoi(buf);
  if(propTag(xml, "kindex", buf, sizeof(buf)))    d->kIndex = (int16_t)atoi(buf);
  propTag(xml, "xray", d->xray, sizeof(d->xray));
  propTag(xml, "updated", d->updated, sizeof(d->updated));
  propTag(xml, "geomagfield", d->geomag, sizeof(d->geomag));
  propTag(xml, "signalnoise", d->noise, sizeof(d->noise));
  if(propTag(xml, "muf", d->muf, sizeof(d->muf)) && !isdigit((unsigned char)d->muf[0])) d->muf[0] = '\0';
  if(propTag(xml, "solarwind", buf, sizeof(buf))) d->wind = (int16_t)atoi(buf);

  // <band name="80m-40m" time="day">Good</band> inside <calculatedconditions>
  const char *cc = strstr(xml, "<calculatedconditions>");
  if(cc)
  {
    for(const char *p = strstr(cc, "<band ") ; p ; p = strstr(p + 1, "<band "))
    {
      const char *end = strchr(p, '>');
      if(!end) break;
      for(int i = 0 ; i < 4 ; i++)
      {
        char key[24];
        size_t kl = strlen(propBandNames[i]);
        memcpy(key, "name=\"", 6); memcpy(key + 6, propBandNames[i], kl); key[6 + kl] = '"'; key[7 + kl] = '\0';
        const char *k = strstr(p, key);
        if(!k || k > end) continue;
        const char *t = strstr(p, "time=\"");
        if(!t || t > end) continue;
        PropCond c = propCondFrom(end + 1);
        if(!strncmp(t + 6, "day", 3)) d->day[i] = c;
        else if(!strncmp(t + 6, "night", 5)) d->night[i] = c;
      }
      if(strstr(p, "</calculatedconditions>") == p) break;
    }
  }
  d->valid = true;
  return(true);
}

// Parse NOAA's Kp forecast. Accepts the current array of objects
//   [{"time_tag":"2026-12-01T00:00:00","kp":1.67,"observed":"predicted",...},...]
// and the older array of arrays with a header row
//   [["time_tag","kp","observed","noaa_scale"],["2026-12-01 00:00:00","1.67","predicted",null],...]
// Uses the "estimated" and "predicted" periods, in order, from the first one on.
static inline bool kpParse(const char *json, KpForecast *k)
{
  memset(k, 0, sizeof(*k));
  const char *p = json;
  int dayIdx = -1;
  while(k->count < KP_SLOTS)
  {
    // Next record: a date "YYYY-MM-DD" in quotes
    const char *q = strchr(p, '"');
    if(!q) break;
    const char *s = q + 1;
    bool isDate = isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[3]) && s[4] == '-' && s[7] == '-' &&
                  (s[10] == 'T' || s[10] == ' ');
    if(!isDate) { p = q + 1; continue; }
    // The record ends at the next '}' or ']'
    const char *end = s;
    while(*end && *end != '}' && *end != ']') end++;
    if(!*end) break;
    // Kp: first number after the date, quoted or not
    const char *n = s + 19;
    while(n < end && !(isdigit((unsigned char)*n))) n++;
    if(n >= end) { p = end; continue; }
    double kp = atof(n);
    bool future = false;
    for(const char *w = n ; w + 9 <= end ; w++)
      if(!strncmp(w, "predicted", 9) || !strncmp(w, "estimated", 9)) { future = true; break; }
    if(future && kp >= 0 && kp <= 9.5)
    {
      uint8_t v = (uint8_t)(kp * 10 + 0.5);
      if(!k->count)
      {
        memcpy(k->firstDay, s, 10); k->firstDay[10] = '\0';
        k->firstHour = (uint8_t)atoi(s + 11);
      }
      k->kp10[k->count++] = v;
      if(dayIdx < 3 && (dayIdx < 0 || strncmp(k->dayDate[dayIdx], s, 10)))
      {
        if(dayIdx < 2) { dayIdx++; memcpy(k->dayDate[dayIdx], s, 10); k->dayDate[dayIdx][10] = '\0'; }
        else dayIdx = 3;   // A fourth day: stop the day summaries
      }
      if(dayIdx < 3 && v > k->dayMax10[dayIdx]) k->dayMax10[dayIdx] = v;
    }
    p = end;
  }
  k->valid = k->count > 0;
  return(k->valid);
}

#endif // PROPAGATION_H
