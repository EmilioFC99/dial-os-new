#ifndef DIALOS_KEYBOARD_CONTROLLER_H
#define DIALOS_KEYBOARD_CONTROLLER_H

#include "protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KEYBOARD_TEXT_CAPACITY 256u
#define KEYBOARD_TITLE_CAPACITY 48u
#define KEYBOARD_PLACEHOLDER_CAPACITY 48u
#define KEYBOARD_STATUS_MESSAGE_CAPACITY 48u
#define KEYBOARD_DEFAULT_MAX_LENGTH 48u
#define KEYBOARD_SECTOR_COUNT 8u

#define KEYBOARD_DIAL_CENTER_X 180.0f
#define KEYBOARD_DIAL_CENTER_Y 180.0f
#define KEYBOARD_UTILITY_CENTER_X 180.0f
#define KEYBOARD_UTILITY_CENTER_Y 188.0f
#define KEYBOARD_BLOOM_CENTER_X 180.0f
#define KEYBOARD_BLOOM_CENTER_Y 184.0f

#define KEYBOARD_OUTER_INNER_RADIUS 104.0f
#define KEYBOARD_OUTER_OUTER_RADIUS 168.0f
#define KEYBOARD_OUTER_PULL_IN_PX 5.0f
#define KEYBOARD_OUTER_START_DEG 206.0f
#define KEYBOARD_OUTER_SECTOR_SPAN_DEG 29.0f
#define KEYBOARD_OUTER_SECTOR_GAP_DEG 2.2f

#define KEYBOARD_UTILITY_INNER_RADIUS 34.0f
#define KEYBOARD_UTILITY_OUTER_RADIUS 92.0f
#define KEYBOARD_CONFIRM_RADIUS 30.0f

#define KEYBOARD_TOP_DOME_MAX_Y 105
#define KEYBOARD_BACK_SWIPE_ZONE_MAX_X 115
#define KEYBOARD_BACK_SWIPE_DRAG_THRESHOLD_PX 14.0f
#define KEYBOARD_LEFT_EDGE_BEZEL_MAX_X 38
#define KEYBOARD_LEFT_EDGE_SWIPE_BROAD_MAX_X 68
#define KEYBOARD_LEFT_EDGE_DRAG_THRESHOLD_PX 20.0f
#define KEYBOARD_LEFT_EDGE_BROAD_DRAG_THRESHOLD_PX 90.0f
#define KEYBOARD_BACK_SWIPE_PULL_PX 96.0f
#define KEYBOARD_BACK_SWIPE_COMMIT_RATIO 0.45f

#define KEYBOARD_PASSWORD_REVEAL_SECONDS 0.80f
#define KEYBOARD_BACKSPACE_HOLD_DELAY_SECONDS 0.45f
#define KEYBOARD_BACKSPACE_WORD_ESCALATE_SECONDS 1.10f
#define KEYBOARD_BACKSPACE_REPEAT_INTERVAL_SECONDS 0.095f
#define KEYBOARD_DIACRITIC_HOLD_SECONDS 0.42f
#define KEYBOARD_COMMIT_FLASH_SECONDS 0.11f

enum keyboard_initial_mode {
    KEYBOARD_MODE_ALPHA_LOWER = 0,
    KEYBOARD_MODE_ALPHA_SHIFT = 1,
    KEYBOARD_MODE_ALPHA_CAPS = 2,
    KEYBOARD_MODE_NUMERIC = 3
};

enum keyboard_page {
    KEYBOARD_PAGE_ABC = 0,
    KEYBOARD_PAGE_NUM = 1,
    KEYBOARD_PAGE_SYM = 2
};

enum keyboard_shift_state {
    KEYBOARD_SHIFT_LOWER = 0,
    KEYBOARD_SHIFT_ONESHOT = 1,
    KEYBOARD_SHIFT_CAPS = 2
};

enum keyboard_interaction_state {
    KEYBOARD_STATE_RESTING = 0,
    KEYBOARD_STATE_RIM_GLIDE = 1,
    KEYBOARD_STATE_SLIDE_HOVER = 2,
    KEYBOARD_STATE_STICKY_BLOOM = 3,
    KEYBOARD_STATE_ACCENT_BLOOM = 4,
    KEYBOARD_STATE_TOP_DOME_TOUCH = 5,
    KEYBOARD_STATE_BACK_SWIPE = 6,
    KEYBOARD_STATE_UTILITY_HOLD = 7
};

enum keyboard_utility_id {
    KEYBOARD_UTIL_NONE = 0,
    KEYBOARD_UTIL_MODE = 1,
    KEYBOARD_UTIL_SHIFT = 2,
    KEYBOARD_UTIL_SPACE = 3,
    KEYBOARD_UTIL_BKSP = 4,
    KEYBOARD_UTIL_CONFIRM = 5
};

struct keyboard_status {
    bool is_valid;
    bool is_alert;
    char message[KEYBOARD_STATUS_MESSAGE_CAPACITY];
};

typedef void (*keyboard_change_fn)(void *user_data, const char *text,
                                   struct keyboard_status *status_out);
typedef void (*keyboard_confirm_fn)(void *user_data, const char *text);
typedef void (*keyboard_cancel_fn)(void *user_data);

struct keyboard_config {
    const char *title;
    const char *initial_text;
    const char *placeholder;
    size_t max_length;
    bool mask_password;
    bool trim_on_confirm;
    enum keyboard_initial_mode initial_mode;
    void *user_data;
    keyboard_change_fn on_change;
    keyboard_confirm_fn on_confirm;
    keyboard_cancel_fn on_cancel;
};

struct keyboard_rect {
    float x;
    float y;
    float width;
    float height;
};

struct keyboard_controller {
    bool active;
    char title[KEYBOARD_TITLE_CAPACITY];
    char placeholder[KEYBOARD_PLACEHOLDER_CAPACITY];
    char text[KEYBOARD_TEXT_CAPACITY];
    size_t max_length;
    bool mask_password;
    bool trim_on_confirm;
    void *user_data;
    keyboard_change_fn on_change;
    keyboard_confirm_fn on_confirm;
    keyboard_cancel_fn on_cancel;

    enum keyboard_page page;
    enum keyboard_shift_state shift_state;
    enum keyboard_interaction_state interaction_state;
    int32_t active_sector_index;
    int32_t hovered_key_index;
    char diacritic_base_letter;
    enum keyboard_utility_id pressed_utility;

    bool password_revealed;
    float password_reveal_remaining_seconds;
    float commit_flash_remaining_seconds;
    float elapsed_seconds;
    float transition_flash;
    float quadrant_flashes[4];
    float back_swipe_progress;

    bool pointer_active;
    bool pointer_started_in_left_edge;
    bool pointer_started_in_left_broad;
    int32_t pointer_start_x;
    int32_t pointer_start_y;

    float backspace_hold_seconds;
    float backspace_repeat_accumulator;
    bool backspace_did_repeat;
    float diacritic_hold_seconds;

    bool toast_active;
    float toast_remaining_seconds;
    char toast_text[48];

    struct keyboard_status status;
};

void keyboard_controller_initialize(struct keyboard_controller *controller);
void keyboard_controller_open(struct keyboard_controller *controller,
                              const struct keyboard_config *config);
void keyboard_controller_close(struct keyboard_controller *controller);
void keyboard_controller_step(struct keyboard_controller *controller, float delta_seconds);
void keyboard_controller_handle_touch(struct keyboard_controller *controller,
                                      const struct touch_event *event);

size_t keyboard_utf8_codepoint_count(const char *text);
uint32_t keyboard_get_bloom_keys(const struct keyboard_controller *controller,
                                 char keys_out[4][8]);
uint32_t keyboard_get_bloom_rects(uint32_t key_count, struct keyboard_rect rects_out[4]);
const char *keyboard_get_sector_label(enum keyboard_page page, int32_t sector_index);
const char *keyboard_get_mode_badge_text(const struct keyboard_controller *controller);
bool keyboard_has_diacritics(char base_letter);

#endif
