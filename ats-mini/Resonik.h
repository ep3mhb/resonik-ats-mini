#ifndef RESONIK_H
#define RESONIK_H

// RESONIK Phase 2: beacon tracker, memory scanner, signal logger,
// propagation data and Kenwood CAT. See Resonik.cpp.

#include "Common.h"
#include "Propagation.h"

// Tune any frequency and mode, switching band when needed
bool tuneToFrequency(uint32_t hz, uint8_t mode);
bool resonikTuneHz(uint32_t hz);   // R5: tune anywhere, changing band if needed

// NCDXF/IARU beacons
const char *beaconLabel(uint32_t freq);      // Station line text on a beacon frequency, or nullptr
extern int8_t beaconFollowIdx;               // Beacon being followed across bands, -1 = off
extern uint8_t beaconNames;                  // R4: 1 = name the scheduled beacon on beacon frequencies
#define BEACON_MENU_COUNT 20
extern const char *const beaconMenuLabels[BEACON_MENU_COUNT];  // Off, Names only, then the 18 beacons
void beaconFollow(int8_t idx, uint16_t holdMs = 0);  // R5: holdMs before the first band change
int beaconMenuIdx();                         // R4: menu position (0 Off, 1 Names only, 2.. following)
void beaconMenuSet(int idx, bool now = false);        // R5: now = from the page, no hold
bool beaconTick();
void beaconEndHere();                        // R5: end a follow without going back

// Memory scanner
bool memScanActive();
void memScanStart();
void memScanStop(const char *why = nullptr);
bool memScanTick();

// Band scanner (R3)
bool bandScanActive();
void bandScanStart();
void bandScanStop(const char *why = nullptr);
void bandScanTurn(int16_t enc);
bool bandScanTick();

// Signal logger (CSV in the flash file system)
#define LOG_PATH   "/log.csv"
#define LOG_CLEAR  4
#define LOG_MAX_BYTES (1024UL * 1024UL)   // the logger stops there
extern uint8_t loggerIdx;
extern const char *const loggerDesc[5];
bool loggerTick();
void loggerClear();
size_t loggerSize();

// Propagation (hamqsl.com and NOAA Kp forecast; PropPage.cpp, R6)
enum PropError : uint8_t { PROP_OK = 0, PROP_E_WIFI, PROP_E_DNS, PROP_E_CLOCK, PROP_E_TLS, PROP_E_TIMEOUT, PROP_E_HTTP, PROP_E_DATA };
bool propagationFetch();          // Network task only
void propagationRequest(bool force);
bool propagationBusy();
bool propagationTick();
void propagationOpen();
void propagationClick();
const PropData *propagationData();
void drawPropagation();
void propagationJson(String &j);   // R6: for Web Control
void netRequestPropagation();     // Network.cpp

#endif // RESONIK_H
