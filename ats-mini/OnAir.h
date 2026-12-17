#ifndef ON_AIR_H
#define ON_AIR_H

// RESONIK R8: the EiBi page (OnAir.cpp): On Air, Full schedule, search and settings
void onAirOpen();
void onAirTurn(int enc);
void onAirTurnFast(int enc);
void onAirClick(bool shortPress);
bool onAirTick();
void drawOnAir();

// Settings, saved with the others (Storage.cpp) and shared with Web Control
#define EIBI_REFRESH_COUNT 4
extern uint8_t eibiRefreshIdx;   // 0 When opened, 1 Quarter hour, 2 At schedule changes, 3 Every minute
extern uint8_t eibiTimesIdx;     // 0 Local (the radio's time zone), 1 UTC
extern uint8_t eibiRangeIdx;     // 0 All LW-SW, 1 Current band
extern const char *const eibiRefreshDesc[EIBI_REFRESH_COUNT];
extern const char *const eibiTimesDesc[2];
extern const char *const eibiRangeDesc[2];

// The range the Range setting gives now, also for Web Control
void eibiRangeNow(uint16_t *from, uint16_t *to, char *name, size_t n);

#endif
