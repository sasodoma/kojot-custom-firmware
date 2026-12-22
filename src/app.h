#ifndef APP_H
#define APP_H

#include "config.h"

enum { APP_REBOOT = 1 };

extern uint8_t cfg_dirty;              /* running config differs from flash */

void app_stage(const struct config *c); /* take c as running config, apply shortly */
void app_schedule(int what);

#endif
