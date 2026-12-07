#ifndef DIALOS_PLAYER_BRIGHTNESS_H
#define DIALOS_PLAYER_BRIGHTNESS_H

#include <stdbool.h>
#include <stdint.h>

bool player_store_brightness(const char *settings_path, uint8_t brightness);

#endif
