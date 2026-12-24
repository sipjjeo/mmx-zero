// MMX-Zero UI (320x170, native fbdev)
#pragma once
#include "app.h"

void uiInit();
void uiDraw(double nowF);
void uiOnKey(int code);
void uiOnEsc();
bool uiWantsExit();
void uiMaintain();   // per-frame housekeeping (HUD camera auto-start)
bool uiIsHud();
bool uiOnShake();      // hardware shake event -> change theme (only on home screen)
void uiToast(const std::string& msg, int ms = 1800);
void uiGotoScreen(int screen);
void uiSetState(int screen, int imuSub, int sel);
void uiGetState(int* screen, int* imuSub);   // current screen / IMU sub-page (for web portal)
// screen ids (must match enum Screen in ui.cpp)
#define UI_SCR_HOME 0
#define UI_SCR_ACCOUNTS 1
#define UI_SCR_ACCOUNT 2
#define UI_SCR_STOCKS 3
#define UI_SCR_STOCK 4
#define UI_SCR_IMU 5
#define UI_SCR_ECO 6
#define UI_SCR_SYS 7
#define UI_SCR_PORTAL 8
#define UI_SCR_THEME 9
// IMU sub-pages (must match enum ImuSub in ui.cpp)
#define UI_SUB_LIVE 0
#define UI_SUB_COMPASS 1
#define UI_SUB_HUD 2
#define UI_SUB_ATT 3
#define UI_SUB_CAL 4
#define UI_SUB_GEST 5
void uiSetSimMagAnomaly(bool on);