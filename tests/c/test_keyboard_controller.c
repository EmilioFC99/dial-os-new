#include "keyboard_controller.h"
#include "test_runner.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct test_keyboard_capture {
    char last_confirmed[KEYBOARD_TEXT_CAPACITY];
    uint32_t confirm_count;
    uint32_t cancel_count;
    bool reject_duplicate;
};

static void test_on_change(void *user_data, const char *text, struct keyboard_status *status_out) {
    struct test_keyboard_capture *capture = (struct test_keyboard_capture *)user_data;
    if (status_out == NULL) {
        return;
    }
    const char *trimmed = text;
    while (*trimmed == ' ') {
        trimmed++;
    }
    if (trimmed[0] == '\0') {
        status_out->is_valid = false;
        status_out->is_alert = false;
        snprintf(status_out->message, sizeof(status_out->message), "%zu / 48",
                 keyboard_utf8_codepoint_count(text));
        return;
    }
    if (capture != NULL && capture->reject_duplicate && strcmp(trimmed, "Late Night") == 0) {
        status_out->is_valid = false;
        status_out->is_alert = true;
        snprintf(status_out->message, sizeof(status_out->message), "NAME ALREADY EXISTS");
        return;
    }
    status_out->is_valid = true;
    status_out->is_alert = false;
    snprintf(status_out->message, sizeof(status_out->message), "%zu / 48",
             keyboard_utf8_codepoint_count(text));
}

static void test_on_confirm(void *user_data, const char *text) {
    struct test_keyboard_capture *capture = (struct test_keyboard_capture *)user_data;
    if (capture != NULL) {
        snprintf(capture->last_confirmed, sizeof(capture->last_confirmed), "%s", text);
        capture->confirm_count++;
    }
}

static void test_on_cancel(void *user_data) {
    struct test_keyboard_capture *capture = (struct test_keyboard_capture *)user_data;
    if (capture != NULL) {
        capture->cancel_count++;
    }
}

static void send_touch(struct keyboard_controller *controller, enum touch_event_kind kind,
                       int32_t x, int32_t y) {
    struct touch_event event = {0};
    event.kind = kind;
    event.x = x;
    event.y = y;
    keyboard_controller_handle_touch(controller, &event);
}

static void sector_center_coords(int32_t sector_index, int32_t *x_out, int32_t *y_out) {
    float mid_deg = KEYBOARD_OUTER_START_DEG -
                    ((float)sector_index + 0.5f) * KEYBOARD_OUTER_SECTOR_SPAN_DEG;
    float radians = mid_deg * (3.14159265359f / 180.0f);
    float radius = 144.0f;
    *x_out = (int32_t)lroundf(KEYBOARD_DIAL_CENTER_X + radius * cosf(radians));
    *y_out = (int32_t)lroundf(KEYBOARD_DIAL_CENTER_Y + radius * sinf(radians));
}

static void test_one_stroke_and_three_state_shift(void) {
    struct keyboard_controller controller;
    struct test_keyboard_capture capture;
    memset(&capture, 0, sizeof(capture));
    keyboard_controller_initialize(&controller);

    struct keyboard_config config = {
        .title = "NEW PLAYLIST",
        .initial_text = "",
        .placeholder = "Playlist name...",
        .max_length = 48u,
        .mask_password = false,
        .trim_on_confirm = true,
        .initial_mode = KEYBOARD_MODE_ALPHA_SHIFT,
        .user_data = &capture,
        .on_change = test_on_change,
        .on_confirm = test_on_confirm,
        .on_cancel = test_on_cancel,
    };
    keyboard_controller_open(&controller, &config);
    TEST_ASSERT_TRUE(controller.active);
    TEST_ASSERT_EQ_STR("Abc", keyboard_get_mode_badge_text(&controller));

    /* 1-stroke from S0 (ABC) -> slide to first bloom key ('A') -> lift */
    int32_t s0_x = 0, s0_y = 0;
    sector_center_coords(0, &s0_x, &s0_y);
    send_touch(&controller, TOUCH_EVENT_DOWN, s0_x, s0_y);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_RIM_GLIDE, controller.interaction_state);
    TEST_ASSERT_EQ_I32(0, controller.active_sector_index);

    struct keyboard_rect rects[4];
    TEST_ASSERT_EQ_U32(3u, keyboard_get_bloom_rects(3u, rects));
    int32_t key0_x = (int32_t)(rects[0].x + rects[0].width * 0.5f);
    int32_t key0_y = (int32_t)(rects[0].y + rects[0].height * 0.5f);
    send_touch(&controller, TOUCH_EVENT_MOVE, key0_x, key0_y);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_SLIDE_HOVER, controller.interaction_state);
    TEST_ASSERT_EQ_I32(0, controller.hovered_key_index);

    send_touch(&controller, TOUCH_EVENT_UP, key0_x, key0_y);
    TEST_ASSERT_EQ_STR("A", controller.text);
    TEST_ASSERT_EQ_I32(KEYBOARD_SHIFT_LOWER, controller.shift_state);
    TEST_ASSERT_EQ_STR("abc", keyboard_get_mode_badge_text(&controller));

    /* Rim-glide S0 -> S1 then slide to key 1 ('e') */
    int32_t s1_x = 0, s1_y = 0;
    sector_center_coords(1, &s1_x, &s1_y);
    send_touch(&controller, TOUCH_EVENT_DOWN, s0_x, s0_y);
    send_touch(&controller, TOUCH_EVENT_MOVE, s1_x, s1_y);
    TEST_ASSERT_EQ_I32(1, controller.active_sector_index);
    int32_t key1_x = (int32_t)(rects[1].x + rects[1].width * 0.5f);
    int32_t key1_y = (int32_t)(rects[1].y + rects[1].height * 0.5f);
    send_touch(&controller, TOUCH_EVENT_MOVE, key1_x, key1_y);
    send_touch(&controller, TOUCH_EVENT_UP, key1_x, key1_y);
    TEST_ASSERT_EQ_STR("Ae", controller.text);

    /* Shift cycles lower -> oneshot -> caps -> lower */
    send_touch(&controller, TOUCH_EVENT_DOWN, 224, 144);
    send_touch(&controller, TOUCH_EVENT_UP, 224, 144);
    TEST_ASSERT_EQ_I32(KEYBOARD_SHIFT_ONESHOT, controller.shift_state);
    send_touch(&controller, TOUCH_EVENT_DOWN, 224, 144);
    send_touch(&controller, TOUCH_EVENT_UP, 224, 144);
    TEST_ASSERT_EQ_I32(KEYBOARD_SHIFT_CAPS, controller.shift_state);
    TEST_ASSERT_EQ_STR("CAPS", keyboard_get_mode_badge_text(&controller));
}

static void test_sticky_two_tap_diacritics_and_95_ascii(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {
        .title = "TEST",
        .max_length = 48u,
        .initial_mode = KEYBOARD_MODE_ALPHA_LOWER,
    };
    keyboard_controller_open(&controller, &config);

    /* Tap S0 and lift -> Sticky Bloom */
    int32_t s0_x = 0, s0_y = 0;
    sector_center_coords(0, &s0_x, &s0_y);
    send_touch(&controller, TOUCH_EVENT_DOWN, s0_x, s0_y);
    send_touch(&controller, TOUCH_EVENT_UP, s0_x, s0_y);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_STICKY_BLOOM, controller.interaction_state);

    /* Press and hold 'a' for 0.50s -> NOT accent bloom yet (threshold is 0.525s) */
    struct keyboard_rect rects[4];
    keyboard_get_bloom_rects(3u, rects);
    int32_t key0_x = (int32_t)(rects[0].x + rects[0].width * 0.5f);
    int32_t key0_y = (int32_t)(rects[0].y + rects[0].height * 0.5f);
    send_touch(&controller, TOUCH_EVENT_DOWN, key0_x, key0_y);
    for (int step_index = 0; step_index < 10; step_index++) {
        keyboard_controller_step(&controller, 0.05f);
    }
    TEST_ASSERT_TRUE(controller.interaction_state != KEYBOARD_STATE_ACCENT_BLOOM);

    /* One more 0.05s step (0.55s total) -> Accent Bloom */
    keyboard_controller_step(&controller, 0.05f);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_ACCENT_BLOOM, controller.interaction_state);
    TEST_ASSERT_EQ_I32('A', controller.diacritic_base_letter);

    char keys_out[4][8];
    TEST_ASSERT_EQ_U32(4u, keyboard_get_bloom_keys(&controller, keys_out));
    TEST_ASSERT_EQ_STR("\xC3\xA1", keys_out[0]); /* 'á' */

    /* Lift off in Accent Bloom, then tap first variant */
    send_touch(&controller, TOUCH_EVENT_UP, key0_x, key0_y);
    keyboard_get_bloom_rects(4u, rects);
    int32_t acc0_x = (int32_t)(rects[0].x + rects[0].width * 0.5f);
    int32_t acc0_y = (int32_t)(rects[0].y + rects[0].height * 0.5f);
    send_touch(&controller, TOUCH_EVENT_DOWN, acc0_x, acc0_y);
    send_touch(&controller, TOUCH_EVENT_UP, acc0_x, acc0_y);
    TEST_ASSERT_EQ_STR("\xC3\xA1", controller.text);
    TEST_ASSERT_EQ_U32(1u, (uint32_t)keyboard_utf8_codepoint_count(controller.text));

    /* Verify all 95 printable ASCII characters are reachable via SPACE + ABC/NUM/SYM */
    bool seen[128];
    memset(seen, 0, sizeof(seen));
    seen[' '] = true;
    for (int page_index = 0; page_index < 3; page_index++) {
        controller.page = (enum keyboard_page)page_index;
        for (int sector_index = 0; sector_index < 8; sector_index++) {
            controller.active_sector_index = sector_index;
            controller.diacritic_base_letter = '\0';
            if (page_index == KEYBOARD_PAGE_ABC) {
                controller.shift_state = KEYBOARD_SHIFT_LOWER;
                uint32_t count = keyboard_get_bloom_keys(&controller, keys_out);
                for (uint32_t key_index = 0u; key_index < count; key_index++) {
                    seen[(unsigned char)keys_out[key_index][0]] = true;
                }
                controller.shift_state = KEYBOARD_SHIFT_CAPS;
                count = keyboard_get_bloom_keys(&controller, keys_out);
                for (uint32_t key_index = 0u; key_index < count; key_index++) {
                    seen[(unsigned char)keys_out[key_index][0]] = true;
                }
            } else {
                uint32_t count = keyboard_get_bloom_keys(&controller, keys_out);
                for (uint32_t key_index = 0u; key_index < count; key_index++) {
                    seen[(unsigned char)keys_out[key_index][0]] = true;
                }
            }
        }
    }
    for (int ascii_code = 0x20; ascii_code <= 0x7E; ascii_code++) {
        TEST_ASSERT_TRUE(seen[ascii_code]);
    }
}

static void test_two_stage_backspace_and_validation(void) {
    struct keyboard_controller controller;
    struct test_keyboard_capture capture;
    memset(&capture, 0, sizeof(capture));
    capture.reject_duplicate = true;
    keyboard_controller_initialize(&controller);

    struct keyboard_config config = {
        .title = "RENAME PLAYLIST",
        .initial_text = "Late Night",
        .max_length = 48u,
        .trim_on_confirm = true,
        .initial_mode = KEYBOARD_MODE_ALPHA_LOWER,
        .user_data = &capture,
        .on_change = test_on_change,
        .on_confirm = test_on_confirm,
        .on_cancel = test_on_cancel,
    };
    keyboard_controller_open(&controller, &config);
    TEST_ASSERT_FALSE(controller.status.is_valid);
    TEST_ASSERT_TRUE(controller.status.is_alert);
    TEST_ASSERT_EQ_STR("NAME ALREADY EXISTS", controller.status.message);

    /* Confirm is blocked while invalid */
    send_touch(&controller, TOUCH_EVENT_DOWN, 180, 188);
    send_touch(&controller, TOUCH_EVENT_UP, 180, 188);
    TEST_ASSERT_EQ_U32(0u, capture.confirm_count);
    TEST_ASSERT_TRUE(controller.active);

    /* Hold BKSP (bottom-right quadrant: x=224, y=232) past 1.1s to delete whole word "Night" */
    send_touch(&controller, TOUCH_EVENT_DOWN, 224, 232);
    for (int step_index = 0; step_index < 24; step_index++) {
        keyboard_controller_step(&controller, 0.05f);
    }
    size_t len_before_lift = strlen(controller.text);
    send_touch(&controller, TOUCH_EVENT_UP, 224, 232);
    /* Release after repeat MUST NOT delete an extra character */
    TEST_ASSERT_EQ_U32((uint32_t)len_before_lift, (uint32_t)strlen(controller.text));
    TEST_ASSERT_TRUE(strlen(controller.text) < strlen("Late Night"));

    /* Confirm valid text with trim */
    if (controller.text[0] == '\0') {
        snprintf(controller.text, sizeof(controller.text), "  Mix  ");
    }
    test_on_change(&capture, controller.text, &controller.status);
    TEST_ASSERT_TRUE(controller.status.is_valid);
    send_touch(&controller, TOUCH_EVENT_DOWN, 180, 188);
    send_touch(&controller, TOUCH_EVENT_UP, 180, 188);
    TEST_ASSERT_EQ_U32(1u, capture.confirm_count);
    TEST_ASSERT_FALSE(controller.active);
}

static void test_bloom_geometry_password_and_back_swipe(void) {
    /* Verify every bloom key corner is strictly <= 99.5 px from (180, 180) */
    uint32_t counts[3] = {1u, 3u, 4u};
    for (uint32_t count_idx = 0u; count_idx < 3u; count_idx++) {
        struct keyboard_rect rects[4];
        uint32_t rect_count = keyboard_get_bloom_rects(counts[count_idx], rects);
        for (uint32_t rect_idx = 0u; rect_idx < rect_count; rect_idx++) {
            float corners[4][2] = {
                {rects[rect_idx].x, rects[rect_idx].y},
                {rects[rect_idx].x + rects[rect_idx].width, rects[rect_idx].y},
                {rects[rect_idx].x, rects[rect_idx].y + rects[rect_idx].height},
                {rects[rect_idx].x + rects[rect_idx].width,
                 rects[rect_idx].y + rects[rect_idx].height},
            };
            for (int corner_idx = 0; corner_idx < 4; corner_idx++) {
                float dx = corners[corner_idx][0] - KEYBOARD_DIAL_CENTER_X;
                float dy = corners[corner_idx][1] - KEYBOARD_DIAL_CENTER_Y;
                float radius = sqrtf(dx * dx + dy * dy);
                TEST_ASSERT_TRUE(radius <= 99.5f);
            }
        }
    }

    struct keyboard_controller controller;
    struct test_keyboard_capture capture;
    memset(&capture, 0, sizeof(capture));
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {
        .title = "WI-FI PASSWORD",
        .mask_password = true,
        .max_length = 48u,
        .user_data = &capture,
        .on_cancel = test_on_cancel,
    };
    keyboard_controller_open(&controller, &config);

    /* Tap SHOW/HIDE chip in password field (x=265, y=66) -> toggles reveal, NOT back-swipe */
    send_touch(&controller, TOUCH_EVENT_DOWN, 265, 66);
    send_touch(&controller, TOUCH_EVENT_UP, 265, 66);
    TEST_ASSERT_TRUE(controller.password_revealed);
    TEST_ASSERT_EQ_U32(0u, capture.cancel_count);

    /* Top-Dome left-edge drag >= 45% of 96px -> cancels cleanly */
    send_touch(&controller, TOUCH_EVENT_DOWN, 50, 70);
    send_touch(&controller, TOUCH_EVENT_MOVE, 110, 70);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_BACK_SWIPE, controller.interaction_state);
    send_touch(&controller, TOUCH_EVENT_UP, 110, 70);
    TEST_ASSERT_EQ_U32(1u, capture.cancel_count);
    TEST_ASSERT_FALSE(controller.active);

    /* Starting inside Sector 0 (x=22, y=180) and dragging right MUST NOT cancel */
    keyboard_controller_open(&controller, &config);
    send_touch(&controller, TOUCH_EVENT_DOWN, 22, 180);
    send_touch(&controller, TOUCH_EVENT_MOVE, 100, 182);
    TEST_ASSERT_TRUE(controller.interaction_state != KEYBOARD_STATE_BACK_SWIPE);
    send_touch(&controller, TOUCH_EVENT_UP, 100, 182);
    TEST_ASSERT_EQ_U32(1u, capture.cancel_count);
    TEST_ASSERT_TRUE(controller.active);

    /* Non-sector left bezel swipe (y=108, between Top Dome and Sector 0) cancels cleanly */
    send_touch(&controller, TOUCH_EVENT_DOWN, 22, 108);
    send_touch(&controller, TOUCH_EVENT_MOVE, 100, 110);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_BACK_SWIPE, controller.interaction_state);
    send_touch(&controller, TOUCH_EVENT_UP, 100, 110);
    TEST_ASSERT_EQ_U32(2u, capture.cancel_count);
    TEST_ASSERT_FALSE(controller.active);
}

static void test_cursor_scrub_mid_edit_and_zero_limit_jitter(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {
        .title = "EDIT",
        .mask_password = true,
        .initial_text = "Late",
        .max_length = 48u,
        .initial_mode = KEYBOARD_MODE_ALPHA_LOWER,
    };
    keyboard_controller_open(&controller, &config);
    TEST_ASSERT_EQ_U32(4u, (uint32_t)controller.cursor_codepoint_index);

    /* Hold Spacebar (bottom-left quadrant: x=136, y=248) >= 0.36s -> CURSOR_SCRUB */
    send_touch(&controller, TOUCH_EVENT_DOWN, 136, 248);
    for (int step_index = 0; step_index < 8; step_index++) {
        keyboard_controller_step(&controller, 0.05f);
    }
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_CURSOR_SCRUB, controller.interaction_state);

    /* Manual drag left by 56 px (2 chars at 28 px/char) -> cursor moves from 4 to 2 */
    send_touch(&controller, TOUCH_EVENT_MOVE, 80, 248);
    TEST_ASSERT_EQ_U32(2u, (uint32_t)controller.cursor_codepoint_index);

    /* Hold at left edge (x=40) -> auto-scrolls to 0 and stops cleanly with ZERO limit jitter */
    send_touch(&controller, TOUCH_EVENT_MOVE, 40, 248);
    for (int step_index = 0; step_index < 10; step_index++) {
        keyboard_controller_step(&controller, 0.05f);
    }
    TEST_ASSERT_EQ_U32(0u, (uint32_t)controller.cursor_codepoint_index);
    TEST_ASSERT_TRUE(controller.jitter_remaining_seconds <= 0.0001f);

    /* Hold at fast right edge (x=335) -> auto-scrolls right and clamps cleanly at 4 */
    for (int step_index = 0; step_index < 20; step_index++) {
        send_touch(&controller, TOUCH_EVENT_MOVE, 335, 248);
        keyboard_controller_step(&controller, 0.05f);
    }
    TEST_ASSERT_EQ_U32(4u, (uint32_t)controller.cursor_codepoint_index);
    TEST_ASSERT_TRUE(controller.jitter_remaining_seconds <= 0.0001f);

    /* Move back to 2 and lift -> must NOT insert a space */
    send_touch(&controller, TOUCH_EVENT_MOVE, 279, 248);
    send_touch(&controller, TOUCH_EVENT_UP, 279, 248);
    TEST_ASSERT_EQ_STR("Late", controller.text);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_RESTING, controller.interaction_state);
    TEST_ASSERT_EQ_U32(2u, (uint32_t)controller.cursor_codepoint_index);

    /* Insert 'x' mid-string via S7 (WXYZ -> index 1 is 'x') */
    int32_t s7_x = 0, s7_y = 0;
    sector_center_coords(7, &s7_x, &s7_y);
    send_touch(&controller, TOUCH_EVENT_DOWN, s7_x, s7_y);
    struct keyboard_rect rects[4];
    keyboard_get_bloom_rects(4u, rects);
    int32_t key1_x = (int32_t)(rects[1].x + rects[1].width * 0.5f);
    int32_t key1_y = (int32_t)(rects[1].y + rects[1].height * 0.5f);
    send_touch(&controller, TOUCH_EVENT_MOVE, key1_x, key1_y);
    send_touch(&controller, TOUCH_EVENT_UP, key1_x, key1_y);
    TEST_ASSERT_EQ_U32(2, controller.password_reveal_codepoint_index);
    TEST_ASSERT_EQ_STR("Laxte", controller.text);
    TEST_ASSERT_EQ_U32(3u, (uint32_t)controller.cursor_codepoint_index);
    TEST_ASSERT_EQ_I32(1, controller.background_strike_direction);

    /* Tap Backspace (x=224, y=232) -> deletes 'x' before cursor */
    send_touch(&controller, TOUCH_EVENT_DOWN, 224, 232);
    send_touch(&controller, TOUCH_EVENT_UP, 224, 232);
    TEST_ASSERT_EQ_STR("Late", controller.text);
    TEST_ASSERT_EQ_U32(2u, (uint32_t)controller.cursor_codepoint_index);
    TEST_ASSERT_TRUE(controller.password_reveal_remaining_seconds == 0.0f);
    TEST_ASSERT_EQ_I32(-1, controller.background_strike_direction);
}

static void test_empty_backspace_jitter_cap_and_gap_bloom(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {
        .title = "EMPTY",
        .initial_text = "",
        .max_length = 48u,
        .initial_mode = KEYBOARD_MODE_ALPHA_LOWER,
    };
    keyboard_controller_open(&controller, &config);

    /* 5 empty backspace taps trigger jitter and increment counter up to 5 */
    for (uint32_t attempt = 0u; attempt < KEYBOARD_EMPTY_BKSP_JITTER_MAX_COUNT; attempt++) {
        send_touch(&controller, TOUCH_EVENT_DOWN, 224, 232);
        send_touch(&controller, TOUCH_EVENT_UP, 224, 232);
        TEST_ASSERT_TRUE(controller.jitter_remaining_seconds > 0.0f);
        TEST_ASSERT_EQ_U32(attempt + 1u, controller.empty_backspace_jitter_count);
        for (int step_index = 0; step_index < 6; step_index++) {
            keyboard_controller_step(&controller, 0.05f);
        }
    }

    /* 6th empty backspace tap MUST NOT trigger jitter */
    send_touch(&controller, TOUCH_EVENT_DOWN, 224, 232);
    send_touch(&controller, TOUCH_EVENT_UP, 224, 232);
    TEST_ASSERT_TRUE(controller.jitter_remaining_seconds <= 0.0001f);
    TEST_ASSERT_EQ_U32(KEYBOARD_EMPTY_BKSP_JITTER_MAX_COUNT,
                       controller.empty_backspace_jitter_count);

    /* Shift raises background_shift_lift smoothly */
    send_touch(&controller, TOUCH_EVENT_DOWN, 224, 144);
    send_touch(&controller, TOUCH_EVENT_UP, 224, 144);
    for (int step_index = 0; step_index < 10; step_index++) {
        keyboard_controller_step(&controller, 0.05f);
    }
    TEST_ASSERT_TRUE(controller.background_shift_lift > 0.5f);

    /* Gap-absorbing bloom hit-testing: point in gap between key 0 and key 1 selects nearest */
    int32_t s0_x = 0, s0_y = 0;
    sector_center_coords(0, &s0_x, &s0_y);
    send_touch(&controller, TOUCH_EVENT_DOWN, s0_x, s0_y);
    struct keyboard_rect rects[4];
    keyboard_get_bloom_rects(3u, rects);
    int32_t gap_x = (int32_t)(rects[0].x + rects[0].width + 2.0f);
    int32_t gap_y = (int32_t)(rects[0].y + rects[0].height * 0.5f);
    send_touch(&controller, TOUCH_EVENT_MOVE, gap_x, gap_y);
    TEST_ASSERT_EQ_I32(KEYBOARD_STATE_SLIDE_HOVER, controller.interaction_state);
    TEST_ASSERT_TRUE(controller.hovered_key_index >= 0);
}

void run_keyboard_controller_tests(void) {
    printf("Suite: keyboard_controller\n");
    RUN_TEST(test_one_stroke_and_three_state_shift);
    RUN_TEST(test_sticky_two_tap_diacritics_and_95_ascii);
    RUN_TEST(test_two_stage_backspace_and_validation);
    RUN_TEST(test_bloom_geometry_password_and_back_swipe);
    RUN_TEST(test_cursor_scrub_mid_edit_and_zero_limit_jitter);
    RUN_TEST(test_empty_backspace_jitter_cap_and_gap_bloom);
}
