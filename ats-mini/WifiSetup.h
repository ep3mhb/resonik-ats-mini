#ifndef WIFI_SETUP_H
#define WIFI_SETUP_H

// RESONIK R4: Wi-Fi Setup page on the radio (WifiSetup.cpp)

void wifiSetupOpen();
void wifiSetupTurn(int16_t enc);
void wifiSetupClick(bool shortPress);
bool wifiSetupTick();              // Main loop; true when the page needs a redraw
void drawWifiSetup();
const char *wifiInfoLine();        // "IP 192.168.1.20 or ats-mini.local", access point, or off
// R6: "Wi-Fi connected" box with the address and a QR code for Web Control
void wifiPopupShow();
void wifiPopupShowAp();
void wifiPopupRearm();             // The user chose a Wi-Fi mode: its box may show again            // AP Only: join-the-radio QR code, then Web Control
bool wifiPopupActive();
void wifiPopupCancel();
bool wifiPopupTick();              // True when the box opens, closes or its address arrives
void wifiPopupDraw();              // Over the main screen while active
void drawQrUrl(int x, int y, int size, const char *url);

#endif
