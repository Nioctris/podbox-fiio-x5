/***************************************************************************
 * Smooth movement of a skinned list, see list_anim.c.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 ****************************************************************************/
#ifndef LIST_ANIM_H
#define LIST_ANIM_H

#include "list.h"

/* For the list's keys */
void list_anim_draw(struct gui_synclist *list, int start, int selected);
void list_anim_finish(struct gui_synclist *list, bool skip);

/* For skinlist_draw(), in this order */
void list_anim_background(const struct viewport *vp);
void list_anim_rows(struct gui_synclist *list, int top, int height, int count);
void list_anim_clear_row(int top);
void list_anim_bar(int top);
/* True while the caller sends the picture itself */
bool list_anim_moving(void);

/* In list_skinned.c */
bool skinlist_can_animate(struct gui_synclist *list);

#endif /* LIST_ANIM_H */
