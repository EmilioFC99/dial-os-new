#include "backlight_reader.h"

#include "constants.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>

#define BACKLIGHT_ATTRIBUTE_BUFFER_BYTES 16u
#define BACKLIGHT_RAW_LEVEL_MAX 255u

uint8_t backlight_effective_level(uint8_t requested_level, uint8_t maximum_level) {
    if (requested_level == 0u || maximum_level == 0u) {
        return 0u;
    }
    uint32_t scaled_level =
        ((uint32_t)maximum_level * BACKLIGHT_AWAKE_PERCENT + PERCENTAGE_ROUNDING_BIAS) /
        PERCENTAGE_DENOMINATOR;
    if (scaled_level == 0u) {
        return 1u;
    }
    return (uint8_t)scaled_level;
}

bool backlight_read_attribute(const char *attribute_path, struct backlight_level *level_out) {
    if (attribute_path == NULL || level_out == NULL) {
        return false;
    }
    level_out->available = false;
    level_out->raw_pwm_level = 0u;
    int attribute_fd = open(attribute_path, O_RDONLY);
    if (attribute_fd < 0) {
        return false;
    }
    char attribute_text[BACKLIGHT_ATTRIBUTE_BUFFER_BYTES];
    ssize_t bytes_read = read(attribute_fd, attribute_text, sizeof(attribute_text));
    close(attribute_fd);
    if (bytes_read <= 0 || (size_t)bytes_read == sizeof(attribute_text)) {
        return false;
    }
    size_t text_length = (size_t)bytes_read;
    size_t text_position = 0u;
    while (text_position < text_length && isspace((unsigned char)attribute_text[text_position])) {
        text_position++;
    }
    if (text_position == text_length || !isdigit((unsigned char)attribute_text[text_position])) {
        return false;
    }
    uint32_t raw_level = 0u;
    while (text_position < text_length && isdigit((unsigned char)attribute_text[text_position])) {
        raw_level = raw_level * 10u + (uint32_t)(attribute_text[text_position] - '0');
        if (raw_level > BACKLIGHT_RAW_LEVEL_MAX) {
            return false;
        }
        text_position++;
    }
    while (text_position < text_length && isspace((unsigned char)attribute_text[text_position])) {
        text_position++;
    }
    if (text_position != text_length) {
        return false;
    }
    level_out->available = true;
    level_out->raw_pwm_level = (uint16_t)raw_level;
    return true;
}

void backlight_read_sample(uint8_t requested_level, const char *configured_path,
                           const char *driver_path, struct backlight_sample *sample_out) {
    if (sample_out == NULL) {
        return;
    }
    sample_out->requested_level = requested_level;
    sample_out->configured_level.available = false;
    sample_out->configured_level.raw_pwm_level = 0u;
    sample_out->driver_level.available = false;
    sample_out->driver_level.raw_pwm_level = 0u;
    (void)backlight_read_attribute(configured_path, &sample_out->configured_level);
    (void)backlight_read_attribute(driver_path, &sample_out->driver_level);
}
