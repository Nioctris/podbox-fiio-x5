#ifndef _PIEZO_H_
#define _PIEZO_H_
/* The X5 has no clicker. PodBox calls it unconditionally. */
#include <stdbool.h>
void piezo_init(void);
void piezo_button_beep(bool beep, bool force);
#endif
