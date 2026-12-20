/*
 * FireMirror Personal - AirPlay constants used by the RTSP handlers.
 * Values from UxPlay lib/dnssdint.h and lib/global.h (GPLv3).
 * The TXT records themselves are built in Kotlin (AirPlayConfig.kt) and
 * must use the same values.
 */
#ifndef DNSSDINT_H
#define DNSSDINT_H

#include "global.h"

#define AIRPLAY_VV "2"
#define AIRPLAY_PI "2e388006-13ba-4041-9a67-25dd4a43d536"

#define AIRPLAY_DISPLAY_UUID   "e0ff8a27-6738-3d56-8a16-cc53aacee925"
#define AIRPLAY_DISPLAY_WIDTH  1920
#define AIRPLAY_DISPLAY_HEIGHT 1080
#define AIRPLAY_DISPLAY_FPS    30

#endif
