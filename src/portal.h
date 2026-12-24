// Built-in Web portal (PIN protected, LAN) — add/remove accounts & watchlist
#pragma once
#include <string>
#include "app.h"

void portalInit(int port);           // starts background HTTP thread
int portalPort();
const std::string& portalPin();
std::string portalUrl();             // http://<ip>:<port>
bool portalRunning();
void portalPoll();                   // main thread: apply queued actions from web
std::string getLanIp();
extern volatile bool g_fetchReq;     // request immediate fetch
extern volatile bool g_fetchFailing; // last fetch round had failures (retry sooner)
extern volatile long long g_lastFetchDoneMs; // monotonic ms when last fetch round finished

// ---- CardputerZero WiFi (the OS owns the STA connection; the app just observes it) ----
void wifiRefresh(double nowF);       // poll operstate / SSID every ~3s (called from main loop)
bool wifiUp();
const std::string& wifiSsid();