/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2016 by Roman Stolyarov
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#include <SDL.h>
#include "button.h"
#include "buttonmap.h"

/* FiiO X5 (1st gen): wheel = Up/Down or mouse wheel keys, center = Enter */
int key_to_button(int keyboard_button)
{
    int new_btn = BUTTON_NONE;
    switch (keyboard_button)
    {
        case SDLK_UP:       new_btn = BUTTON_SCROLL_BACK; break;
        case SDLK_DOWN:     new_btn = BUTTON_SCROLL_FWD;  break;
        case SDLK_LEFT:     new_btn = BUTTON_PREV;        break;
        case SDLK_RIGHT:    new_btn = BUTTON_NEXT;        break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER: new_btn = BUTTON_SELECT;      break;
        case SDLK_BACKSPACE:
        case SDLK_ESCAPE:   new_btn = BUTTON_BACK;        break;
        case SDLK_SPACE: /* Tab belongs to the simulator itself */
        case SDLK_s:        new_btn = BUTTON_SHORTCUT;    break;
        case SDLK_p:        new_btn = BUTTON_POWER;       break;
        case SDLK_PAGEUP:   new_btn = BUTTON_VOL_UP;      break;
        case SDLK_PAGEDOWN: new_btn = BUTTON_VOL_DOWN;    break;
    }
    return new_btn;
}

struct button_map bm[] = {
    { 0, 0, 0, 0, "None" }
};
