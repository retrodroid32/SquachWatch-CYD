// SquachWatch-CYD — where this build's releases live, in one place.
//
// Upstream wrote "squachwatch.com" into a dozen strings: the update screen,
// the Wi-Fi updater's host, its error messages and the WiGLE toasts. A fork
// (or a bench server) had to find and change every one, and missing one sent
// a board to a site whose releases are signed with somebody else's key.
//
// SQW_SITE_HOST   the host name, used for the Wi-Fi updater and shown on screen
// SQW_SITE_PATH   the path to the flasher site on that host, ending in "/"
// SQW_SITE_SHOWN  what the board prints where it names the site
//
// Any of them can be overridden with -D for a bench build. OTA_WIFI_BASE
// (ota_wifi.h) still wins for the updater alone.
#pragma once

#ifndef SQW_SITE_HOST
#define SQW_SITE_HOST  "retrodroid32.github.io"
#endif
#ifndef SQW_SITE_PATH
#define SQW_SITE_PATH  "/SquachWatch-CYD/"
#endif
#ifndef SQW_SITE_SHOWN
#define SQW_SITE_SHOWN SQW_SITE_HOST SQW_SITE_PATH
#endif

