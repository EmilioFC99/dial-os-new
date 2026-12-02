#include "render_keyboard.h"
#include "font_atlas.h"
#include "render_primitives.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define DEG_TO_RAD_FACTOR (3.14159265359f / 180.0f)

static void polar_coords(float center_x, float center_y, float radius, float angle_deg,
                         float *x_out, float *y_out) {
    float radians = angle_deg * DEG_TO_RAD_FACTOR;
    *x_out = center_x + radius * cosf(radians);
    *y_out = center_y + radius * sinf(radians);
}

static void draw_chevron_back_cue(const struct framebuffer_surface *surface, uint32_t color,
                                  float alpha) {
    render_draw_line_aa(surface, 59.0f, 65.0f, 54.0f, 70.0f, 1.8f, color, alpha);
    render_draw_line_aa(surface, 54.0f, 70.0f, 59.0f, 75.0f, 1.8f, color, alpha);
}

static void draw_shift_arrow_glyph(const struct framebuffer_surface *surface, float center_x,
                                   float center_y, enum keyboard_shift_state shift_state,
                                   uint32_t ink_color, float alpha) {
    if (shift_state == KEYBOARD_SHIFT_CAPS) {
        struct point_2d body[4] = {
            {center_x - 4.0f, center_y + 1.0f},
            {center_x + 4.0f, center_y + 1.0f},
            {center_x + 4.0f, center_y + 8.0f},
            {center_x - 4.0f, center_y + 8.0f},
        };
        struct point_2d head[3] = {
            {center_x, center_y - 9.0f},
            {center_x + 9.0f, center_y + 1.0f},
            {center_x - 9.0f, center_y + 1.0f},
        };
        render_draw_filled_convex_polygon_fast(surface, head, 3u, ink_color, alpha);
        render_draw_filled_convex_polygon_fast(surface, body, 4u, ink_color, alpha);
        render_draw_filled_rect_alpha(surface, center_x - 5.0f, center_y + 10.0f, 10.0f, 2.5f,
                                      ink_color, alpha);
        return;
    }

    render_draw_line_aa(surface, center_x, center_y - 9.0f, center_x + 9.0f, center_y + 1.0f, 2.0f,
                        ink_color, alpha);
    render_draw_line_aa(surface, center_x + 9.0f, center_y + 1.0f, center_x + 4.0f, center_y + 1.0f,
                        2.0f, ink_color, alpha);
    render_draw_line_aa(surface, center_x + 4.0f, center_y + 1.0f, center_x + 4.0f, center_y + 8.0f,
                        2.0f, ink_color, alpha);
    render_draw_line_aa(surface, center_x + 4.0f, center_y + 8.0f, center_x - 4.0f, center_y + 8.0f,
                        2.0f, ink_color, alpha);
    render_draw_line_aa(surface, center_x - 4.0f, center_y + 8.0f, center_x - 4.0f, center_y + 1.0f,
                        2.0f, ink_color, alpha);
    render_draw_line_aa(surface, center_x - 4.0f, center_y + 1.0f, center_x - 9.0f, center_y + 1.0f,
                        2.0f, ink_color, alpha);
    render_draw_line_aa(surface, center_x - 9.0f, center_y + 1.0f, center_x, center_y - 9.0f, 2.0f,
                        ink_color, alpha);

    if (shift_state == KEYBOARD_SHIFT_ONESHOT) {
        render_draw_filled_rect_alpha(surface, center_x - 2.0f, center_y - 15.0f, 4.0f, 4.0f,
                                      ink_color, alpha);
    }
}

static void draw_space_glyph(const struct framebuffer_surface *surface, float center_x,
                             float center_y, uint32_t ink_color, float alpha) {
    float left_x = center_x - 12.0f;
    float right_x = center_x + 12.0f;
    float top_y = center_y - 2.0f;
    float bottom_y = center_y + 6.0f;
    render_draw_line_aa(surface, left_x, top_y, left_x, bottom_y, 2.2f, ink_color, alpha);
    render_draw_line_aa(surface, left_x, bottom_y, right_x, bottom_y, 2.2f, ink_color, alpha);
    render_draw_line_aa(surface, right_x, bottom_y, right_x, top_y, 2.2f, ink_color, alpha);
}

static void draw_backspace_glyph(const struct framebuffer_surface *surface, float center_x,
                                 float center_y, uint32_t ink_color, float alpha) {
    render_draw_line_aa(surface, center_x - 11.0f, center_y, center_x - 4.0f, center_y - 7.0f,
                        1.8f, ink_color, alpha);
    render_draw_line_aa(surface, center_x - 4.0f, center_y - 7.0f, center_x + 10.0f,
                        center_y - 7.0f, 1.8f, ink_color, alpha);
    render_draw_line_aa(surface, center_x + 10.0f, center_y - 7.0f, center_x + 10.0f,
                        center_y + 7.0f, 1.8f, ink_color, alpha);
    render_draw_line_aa(surface, center_x + 10.0f, center_y + 7.0f, center_x - 4.0f,
                        center_y + 7.0f, 1.8f, ink_color, alpha);
    render_draw_line_aa(surface, center_x - 4.0f, center_y + 7.0f, center_x - 11.0f, center_y,
                        1.8f, ink_color, alpha);
    render_draw_diagonal_mark(surface, center_x + 2.0f, center_y, 3.0f, 1.8f, ink_color, alpha);
}

static void draw_top_dome(const struct framebuffer_surface *surface,
                          const struct keyboard_controller *controller,
                          const struct appearance_palette *palette, bool is_dark) {
    draw_chevron_back_cue(surface, palette->telemetry_cyan, 0.78f);

    /* Centered Row 1: Title + sharp 0 px inverse mode badge */
    const char *badge_text = keyboard_get_mode_badge_text(controller);
    const struct bitmap_font *title_font = font_atlas_get(FONT_STYLE_MONO_9);
    const struct bitmap_font *badge_font = font_atlas_get(FONT_STYLE_MONO_8);
    int32_t title_width = font_atlas_measure_width(title_font, controller->title);
    if (title_width > 104) {
        title_width = 104;
    }
    int32_t badge_text_width = font_atlas_measure_width(badge_font, badge_text);
    float badge_w = (float)badge_text_width + 8.0f;
    float gap = 6.0f;
    float total_w = (float)title_width + gap + badge_w;
    float group_left = KEYBOARD_DIAL_CENTER_X - total_w * 0.5f;

    struct clip_rect title_clip = {(int32_t)group_left, 18,
                                   (int32_t)(group_left + (float)title_width + 2.0f), 36};
    render_draw_text_rect_clipped_alpha(surface, FONT_STYLE_MONO_9, controller->title, group_left,
                                        27.0f, TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE, &title_clip,
                                        palette->ink_secondary, 1.0f);

    float badge_x = group_left + (float)title_width + gap;
    render_draw_filled_rect_alpha(surface, badge_x, 20.5f, badge_w, 13.0f,
                                  palette->signal_highlight, 1.0f);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_8, badge_text, badge_x + badge_w * 0.5f,
                           27.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           palette->signal_highlight_ink, 1.0f);

    /* Centered Row 2: Live status or sector/accent telemetry inside circular bezel chord */
    char status_text[64];
    uint32_t status_color = palette->ink_secondary;
    if (controller->diacritic_base_letter != '\0') {
        snprintf(status_text, sizeof(status_text), "ACCENTS // %c",
                 controller->diacritic_base_letter);
        status_color = palette->telemetry_cyan;
    } else if (controller->active_sector_index >= 0) {
        const char *sector_label =
            keyboard_get_sector_label(controller->page, controller->active_sector_index);
        snprintf(status_text, sizeof(status_text), "S%d // %s",
                 controller->active_sector_index + 1, sector_label);
        status_color = palette->telemetry_cyan;
    } else {
        snprintf(status_text, sizeof(status_text), "%s", controller->status.message);
        if (controller->status.is_alert) {
            status_color = palette->signal_alert;
        } else if (controller->status.is_valid) {
            status_color = palette->signal_highlight;
        }
    }
    struct clip_rect status_clip = {84, 34, 276, 50};
    render_draw_text_rect_clipped_alpha(surface, FONT_STYLE_MONO_8, status_text,
                                        KEYBOARD_DIAL_CENTER_X, 42.0f, TEXT_ALIGN_CENTER,
                                        TEXT_BASELINE_MIDDLE, &status_clip, status_color, 1.0f);

    /* Chamfered optical-glass text field (68, 51, 224, 38, chamfer 8) */
    render_draw_chamfer_plate_filled_aa(surface, 68.0f, 51.0f, 224.0f, 38.0f, 8.0f,
                                        palette->surface, is_dark ? 0.80f : 0.86f);
    render_draw_line_fast(surface, 78.0f, 54.0f, 282.0f, 54.0f, 0xFFFFFFFFu,
                          is_dark ? 0.08f : 0.30f);
    uint32_t border_color = palette->hairline_strong;
    if (controller->status.is_alert) {
        border_color = palette->signal_alert;
    } else if (controller->hovered_key_index >= 0) {
        border_color = palette->signal_highlight;
    }
    render_draw_chamfer_plate_stroked_aa(surface, 68.0f, 51.0f, 224.0f, 38.0f, 8.0f, 1.2f,
                                         border_color, 1.0f);

    /* Prepare display text (masked password or plain) + ghost hover char */
    char display_text[KEYBOARD_TEXT_CAPACITY];
    size_t codepoint_count = keyboard_utf8_codepoint_count(controller->text);
    if (controller->mask_password && !controller->password_revealed && codepoint_count > 0u) {
        bool reveal_last = (controller->password_reveal_remaining_seconds > 0.0f);
        size_t mask_count = reveal_last ? (codepoint_count - 1u) : codepoint_count;
        size_t write_offset = 0u;
        for (size_t mask_index = 0u;
             mask_index < mask_count && write_offset + 2u < sizeof(display_text); mask_index++) {
            display_text[write_offset++] = '*';
        }
        if (reveal_last) {
            size_t byte_offset = 0u;
            size_t current_cp = 0u;
            while (controller->text[byte_offset] != '\0' && current_cp + 1u < codepoint_count) {
                (void)font_atlas_decode_utf8_next(controller->text, &byte_offset);
                current_cp++;
            }
            snprintf(display_text + write_offset, sizeof(display_text) - write_offset, "%s",
                     controller->text + byte_offset);
        } else {
            display_text[write_offset] = '\0';
        }
    } else {
        snprintf(display_text, sizeof(display_text), "%s", controller->text);
    }

    char bloom_keys[4][8];
    const char *ghost_str = NULL;
    if (controller->hovered_key_index >= 0) {
        uint32_t bloom_count = keyboard_get_bloom_keys(controller, bloom_keys);
        if ((uint32_t)controller->hovered_key_index < bloom_count) {
            ghost_str = bloom_keys[controller->hovered_key_index];
        }
    }

    float right_limit_x = controller->mask_password ? 244.0f : 280.0f;
    struct clip_rect field_clip = {78, 55, (int32_t)right_limit_x, 85};
    const struct bitmap_font *text_font = font_atlas_get(FONT_STYLE_DISPLAY_15);

    if (display_text[0] == '\0' && ghost_str == NULL) {
        render_draw_text_rect_clipped_alpha(surface, FONT_STYLE_DISPLAY_13, controller->placeholder,
                                            80.0f, 70.0f, TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE,
                                            &field_clip, palette->ink_secondary, 0.72f);
        float cursor_x = 80.0f;
        bool blink_on = (fmodf(controller->elapsed_seconds, 0.66f) < 0.36f);
        if (blink_on || controller->commit_flash_remaining_seconds > 0.0f) {
            render_draw_filled_rect_alpha(surface, cursor_x, 60.5f, 9.0f, 19.0f,
                                          palette->signal_highlight, 1.0f);
        }
    } else {
        int32_t text_width = font_atlas_measure_width(text_font, display_text);
        int32_t ghost_width = (ghost_str != NULL) ? 15 : 11;
        float available_width = right_limit_x - 80.0f;
        float cursor_x = 80.0f + (float)text_width + 2.0f;
        if ((float)(text_width + ghost_width + 2) > available_width) {
            float end_x = right_limit_x - (float)ghost_width - 2.0f;
            render_draw_text_rect_clipped_alpha(surface, FONT_STYLE_DISPLAY_15, display_text, end_x,
                                                70.0f, TEXT_ALIGN_RIGHT, TEXT_BASELINE_MIDDLE,
                                                &field_clip, palette->ink_primary, 1.0f);
            cursor_x = end_x + 2.0f;
        } else {
            render_draw_text_rect_clipped_alpha(surface, FONT_STYLE_DISPLAY_15, display_text,
                                                80.0f, 70.0f, TEXT_ALIGN_LEFT,
                                                TEXT_BASELINE_MIDDLE, &field_clip,
                                                palette->ink_primary, 1.0f);
        }

        if (ghost_str != NULL) {
            render_draw_filled_rect_alpha(surface, cursor_x, 60.5f, 15.0f, 19.0f,
                                          palette->signal_highlight, 1.0f);
            render_draw_text_alpha(surface, FONT_STYLE_DISPLAY_13, ghost_str, cursor_x + 7.5f,
                                   70.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                                   palette->signal_highlight_ink, 1.0f);
        } else if (controller->commit_flash_remaining_seconds > 0.0f) {
            render_draw_filled_rect_alpha(surface, cursor_x, 60.5f, 11.0f, 19.0f,
                                          palette->ink_primary, 1.0f);
        } else if (fmodf(controller->elapsed_seconds, 0.66f) < 0.36f) {
            render_draw_filled_rect_alpha(surface, cursor_x, 60.5f, 9.0f, 19.0f,
                                          palette->signal_highlight, 1.0f);
        }
    }

    if (controller->mask_password) {
        uint32_t eye_color =
            controller->password_revealed ? palette->telemetry_cyan : palette->ink_secondary;
        render_draw_stroked_rect_alpha(surface, 248.0f, 62.0f, 34.0f, 16.0f, 1.0f, eye_color,
                                       1.0f);
        render_draw_text_alpha(surface, FONT_STYLE_MONO_8,
                               controller->password_revealed ? "SHOW" : "HIDE", 265.0f, 70.0f,
                               TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, eye_color, 1.0f);
    }

    /* +-capped hairline divider at Y = 98 */
    render_draw_line_fast(surface, 56.0f, 98.0f, 304.0f, 98.0f, palette->hairline_strong, 1.0f);
    render_draw_crosshair_mark(surface, 56.0f, 98.0f, 3.0f, 1.2f, palette->telemetry_cyan, 1.0f);
    render_draw_crosshair_mark(surface, 304.0f, 98.0f, 3.0f, 1.2f, palette->telemetry_cyan, 1.0f);
}

static void draw_outer_sectors(const struct framebuffer_surface *surface,
                               const struct keyboard_controller *controller,
                               const struct appearance_palette *palette, bool is_dark) {
    float half_gap = KEYBOARD_OUTER_SECTOR_GAP_DEG * 0.5f;
    for (int32_t sector_index = 0; sector_index < (int32_t)KEYBOARD_SECTOR_COUNT; sector_index++) {
        float raw_start =
            KEYBOARD_OUTER_START_DEG - (float)sector_index * KEYBOARD_OUTER_SECTOR_SPAN_DEG;
        float raw_end = raw_start - KEYBOARD_OUTER_SECTOR_SPAN_DEG;
        float start_deg = raw_start - half_gap;
        float end_deg = raw_end + half_gap;
        float mid_deg = (raw_start + raw_end) * 0.5f;

        bool is_active = (sector_index == controller->active_sector_index);
        float radius_in = is_active ? (KEYBOARD_OUTER_INNER_RADIUS - KEYBOARD_OUTER_PULL_IN_PX)
                                    : KEYBOARD_OUTER_INNER_RADIUS;
        float radius_out = is_active ? (KEYBOARD_OUTER_OUTER_RADIUS - KEYBOARD_OUTER_PULL_IN_PX)
                                     : KEYBOARD_OUTER_OUTER_RADIUS;

        uint32_t fill_color = is_active ? palette->signal_highlight : palette->surface;
        float fill_alpha = is_active ? 1.0f : (is_dark ? 0.78f : 0.84f);
        render_draw_annular_wedge_fast(surface, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y,
                                       radius_in, radius_out, end_deg * DEG_TO_RAD_FACTOR,
                                       start_deg * DEG_TO_RAD_FACTOR, fill_color, fill_alpha);

        uint32_t edge_color = is_active ? palette->signal_highlight : palette->hairline_strong;
        render_draw_arc_aa(surface, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y, radius_out,
                           1.1f, end_deg * DEG_TO_RAD_FACTOR, start_deg * DEG_TO_RAD_FACTOR,
                           edge_color, 1.0f);
        render_draw_arc_aa(surface, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y, radius_in,
                           1.1f, end_deg * DEG_TO_RAD_FACTOR, start_deg * DEG_TO_RAD_FACTOR,
                           edge_color, 1.0f);

        const char *raw_label = keyboard_get_sector_label(controller->page, sector_index);
        char display_label[8];
        snprintf(display_label, sizeof(display_label), "%s", raw_label);
        if (controller->page == KEYBOARD_PAGE_ABC &&
            controller->shift_state == KEYBOARD_SHIFT_LOWER) {
            for (size_t char_index = 0u; display_label[char_index] != '\0'; char_index++) {
                display_label[char_index] = (char)tolower((unsigned char)display_label[char_index]);
            }
        }

        float label_x = 0.0f;
        float label_y = 0.0f;
        polar_coords(KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y,
                     (radius_in + radius_out) * 0.5f, mid_deg, &label_x, &label_y);
        render_draw_text_alpha(
            surface, FONT_STYLE_MONO_11, display_label, label_x, label_y, TEXT_ALIGN_CENTER,
            TEXT_BASELINE_MIDDLE,
            is_active ? palette->signal_highlight_ink : palette->ink_primary, 1.0f);
    }
}

static void draw_resting_center_iris(const struct framebuffer_surface *surface,
                                     const struct keyboard_controller *controller,
                                     const struct appearance_palette *palette, bool is_dark) {
    struct quadrant_spec {
        enum keyboard_utility_id id;
        float start_deg;
        float end_deg;
        bool active_highlight;
    };
    struct quadrant_spec quadrants[4] = {
        {KEYBOARD_UTIL_MODE, 184.0f, 266.0f, false},
        {KEYBOARD_UTIL_SHIFT, 274.0f, 356.0f,
         (controller->page == KEYBOARD_PAGE_ABC)
             ? (controller->shift_state != KEYBOARD_SHIFT_LOWER)
             : (controller->page == KEYBOARD_PAGE_SYM)},
        {KEYBOARD_UTIL_SPACE, 94.0f, 176.0f, false},
        {KEYBOARD_UTIL_BKSP, 4.0f, 86.0f, false},
    };

    for (uint32_t quadrant_index = 0u; quadrant_index < 4u; quadrant_index++) {
        const struct quadrant_spec *quad = &quadrants[quadrant_index];
        bool is_pressed = (controller->pressed_utility == quad->id);
        uint32_t fill_color = palette->surface;
        float fill_alpha = is_dark ? 0.78f : 0.84f;
        if (is_pressed) {
            fill_color = palette->signal_highlight;
            fill_alpha = 1.0f;
        } else if (quad->active_highlight) {
            fill_color = palette->signal_highlight;
            fill_alpha = 0.18f;
        }
        render_draw_annular_wedge_fast(surface, KEYBOARD_UTILITY_CENTER_X,
                                       KEYBOARD_UTILITY_CENTER_Y, KEYBOARD_UTILITY_INNER_RADIUS,
                                       KEYBOARD_UTILITY_OUTER_RADIUS,
                                       quad->start_deg * DEG_TO_RAD_FACTOR,
                                       quad->end_deg * DEG_TO_RAD_FACTOR, fill_color, fill_alpha);

        uint32_t stroke_color =
            (is_pressed || quad->active_highlight) ? palette->signal_highlight : palette->hairline_strong;
        render_draw_arc_aa(surface, KEYBOARD_UTILITY_CENTER_X, KEYBOARD_UTILITY_CENTER_Y,
                           KEYBOARD_UTILITY_OUTER_RADIUS, 1.2f,
                           quad->start_deg * DEG_TO_RAD_FACTOR, quad->end_deg * DEG_TO_RAD_FACTOR,
                           stroke_color, 1.0f);

        float label_x = 0.0f;
        float label_y = 0.0f;
        polar_coords(KEYBOARD_UTILITY_CENTER_X, KEYBOARD_UTILITY_CENTER_Y,
                     (KEYBOARD_UTILITY_INNER_RADIUS + KEYBOARD_UTILITY_OUTER_RADIUS) * 0.5f,
                     (quad->start_deg + quad->end_deg) * 0.5f, &label_x, &label_y);

        uint32_t ink_color =
            is_pressed ? palette->signal_highlight_ink : palette->ink_primary;

        if (quad->id == KEYBOARD_UTIL_SHIFT && controller->page == KEYBOARD_PAGE_ABC) {
            uint32_t shift_ink = is_pressed
                                     ? palette->signal_highlight_ink
                                     : ((controller->shift_state != KEYBOARD_SHIFT_LOWER)
                                            ? palette->signal_highlight
                                            : palette->ink_primary);
            draw_shift_arrow_glyph(surface, label_x, label_y, controller->shift_state, shift_ink,
                                   1.0f);
        } else if (quad->id == KEYBOARD_UTIL_SPACE) {
            draw_space_glyph(surface, label_x, label_y, ink_color, 1.0f);
        } else if (quad->id == KEYBOARD_UTIL_BKSP) {
            draw_backspace_glyph(surface, label_x, label_y, ink_color, 1.0f);
        } else {
            const char *active_label = NULL;
            const char *next_label = NULL;
            if (quad->id == KEYBOARD_UTIL_MODE) {
                active_label = (controller->page == KEYBOARD_PAGE_ABC) ? "ABC" : "123";
                next_label = (controller->page == KEYBOARD_PAGE_ABC) ? "123" : "ABC";
            } else {
                active_label = (controller->page == KEYBOARD_PAGE_NUM) ? "123" : "#+=";
                next_label = (controller->page == KEYBOARD_PAGE_NUM) ? "#+=" : "123";
            }
            render_draw_text_alpha(surface, FONT_STYLE_MONO_11, active_label, label_x,
                                   label_y - 5.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                                   ink_color, 1.0f);
            render_draw_text_alpha(surface, FONT_STYLE_MONO_8, next_label, label_x, label_y + 8.0f,
                                   TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                                   is_pressed ? palette->signal_highlight_ink : palette->telemetry_cyan,
                                   0.82f);
        }
    }

    /* Center Confirm Octagon */
    bool confirm_ready = controller->status.is_valid;
    bool confirm_pressed = (controller->pressed_utility == KEYBOARD_UTIL_CONFIRM);
    uint32_t confirm_fill = confirm_ready ? palette->signal_highlight : palette->surface;
    float confirm_alpha = confirm_ready ? 1.0f : (confirm_pressed ? 0.92f : (is_dark ? 0.78f : 0.84f));
    uint32_t confirm_stroke = confirm_ready ? palette->signal_highlight : palette->hairline_strong;
    uint32_t confirm_ink =
        confirm_ready ? palette->signal_highlight_ink : palette->ink_secondary;

    float oct_size = KEYBOARD_CONFIRM_RADIUS * 2.0f;
    render_draw_chamfer_plate_filled_aa(
        surface, KEYBOARD_UTILITY_CENTER_X - KEYBOARD_CONFIRM_RADIUS,
        KEYBOARD_UTILITY_CENTER_Y - KEYBOARD_CONFIRM_RADIUS, oct_size, oct_size, 10.0f,
        confirm_fill, confirm_alpha);
    render_draw_chamfer_plate_stroked_aa(
        surface, KEYBOARD_UTILITY_CENTER_X - KEYBOARD_CONFIRM_RADIUS,
        KEYBOARD_UTILITY_CENTER_Y - KEYBOARD_CONFIRM_RADIUS, oct_size, oct_size, 10.0f,
        confirm_ready ? 1.8f : 1.2f, confirm_stroke, 1.0f);

    render_draw_line_aa(surface, KEYBOARD_UTILITY_CENTER_X - 9.0f, KEYBOARD_UTILITY_CENTER_Y + 1.0f,
                        KEYBOARD_UTILITY_CENTER_X - 2.0f, KEYBOARD_UTILITY_CENTER_Y + 8.0f, 3.0f,
                        confirm_ink, 1.0f);
    render_draw_line_aa(surface, KEYBOARD_UTILITY_CENTER_X - 2.0f, KEYBOARD_UTILITY_CENTER_Y + 8.0f,
                        KEYBOARD_UTILITY_CENTER_X + 10.0f, KEYBOARD_UTILITY_CENTER_Y - 7.0f, 3.0f,
                        confirm_ink, 1.0f);
}

static void draw_active_bloom(const struct framebuffer_surface *surface,
                              const struct keyboard_controller *controller,
                              const struct appearance_palette *palette, bool is_dark) {
    char bloom_keys[4][8];
    uint32_t key_count = keyboard_get_bloom_keys(controller, bloom_keys);
    struct keyboard_rect rects[4];
    uint32_t rect_count = keyboard_get_bloom_rects(key_count, rects);

    for (uint32_t key_index = 0u; key_index < rect_count; key_index++) {
        const struct keyboard_rect *rect = &rects[key_index];
        bool is_hovered = ((int32_t)key_index == controller->hovered_key_index);
        uint32_t fill_color = is_hovered ? palette->signal_highlight : palette->surface;
        float fill_alpha = is_hovered ? 1.0f : (is_dark ? 0.88f : 0.90f);
        uint32_t stroke_color = is_hovered ? palette->signal_highlight : palette->hairline_strong;

        render_draw_chamfer_plate_filled_aa(surface, rect->x, rect->y, rect->width, rect->height,
                                            9.0f, fill_color, fill_alpha);
        if (!is_hovered) {
            render_draw_line_fast(surface, rect->x + 10.0f, rect->y + 4.0f,
                                  rect->x + rect->width - 10.0f, rect->y + 4.0f, 0xFFFFFFFFu,
                                  is_dark ? 0.08f : 0.32f);
        }
        render_draw_chamfer_plate_stroked_aa(surface, rect->x, rect->y, rect->width, rect->height,
                                             9.0f, is_hovered ? 2.0f : 1.2f, stroke_color, 1.0f);
        if (is_hovered) {
            render_draw_rect_corner_brackets(surface, rect->x - 2.0f, rect->y - 2.0f,
                                             rect->width + 4.0f, rect->height + 4.0f, 7.0f, 1.8f,
                                             palette->signal_highlight, 1.0f);
        }

        if (controller->diacritic_base_letter == '\0' && controller->page == KEYBOARD_PAGE_ABC &&
            bloom_keys[key_index][0] != '\0') {
            char upper_letter = (char)toupper((unsigned char)bloom_keys[key_index][0]);
            if (keyboard_has_diacritics(upper_letter)) {
                render_draw_filled_rect_alpha(
                    surface, rect->x + rect->width - 11.0f, rect->y + 7.0f, 3.5f, 3.5f,
                    is_hovered ? palette->signal_highlight_ink : palette->telemetry_cyan, 1.0f);
            }
        }

        render_draw_text_alpha(
            surface, FONT_STYLE_DISPLAY_22, bloom_keys[key_index], rect->x + rect->width * 0.5f,
            rect->y + rect->height * 0.5f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
            is_hovered ? palette->signal_highlight_ink : palette->ink_primary, 1.0f);
    }
}

void render_draw_keyboard_frame(const struct framebuffer_surface *surface,
                                const struct keyboard_controller *controller,
                                enum appearance_mode appearance_mode) {
    if (surface == NULL || surface->pixels == NULL || controller == NULL) {
        return;
    }

    const struct appearance_palette *palette = theme_get_palette(appearance_mode);
    bool is_dark = (appearance_mode == APPEARANCE_MODE_DARK);
    render_fill_canvas(surface, palette->canvas);

    render_draw_optical_matrix_ambient(surface, controller->elapsed_seconds,
                                       controller->transition_flash, controller->quadrant_flashes,
                                       palette, is_dark);

    /* Subtle elliptical caustic center glow behind Confirm spindle */
    render_draw_filled_ellipse_aa(surface, KEYBOARD_UTILITY_CENTER_X, KEYBOARD_UTILITY_CENTER_Y,
                                  82.0f, 66.0f, 0.0f, palette->signal_highlight,
                                  is_dark ? 0.055f : 0.065f);

    /* Top 48-tick perimeter accents */
    for (uint32_t tick_index = 0u; tick_index < 48u; tick_index++) {
        float tick_deg = -90.0f + (float)tick_index * 7.5f;
        if (tick_deg > -28.0f && tick_deg < 208.0f) {
            continue;
        }
        bool is_major = (tick_index % 6u == 0u);
        float inner_x = 0.0f, inner_y = 0.0f, outer_x = 0.0f, outer_y = 0.0f;
        polar_coords(KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y, is_major ? 164.0f : 168.0f,
                     tick_deg, &inner_x, &inner_y);
        polar_coords(KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y, 173.0f, tick_deg, &outer_x,
                     &outer_y);
        render_draw_line_aa(surface, inner_x, inner_y, outer_x, outer_y, is_major ? 1.5f : 1.0f,
                            is_major ? palette->hairline_strong : palette->hairline, 1.0f);
    }

    draw_top_dome(surface, controller, palette, is_dark);
    draw_outer_sectors(surface, controller, palette, is_dark);

    bool bloom_open = (controller->active_sector_index >= 0) &&
                      (controller->interaction_state == KEYBOARD_STATE_RIM_GLIDE ||
                       controller->interaction_state == KEYBOARD_STATE_SLIDE_HOVER ||
                       controller->interaction_state == KEYBOARD_STATE_STICKY_BLOOM ||
                       controller->interaction_state == KEYBOARD_STATE_ACCENT_BLOOM);
    if (bloom_open) {
        draw_active_bloom(surface, controller, palette, is_dark);
    } else {
        draw_resting_center_iris(surface, controller, palette, is_dark);
    }

    if (controller->interaction_state == KEYBOARD_STATE_BACK_SWIPE &&
        controller->back_swipe_progress > 0.02f) {
        float half_span_rad = (22.0f * controller->back_swipe_progress) * DEG_TO_RAD_FACTOR;
        uint32_t swipe_color =
            (controller->back_swipe_progress >= KEYBOARD_BACK_SWIPE_COMMIT_RATIO)
                ? palette->signal_alert
                : palette->signal_highlight;
        render_draw_arc_aa(surface, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y, 171.0f, 4.2f,
                           HALF_CIRCLE_RADIANS - half_span_rad,
                           HALF_CIRCLE_RADIANS + half_span_rad, swipe_color, 1.0f);
    }

    if (controller->toast_active && controller->toast_text[0] != '\0') {
        render_draw_chamfer_plate_filled_aa(surface, 96.0f, 314.0f, 168.0f, 24.0f, 6.0f,
                                            palette->surface, 0.94f);
        render_draw_chamfer_plate_stroked_aa(surface, 96.0f, 314.0f, 168.0f, 24.0f, 6.0f, 1.2f,
                                             palette->signal_alert, 1.0f);
        render_draw_text_alpha(surface, FONT_STYLE_MONO_9, controller->toast_text, 180.0f, 326.0f,
                               TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_primary, 1.0f);
    }
}
