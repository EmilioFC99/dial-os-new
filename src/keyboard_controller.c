#include "keyboard_controller.h"
#include "render_primitives.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define ASCII_PRINTABLE_MIN 0x20u /* 32: ' ' SPACE */
#define ASCII_PRINTABLE_MAX 0x7Eu /* 126: '~' TILDE */
#define ASCII_CODEPOINT_LIMIT 0x80u /* 128: 1-byte ASCII -> multi-byte UTF-8 */
#define UTF8_CONTINUATION_TEST_MASK 0xC0u /* binary 1100 0000: tests top 2 UTF-8 bits */
#define UTF8_CONTINUATION_TAG 0x80u       /* binary 1000 0000: matches 10xx xxxx continuation byte */

#define RAD_TO_DEG_FACTOR (180.0f / 3.14159265359f)
#define MAX_STEP_DELTA_SECONDS 0.05f
#define FLASH_DECAY_RATE 3.0f
#define TOAST_DURATION_SECONDS 1.50f

struct sector_definition {
    const char *label;
    uint32_t key_count;
    const char *keys[4];
};

static const struct sector_definition SECTOR_TABLES[3][KEYBOARD_SECTOR_COUNT] = {
    /* KEYBOARD_PAGE_ABC */
    {
        {"ABC", 3u, {"A", "B", "C", NULL}},
        {"DEF", 3u, {"D", "E", "F", NULL}},
        {"GHI", 3u, {"G", "H", "I", NULL}},
        {"JKL", 3u, {"J", "K", "L", NULL}},
        {"MNO", 3u, {"M", "N", "O", NULL}},
        {"PQRS", 4u, {"P", "Q", "R", "S"}},
        {"TUV", 3u, {"T", "U", "V", NULL}},
        {"WXYZ", 4u, {"W", "X", "Y", "Z"}},
    },
    /* KEYBOARD_PAGE_NUM */
    {
        {"123", 3u, {"1", "2", "3", NULL}},
        {"456", 3u, {"4", "5", "6", NULL}},
        {"789", 3u, {"7", "8", "9", NULL}},
        {"0.-_", 4u, {"0", ".", "-", "_"}},
        {"!?,'", 4u, {"!", "?", ",", "'"}},
        {"@#$%", 4u, {"@", "#", "$", "%"}},
        {"&*+=", 4u, {"&", "*", "+", "="}},
        {"/:()", 4u, {"/", ":", "(", ")"}},
    },
    /* KEYBOARD_PAGE_SYM */
    {
        {"\"';:", 4u, {"\"", "'", ";", ":"}},
        {"[]{}", 4u, {"[", "]", "{", "}"}},
        {"<>()", 4u, {"<", ">", "(", ")"}},
        {"\\|/_", 4u, {"\\", "|", "/", "_"}},
        {"~^`-", 4u, {"~", "^", "`", "-"}},
        {"!?.,", 4u, {"!", "?", ".", ","}},
        {"@#$%", 4u, {"@", "#", "$", "%"}},
        {"&*+=", 4u, {"&", "*", "+", "="}},
    },
};

struct diacritic_entry {
    char base_letter;
    uint32_t count;
    const char *lower_variants[4];
    const char *upper_variants[4];
};

static const struct diacritic_entry DIACRITIC_TABLE[] = {
    {'A', 4u, {"\xC3\xA1", "\xC3\xA0", "\xC3\xA4", "\xC3\xA2"},
              {"\xC3\x81", "\xC3\x80", "\xC3\x84", "\xC3\x82"}},
    {'E', 4u, {"\xC3\xA9", "\xC3\xA8", "\xC3\xAB", "\xC3\xAA"},
              {"\xC3\x89", "\xC3\x88", "\xC3\x8B", "\xC3\x8A"}},
    {'I', 4u, {"\xC3\xAD", "\xC3\xAC", "\xC3\xAF", "\xC3\xAE"},
              {"\xC3\x8D", "\xC3\x8C", "\xC3\x8F", "\xC3\x8E"}},
    {'O', 4u, {"\xC3\xB3", "\xC3\xB2", "\xC3\xB6", "\xC3\xB4"},
              {"\xC3\x93", "\xC3\x92", "\xC3\x96", "\xC3\x94"}},
    {'U', 4u, {"\xC3\xBA", "\xC3\xB9", "\xC3\xBC", "\xC3\xBB"},
              {"\xC3\x9A", "\xC3\x99", "\xC3\x9C", "\xC3\x9B"}},
    {'N', 1u, {"\xC3\xB1", NULL, NULL, NULL},
              {"\xC3\x91", NULL, NULL, NULL}},
    {'C', 1u, {"\xC3\xA7", NULL, NULL, NULL},
              {"\xC3\x87", NULL, NULL, NULL}},
};

static void copy_bounded_text(char *destination, size_t capacity, const char *source) {
    if (destination == NULL || capacity == 0u) {
        return;
    }
    if (source == NULL) {
        destination[0] = '\0';
        return;
    }
    snprintf(destination, capacity, "%s", source);
}

static const struct diacritic_entry *find_diacritic_entry(char base_letter) {
    size_t entry_count = sizeof(DIACRITIC_TABLE) / sizeof(DIACRITIC_TABLE[0]);
    for (size_t entry_index = 0u; entry_index < entry_count; entry_index++) {
        if (DIACRITIC_TABLE[entry_index].base_letter == base_letter) {
            return &DIACRITIC_TABLE[entry_index];
        }
    }
    return NULL;
}

static void show_toast(struct keyboard_controller *controller, const char *message) {
    if (controller == NULL || message == NULL) {
        return;
    }
    copy_bounded_text(controller->toast_text, sizeof(controller->toast_text), message);
    controller->toast_active = true;
    controller->toast_remaining_seconds = TOAST_DURATION_SECONDS;
}

static void trigger_quadrant_ignition(struct keyboard_controller *controller, int32_t sector_index) {
    if (controller == NULL) {
        return;
    }
    if (sector_index >= 0 && sector_index <= 1) {
        controller->quadrant_flashes[2] = 1.0f;
    } else if (sector_index >= 2 && sector_index <= 5) {
        controller->quadrant_flashes[2] = 0.7f;
        controller->quadrant_flashes[3] = 0.7f;
    } else if (sector_index >= 6) {
        controller->quadrant_flashes[3] = 1.0f;
    }
}

static void evaluate_status(struct keyboard_controller *controller) {
    if (controller == NULL) {
        return;
    }
    if (controller->on_change != NULL) {
        memset(&controller->status, 0, sizeof(controller->status));
        controller->on_change(controller->user_data, controller->text, &controller->status);
        return;
    }
    size_t count = keyboard_utf8_codepoint_count(controller->text);
    const char *trimmed = controller->text;
    while (*trimmed == ' ') {
        trimmed++;
    }
    controller->status.is_valid = (trimmed[0] != '\0');
    controller->status.is_alert = false;
    snprintf(controller->status.message, sizeof(controller->status.message), "%zu / %zu", count,
             controller->max_length);
}

static size_t byte_offset_for_codepoint(const char *text, size_t codepoint_index) {
    if (text == NULL) {
        return 0u;
    }
    size_t count = 0u;
    size_t byte_index = 0u;
    while (text[byte_index] != '\0') {
        unsigned char byte_value = (unsigned char)text[byte_index];
        if ((byte_value & UTF8_CONTINUATION_TEST_MASK) != UTF8_CONTINUATION_TAG) {
            if (count == codepoint_index) {
                return byte_index;
            }
            count++;
        }
        byte_index++;
    }
    return byte_index;
}

static void clamp_cursor_to_text(struct keyboard_controller *controller) {
    if (controller == NULL) {
        return;
    }
    size_t total_codepoints = keyboard_utf8_codepoint_count(controller->text);
    if (controller->cursor_codepoint_index > total_codepoints) {
        controller->cursor_codepoint_index = total_codepoints;
    }
}

static void spawn_ripple(struct keyboard_controller *controller, float center_x, float center_y,
                         bool is_accent) {
    if (controller == NULL) {
        return;
    }
    size_t target_slot = 0u;
    float max_progress = -1.0f;
    for (size_t slot_index = 0u; slot_index < KEYBOARD_RIPPLE_CAPACITY; slot_index++) {
        if (!controller->ripples[slot_index].active) {
            target_slot = slot_index;
            break;
        }
        if (controller->ripples[slot_index].progress > max_progress) {
            max_progress = controller->ripples[slot_index].progress;
            target_slot = slot_index;
        }
    }
    controller->ripples[target_slot] = (struct keyboard_ripple){
        .active = true,
        .center_x = center_x,
        .center_y = center_y,
        .progress = 0.0f,
        .is_accent = is_accent,
    };
}

static bool insert_utf8_at_cursor(struct keyboard_controller *controller, const char *utf8_char,
                                  float ripple_x, float ripple_y, bool is_accent) {
    if (controller == NULL || utf8_char == NULL || utf8_char[0] == '\0') {
        return false;
    }
    size_t current_codepoints = keyboard_utf8_codepoint_count(controller->text);
    if (current_codepoints >= controller->max_length) {
        char toast_message[48];
        snprintf(toast_message, sizeof(toast_message), "MAX %zu CHARS", controller->max_length);
        show_toast(controller, toast_message);
        controller->jitter_remaining_seconds = KEYBOARD_JITTER_DURATION_SECONDS;
        return false;
    }
    size_t current_bytes = strlen(controller->text);
    size_t add_bytes = strlen(utf8_char);
    if (current_bytes + add_bytes + 1u > sizeof(controller->text)) {
        return false;
    }
    clamp_cursor_to_text(controller);
    size_t insert_offset = byte_offset_for_codepoint(controller->text, controller->cursor_codepoint_index);
    size_t tail_bytes = current_bytes - insert_offset;
    memmove(controller->text + insert_offset + add_bytes, controller->text + insert_offset,
            tail_bytes + 1u);
    memcpy(controller->text + insert_offset, utf8_char, add_bytes);

    controller->cursor_codepoint_index++;
    controller->background_carriage_target = (float)controller->cursor_codepoint_index;
    controller->background_strike_impulse = 1.0f;
    controller->background_strike_direction = 1;
    controller->empty_backspace_jitter_count = 0u;
    controller->commit_flash_remaining_seconds = KEYBOARD_COMMIT_FLASH_SECONDS;
    controller->transition_flash = 0.65f;
    spawn_ripple(controller, ripple_x, ripple_y, is_accent);

    if (controller->page == KEYBOARD_PAGE_ABC &&
        controller->shift_state == KEYBOARD_SHIFT_ONESHOT && utf8_char[0] != ' ') {
        controller->shift_state = KEYBOARD_SHIFT_LOWER;
    }
    if (controller->mask_password) {
        controller->password_reveal_codepoint_index = controller->cursor_codepoint_index - 1u;
        controller->password_reveal_remaining_seconds = KEYBOARD_PASSWORD_REVEAL_SECONDS;
    }
    evaluate_status(controller);
    return true;
}

static bool delete_codepoint_before_cursor(struct keyboard_controller *controller) {
    if (controller == NULL) {
        return false;
    }
    clamp_cursor_to_text(controller);
    if (controller->cursor_codepoint_index == 0u || controller->text[0] == '\0') {
        if (!controller->backspace_hold_hit_empty &&
            controller->empty_backspace_jitter_count < KEYBOARD_EMPTY_BKSP_JITTER_MAX_COUNT) {
            controller->jitter_remaining_seconds = KEYBOARD_JITTER_DURATION_SECONDS;
            controller->empty_backspace_jitter_count++;
            controller->backspace_hold_hit_empty = true;
        }
        return false;
    }
    size_t end_byte = byte_offset_for_codepoint(controller->text, controller->cursor_codepoint_index);
    size_t start_byte =
        byte_offset_for_codepoint(controller->text, controller->cursor_codepoint_index - 1u);
    size_t tail_bytes = strlen(controller->text + end_byte);
    memmove(controller->text + start_byte, controller->text + end_byte, tail_bytes + 1u);
    controller->cursor_codepoint_index--;
    controller->background_carriage_target = (float)controller->cursor_codepoint_index;
    controller->background_strike_impulse = 1.0f;
    controller->password_reveal_remaining_seconds = 0.0f;
    controller->background_strike_direction = -1;
    evaluate_status(controller);
    return true;
}

static bool delete_word_before_cursor(struct keyboard_controller *controller) {
    if (controller == NULL) {
        return false;
    }
    clamp_cursor_to_text(controller);
    if (controller->cursor_codepoint_index == 0u || controller->text[0] == '\0') {
        return delete_codepoint_before_cursor(controller);
    }
    size_t end_byte = byte_offset_for_codepoint(controller->text, controller->cursor_codepoint_index);
    size_t start_byte = end_byte;
    while (start_byte > 0u && controller->text[start_byte - 1u] == ' ') {
        start_byte--;
        controller->cursor_codepoint_index--;
    }
    while (start_byte > 0u && controller->text[start_byte - 1u] != ' ') {
        unsigned char byte_value = (unsigned char)controller->text[start_byte - 1u];
        start_byte--;
        if ((byte_value & UTF8_CONTINUATION_TEST_MASK) != UTF8_CONTINUATION_TAG) {
            controller->cursor_codepoint_index--;
        }
    }
    size_t tail_bytes = strlen(controller->text + end_byte);
    memmove(controller->text + start_byte, controller->text + end_byte, tail_bytes + 1u);
    controller->background_carriage_target = (float)controller->cursor_codepoint_index;
    controller->background_strike_impulse = 1.0f;
    controller->password_reveal_remaining_seconds = 0.0f;
    controller->background_strike_direction = -1;
    evaluate_status(controller);
    return true;
}

/* Recover the resting face coordinate so touch targets stay stable during key travel. */
static struct point_2d key_touch_point(int32_t pointer_x, int32_t pointer_y, float height) {
    float inverse_scale = 1.0f - height / PERSPECTIVE_FOCAL_PX;
    return (struct point_2d){
        KEYBOARD_DIAL_CENTER_X + (pointer_x - KEYBOARD_DIAL_CENTER_X) * inverse_scale,
        KEYBOARD_DIAL_CENTER_Y + (pointer_y - KEYBOARD_DIAL_CENTER_Y) * inverse_scale +
            height * KEYBOARD_RELIEF_SLOPE
    };
}

static int32_t sector_at(float pointer_x, float pointer_y) {
    float delta_x = (float)pointer_x - KEYBOARD_DIAL_CENTER_X;
    float delta_y = (float)pointer_y - KEYBOARD_DIAL_CENTER_Y;
    float radius = sqrtf(delta_x * delta_x + delta_y * delta_y);
    if (radius < KEYBOARD_OUTER_INNER_RADIUS - 2.0f ||
        radius > KEYBOARD_OUTER_OUTER_RADIUS + 8.0f) {
        return -1;
    }
    float angle_deg = atan2f(delta_y, delta_x) * RAD_TO_DEG_FACTOR;
    if (angle_deg < -90.0f) {
        angle_deg += 360.0f;
    }
    float min_deg =
        KEYBOARD_OUTER_START_DEG - (float)KEYBOARD_SECTOR_COUNT * KEYBOARD_OUTER_SECTOR_SPAN_DEG;
    if (angle_deg > KEYBOARD_OUTER_START_DEG || angle_deg < min_deg) {
        return -1;
    }
    int32_t sector_index =
        (int32_t)floorf((KEYBOARD_OUTER_START_DEG - angle_deg) / KEYBOARD_OUTER_SECTOR_SPAN_DEG);
    if (sector_index >= 0 && sector_index < (int32_t)KEYBOARD_SECTOR_COUNT) {
        return sector_index;
    }
    return -1;
}

static int32_t hit_test_outer_sector(int32_t pointer_x, int32_t pointer_y) {
    struct point_2d face = key_touch_point(pointer_x, pointer_y, KEYBOARD_KEY_HEIGHT_PX);
    int32_t sector = sector_at(face.x, face.y);
    return sector >= 0 ? sector : sector_at(pointer_x, pointer_y);
}

static int32_t hit_test_bloom_key(const struct keyboard_controller *controller, int32_t pointer_x,
                                  int32_t pointer_y) {
    char keys[4][8];
    uint32_t key_count = keyboard_get_bloom_keys(controller, keys);
    if (key_count == 0u) {
        return -1;
    }
    struct keyboard_rect rects[4];
    uint32_t rect_count = keyboard_get_bloom_rects(key_count, rects);
    float min_x = rects[0].x;
    float min_y = rects[0].y;
    float max_x = rects[0].x + rects[0].width;
    float max_y = rects[0].y + rects[0].height;
    for (uint32_t rect_index = 0u; rect_index < rect_count; rect_index++) {
        if ((float)pointer_x >= rects[rect_index].x &&
            (float)pointer_x <= rects[rect_index].x + rects[rect_index].width &&
            (float)pointer_y >= rects[rect_index].y &&
            (float)pointer_y <= rects[rect_index].y + rects[rect_index].height) {
            return (int32_t)rect_index;
        }
        if (rects[rect_index].x < min_x) {
            min_x = rects[rect_index].x;
        }
        if (rects[rect_index].y < min_y) {
            min_y = rects[rect_index].y;
        }
        if (rects[rect_index].x + rects[rect_index].width > max_x) {
            max_x = rects[rect_index].x + rects[rect_index].width;
        }
        if (rects[rect_index].y + rects[rect_index].height > max_y) {
            max_y = rects[rect_index].y + rects[rect_index].height;
        }
    }
    /* Gap-absorbing fallback inside expanded bloom bounding box prevents dead-gap flickers */
    if ((float)pointer_x >= min_x - 8.0f && (float)pointer_x <= max_x + 8.0f &&
        (float)pointer_y >= min_y - 8.0f && (float)pointer_y <= max_y + 8.0f) {
        int32_t nearest_index = 0;
        float best_distance_sq = 1e9f;
        for (uint32_t rect_index = 0u; rect_index < rect_count; rect_index++) {
            float center_x = rects[rect_index].x + rects[rect_index].width * 0.5f;
            float center_y = rects[rect_index].y + rects[rect_index].height * 0.5f;
            float delta_x = (float)pointer_x - center_x;
            float delta_y = (float)pointer_y - center_y;
            float distance_sq = delta_x * delta_x + delta_y * delta_y;
            if (distance_sq < best_distance_sq) {
                best_distance_sq = distance_sq;
                nearest_index = (int32_t)rect_index;
            }
        }
        return nearest_index;
    }
    return -1;
}

static enum keyboard_utility_id utility_at(float pointer_x, float pointer_y) {
    float delta_x = (float)pointer_x - KEYBOARD_UTILITY_CENTER_X;
    float delta_y = (float)pointer_y - KEYBOARD_UTILITY_CENTER_Y;
    float abs_x = fabsf(delta_x);
    float abs_y = fabsf(delta_y);
    if (abs_x <= KEYBOARD_CONFIRM_HALF_SIZE && abs_y <= KEYBOARD_CONFIRM_HALF_SIZE &&
        (abs_x + abs_y) <= (2.0f * KEYBOARD_CONFIRM_HALF_SIZE - KEYBOARD_CONFIRM_CHAMFER)) {
        return KEYBOARD_UTIL_CONFIRM;
    }
    float radius = sqrtf(delta_x * delta_x + delta_y * delta_y);
    if (radius > KEYBOARD_UTILITY_INNER_RADIUS && radius <= KEYBOARD_UTILITY_OUTER_RADIUS + 4.0f) {
        if (delta_x < 0.0f && delta_y < 0.0f) {
            return KEYBOARD_UTIL_MODE;
        }
        if (delta_x >= 0.0f && delta_y < 0.0f) {
            return KEYBOARD_UTIL_SHIFT;
        }
        if (delta_x < 0.0f && delta_y >= 0.0f) {
            return KEYBOARD_UTIL_SPACE;
        }
        return KEYBOARD_UTIL_BKSP;
    }
    return KEYBOARD_UTIL_NONE;
}

static enum keyboard_utility_id hit_test_utility_control(int32_t pointer_x, int32_t pointer_y) {
    struct point_2d confirm = key_touch_point(pointer_x, pointer_y, KEYBOARD_CONFIRM_HEIGHT_PX);
    if (utility_at(confirm.x, confirm.y) == KEYBOARD_UTIL_CONFIRM) {
        return KEYBOARD_UTIL_CONFIRM;
    }
    struct point_2d face = key_touch_point(pointer_x, pointer_y, KEYBOARD_KEY_HEIGHT_PX);
    enum keyboard_utility_id utility = utility_at(face.x, face.y);
    return utility != KEYBOARD_UTIL_NONE ? utility : utility_at(pointer_x, pointer_y);
}

static bool is_point_in_text_field(int32_t pointer_x, int32_t pointer_y) {
    return pointer_x >= 68 && pointer_x <= 292 && pointer_y >= 46 && pointer_y <= 88;
}

static void reset_bloom_and_pointer(struct keyboard_controller *controller) {
    controller->interaction_state = KEYBOARD_STATE_RESTING;
    controller->active_sector_index = -1;
    controller->hovered_key_index = -1;
    controller->diacritic_base_letter = '\0';
    controller->pressed_utility = KEYBOARD_UTIL_NONE;
    controller->pointer_started_in_left_edge = false;
    controller->pointer_started_in_left_broad = false;
    controller->back_swipe_progress = 0.0f;
    controller->diacritic_hold_seconds = 0.0f;
    controller->backspace_hold_seconds = 0.0f;
    controller->backspace_repeat_accumulator = 0.0f;
    controller->backspace_did_repeat = false;
    controller->backspace_hold_hit_empty = false;
    controller->space_hold_seconds = 0.0f;
    controller->cursor_auto_scroll_accumulator = 0.0f;
    controller->cursor_auto_scroll_interval = KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS;
    controller->cursor_auto_scroll_direction = 0;
    controller->cursor_scrub_reached_limit = false;
}

static void execute_utility_action(struct keyboard_controller *controller,
                                   enum keyboard_utility_id utility_id) {
    if (utility_id == KEYBOARD_UTIL_SHIFT) {
        if (controller->page == KEYBOARD_PAGE_ABC) {
            if (controller->shift_state == KEYBOARD_SHIFT_LOWER) {
                controller->shift_state = KEYBOARD_SHIFT_ONESHOT;
            } else if (controller->shift_state == KEYBOARD_SHIFT_ONESHOT) {
                controller->shift_state = KEYBOARD_SHIFT_CAPS;
            } else {
                controller->shift_state = KEYBOARD_SHIFT_LOWER;
            }
        } else {
            controller->page =
                (controller->page == KEYBOARD_PAGE_NUM) ? KEYBOARD_PAGE_SYM : KEYBOARD_PAGE_NUM;
        }
    } else if (utility_id == KEYBOARD_UTIL_MODE) {
        controller->page =
            (controller->page == KEYBOARD_PAGE_ABC) ? KEYBOARD_PAGE_NUM : KEYBOARD_PAGE_ABC;
    } else if (utility_id == KEYBOARD_UTIL_SPACE) {
        (void)insert_utf8_at_cursor(controller, " ", KEYBOARD_UTILITY_CENTER_X - 42.0f,
                                    KEYBOARD_UTILITY_CENTER_Y + 42.0f, false);
    } else if (utility_id == KEYBOARD_UTIL_BKSP) {
        if (!controller->backspace_did_repeat) {
            (void)delete_codepoint_before_cursor(controller);
        }
    } else if (utility_id == KEYBOARD_UTIL_CONFIRM) {
        evaluate_status(controller);
        if (!controller->status.is_valid) {
            show_toast(controller,
                       controller->status.message[0] != '\0' ? controller->status.message
                                                              : "ENTER TEXT");
            controller->jitter_remaining_seconds = KEYBOARD_JITTER_DURATION_SECONDS;
            return;
        }
        char output_text[KEYBOARD_TEXT_CAPACITY];
        copy_bounded_text(output_text, sizeof(output_text), controller->text);
        if (controller->trim_on_confirm) {
            char *start_ptr = output_text;
            while (*start_ptr == ' ') {
                start_ptr++;
            }
            size_t trimmed_length = strlen(start_ptr);
            while (trimmed_length > 0u && start_ptr[trimmed_length - 1u] == ' ') {
                trimmed_length--;
            }
            start_ptr[trimmed_length] = '\0';
            if (start_ptr != output_text) {
                memmove(output_text, start_ptr, trimmed_length + 1u);
            }
        }
        keyboard_confirm_fn confirm_cb = controller->on_confirm;
        void *user_data = controller->user_data;
        controller->active = false;
        reset_bloom_and_pointer(controller);
        if (confirm_cb != NULL) {
            confirm_cb(user_data, output_text);
        }
    }
}

void keyboard_controller_initialize(struct keyboard_controller *controller) {
    if (controller == NULL) {
        return;
    }
    memset(controller, 0, sizeof(*controller));
    controller->active_sector_index = -1;
    controller->hovered_key_index = -1;
}

void keyboard_controller_open(struct keyboard_controller *controller,
                              const struct keyboard_config *config) {
    if (controller == NULL || config == NULL) {
        return;
    }
    keyboard_controller_initialize(controller);
    controller->active = true;
    copy_bounded_text(controller->title, sizeof(controller->title), config->title);
    copy_bounded_text(controller->placeholder, sizeof(controller->placeholder),
                      config->placeholder != NULL ? config->placeholder : "Type text...");
    copy_bounded_text(controller->text, sizeof(controller->text), config->initial_text);
    controller->max_length =
        (config->max_length > 0u) ? config->max_length : KEYBOARD_DEFAULT_MAX_LENGTH;
    controller->mask_password = config->mask_password;
    controller->trim_on_confirm = config->trim_on_confirm;
    controller->user_data = config->user_data;
    controller->on_change = config->on_change;
    controller->on_confirm = config->on_confirm;
    controller->on_cancel = config->on_cancel;
    controller->transition_flash = 0.9f;
    controller->cursor_codepoint_index = keyboard_utf8_codepoint_count(controller->text);
    controller->background_carriage_target = (float)controller->cursor_codepoint_index;
    controller->background_carriage_position = controller->background_carriage_target;
    controller->entry_progress = 0.0f;
    controller->bloom_progress = 0.0f;

    switch (config->initial_mode) {
        case KEYBOARD_MODE_ALPHA_SHIFT:
            controller->page = KEYBOARD_PAGE_ABC;
            controller->shift_state = KEYBOARD_SHIFT_ONESHOT;
            break;
        case KEYBOARD_MODE_ALPHA_CAPS:
            controller->page = KEYBOARD_PAGE_ABC;
            controller->shift_state = KEYBOARD_SHIFT_CAPS;
            break;
        case KEYBOARD_MODE_NUMERIC:
            controller->page = KEYBOARD_PAGE_NUM;
            controller->shift_state = KEYBOARD_SHIFT_LOWER;
            break;
        case KEYBOARD_MODE_ALPHA_LOWER:
        default:
            controller->page = KEYBOARD_PAGE_ABC;
            controller->shift_state = KEYBOARD_SHIFT_LOWER;
            break;
    }

    evaluate_status(controller);
}

void keyboard_controller_close(struct keyboard_controller *controller) {
    if (controller == NULL) {
        return;
    }
    controller->active = false;
    controller->pointer_active = false;
    reset_bloom_and_pointer(controller);
}

void keyboard_controller_step(struct keyboard_controller *controller, float delta_seconds) {
    if (controller == NULL || !controller->active) {
        return;
    }
    float clamped_delta_seconds = delta_seconds;
    if (clamped_delta_seconds < 0.0f) {
        clamped_delta_seconds = 0.0f;
    } else if (clamped_delta_seconds > MAX_STEP_DELTA_SECONDS) {
        clamped_delta_seconds = MAX_STEP_DELTA_SECONDS;
    }

    controller->elapsed_seconds += clamped_delta_seconds;
    if (controller->entry_progress < 1.0f) {
        controller->entry_progress =
            fminf(1.0f, controller->entry_progress + clamped_delta_seconds * 4.5f);
    }
    bool in_bloom = (controller->interaction_state == KEYBOARD_STATE_RIM_GLIDE ||
                     controller->interaction_state == KEYBOARD_STATE_SLIDE_HOVER ||
                     controller->interaction_state == KEYBOARD_STATE_STICKY_BLOOM ||
                     controller->interaction_state == KEYBOARD_STATE_ACCENT_BLOOM);
    float bloom_target = in_bloom ? 1.0f : 0.0f;
    float bloom_rate = in_bloom ? 12.0f : 9.0f;
    controller->bloom_progress +=
        (bloom_target - controller->bloom_progress) * fminf(1.0f, clamped_delta_seconds * bloom_rate);

    const float press_easing = 1.0f - expf(-24.0f * clamped_delta_seconds);
    for (int32_t sector = 0; sector < (int32_t)KEYBOARD_SECTOR_COUNT; sector++) {
        bool held = controller->pointer_active && controller->interaction_state == KEYBOARD_STATE_RIM_GLIDE &&
                    sector == controller->active_sector_index;
        controller->sector_travel[sector] += ((held ? 1.0f : 0.0f) - controller->sector_travel[sector]) * press_easing;
    }
    for (enum keyboard_utility_id key = KEYBOARD_UTIL_MODE; key <= KEYBOARD_UTIL_CONFIRM; key++) {
        bool held = controller->pointer_active && controller->interaction_state == KEYBOARD_STATE_UTILITY_HOLD &&
                    key == controller->pressed_utility;
        controller->utility_travel[key] += ((held ? 1.0f : 0.0f) - controller->utility_travel[key]) * press_easing;
    }

    if (controller->transition_flash > 0.0f) {
        controller->transition_flash =
            fmaxf(0.0f, controller->transition_flash - clamped_delta_seconds * 2.8f);
    }
    for (uint32_t quadrant_index = 0u; quadrant_index < 4u; quadrant_index++) {
        if (controller->quadrant_flashes[quadrant_index] > 0.0f) {
            controller->quadrant_flashes[quadrant_index] =
                fmaxf(0.0f,
                      controller->quadrant_flashes[quadrant_index] - clamped_delta_seconds * FLASH_DECAY_RATE);
        }
    }
    if (controller->password_reveal_remaining_seconds > 0.0f) {
        controller->password_reveal_remaining_seconds =
            fmaxf(0.0f, controller->password_reveal_remaining_seconds - clamped_delta_seconds);
    }
    if (controller->commit_flash_remaining_seconds > 0.0f) {
        controller->commit_flash_remaining_seconds =
            fmaxf(0.0f, controller->commit_flash_remaining_seconds - clamped_delta_seconds);
    }
    if (controller->jitter_remaining_seconds > 0.0f) {
        controller->jitter_remaining_seconds =
            fmaxf(0.0f, controller->jitter_remaining_seconds - clamped_delta_seconds);
    }
    if (controller->toast_active) {
        controller->toast_remaining_seconds -= clamped_delta_seconds;
        if (controller->toast_remaining_seconds <= 0.0f) {
            controller->toast_active = false;
            controller->toast_remaining_seconds = 0.0f;
        }
    }

    /* Switch-Tape background kinematics */
    controller->background_carriage_target = (float)controller->cursor_codepoint_index;
    controller->background_carriage_position +=
        (controller->background_carriage_target - controller->background_carriage_position) *
        fminf(1.0f, clamped_delta_seconds * 14.0f);
    /* One-shot Shift raises a single layer. Caps exposes the second layer. */
    float target_lift = 0.0f;
    if (controller->page == KEYBOARD_PAGE_ABC) {
        if (controller->shift_state == KEYBOARD_SHIFT_ONESHOT) {
            target_lift = KEYBOARD_SHIFT_LIFT_PX;
        } else if (controller->shift_state == KEYBOARD_SHIFT_CAPS) {
            target_lift = KEYBOARD_CAPS_LIFT_PX;
        }
    }
    controller->background_keycap_lift += (target_lift - controller->background_keycap_lift) *
                                          fminf(1.0f, clamped_delta_seconds * 12.0f);
    if (controller->background_strike_impulse > 0.0f) {
        controller->background_strike_impulse =
            fmaxf(0.0f, controller->background_strike_impulse - clamped_delta_seconds * 5.0f);
    }
    float finger_target = controller->pointer_active ? 1.0f : 0.0f;
    controller->background_finger_press +=
        (finger_target - controller->background_finger_press) *
        fminf(1.0f, clamped_delta_seconds * 14.0f);

    for (size_t slot_index = 0u; slot_index < KEYBOARD_RIPPLE_CAPACITY; slot_index++) {
        if (controller->ripples[slot_index].active) {
            controller->ripples[slot_index].progress += clamped_delta_seconds * 3.2f;
            if (controller->ripples[slot_index].progress >= 1.0f) {
                controller->ripples[slot_index].active = false;
                controller->ripples[slot_index].progress = 0.0f;
            }
        }
    }

    /* 2-stage BKSP hold */
    if (controller->pointer_active && controller->interaction_state == KEYBOARD_STATE_UTILITY_HOLD &&
        controller->pressed_utility == KEYBOARD_UTIL_BKSP) {
        controller->backspace_hold_seconds += clamped_delta_seconds;
        if (controller->backspace_hold_seconds >= KEYBOARD_BACKSPACE_HOLD_DELAY_SECONDS) {
            if (!controller->backspace_did_repeat) {
                controller->backspace_did_repeat = true;
                (void)delete_codepoint_before_cursor(controller);
                controller->backspace_repeat_accumulator = 0.0f;
            } else {
                controller->backspace_repeat_accumulator += clamped_delta_seconds;
                if (controller->backspace_repeat_accumulator >=
                    KEYBOARD_BACKSPACE_REPEAT_INTERVAL_SECONDS) {
                    controller->backspace_repeat_accumulator -=
                        KEYBOARD_BACKSPACE_REPEAT_INTERVAL_SECONDS;
                    if (controller->backspace_hold_seconds >=
                        KEYBOARD_BACKSPACE_WORD_ESCALATE_SECONDS) {
                        (void)delete_word_before_cursor(controller);
                    } else {
                        (void)delete_codepoint_before_cursor(controller);
                    }
                }
            }
        }
    }

    /* Spacebar long-press -> Cursor Scrub Trackpad */
    if (controller->pointer_active && controller->interaction_state == KEYBOARD_STATE_UTILITY_HOLD &&
        controller->pressed_utility == KEYBOARD_UTIL_SPACE) {
        controller->space_hold_seconds += clamped_delta_seconds;
        if (controller->space_hold_seconds >= KEYBOARD_SPACE_HOLD_SECONDS) {
            controller->interaction_state = KEYBOARD_STATE_CURSOR_SCRUB;
            controller->cursor_anchor_x = controller->pointer_current_x;
            controller->cursor_anchor_codepoint = controller->cursor_codepoint_index;
            controller->cursor_auto_scroll_accumulator = 0.0f;
            controller->cursor_auto_scroll_interval = KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS;
            controller->cursor_auto_scroll_direction = 0;
            controller->cursor_scrub_reached_limit = false;
            controller->transition_flash = 0.7f;
        }
    }

    /* Edge auto-scroll during Cursor Scrub (zero limit jitter) */
    if (controller->pointer_active && controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB &&
        controller->cursor_auto_scroll_direction != 0) {
        controller->cursor_auto_scroll_accumulator += clamped_delta_seconds;
        while (controller->cursor_auto_scroll_accumulator >=
               controller->cursor_auto_scroll_interval) {
            controller->cursor_auto_scroll_accumulator -= controller->cursor_auto_scroll_interval;
            size_t total_codepoints = keyboard_utf8_codepoint_count(controller->text);
            if (controller->cursor_auto_scroll_direction < 0) {
                if (controller->cursor_codepoint_index > 0u) {
                    controller->cursor_codepoint_index--;
                    controller->cursor_scrub_reached_limit = false;
                } else {
                    controller->cursor_scrub_reached_limit = true;
                }
            } else {
                if (controller->cursor_codepoint_index < total_codepoints) {
                    controller->cursor_codepoint_index++;
                    controller->cursor_scrub_reached_limit = false;
                } else {
                    controller->cursor_scrub_reached_limit = true;
                }
            }
            controller->cursor_anchor_codepoint = controller->cursor_codepoint_index;
            controller->cursor_anchor_x = controller->pointer_current_x;
        }
    }

    /* Sticky 2-tap diacritic long-press hold */
    if (controller->pointer_active && controller->interaction_state == KEYBOARD_STATE_SLIDE_HOVER &&
        controller->page == KEYBOARD_PAGE_ABC && controller->diacritic_base_letter == '\0' &&
        controller->active_sector_index >= 0 && controller->hovered_key_index >= 0) {
        const char *base_str =
            SECTOR_TABLES[KEYBOARD_PAGE_ABC][controller->active_sector_index]
                .keys[controller->hovered_key_index];
        if (base_str != NULL && keyboard_has_diacritics(base_str[0])) {
            controller->diacritic_hold_seconds += clamped_delta_seconds;
            if (controller->diacritic_hold_seconds >= KEYBOARD_DIACRITIC_HOLD_SECONDS) {
                controller->diacritic_base_letter = base_str[0];
                controller->hovered_key_index = -1;
                controller->interaction_state = KEYBOARD_STATE_ACCENT_BLOOM;
                controller->diacritic_hold_seconds = 0.0f;
                controller->transition_flash = 0.85f;
            }
        }
    }
}

void keyboard_controller_handle_touch(struct keyboard_controller *controller,
                                      const struct touch_event *event) {
    if (controller == NULL || !controller->active || event == NULL ||
        event->kind == TOUCH_EVENT_NONE) {
        return;
    }

    if (event->kind == TOUCH_EVENT_DOWN) {
        if (controller->pointer_active) {
            return;
        }
        controller->pointer_active = true;
        controller->pointer_start_x = event->x;
        controller->pointer_start_y = event->y;
        controller->pointer_current_x = event->x;
        controller->pointer_current_y = event->y;
        controller->pointer_started_in_left_edge = false;
        controller->pointer_started_in_left_broad = false;
        controller->diacritic_hold_seconds = 0.0f;

        if (event->y < KEYBOARD_TOP_DOME_MAX_Y && event->x <= KEYBOARD_BACK_SWIPE_ZONE_MAX_X) {
            controller->interaction_state = KEYBOARD_STATE_TOP_DOME_TOUCH;
            controller->back_swipe_progress = 0.0f;
            return;
        }

        int32_t sector_index = hit_test_outer_sector(event->x, event->y);
        if (sector_index >= 0) {
            controller->diacritic_base_letter = '\0';
            controller->active_sector_index = sector_index;
            controller->hovered_key_index = -1;
            controller->interaction_state = KEYBOARD_STATE_RIM_GLIDE;
            trigger_quadrant_ignition(controller, sector_index);
            return;
        }

        if (event->y >= KEYBOARD_TOP_DOME_MAX_Y) {
            controller->pointer_started_in_left_edge = (event->x <= KEYBOARD_LEFT_EDGE_BEZEL_MAX_X);
            controller->pointer_started_in_left_broad =
                (event->x <= KEYBOARD_LEFT_EDGE_SWIPE_BROAD_MAX_X);
        }

        if (controller->interaction_state == KEYBOARD_STATE_STICKY_BLOOM ||
            controller->interaction_state == KEYBOARD_STATE_ACCENT_BLOOM) {
            int32_t bloom_index = hit_test_bloom_key(controller, event->x, event->y);
            if (bloom_index >= 0) {
                controller->hovered_key_index = bloom_index;
                if (controller->interaction_state == KEYBOARD_STATE_STICKY_BLOOM) {
                    controller->interaction_state = KEYBOARD_STATE_SLIDE_HOVER;
                }
                return;
            }
            reset_bloom_and_pointer(controller);
            return;
        }

        if (controller->mask_password && is_point_in_text_field(event->x, event->y)) {
            controller->password_revealed = !controller->password_revealed;
            return;
        }

        enum keyboard_utility_id utility_id = hit_test_utility_control(event->x, event->y);
        if (utility_id != KEYBOARD_UTIL_NONE) {
            controller->pressed_utility = utility_id;
            controller->interaction_state = KEYBOARD_STATE_UTILITY_HOLD;
            controller->backspace_hold_seconds = 0.0f;
            controller->backspace_repeat_accumulator = 0.0f;
            controller->backspace_did_repeat = false;
            controller->backspace_hold_hit_empty = false;
            controller->space_hold_seconds = 0.0f;
            controller->cursor_scrub_reached_limit = false;
        }
        return;
    }

    if (!controller->pointer_active) {
        return;
    }

    if (event->kind == TOUCH_EVENT_MOVE) {
        controller->pointer_current_x = event->x;
        controller->pointer_current_y = event->y;

        if (controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB) {
            size_t total_codepoints = keyboard_utf8_codepoint_count(controller->text);
            if (event->x <= KEYBOARD_CURSOR_EDGE_LEFT_SLOW_X) {
                float span = (float)(KEYBOARD_CURSOR_EDGE_LEFT_SLOW_X -
                                     KEYBOARD_CURSOR_EDGE_LEFT_FAST_X);
                float ratio =
                    fmaxf(0.0f, fminf(1.0f, (float)(KEYBOARD_CURSOR_EDGE_LEFT_SLOW_X - event->x) /
                                                span));
                controller->cursor_auto_scroll_direction = -1;
                controller->cursor_auto_scroll_interval =
                    KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS -
                    ratio * (KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS -
                             KEYBOARD_CURSOR_AUTO_STEP_FAST_SECONDS);
            } else if (event->x >= KEYBOARD_CURSOR_EDGE_RIGHT_SLOW_X) {
                float span = (float)(KEYBOARD_CURSOR_EDGE_RIGHT_FAST_X -
                                     KEYBOARD_CURSOR_EDGE_RIGHT_SLOW_X);
                float ratio =
                    fmaxf(0.0f, fminf(1.0f, (float)(event->x - KEYBOARD_CURSOR_EDGE_RIGHT_SLOW_X) /
                                                span));
                controller->cursor_auto_scroll_direction = 1;
                controller->cursor_auto_scroll_interval =
                    KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS -
                    ratio * (KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS -
                             KEYBOARD_CURSOR_AUTO_STEP_FAST_SECONDS);
            } else {
                controller->cursor_auto_scroll_direction = 0;
                controller->cursor_auto_scroll_accumulator = 0.0f;
                int32_t delta_x = event->x - controller->cursor_anchor_x;
                int32_t step_chars = (int32_t)((float)delta_x / KEYBOARD_CURSOR_PX_PER_CHAR);
                int32_t raw_target = (int32_t)controller->cursor_anchor_codepoint + step_chars;
                if (raw_target <= 0) {
                    controller->cursor_codepoint_index = 0u;
                    controller->cursor_scrub_reached_limit = true;
                    controller->cursor_anchor_codepoint = 0u;
                    controller->cursor_anchor_x = event->x;
                } else if ((size_t)raw_target >= total_codepoints) {
                    controller->cursor_codepoint_index = total_codepoints;
                    controller->cursor_scrub_reached_limit = true;
                    controller->cursor_anchor_codepoint = total_codepoints;
                    controller->cursor_anchor_x = event->x;
                } else {
                    controller->cursor_codepoint_index = (size_t)raw_target;
                    controller->cursor_scrub_reached_limit = false;
                }
            }
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_TOP_DOME_TOUCH) {
            float pull_distance = (float)(event->x - controller->pointer_start_x);
            if (pull_distance >= KEYBOARD_BACK_SWIPE_DRAG_THRESHOLD_PX) {
                controller->interaction_state = KEYBOARD_STATE_BACK_SWIPE;
                float ratio = pull_distance / KEYBOARD_BACK_SWIPE_PULL_PX;
                controller->back_swipe_progress = (ratio > 1.0f) ? 1.0f : ratio;
            }
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_BACK_SWIPE) {
            float pull_distance = (float)(event->x - controller->pointer_start_x);
            if (pull_distance < 0.0f) {
                pull_distance = 0.0f;
            }
            float ratio = pull_distance / KEYBOARD_BACK_SWIPE_PULL_PX;
            controller->back_swipe_progress = (ratio > 1.0f) ? 1.0f : ratio;
            return;
        }

        float dx_total = (float)(event->x - controller->pointer_start_x);
        float dy_total = (float)(event->y - controller->pointer_start_y);
        bool bezel_back_swipe =
            controller->pointer_started_in_left_edge &&
            dx_total >= KEYBOARD_LEFT_EDGE_DRAG_THRESHOLD_PX &&
            dx_total > fabsf(dy_total) * 1.35f;
        bool broad_back_swipe =
            controller->pointer_started_in_left_broad &&
            dx_total >= KEYBOARD_LEFT_EDGE_BROAD_DRAG_THRESHOLD_PX &&
            dx_total > fabsf(dy_total) * 1.5f &&
            hit_test_bloom_key(controller, event->x, event->y) < 0;
        if (bezel_back_swipe || broad_back_swipe) {
            controller->interaction_state = KEYBOARD_STATE_BACK_SWIPE;
            controller->active_sector_index = -1;
            controller->hovered_key_index = -1;
            controller->diacritic_base_letter = '\0';
            controller->pressed_utility = KEYBOARD_UTIL_NONE;
            float ratio = dx_total / KEYBOARD_BACK_SWIPE_PULL_PX;
            controller->back_swipe_progress = (ratio > 1.0f) ? 1.0f : ratio;
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_RIM_GLIDE ||
            controller->interaction_state == KEYBOARD_STATE_SLIDE_HOVER ||
            controller->interaction_state == KEYBOARD_STATE_ACCENT_BLOOM) {
            int32_t bloom_index = hit_test_bloom_key(controller, event->x, event->y);
            if (bloom_index >= 0) {
                if (bloom_index != controller->hovered_key_index) {
                    controller->diacritic_hold_seconds = 0.0f;
                }
                controller->hovered_key_index = bloom_index;
                if (controller->interaction_state != KEYBOARD_STATE_ACCENT_BLOOM) {
                    controller->interaction_state = KEYBOARD_STATE_SLIDE_HOVER;
                }
                return;
            }

            controller->diacritic_hold_seconds = 0.0f;
            if (controller->diacritic_base_letter != '\0') {
                controller->hovered_key_index = -1;
                return;
            }

            int32_t sector_index = hit_test_outer_sector(event->x, event->y);
            if (sector_index >= 0) {
                if (sector_index != controller->active_sector_index) {
                    trigger_quadrant_ignition(controller, sector_index);
                }
                controller->active_sector_index = sector_index;
                controller->hovered_key_index = -1;
                controller->interaction_state = KEYBOARD_STATE_RIM_GLIDE;
                return;
            }

            controller->hovered_key_index = -1;
            controller->interaction_state = KEYBOARD_STATE_RIM_GLIDE;
        }
        return;
    }

    if (event->kind == TOUCH_EVENT_UP) {
        controller->pointer_active = false;
        controller->diacritic_hold_seconds = 0.0f;

        if (controller->interaction_state == KEYBOARD_STATE_TOP_DOME_TOUCH) {
            if (controller->mask_password && is_point_in_text_field(event->x, event->y)) {
                controller->password_revealed = !controller->password_revealed;
            }
            reset_bloom_and_pointer(controller);
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_BACK_SWIPE) {
            bool commit_cancel =
                (controller->back_swipe_progress >= KEYBOARD_BACK_SWIPE_COMMIT_RATIO);
            reset_bloom_and_pointer(controller);
            if (commit_cancel) {
                keyboard_cancel_fn cancel_cb = controller->on_cancel;
                void *user_data = controller->user_data;
                controller->active = false;
                if (cancel_cb != NULL) {
                    cancel_cb(user_data);
                }
            }
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB) {
            reset_bloom_and_pointer(controller);
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_ACCENT_BLOOM) {
            if (controller->hovered_key_index >= 0) {
                char keys[4][8];
                uint32_t count = keyboard_get_bloom_keys(controller, keys);
                if ((uint32_t)controller->hovered_key_index < count) {
                    struct keyboard_rect rects[4];
                    keyboard_get_bloom_rects(count, rects);
                    float ripple_x = rects[controller->hovered_key_index].x +
                                     rects[controller->hovered_key_index].width * 0.5f;
                    float ripple_y = rects[controller->hovered_key_index].y +
                                     rects[controller->hovered_key_index].height * 0.5f;
                    (void)insert_utf8_at_cursor(controller, keys[controller->hovered_key_index],
                                                ripple_x, ripple_y, true);
                }
                reset_bloom_and_pointer(controller);
            }
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_SLIDE_HOVER &&
            controller->hovered_key_index >= 0) {
            char keys[4][8];
            uint32_t count = keyboard_get_bloom_keys(controller, keys);
            if ((uint32_t)controller->hovered_key_index < count) {
                struct keyboard_rect rects[4];
                keyboard_get_bloom_rects(count, rects);
                float ripple_x = rects[controller->hovered_key_index].x +
                                 rects[controller->hovered_key_index].width * 0.5f;
                float ripple_y = rects[controller->hovered_key_index].y +
                                 rects[controller->hovered_key_index].height * 0.5f;
                (void)insert_utf8_at_cursor(controller, keys[controller->hovered_key_index],
                                            ripple_x, ripple_y, false);
            }
            reset_bloom_and_pointer(controller);
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_RIM_GLIDE) {
            int32_t sector_index = hit_test_outer_sector(event->x, event->y);
            if (sector_index >= 0) {
                controller->active_sector_index = sector_index;
                controller->hovered_key_index = -1;
                controller->interaction_state = KEYBOARD_STATE_STICKY_BLOOM;
            } else {
                reset_bloom_and_pointer(controller);
            }
            return;
        }

        if (controller->interaction_state == KEYBOARD_STATE_UTILITY_HOLD &&
            controller->pressed_utility != KEYBOARD_UTIL_NONE) {
            enum keyboard_utility_id pressed_utility = controller->pressed_utility;
            enum keyboard_utility_id release_utility = hit_test_utility_control(event->x, event->y);
            bool did_repeat = controller->backspace_did_repeat;
            bool should_execute = (release_utility == pressed_utility) ||
                                  (pressed_utility == KEYBOARD_UTIL_BKSP && did_repeat);
            controller->pressed_utility = KEYBOARD_UTIL_NONE;
            controller->interaction_state = KEYBOARD_STATE_RESTING;
            controller->backspace_hold_seconds = 0.0f;
            controller->backspace_repeat_accumulator = 0.0f;
            if (should_execute) {
                execute_utility_action(controller, pressed_utility);
            }
            controller->backspace_did_repeat = false;
        }
    }
}

size_t keyboard_utf8_codepoint_count(const char *text) {
    if (text == NULL) {
        return 0u;
    }
    size_t count = 0u;
    for (size_t index = 0u; text[index] != '\0'; index++) {
        unsigned char byte_value = (unsigned char)text[index];
        if ((byte_value & UTF8_CONTINUATION_TEST_MASK) != UTF8_CONTINUATION_TAG) {
            count++;
        }
    }
    return count;
}

uint32_t keyboard_get_bloom_keys(const struct keyboard_controller *controller,
                                 char keys_out[4][8]) {
    if (controller == NULL || keys_out == NULL) {
        return 0u;
    }
    memset(keys_out, 0, 4u * 8u);
    if (controller->diacritic_base_letter != '\0') {
        const struct diacritic_entry *entry =
            find_diacritic_entry(controller->diacritic_base_letter);
        if (entry == NULL) {
            return 0u;
        }
        bool is_lower = (controller->shift_state == KEYBOARD_SHIFT_LOWER);
        for (uint32_t key_index = 0u; key_index < entry->count; key_index++) {
            const char *variant =
                is_lower ? entry->lower_variants[key_index] : entry->upper_variants[key_index];
            copy_bounded_text(keys_out[key_index], 8u, variant);
        }
        return entry->count;
    }

    if (controller->active_sector_index < 0 ||
        controller->active_sector_index >= (int32_t)KEYBOARD_SECTOR_COUNT) {
        return 0u;
    }
    const struct sector_definition *sector =
        &SECTOR_TABLES[controller->page][controller->active_sector_index];
    for (uint32_t key_index = 0u; key_index < sector->key_count; key_index++) {
        const char *raw_key = sector->keys[key_index];
        if (raw_key == NULL) {
            continue;
        }
        if (controller->page == KEYBOARD_PAGE_ABC &&
            controller->shift_state == KEYBOARD_SHIFT_LOWER) {
            keys_out[key_index][0] = (char)tolower((unsigned char)raw_key[0]);
            keys_out[key_index][1] = '\0';
        } else {
            copy_bounded_text(keys_out[key_index], 8u, raw_key);
        }
    }
    return sector->key_count;
}

uint32_t keyboard_get_bloom_rects(uint32_t key_count, struct keyboard_rect rects_out[4]) {
    if (rects_out == NULL) {
        return 0u;
    }
    if (key_count == 1u) {
        float key_width = 80.0f;
        float key_height = 56.0f;
        rects_out[0] = (struct keyboard_rect){
            KEYBOARD_BLOOM_CENTER_X - key_width * 0.5f,
            KEYBOARD_BLOOM_CENTER_Y - key_height * 0.5f,
            key_width,
            key_height,
        };
        return 1u;
    }
    if (key_count == 4u) {
        float key_width = 56.0f;
        float key_height = 48.0f;
        float gap = 8.0f;
        float start_x = KEYBOARD_BLOOM_CENTER_X - key_width - gap * 0.5f;
        float start_y = KEYBOARD_BLOOM_CENTER_Y - key_height - gap * 0.5f;
        rects_out[0] = (struct keyboard_rect){start_x, start_y, key_width, key_height};
        rects_out[1] =
            (struct keyboard_rect){start_x + key_width + gap, start_y, key_width, key_height};
        rects_out[2] =
            (struct keyboard_rect){start_x, start_y + key_height + gap, key_width, key_height};
        rects_out[3] = (struct keyboard_rect){start_x + key_width + gap, start_y + key_height + gap,
                                              key_width, key_height};
        return 4u;
    }
    if (key_count == 3u) {
        float key_width = 60.0f;
        float key_height = 48.0f;
        float gap = 8.0f;
        float top_start_x = KEYBOARD_BLOOM_CENTER_X - key_width - gap * 0.5f;
        float start_y = KEYBOARD_BLOOM_CENTER_Y - key_height - gap * 0.5f;
        rects_out[0] = (struct keyboard_rect){top_start_x, start_y, key_width, key_height};
        rects_out[1] = (struct keyboard_rect){top_start_x + key_width + gap, start_y, key_width,
                                              key_height};
        rects_out[2] = (struct keyboard_rect){KEYBOARD_BLOOM_CENTER_X - key_width * 0.5f,
                                              start_y + key_height + gap, key_width, key_height};
        return 3u;
    }
    return 0u;
}

const char *keyboard_get_sector_label(enum keyboard_page page, int32_t sector_index) {
    if (sector_index < 0 || sector_index >= (int32_t)KEYBOARD_SECTOR_COUNT) {
        return "";
    }
    if (page < KEYBOARD_PAGE_ABC || page > KEYBOARD_PAGE_SYM) {
        return "";
    }
    return SECTOR_TABLES[page][sector_index].label;
}

const char *keyboard_get_mode_badge_text(const struct keyboard_controller *controller) {
    if (controller == NULL) {
        return "abc";
    }
    if (controller->page == KEYBOARD_PAGE_NUM) {
        return "123";
    }
    if (controller->page == KEYBOARD_PAGE_SYM) {
        return "#+=";
    }
    if (controller->shift_state == KEYBOARD_SHIFT_CAPS) {
        return "CAPS";
    }
    if (controller->shift_state == KEYBOARD_SHIFT_ONESHOT) {
        return "Abc";
    }
    return "abc";
}

bool keyboard_has_diacritics(char base_letter) {
    return find_diacritic_entry((char)toupper((unsigned char)base_letter)) != NULL;
}
