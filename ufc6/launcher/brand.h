// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The launcher's name, in one place. The window, its dialogs, the exe's details in Windows, the in-game overlay
   (F2, through KYTY_OVERLAY_NAME) and the release's README.txt (make_release.py) all take it from here.
   Plain ASCII only: the engine reads the overlay name in the PC's own code page, and rc.exe reads this file too.

   Not here on purpose, because launchers that are already installed look for exactly these when they update:
   UFC6-Launcher.exe, UFC6-Kyty-<version>[-AMD].zip, and the settings key in the registry. */
#ifndef BRAND_H
#define BRAND_H

#define BRAND_NAME    L"Womack Launcher"       /* windows, dialogs, exe details */
#define BRAND_SHORT   L"WOMACK"                /* sidebar, first line */
#define BRAND_TAG     L"Launcher for UFC 6"    /* sidebar, second line */
#define BRAND_OVERLAY L"Womack UFC 6"          /* in-game overlay, first line */

/* The version of the public build: the sidebar, reports, the exe's details, and version.txt and the zip names of test
   builds. A tester version is "v<next release>-test<n>"; it counts as older than that release (LaunchVerNewer). */
#define BRAND_VERSION       L"v1.3.7-test1"
#define BRAND_VERSION_NUMS  1,3,7,0

/* The mark: a tile cut by a slash, red corner left and blue corner right, with a white W (makeicon.py, ui.cpp Mark) */
#define BRAND_RED  0xE8434B
#define BRAND_BLUE 0x2F6FED

#endif
