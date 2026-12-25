/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adapted from yzddmr6/onepluspad-2pro-macos boot/installer/ui/ui.h for Xiaomi Pad 8 Pro (piano). */
#ifndef PIANO_INSTALLER_UI_H
#define PIANO_INSTALLER_UI_H

#include "lvgl.h"
#include "cJSON.h"

int ui_init(lv_display_t *disp, const char *font_path, int english);
/* Draws the screen named by msg's "screen"; takes ownership of msg. */
void ui_show(cJSON *msg);
/* Writes one action line to stdout; takes ownership of msg. */
void ui_send(cJSON *msg);

/* Centre of the first label showing s, for headless test runs. */
int ui_locate(const char *s, lv_point_t *pt);

#endif
