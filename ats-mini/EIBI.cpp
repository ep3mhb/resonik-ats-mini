#include "Common.h"
#include "Draw.h"
#include "Utils.h"
#include "EIBI.h"
#include "Button.h"

#include <HTTPClient.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <FS.h>

#include <ctype.h>
#include <time.h>
#include <algorithm>
#include <esp_heap_caps.h>
#include <string.h>

// RESONIK: new record layout (days, language, target), so a new file name;
// a schedule loaded by older firmware is ignored until "Load EiBi" runs again.
// R6: the country (ITU) was added: schedules3.bin. A schedules2.bin from R5
// is converted once at start (without countries until the next Load EiBi).
#define EIBI_PATH "/schedules3.bin"
#define R5_EIBI_PATH "/schedules2.bin"
#define OLD_EIBI_PATH "/schedules.bin"
#define TEMP_PATH "/schedules.tmp"
#define EIBI_CSV_BASE "http://eibispace.de/dx/"
#define EIBI_MAX_ENTRIES 20000
#ifndef EIBI_URL
#define EIBI_URL  "http://eibispace.de/dx/eibi.txt"
#endif

extern ButtonTracker pb1;

const BandLabel bandLabels[] =
{
  {  472,   479,  "630m (CW)"     },
  {  500,   518,  "NAVTEX"        },
  {  525,  1705,  "MW Broadcast"  },
  { 1600,  1800,  "Top Band"      },
  { 2300,  2495,  "120m BC"       },
  { 3200,  3400,  "90m BC"        },
  { 3500,  3800,  "80m (Amateur)" },
  { 3700,  3800,  "80m (SSB)"     },
  { 3900,  4000,  "75m BC"        },
  { 4720,  4750,  "60m (Amateur)" },
  { 4750,  4995,  "60m BC"        },
  { 5900,  6200,  "49m BC"        },
  { 7000,  7040,  "40m (CW)"      },
  { 7040,  7100,  "40m (DIGI)"    },
  { 7100,  7200,  "40m (SSB)"     },
  { 7200,  7600,  "41m BC"        },
  { 9400,  9900,  "31m BC"        },
  {10100, 10140,  "30m (CW)"      },
  {10136, 10140,  "30m (FT8)"     },
  {10140, 10150,  "30m (DIGI)"    },
  {11600, 12100,  "25m BC"        },
  {14000, 14070,  "20m (CW)"      },
  {14070, 14100,  "20m (DIGI/FT8)"},
  {14100, 14350,  "20m (SSB)"     },
  {15100, 15800,  "19m BC"        },
  {18068, 18110,  "17m (CW)"      },
  {18100, 18110,  "17m (FT8)"     },
  {18110, 18168,  "17m (SSB)"     },
  {17480, 17900,  "16m BC"        },
  {21000, 21070,  "15m (CW)"      },
  {21070, 21100,  "15m (DIGI/FT8)"},
  {21100, 21450,  "15m (SSB)"     },
  {21450, 21850,  "13m BC"        },
  {24890, 24915,  "12m (CW)"      },
  {24915, 24925,  "12m (FT8)"     },
  {24925, 24990,  "12m (SSB)"     },
  {26960, 27410,  "11m (CB)"      },
  {25670, 26100,  "11m BC"        },
  {28000, 28120,  "10m (CW)"      },
  {28120, 28190,  "10m (DIGI/FT8)"},
  {28200, 29700,  "10m (SSB/FM)"  },
  {26100, 26500,  "11m BC"        },
  {29600, 30000,  "9m BC"         }
};

// R6: convert an R5 schedule file to the new record layout (once)
void eibiMigrate()
{
  if(LittleFS.exists(EIBI_PATH) || !LittleFS.exists(R5_EIBI_PATH)) return;
  fs::File in = LittleFS.open(R5_EIBI_PATH, "rb");
  fs::File out = in ? LittleFS.open(TEMP_PATH, "wb") : fs::File();
  bool ok = in && out;
  StationScheduleR5 o;
  while(ok && in.read((uint8_t *)&o, sizeof(o)) == sizeof(o))
  {
    StationSchedule n;
    memset(&n, 0, sizeof(n));
    n.freq = o.freq; n.start_h = o.start_h; n.start_m = o.start_m; n.end_h = o.end_h; n.end_m = o.end_m;
    n.days = o.days;
    memcpy(n.lang, o.lang, sizeof(n.lang)); memcpy(n.target, o.target, sizeof(n.target)); memcpy(n.name, o.name, sizeof(n.name));
    ok = out.write((uint8_t *)&n, sizeof(n)) == sizeof(n);
  }
  if(in) in.close();
  if(out) out.close();
  if(ok && LittleFS.rename(TEMP_PATH, EIBI_PATH)) LittleFS.remove(R5_EIBI_PATH);
  else LittleFS.remove(TEMP_PATH);
}

// FIXME: this might be slow
bool eibiAvailable()
{
  return(LittleFS.exists(EIBI_PATH));
}

// Today's weekday bit (bit 0 = Monday), from the UTC clock
static uint8_t todayBit()
{
  return(eibiDayBit((uint32_t)time(NULL)));
}

static bool entryIsNow(const StationSchedule *entry, int now)
{
  // Days of the week (RESONIK): a broadcast that runs past midnight
  // belongs to the day it started
  uint8_t day = todayBit();

  // Check if entry applies to all hours
  if(entry->start_h < 0 || entry->end_h < 0) return((entry->days & day) != 0);

  // These are starting/ending times in minutes
  int start = entry->start_h * 60 + entry->start_m;
  int end   = entry->end_h * 60 + entry->end_m;

  // Check for inclusive schedule
  if(start <= end && now >= start && now <= end) return((entry->days & day) != 0);

  // Check for exclusive schedule (crosses midnight)
  if(start > end && now >= start) return((entry->days & day) != 0);
  if(start > end && now <= end)
  {
    uint8_t yesterday = day == 0x01 ? 0x40 : day >> 1;
    return((entry->days & yesterday) != 0);
  }

  // Nope
  return(false);
}

// R6: the stations on air now between two frequencies (kHz, inclusive), in
// frequency order, at most max of them. Needs the clock. Returns the count.
// With pos, a long list comes in parts: *pos 0 starts at fromKhz, and on
// return holds the record to go on from (0 when the end was reached).
int eibiOnAir(uint16_t fromKhz, uint16_t toKhz, StationSchedule *out, int max, uint32_t *pos)
{
  if(!clockAvailable() || !out || max <= 0) return(0);
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(0);
  StationSchedule e;
  ssize_t total = file.size() / sizeof(e);
  // First record at or above fromKhz
  ssize_t left = 0, right = total;
  if(pos && *pos) left = right = *pos;
  while(left < right)
  {
    ssize_t mid = (left + right) / 2;
    if(!file.seek(mid * sizeof(e), fs::SeekSet) || file.read((uint8_t *)&e, sizeof(e)) != sizeof(e)) { file.close(); return(0); }
    if(e.freq < fromKhz) left = mid + 1; else right = mid;
  }
  time_t t = time(NULL);
  struct tm tm;
  gmtime_r(&t, &tm);
  int now = tm.tm_hour * 60 + tm.tm_min;
  int n = 0;
  ssize_t at = left;
  bool more = false;
  if(file.seek(left * sizeof(e), fs::SeekSet))
  {
    while(file.read((uint8_t *)&e, sizeof(e)) == sizeof(e))
    {
      if(e.freq > toKhz) break;
      if(n >= max) { more = true; break; }
      at++;
      if(!entryIsNow(&e, now)) continue;
      // The same station on the same frequency twice (two schedule lines): once
      if(n && out[n - 1].freq == e.freq && !strcmp(out[n - 1].name, e.name)) continue;
      out[n++] = e;
    }
  }
  file.close();
  if(pos) *pos = more ? (uint32_t)at : 0;
  return(n);
}

// R8 (EiBi page): is this entry on air at this UTC minute of the day (today)?
bool eibiIsNow(const StationSchedule *entry, int nowUtcMin)
{
  return(entry && entryIsNow(entry, nowUtcMin));
}

// R8: schedule lines from fromKhz to toKhz (the Full schedule), in frequency
// order, from the start-th line of that range on; *total is set to the
// number of lines in the range
static ssize_t eibiFirstAtLeast(fs::File &file, ssize_t all, uint32_t khz)
{
  StationSchedule e;
  ssize_t left = 0, right = all;
  while(left < right)
  {
    ssize_t mid = (left + right) / 2;
    if(!file.seek(mid * sizeof(e), fs::SeekSet) || file.read((uint8_t *)&e, sizeof(e)) != sizeof(e)) return(-1);
    if(e.freq < khz) left = mid + 1; else right = mid;
  }
  return(left);
}

int eibiRange(uint16_t fromKhz, uint16_t toKhz, StationSchedule *out, int max, int *total, int start)
{
  if(total) *total = 0;
  if(!out || max <= 0) return(0);
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(0);
  ssize_t all = file.size() / sizeof(StationSchedule);
  ssize_t lo = eibiFirstAtLeast(file, all, fromKhz), hi = eibiFirstAtLeast(file, all, (uint32_t)toKhz + 1);
  if(lo < 0 || hi < 0) { file.close(); return(0); }
  if(total) *total = (int)(hi - lo);
  int n = 0;
  ssize_t at = lo + (start > 0 ? start : 0);
  if(at < hi && file.seek(at * sizeof(StationSchedule), fs::SeekSet))
  {
    int want = (int)min((ssize_t)max, hi - at);
    size_t bytes = file.read((uint8_t *)out, want * sizeof(StationSchedule));
    n = bytes / sizeof(StationSchedule);
  }
  file.close();
  return(n);
}

// R8: the schedule file's size, so Web Control knows when it changed
uint32_t eibiFileSize()
{
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(0);
  uint32_t n = file.size();
  file.close();
  return(n);
}

// R8: minutes from now (UTC) to the next start or end of a broadcast from
// fromKhz to toKhz, 1..1440; 0 when there is no schedule or no clock
int eibiNextChange(uint16_t fromKhz, uint16_t toKhz)
{
  if(!clockAvailable()) return(0);
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(0);
  time_t t = time(NULL);
  struct tm tm;
  gmtime_r(&t, &tm);
  int now = tm.tm_hour * 60 + tm.tm_min, best = 0;
  StationSchedule e;
  while(file.read((uint8_t *)&e, sizeof(e)) == sizeof(e))
  {
    if(e.freq < fromKhz) continue;
    if(e.freq > toKhz) break;
    if(e.start_h < 0 || e.end_h < 0) continue;
    // The minute after the end: the station is listed up to its end minute
    int marks[2] = { e.start_h * 60 + e.start_m, (e.end_h * 60 + e.end_m + 1) % 1440 };
    for(int m : marks)
    {
      int d = (m - now + 1440) % 1440;
      if(!d) d = 1440;
      if(!best || d < best) best = d;
    }
  }
  file.close();
  return(best);
}

const StationSchedule *eibiNext(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset)
{
  // Will return this static entry
  static StationSchedule entry;

  // Must have valid offset
  if(!offset) return(NULL);

  // If no valid offset yet, find some
  if(*offset==(size_t)-1) eibiLookup(freq, hour, minute, offset);

  // Open file with EIBI data
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(NULL);

  StationSchedule *result = NULL;
  int now = hour * 60 + minute;

  // Go to the starting offset
  if(!file.seek(*offset, fs::SeekSet))
  {
    file.close();
    return(NULL);
  }

  while(file.read((uint8_t*)&entry, sizeof(entry)) == sizeof(entry))
  {
    if((entry.freq>freq) && entryIsNow(&entry, now))
    {
      *offset = file.position() - sizeof(entry);
      result = &entry;
      break;
    }
  }

  file.close();
  return(result);
}

const StationSchedule *eibiPrev(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset)
{
  // Will return this static entry
  static StationSchedule entry;

  // Must have valid offset
  if(!offset) return(NULL);

  // If no valid offset yet, find some
  if(*offset==(size_t)-1) eibiLookup(freq, hour, minute, offset);

  // Open file with EIBI data
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(NULL);

  StationSchedule *result = NULL;
  int now = hour * 60 + minute;

  for(size_t pos = *offset; file.seek(pos, fs::SeekSet) ; pos -= sizeof(entry))
  {
    if(file.read((uint8_t*)&entry, sizeof(entry)) != sizeof(entry)) break;

    if((entry.freq<freq) && entryIsNow(&entry, now))
    {
      *offset = pos;
      result = &entry;
      break;
    }
  }

  file.close();
  return(result);
}

const StationSchedule *eibiAtSameFreq(uint8_t hour, uint8_t minute, size_t *offset, bool same)
{
  // Will return this static entry
  static StationSchedule entry;

  // Must have valid offset
  if(!offset) return(NULL);

  // Open file with EIBI data
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(NULL);

  // Read current entry to get frequency
  StationSchedule e0;
  if(!file.seek(*offset, fs::SeekSet) || file.read((uint8_t*)&e0, sizeof(e0)) != sizeof(e0))
  {
    file.close();
    return(NULL);
  }

  StationSchedule *result = NULL;
  int now = hour * 60 + minute;

  if(same && entryIsNow(&e0, now))
  {
    entry = e0;
    result = &entry;
    file.close();
    return(result);
  }

  while(file.read((uint8_t*)&entry, sizeof(entry)) == sizeof(entry))
  {
    if(entry.freq != e0.freq)
      break;
    else if(entryIsNow(&entry, now))
    {
      *offset = file.position() - sizeof(entry);
      result = &entry;
      break;
    }
  }

  file.close();
  return(result);
}

const StationSchedule *eibiLookup(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset)
{
  // Will return this static entry
  static StationSchedule entry;

  // Open file with EIBI data
  fs::File file = LittleFS.open(EIBI_PATH, "rb");
  if(!file) return(NULL);

  // Set up binary search
  ssize_t total = file.size() / sizeof(entry);
  ssize_t left  = 0;
  ssize_t right = total;
  ssize_t match = -1;
  ssize_t mid;

  // Search for the frequency
  while(left <= right)
  {
    // Go to the middle entry
    mid = (left + right) / 2;

    // Save current offset, correcting for file size
    if(offset) *offset = (mid<0? 0 : mid>=total? total-1 : mid) * sizeof(entry);

    // Go to the middle entry
    if(!file.seek(mid * sizeof(entry), fs::SeekSet))
    {
      file.close();
      return(NULL);
    }

    // Read middle entry
    if(file.read((uint8_t*)&entry, sizeof(entry)) != sizeof(entry))
    {
      file.close();
      return(NULL);
    }

    // Compare frequency
    if(entry.freq < freq)
      left = mid + 1;
    else if(entry.freq > freq)
      right = mid - 1;
    else
    {
      match = mid;
      right = mid - 1;
    }
  }

  // Drop out if not found
  if(match < 0)
  {
    file.close();
    return(NULL);
  }

  // If found entry is not the same as the last read entry...
  if(match != mid)
  {
    // Read the right entry
    if(file.seek(match * sizeof(entry), fs::SeekSet))
      if(file.read((uint8_t*)&entry, sizeof(entry)) == sizeof(entry))
        mid = match;

    // Drop out if failed to read
    if(match != mid)
    {
      file.close();
      return(NULL);
    }
  }

  // This is our current time in minutes
  int now = hour * 60 + minute;

  // Keep reading entries from file
  do
  {
    // Report offset within the file
    if(offset) *offset = file.position() - sizeof(entry);

    // Match frequency
    if(entry.freq != freq) break;

    // Match time
    if(entryIsNow(&entry, now))
    {
      file.close();
      return(&entry);
    }
  }
  while(file.read((uint8_t*)&entry, sizeof(entry)) == sizeof(entry));

  // Not found
  file.close();
  return(NULL);
}

char replace_accented_char(char c)
{
  switch((unsigned char)c)
  {
    // Lowercase vowels with accents
    case 0xE1: case 0xE0: case 0xE2: case 0xE3: case 0xE4: return 'a'; // á, à, â, ã, ä
    case 0xE9: case 0xE8: case 0xEA: case 0xEB: return 'e';             // é, è, ê, ë
    case 0xED: case 0xEC: case 0xEE: case 0xEF: return 'i';            // í, ì, î, ï
    case 0xF3: case 0xF2: case 0xF4: case 0xF5: case 0xF6: return 'o';  // ó, ò, ô, õ, ö
    case 0xFA: case 0xF9: case 0xFB: case 0xFC: return 'u';             // ú, ù, û, ü
    // Uppercase vowels with accents
    case 0xC1: case 0xC0: case 0xC2: case 0xC3: case 0xC4: return 'A';  // Á, À, Â, Ã, Ä
    case 0xC9: case 0xC8: case 0xCA: case 0xCB: return 'E';             // É, È, Ê, Ë
    case 0xCD: case 0xCC: case 0xCE: case 0xCF: return 'I';             // Í, Ì, Î, Ï
    case 0xD3: case 0xD2: case 0xD4: case 0xD5: case 0xD6: return 'O';  // Ó, Ò, Ô, Õ, Ö
    case 0xDA: case 0xD9: case 0xDB: case 0xDC: return 'U';             // Ú, Ù, Û, Ü
    // Other special chars
    case 0xF1: return 'n';  // ñ
    case 0xD1: return 'N';  // Ñ
    case 0xE7: return 'c';  // ç
    case 0xC7: return 'C';  // Ç
    default: return c;      // No change
  }
}

static bool eibiParseLine(const char *line, StationSchedule &entry)
{
  char nameStr[sizeof(entry.name) + 1];
  char freqStr[15] = {0};
  char timeStr[10] = {0};
  char tmpCol[12]  = {0};
  char *p, *t;

  // Scan line for data
  if(sscanf(line, "%14c%9c%11c%24c", freqStr, timeStr, tmpCol, nameStr)<3)
    return(false);

  // Terminate found data
  freqStr[14] = '\0';
  timeStr[9] = '\0';
  nameStr[24] = '\0';

  // Parse frequency
  entry.freq = (uint16_t)atof(freqStr);
  if(!entry.freq) return(false);

  // Parse time
  int sh, sm, eh, em;
  if(sscanf(timeStr, "%2d%2d-%2d%2d", &sh, &sm, &eh, &em) != 4) return(false);
  entry.start_h = sh;
  entry.start_m = sm;
  entry.end_h   = eh;
  entry.end_m   = em;

  // Remove jammers
  if(strstr(nameStr, "Jammer")) return(false);

  // Remove leading and trailing white space from name
  for(p = nameStr ; *p==' ' || *p=='\t' ; ++p);
  for(t = p + strlen(p) - 1 ; t>=p && (*t==' ' || *t=='\t') ; *t--='\0');

  // Replace accented characters
  for (t = p; *t != '\0'; t++) {
    *t = replace_accented_char(*t);
  }

  // Copy name
  strncpy(entry.name, p, sizeof(entry.name) - 1);
  entry.name[sizeof(entry.name)-1] = '\0';

  // The plain text schedule has no reliable days, language or target columns
  entry.days = EIBI_ALL_DAYS;
  entry.lang[0] = entry.target[0] = entry.itu[0] = '\0';

  // Done
  return(true);
}

//
// Download one schedule into entries[] (in PSRAM). csv selects the parser.
// Returns: 1 on success, 0 if the file is not there, -1 if cancelled.
//
static int eibiDownload(const char *url, bool csv, StationSchedule *entries, size_t *count)
{
  static const char *eibiMessage = "Loading EiBi Schedule";
  HTTPClient http;

  statusShow(eibiMessage, "Connecting...", 0);
  drawScreen();

  http.setUserAgent(getUserAgent());
  http.setTimeout(8000);
  http.begin(url);
  if(http.GET() != HTTP_CODE_OK)
  {
    http.end();
    return(0);
  }

  WiFiClient *stream = http.getStreamPtr();
  int totalLen = http.getSize();
  int byteCnt, charCnt;
  char charBuf[256];
  size_t n = 0;
  // r10, from upstream 2.49 "Faster downloads": read the stream in blocks,
  // not one byte at a time
  static uint8_t rxBuf[512];
  int rxLen = 0, rxPos = 0;

  for(byteCnt = charCnt = 0 ; (http.connected() || rxPos < rxLen) && (totalLen<0 || byteCnt<totalLen) ; )
  {
    if(consumeAbortPending())
    {
      http.end();
      statusShow(eibiMessage, "CANCELED!");
      return(-1);
    }

    if(rxPos >= rxLen)
    {
      size_t room = sizeof(rxBuf);
      if(totalLen >= 0 && room > size_t(totalLen - byteCnt)) room = totalLen - byteCnt;
      rxLen = stream->read(rxBuf, room);
      rxPos = 0;
      if(rxLen <= 0) { rxLen = 0; delay(1); continue; }
    }

    char c = (char)rxBuf[rxPos++];
    byteCnt++;

    if(c != '\n' && charCnt < (int)sizeof(charBuf) - 1) { charBuf[charCnt++] = c; continue; }

    charBuf[charCnt] = '\0';
    charCnt = 0;
    if(c != '\n') charBuf[charCnt++] = c;

    // Skip leading white space; schedule lines start with the frequency
    char *p = charBuf;
    while(*p && *p <= ' ') ++p;
    if(!isdigit((unsigned char)*p) || n >= EIBI_MAX_ENTRIES) continue;

    StationSchedule entry;
    bool ok;
    if(csv) ok = eibiParseCsvLine(p, entry);
    else
    {
      // Plain text: trim the end and replace CRs, then use the fixed-column parser
      for(char *t = p ; *t ; ++t) if(*t == '\r') *t = ' ';
      for(char *t = p + strlen(p) - 1 ; t >= p && *t <= ' ' ; *t-- = '\0');
      ok = eibiParseLine(p, entry);
    }
    if(!ok) continue;

    entries[n++] = entry;
    if(!(n & 63))
    {
      char statusMessage[64];
      sprintf(statusMessage, "... %d bytes, %u entries ...", byteCnt, (unsigned)n);
      statusShow(eibiMessage, statusMessage, 0);
      drawScreen();
    }
  }

  http.end();
  *count = n;
  return(n ? 1 : 0);
}

bool eibiLoadSchedule()
{
  static const char *eibiMessage = "Loading EiBi Schedule";

  // Need to be connected to the network
  consumeAbortPending();
  if(getWiFiStatus() < 2)
    return(false);

  // Collect everything in PSRAM, then sort by frequency for the binary search
  StationSchedule *entries = (StationSchedule *)heap_caps_malloc(EIBI_MAX_ENTRIES * sizeof(StationSchedule), MALLOC_CAP_SPIRAM);
  if(!entries)
  {
    statusShow(eibiMessage, "Not enough memory!");
    return(false);
  }

  // The season's CSV (with days, language and target), else the previous
  // season's, else the plain text schedule as before
  char cur[16], prev[16];
  struct tm t;
  time_t now = time(NULL);
  gmtime_r(&now, &t);
  eibiSeasonFiles(t.tm_year + 1900, t.tm_mon + 1, cur, prev);

  size_t count = 0;
  int result = 0;
  const char *urls[3] = { cur, prev, nullptr };
  for(int i = 0 ; i < 3 && result == 0 ; i++)
  {
    String url = urls[i] ? String(EIBI_CSV_BASE) + urls[i] : String(EIBI_URL);
    result = eibiDownload(url.c_str(), urls[i] != nullptr, entries, &count);
  }

  if(result <= 0)
  {
    heap_caps_free(entries);
    if(!result) statusShow(eibiMessage, "Failed connecting to EiBi!");
    return(false);
  }

  std::stable_sort(entries, entries + count, [](const StationSchedule &a, const StationSchedule &b) {
    return(a.freq < b.freq);
  });

  fs::File file = LittleFS.open(TEMP_PATH, "wb");
  if(!file)
  {
    heap_caps_free(entries);
    statusShow(eibiMessage, "Failed opening local storage!");
    return(false);
  }
  size_t bytes = count * sizeof(StationSchedule);
  bool written = file.write((uint8_t *)entries, bytes) == bytes;
  file.close();
  heap_caps_free(entries);

  if(!written)
  {
    LittleFS.remove(TEMP_PATH);
    statusShow(eibiMessage, "Storage full!");
    return(false);
  }

  // Move new schedule to its permanent place
  LittleFS.remove(EIBI_PATH);
  LittleFS.remove(OLD_EIBI_PATH);
  LittleFS.remove(R5_EIBI_PATH);
  LittleFS.rename(TEMP_PATH, EIBI_PATH);

  // Success
  identifyFrequency(currentFrequency);
  char done[40];
  snprintf(done, sizeof(done), "DONE! %u entries", (unsigned)count);
  statusShow(eibiMessage, done);
  return(true);
}
