#ifndef EIBI_H
#define EIBI_H

struct BandLabel
{
  uint16_t freq_start;  // Starting frequency
  uint16_t freq_end;    // Ending frequency
  const char *name;     // Band name
};

// StationSchedule and the CSV parser live in EibiParse.h (host-testable)
#include "EibiParse.h"

bool eibiAvailable();
void eibiMigrate();
int eibiOnAir(uint16_t fromKhz, uint16_t toKhz, StationSchedule *out, int max, uint32_t *pos = nullptr);   // R6            // R6: once at start, after the file system is mounted
bool eibiLoadSchedule();
bool eibiIsNow(const StationSchedule *entry, int nowUtcMin);                                       // R8
int eibiRange(uint16_t fromKhz, uint16_t toKhz, StationSchedule *out, int max, int *total = nullptr, int start = 0); // R8
uint32_t eibiFileSize();                                                                          // R8
int eibiNextChange(uint16_t fromKhz, uint16_t toKhz);                                             // R8
const StationSchedule *eibiLookup(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset=NULL);
const StationSchedule *eibiPrev(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset);
const StationSchedule *eibiNext(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset);
const StationSchedule *eibiAtSameFreq(uint8_t hour, uint8_t minute, size_t *offset, bool same);

#endif // EIBI_H
