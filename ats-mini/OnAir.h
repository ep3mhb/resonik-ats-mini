#ifndef ON_AIR_H
#define ON_AIR_H

// RESONIK R6: On Air page (OnAir.cpp): EiBi stations broadcasting now
void onAirOpen();
void onAirTurn(int enc);
void onAirClick(bool shortPress);
bool onAirTick();
void drawOnAir();

#endif
