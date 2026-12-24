// IMX219 (CSI-2, 8MP) live background for HUD AR on CardputerZero.
// The board's /dev/video0 (unicam-image) is NOT a V4L2 capture device with UYVY output;
// capture goes through libcamera via rpicam-vid (YUV420 I420 on stdout), started lazily
// only while the HUD sub-page is visible.
#pragma once
#include <stdint.h>
void camInit(const char* dev);
bool camAvailable();          // rpicam-vid present
bool camToggle();             // enable/disable camera AR background
bool camEnabled();
bool camHasFrame();
void camPoll(bool active);    // call every main-loop tick: active=true only on HUD page
void camDrawDimmed(int dim);  // blit current frame over the screen buffer
const char* camDevName();
float camFps();               // measured decoded frame rate (for the HUD status line)
void camSaveFrame(const char* path);  // dump the last converted frame as PPM (debug)
