// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The launcher's name, in one place. The window, its dialogs, the exe's details in Windows, the in-game overlay
   (F2, through KYTY_OVERLAY_NAME) and the release's README.txt (make_release.py) all take it from here.
   Plain ASCII only: the engine reads the overlay name in the PC's own code page, and rc.exe reads this file too.

   Not here on purpose, because launchers that are already installed look for exactly these when they update:
   UFC6-Launcher.exe, UFC6-Kyty-<version>[-AMD].zip, and the settings key in the registry. */
#ifndef BRAND_H
#define BRAND_H

#define BRAND_NAME    L"Haymaker by Womack"    /* windows, dialogs, exe details */
#define BRAND_SHORT   L"HAYMAKER"              /* sidebar, first line */
#define BRAND_TAG     L"by Womack"             /* sidebar, second line: part of the name, the same in every language */
#define BRAND_OVERLAY L"Haymaker by Womack"    /* in-game overlay, first line */

/* The version of the public build: the sidebar, reports, the exe's details, and version.txt and the zip names of test
   builds. A tester version is "v<next release>-test<n>"; it counts as older than that release (LaunchVerNewer). */
#define BRAND_VERSION       L"v1.3.7-test10"
#define BRAND_VERSION_NUMS  1,3,7,0

/* The Google form that gets the reports which test versions send by themselves, when the player says yes (autoreport.inc). All
   seven empty = there is no such thing: no question, no row in Settings, nothing sent, and PLAY waits for no answer.
   FORM: from the form's "Send" link, https://docs.google.com/forms/d/e/<this part>/viewform
   ENTRIES: the numbers of its six paragraph questions, in the order of autoreport.inc (AUTO_TITLE), digits only: in the form's
   menu "Get pre-filled link", each stands in the link as entry.<this part>=
   None of this is a secret: whoever reads the source can write into the form. */
#define BRAND_REPORT_FORM    "1FAIpQLSfgxvu9nz6LFMtGsQ_3MgL-oZNcmpn4yNDcARMs45JMuUX_cg"
#define BRAND_REPORT_ENTRIES "892571931", "506831466", "69847373", "1922246755", "305401415", "1422616985"

/* The mark: a tile cut by a slash, red corner left and blue corner right, with a white W (makeicon.py, ui.cpp Mark) */
#define BRAND_RED  0xE8434B
#define BRAND_BLUE 0x2F6FED

#endif
