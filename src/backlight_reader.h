#ifndef DIALOS_BACKLIGHT_READER_H
#define DIALOS_BACKLIGHT_READER_H

#include "platform.h"

#include <stdbool.h>

bool backlight_read_attribute(const char *attribute_path, struct backlight_level *level_out);
void backlight_read_sample(uint8_t requested_level, const char *configured_path,
                           const char *driver_path, struct backlight_sample *sample_out);

#endif
