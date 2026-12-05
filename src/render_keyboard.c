#include "render_keyboard.h"

#include "font_atlas.h"
#include "render_primitives.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define DEG_TO_RAD_FACTOR (3.14159265359f / 180.0f)
#define KEYBOARD_PI 3.14159265359f
#define UTF8_CONTINUATION_TEST_MASK 0xC0u /* binary 1100 0000: tests top 2 UTF-8 bits */
#define UTF8_CONTINUATION_TAG 0x80u       /* binary 1000 0000: matches 10xx xxxx continuation byte */

#define SWITCH_TAPE_PITCH_X 36.0f
#define SWITCH_TAPE_PITCH_Y 32.0f
#define SWITCH_TAPE_CAP_WIDTH 22.0f
#define SWITCH_TAPE_CAP_HEIGHT 15.0f
#define SWITCH_TAPE_FACE_ALPHA 0.39375f
#define SWITCH_TAPE_OUTLINE_ALPHA 0.515625f
#define SWITCH_TAPE_ORIGIN_Y 116.0f
#define SWITCH_TAPE_ROWS 5
#define SWITCH_TAPE_COLS 13
#define SWITCH_TAPE_FEATHER_INNER_RADIUS 140.0f
#define SWITCH_TAPE_FEATHER_OUTER_RADIUS 168.0f

#define TOP_DOME_DIVIDER_Y 103.0f
#define MICRO_OLED_LEFT_X 70.0f
#define MICRO_OLED_TOP_Y 45.0f
#define KEYBOARD_LETTER_GAP_PX 2
#define TEXT_FIELD_LEFT_INSET_PX 16
#define CARET_LOOKAHEAD_PX 18.0f
#define MICRO_OLED_WIDTH 220.0f
#define MICRO_OLED_HEIGHT 36.0f

static void draw_midpoint_circle_1px(const struct framebuffer_surface *surface, float center_x,
                                     float center_y, int32_t radius_px, uint32_t color,
                                     float alpha) {
    if (surface == NULL || radius_px <= 0 || alpha <= ALPHA_VISIBILITY_THRESHOLD) {
        return;
    }
    int32_t center_px_x = (int32_t)lroundf(center_x);
    int32_t center_px_y = (int32_t)lroundf(center_y);
    uint8_t alpha_byte = (uint8_t)lroundf(render_clamp_f32(alpha, 0.0f, 1.0f) * 255.0f);
    int32_t offset_x = radius_px;
    int32_t offset_y = 0;
    int32_t decision = 1 - radius_px;

    while (offset_x >= offset_y) {
        render_blend_pixel(surface, center_px_x + offset_x, center_px_y + offset_y, color, alpha_byte);
        render_blend_pixel(surface, center_px_x + offset_y, center_px_y + offset_x, color, alpha_byte);
        render_blend_pixel(surface, center_px_x - offset_y, center_px_y + offset_x, color, alpha_byte);
        render_blend_pixel(surface, center_px_x - offset_x, center_px_y + offset_y, color, alpha_byte);
        render_blend_pixel(surface, center_px_x - offset_x, center_px_y - offset_y, color, alpha_byte);
        render_blend_pixel(surface, center_px_x - offset_y, center_px_y - offset_x, color, alpha_byte);
        render_blend_pixel(surface, center_px_x + offset_y, center_px_y - offset_x, color, alpha_byte);
        render_blend_pixel(surface, center_px_x + offset_x, center_px_y - offset_y, color, alpha_byte);
        offset_y++;
        if (decision < 0) {
            decision += 2 * offset_y + 1;
        } else {
            offset_x--;
            decision += 2 * (offset_y - offset_x) + 1;
        }
    }
}

/* Cover only the two neighboring pixels along the minor axis of a one-pixel stroke. */
static void draw_outline(const struct framebuffer_surface *surface, float start_x, float start_y,
                         float end_x, float end_y, uint32_t color, float alpha) {
    bool steep = fabsf(end_y - start_y) > fabsf(end_x - start_x);
    float start = steep ? start_y : start_x;
    float end = steep ? end_y : end_x;
    float minor_start = steep ? start_x : start_y;
    float minor_end = steep ? end_x : end_y;
    if (start > end) {
        float swap = start;
        start = end;
        end = swap;
        swap = minor_start;
        minor_start = minor_end;
        minor_end = swap;
    }
    if (end <= start) {
        return;
    }
    const int32_t subpixels = 256;
    float slope = (minor_end - minor_start) / (end - start);
    int32_t first = (int32_t)ceilf(start);
    int32_t last = (int32_t)ceilf(end);
    int32_t position = (int32_t)lroundf((minor_start + (first - start) * slope) * subpixels);
    int32_t step = (int32_t)lroundf(slope * subpixels);
    int32_t opacity = (int32_t)lroundf(alpha * 255);
    for (int32_t major = first; major < last; major++, position += step) {
        int32_t minor = position >> 8;
        int32_t fraction = position - minor * subpixels;
        uint8_t neighbor = (uint8_t)((opacity * fraction + subpixels / 2) / subpixels);
        render_blend_pixel(surface, steep ? minor : major, steep ? major : minor, color, opacity - neighbor);
        render_blend_pixel(surface, steep ? minor + 1 : major, steep ? major : minor + 1, color, neighbor);
    }
}

static void draw_keycap(const struct framebuffer_surface *surface, float left, float base_top,
                        float lift, const struct appearance_palette *palette, float feather) {
    float right = left + SWITCH_TAPE_CAP_WIDTH;
    float top = base_top - lift;
    float face_bottom = top + SWITCH_TAPE_CAP_HEIGHT;
    float base_bottom = base_top + SWITCH_TAPE_CAP_HEIGHT;
    float alpha = SWITCH_TAPE_OUTLINE_ALPHA * feather;
    render_draw_filled_rect_alpha(surface, left, top, SWITCH_TAPE_CAP_WIDTH, SWITCH_TAPE_CAP_HEIGHT,
                                  palette->surface, SWITCH_TAPE_FACE_ALPHA * feather);
    draw_outline(surface, left, top, right, top, palette->hairline_strong, alpha);
    draw_outline(surface, left, top, left, base_bottom, palette->hairline_strong, alpha);
    draw_outline(surface, right, top, right, base_bottom, palette->hairline_strong, alpha);
    draw_outline(surface, left, face_bottom, right, face_bottom, palette->hairline_strong, alpha);
    /* Fade in each exposed edge as the face clears it, including on a mid-lift reversal. */
    if (lift > 0.0f) {
        draw_outline(surface, left, base_bottom, right, base_bottom, palette->hairline_strong,
                     alpha * fminf(1.0f, lift));
    }
    float collar_alpha = render_clamp_f32((lift - KEYBOARD_SHIFT_LIFT_PX) /
                                          (KEYBOARD_CAPS_LIFT_PX - KEYBOARD_SHIFT_LIFT_PX), 0, 1);
    if (collar_alpha > 0.0f) {
        float middle = face_bottom + lift * 0.5f;
        draw_outline(surface, left + 1, middle, right - 1, middle, palette->telemetry_cyan,
                     alpha * collar_alpha);
    }
}

static void draw_switch_tape_background(const struct framebuffer_surface *surface,
                                        const struct keyboard_controller *controller,
                                        const struct appearance_palette *palette) {
    render_fill_canvas(surface, palette->canvas);

    float carriage_position = controller->background_carriage_position;
    float whole_shift = floorf(carriage_position);
    float fractional_shift = carriage_position - whole_shift;
    float scroll_offset_x = -fractional_shift * SWITCH_TAPE_PITCH_X;
    float finger_press = render_clamp_f32(controller->background_finger_press, 0.0f, 1.0f);
    float pointer_px_x = (float)controller->pointer_current_x;
    float pointer_px_y = (float)controller->pointer_current_y;

    for (int32_t row_index = 0; row_index < SWITCH_TAPE_ROWS; row_index++) {
        float row_y = SWITCH_TAPE_ORIGIN_Y + (float)row_index * SWITCH_TAPE_PITCH_Y;
        for (int32_t column_index = -1; column_index < SWITCH_TAPE_COLS - 1; column_index++) {
            float tile_center_x = 180.0f + ((float)column_index - 5.0f) * SWITCH_TAPE_PITCH_X + scroll_offset_x;
            float delta_center_x = tile_center_x - KEYBOARD_DIAL_CENTER_X;
            float delta_center_y = row_y - KEYBOARD_DIAL_CENTER_Y;
            float radial_dist = sqrtf(delta_center_x * delta_center_x + delta_center_y * delta_center_y);
            if (radial_dist > SWITCH_TAPE_FEATHER_OUTER_RADIUS) {
                continue;
            }
            float feather_alpha = 1.0f;
            if (radial_dist > SWITCH_TAPE_FEATHER_INNER_RADIUS) {
                feather_alpha = 1.0f - (radial_dist - SWITCH_TAPE_FEATHER_INNER_RADIUS) /
                                           (SWITCH_TAPE_FEATHER_OUTER_RADIUS -
                                            SWITCH_TAPE_FEATHER_INNER_RADIUS);
            }
            if (feather_alpha <= 0.04f) {
                continue;
            }

            float cap_left_x = tile_center_x - SWITCH_TAPE_CAP_WIDTH * 0.5f;
            float cap_top_y = row_y - SWITCH_TAPE_CAP_HEIGHT * 0.5f;

            /* Subtle z-depression near active pointer */
            float depression_px = 0.0f;
            if (finger_press > 0.02f) {
                float pointer_dx = tile_center_x - pointer_px_x;
                float pointer_dy = row_y - pointer_px_y;
                float pointer_dist_sq = pointer_dx * pointer_dx + pointer_dy * pointer_dy;
                if (pointer_dist_sq < 2500.0f) {
                    depression_px = (1.0f - pointer_dist_sq / 2500.0f) * 2.2f * finger_press;
                }
            }

            draw_keycap(surface, cap_left_x, cap_top_y + depression_px,
                        controller->background_keycap_lift, palette, feather_alpha);
        }
    }
}

static void draw_orbital_rim_ticks(const struct framebuffer_surface *surface,
                                   const struct keyboard_controller *controller,
                                   const struct appearance_palette *palette) {
    float visible_ratio = render_clamp_f32(controller->entry_progress, 0.15f, 1.0f);
    render_draw_perimeter_ticks(surface, 48u, 171.0f, 176.0f, visible_ratio, palette, 0.52f);
}

static size_t build_display_text(const struct keyboard_controller *controller,
                                 char display_text[KEYBOARD_TEXT_CAPACITY]) {
    size_t byte_offset = 0u;
    size_t display_length = 0u;
    size_t cursor_offset = 0u;
    for (size_t codepoint = 0u; controller->text[byte_offset]; codepoint++) {
        size_t start = byte_offset++;
        while (((uint8_t)controller->text[byte_offset] & UTF8_CONTINUATION_TEST_MASK) ==
               UTF8_CONTINUATION_TAG) {
            byte_offset++;
        }
        bool reveal = controller->password_reveal_remaining_seconds > 0.0f &&
                      codepoint == controller->password_reveal_codepoint_index;
        if (controller->mask_password && !controller->password_revealed && !reveal) {
            display_text[display_length++] = '*';
        } else {
            size_t length = byte_offset - start;
            memcpy(display_text + display_length, controller->text + start, length);
            display_length += length;
        }
        if (codepoint < controller->cursor_codepoint_index) {
            cursor_offset = display_length;
        }
    }
    display_text[display_length] = '\0';
    return cursor_offset;
}

static int32_t letter_advance(const struct bitmap_glyph *glyph) {
    /* The atlas crops each bitmap to its ink. Preserve whitespace advances. */
    return glyph->width ? glyph->width + KEYBOARD_LETTER_GAP_PX : glyph->advance_x;
}

static int32_t keyboard_text_width(enum font_style_id style, const char *text) {
    const struct bitmap_font *font = font_atlas_get(style);
    int32_t width = 0;
    for (size_t offset = 0; text[offset];) {
        const struct bitmap_glyph *glyph = font_atlas_lookup_glyph(font, font_atlas_decode_utf8_next(text, &offset));
        if (glyph) {
            width += letter_advance(glyph);
        }
    }
    return width;
}

static void draw_letters(const struct framebuffer_surface *surface, enum font_style_id style,
                         const char *text, float left, float baseline, float right,
                         uint32_t ink, float alpha) {
    const struct bitmap_font *font = font_atlas_get(style);
    for (size_t offset = 0; text[offset];) {
        size_t start = offset;
        const struct bitmap_glyph *glyph = font_atlas_lookup_glyph(font, font_atlas_decode_utf8_next(text, &offset));
        if (!glyph) {
            continue;
        }
        if (left + glyph->width > right) {
            break;
        }
        if (glyph->width) {
            char letter[5] = {0};
            memcpy(letter, text + start, offset - start);
            render_draw_text_clipped_alpha(surface, style, letter, left - glyph->offset_x, baseline,
                                           TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE, 0,
                                           (int32_t)right, ink, alpha);
        }
        left += letter_advance(glyph);
    }
}

static void draw_label(const struct framebuffer_surface *surface, enum font_style_id style,
                       const char *text, float center_x, float baseline, uint32_t ink, float alpha) {
    int32_t width = keyboard_text_width(style, text) - KEYBOARD_LETTER_GAP_PX;
    draw_letters(surface, style, text, roundf(center_x - width * 0.5f), baseline, 360, ink, alpha);
}

static void draw_edit_text(const struct framebuffer_surface *surface,
                           const struct keyboard_controller *controller,
                           const struct appearance_palette *palette, float left, float right,
                           uint32_t ink) {
    char display_text[KEYBOARD_TEXT_CAPACITY + 1] = {0};
    size_t cursor_offset = build_display_text(controller, display_text);
    char keys[4][8];
    const char *preview = NULL;
    if (controller->hovered_key_index >= 0 &&
        (uint32_t)controller->hovered_key_index < keyboard_get_bloom_keys(controller, keys)) {
        preview = keys[controller->hovered_key_index];
    }
    bool at_tail = display_text[cursor_offset] == '\0';
    bool show_placeholder = display_text[0] == '\0' && !preview;
    char suffix_start = display_text[cursor_offset];
    display_text[cursor_offset] = '\0';
    float cursor_width = preview ? 14.0f : (at_tail ? 8.0f : 2.0f);
    int32_t prefix_width = keyboard_text_width(FONT_STYLE_MONO_13, display_text);
    /* Pan by whole glyphs so clipping cannot turn the leading M into a V. */
    float available = right - left - CARET_LOOKAHEAD_PX - (preview ? cursor_width : 0);
    size_t first_visible = 0;
    while (prefix_width > available && display_text[first_visible]) {
        const struct bitmap_glyph *glyph = font_atlas_lookup_glyph(font_atlas_get(FONT_STYLE_MONO_13),
            font_atlas_decode_utf8_next(display_text, &first_visible));
        if (glyph) {
            prefix_width -= letter_advance(glyph);
        }
    }
    float cursor_x = left + prefix_width;
    float baseline = MICRO_OLED_TOP_Y + MICRO_OLED_HEIGHT * 0.5f;
    draw_letters(surface, FONT_STYLE_MONO_13, display_text + first_visible, left, baseline, right, ink, 1);
    display_text[cursor_offset] = suffix_start;
    const char *suffix = show_placeholder ? controller->placeholder : display_text + cursor_offset;
    draw_letters(surface, FONT_STYLE_MONO_13, suffix, cursor_x + cursor_width + 2, baseline, right, ink,
                      show_placeholder ? 0.6f : 1.0f);
    bool scrubbing = controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB;
    if (preview || scrubbing || fmodf(controller->elapsed_seconds, 1.0f) < 0.65f) {
        render_draw_filled_rect_alpha(surface, cursor_x, baseline - 9.0f, cursor_width, 18.0f,
                                      scrubbing ? palette->telemetry_cyan : palette->signal_highlight, 1.0f);
        if (preview) {
            draw_label(surface, FONT_STYLE_MONO_13, preview, cursor_x + cursor_width * 0.5f,
                                   baseline, palette->signal_highlight_ink, 1.0f);
        }
    }
}

static void draw_top_dome(const struct framebuffer_surface *surface,
                          const struct keyboard_controller *controller,
                          const struct appearance_palette *palette) {
    float jitter_offset_x = 0.0f;
    if (controller->jitter_remaining_seconds > 0.0f) {
        float ratio = render_clamp_f32(
            controller->jitter_remaining_seconds / KEYBOARD_JITTER_DURATION_SECONDS, 0.0f, 1.0f);
        jitter_offset_x = sinf(ratio * 5.0f * KEYBOARD_PI) * 4.0f * ratio;
    }

    bool alert_active = controller->status.is_alert || controller->toast_active ||
                        controller->jitter_remaining_seconds > 0.0f;
    bool deleting = controller->background_strike_direction < 0 && controller->background_strike_impulse > 0.0f;
    uint32_t divider_color = deleting || alert_active ? palette->signal_alert : palette->hairline_strong;
    render_draw_line_fast(surface, 58, TOP_DOME_DIVIDER_Y, 302, TOP_DOME_DIVIDER_Y, divider_color, 1.0f);
    for (int32_t column = 58; column <= 302; column += 244) {
        render_draw_line_fast(surface, column, 100, column, 106,
                              deleting ? palette->signal_alert : palette->telemetry_cyan, 1.0f);
    }
    for (int32_t column = 168; column < 192; column += 7) {
        render_draw_filled_rect_alpha(surface, column, 102, 5, 3, divider_color, 1.0f);
    }
    const char *title = controller->title[0] ? controller->title : "TEXT INPUT";
    const float title_width = fminf(152, keyboard_text_width(FONT_STYLE_MONO_9, title) -
                                            KEYBOARD_LETTER_GAP_PX);
    const float title_left = roundf(KEYBOARD_DIAL_CENTER_X - title_width * 0.5f);
    const float title_right = title_left + title_width;
    render_draw_filled_rect_alpha(surface, title_left - 8, 28, 3, 4, palette->telemetry_cyan, 1);
    render_draw_filled_rect_alpha(surface, title_right + 5, 30, 4, 1, palette->hairline_strong, 1);
    draw_letters(surface, FONT_STYLE_MONO_9, title, title_left, 30, title_right, palette->ink_secondary, 1);

    /* Micro-OLED text cavity */
    float box_left_x = MICRO_OLED_LEFT_X + jitter_offset_x;
    float box_top_y = MICRO_OLED_TOP_Y;
    render_draw_chamfer_plate_filled_aa(surface, box_left_x, box_top_y, MICRO_OLED_WIDTH,
                                        MICRO_OLED_HEIGHT, 6.0f, palette->surface, 0.94f);
    render_draw_chamfer_plate_stroked_aa(surface, box_left_x, box_top_y, MICRO_OLED_WIDTH,
                                         MICRO_OLED_HEIGHT, 6.0f, 1.0f,
                                         alert_active ? palette->signal_alert : palette->hairline_strong,
                                         0.90f);
    render_draw_rect_corner_brackets(surface, box_left_x, box_top_y, MICRO_OLED_WIDTH,
                                     MICRO_OLED_HEIGHT, 6.0f, 1.2f,
                                     controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB
                                         ? palette->telemetry_cyan
                                         : palette->ink_secondary,
                                     0.85f);

    bool light_mode = palette == theme_get_palette(APPEARANCE_MODE_LIGHT);
    uint32_t cavity = light_mode ? palette->ink_primary : palette->canvas;
    uint32_t ink = light_mode ? palette->canvas : palette->ink_primary;
    render_draw_chamfer_plate_filled_aa(surface, box_left_x + 3, box_top_y + 3, MICRO_OLED_WIDTH - 6,
                                        MICRO_OLED_HEIGHT - 6, 4, cavity, 1);
    uint32_t strip = alert_active ? palette->signal_alert : palette->hairline_strong;
    if (!alert_active && controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB) {
        strip = palette->telemetry_cyan;
    } else if (!alert_active && controller->hovered_key_index >= 0) {
        strip = palette->signal_highlight;
    }
    render_draw_filled_rect_alpha(surface, box_left_x + 6, box_top_y + 7, 3, MICRO_OLED_HEIGHT - 14, strip, 1);

    /* Password SHOW / HIDE chip */
    float text_clip_right_x = box_left_x + MICRO_OLED_WIDTH - 10.0f;
    if (controller->mask_password) {
        float chip_left_x = box_left_x + MICRO_OLED_WIDTH - 44.0f;
        float chip_top_y = box_top_y + 7.0f;
        render_draw_filled_rect_alpha(surface, chip_left_x, chip_top_y, 36.0f, 22.0f,
                                      palette->canvas, 0.85f);
        render_draw_stroked_rect_alpha(surface, chip_left_x, chip_top_y, 36.0f, 22.0f, 1.0f,
                                       palette->hairline_strong, 0.9f);
        draw_label(surface, FONT_STYLE_MONO_9,
                               controller->password_revealed ? "HIDE" : "SHOW",
                               chip_left_x + 18.0f, chip_top_y + 11.0f, palette->telemetry_cyan, 0.95f);
        text_clip_right_x = chip_left_x - 6.0f;
    }

    draw_edit_text(surface, controller, palette, box_left_x + TEXT_FIELD_LEFT_INSET_PX, text_clip_right_x, ink);

    /* Top telemetry strip (alerts render here, never bottom toasts) */
    if (controller->toast_active || controller->status.is_alert) {
        const char *alert_message = controller->toast_active ? controller->toast_text
                                                         : controller->status.message;
        render_draw_hazard_stripe_band(surface, 66.0f, 85.0f, 34.0f, 12.0f,
                                       controller->elapsed_seconds * 12.0f, palette->signal_alert);
        render_draw_hazard_stripe_band(surface, 260.0f, 85.0f, 34.0f, 12.0f,
                                       controller->elapsed_seconds * 12.0f, palette->signal_alert);
        render_draw_filled_rect_alpha(surface, 102.0f, 84.0f, 156.0f, 14.0f, palette->signal_alert,
                                      0.95f);
        draw_label(surface, FONT_STYLE_MONO_9, alert_message, 180.0f, 91.0f,
                               palette->signal_alert_ink,
                               1.0f);
    } else if (controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB) {
        size_t total_codepoints = keyboard_utf8_codepoint_count(controller->text);
        char scrub_telemetry[48];
        snprintf(scrub_telemetry, sizeof(scrub_telemetry), "CURSOR // %02zu/%02zu",
                 controller->cursor_codepoint_index, total_codepoints);
        draw_label(surface, FONT_STYLE_MONO_9, scrub_telemetry, 180.0f, 92.0f,
                               palette->telemetry_cyan,
                               0.98f);
    } else {
        const char *status_message =
            controller->status.message[0] != '\0' ? controller->status.message : "READY";
        draw_label(surface, FONT_STYLE_MONO_9, status_message, 180.0f, 92.0f,
                               palette->ink_secondary,
                               0.88f);
    }
}

struct key_projection {
    float scale;
    float vertical_offset;
};

static struct key_projection project_key(float rest_height, float travel) {
    float height = rest_height * (1.0f - 0.82f * travel);
    return (struct key_projection){PERSPECTIVE_FOCAL_PX / (PERSPECTIVE_FOCAL_PX - height),
                                   -height * KEYBOARD_RELIEF_SLOPE};
}

static struct point_2d key_face_point(struct key_projection plane, float x, float y) {
    return (struct point_2d){
        KEYBOARD_DIAL_CENTER_X + (x - KEYBOARD_DIAL_CENTER_X) * plane.scale,
        KEYBOARD_DIAL_CENTER_Y + (y - KEYBOARD_DIAL_CENTER_Y + plane.vertical_offset) * plane.scale
    };
}

static void draw_key_wall(const struct framebuffer_surface *surface, struct point_2d start,
                          struct point_2d end, struct point_2d top_start, struct point_2d top_end,
                          const struct appearance_palette *palette) {
    float horizontal = end.x - start.x;
    float vertical = end.y - start.y;
    if (horizontal * (top_start.y - start.y) <= vertical * (top_start.x - start.x)) return;
    bool lit = horizontal < 0 && 15.0f * horizontal * horizontal > vertical * vertical;
    uint32_t color = lit ? palette->key_wall : palette->key_shadow;
    struct point_2d wall[] = {start, end, top_end, top_start};
    render_draw_filled_convex_polygon_fast(surface, wall, 4, color, 1);
}

static void draw_sector(const struct framebuffer_surface *surface, float center_x, float center_y,
                        float inner, float outer, float start, float end, uint32_t fill,
                        float opacity, uint32_t outline, float outline_opacity,
                        const struct key_projection *plane, const struct appearance_palette *palette) {
    /* Short chords keep the curve within a fraction of a pixel of the physical radius. */
    const float max_chord_radians = 0.10f;
    int32_t segments = (int32_t)ceilf((end - start) / max_chord_radians);
    float step = (end - start) / segments;
    float cosine_step = cosf(step), sine_step = sinf(step);
    float cosine = cosf(start), sine = sinf(start);
    for (int32_t segment = 0; segment < segments; segment++) {
        float next_cosine = cosine * cosine_step - sine * sine_step;
        float next_sine = sine * cosine_step + cosine * sine_step;
        struct point_2d corners[4] = {
            {center_x + inner * cosine, center_y + inner * sine},
            {center_x + outer * cosine, center_y + outer * sine},
            {center_x + outer * next_cosine, center_y + outer * next_sine},
            {center_x + inner * next_cosine, center_y + inner * next_sine}
        };
        if (plane) {
            struct point_2d top[4];
            for (size_t corner = 0; corner < 4; corner++) {
                top[corner] = key_face_point(*plane, corners[corner].x, corners[corner].y);
            }
            draw_key_wall(surface, corners[1], corners[2], top[1], top[2], palette);
            draw_key_wall(surface, corners[3], corners[0], top[3], top[0], palette);
            if (segment == 0) draw_key_wall(surface, corners[0], corners[1], top[0], top[1], palette);
            if (segment + 1 == segments) draw_key_wall(surface, corners[2], corners[3], top[2], top[3], palette);
            memcpy(corners, top, sizeof(corners));
        }
        render_draw_filled_convex_polygon_fast(surface, corners, 4, fill, opacity);
        draw_outline(surface, corners[0].x, corners[0].y, corners[3].x, corners[3].y, outline, outline_opacity);
        draw_outline(surface, corners[1].x, corners[1].y, corners[2].x, corners[2].y, outline, outline_opacity);
        if (segment == 0) {
            draw_outline(surface, corners[0].x, corners[0].y, corners[1].x, corners[1].y, outline, outline_opacity);
        }
        if (segment + 1 == segments) {
            draw_outline(surface, corners[2].x, corners[2].y, corners[3].x, corners[3].y, outline, outline_opacity);
        }
        cosine = next_cosine;
        sine = next_sine;
    }
}

static void draw_outer_sectors(const struct framebuffer_surface *surface,
                               const struct keyboard_controller *controller,
                               const struct appearance_palette *palette) {
    float half_gap = KEYBOARD_OUTER_SECTOR_GAP_DEG * 0.5f;
    float entry_pull = (1.0f - render_ease_out_cubic(controller->entry_progress)) * 18.0f;

    for (int32_t sector_index = 0; sector_index < (int32_t)KEYBOARD_SECTOR_COUNT; sector_index++) {
        float start_deg = KEYBOARD_OUTER_START_DEG -
                          (float)sector_index * KEYBOARD_OUTER_SECTOR_SPAN_DEG - half_gap;
        float end_deg = KEYBOARD_OUTER_START_DEG -
                        (float)(sector_index + 1) * KEYBOARD_OUTER_SECTOR_SPAN_DEG + half_gap;
        float start_rad = end_deg * DEG_TO_RAD_FACTOR;
        float end_rad = start_deg * DEG_TO_RAD_FACTOR;

        bool is_active = (controller->active_sector_index == sector_index);
        float inner_radius = KEYBOARD_OUTER_INNER_RADIUS + entry_pull -
                             (is_active ? KEYBOARD_OUTER_PULL_IN_PX : 0.0f);
        float outer_radius = inner_radius + KEYBOARD_OUTER_OUTER_RADIUS - KEYBOARD_OUTER_INNER_RADIUS;

        uint32_t fill_color = is_active ? palette->signal_highlight : palette->surface;
        uint32_t border_color = is_active ? palette->signal_highlight : palette->hairline_strong;
        struct key_projection plane = project_key(KEYBOARD_KEY_HEIGHT_PX, controller->sector_travel[sector_index]);
        draw_sector(surface, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y, inner_radius, outer_radius,
                    start_rad, end_rad, fill_color, 1, border_color, 1, &plane, palette);

        struct point_2d center = key_face_point(plane, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y);
        inner_radius *= plane.scale;
        outer_radius *= plane.scale;

        float mid_rad = ((start_deg + end_deg) * 0.5f) * DEG_TO_RAD_FACTOR;
        float label_radius = (inner_radius + outer_radius) * 0.5f;
        float label_x = center.x + label_radius * cosf(mid_rad);
        float label_y = center.y + label_radius * sinf(mid_rad);

        /* Detent notch on outer edge */
        float notch_outer_x = center.x + (outer_radius - 1.0f) * cosf(mid_rad);
        float notch_outer_y = center.y + (outer_radius - 1.0f) * sinf(mid_rad);
        float notch_inner_x = center.x + (outer_radius - 3.0f) * cosf(mid_rad);
        float notch_inner_y = center.y + (outer_radius - 3.0f) * sinf(mid_rad);
        render_draw_line_aa(surface, notch_outer_x, notch_outer_y, notch_inner_x, notch_inner_y, 1.3f, is_active ? palette->signal_highlight : palette->hairline_strong, 0.90f);

        const char *sector_label = keyboard_get_sector_label(controller->page, sector_index);
        draw_label(surface, FONT_STYLE_MONO_11, sector_label, label_x, label_y,
                               is_active ? palette->signal_highlight_ink : palette->ink_primary, 0.96f);

        if (is_active) {
            float tip_radius = inner_radius - 6.0f;
            float tip_x = center.x + tip_radius * cosf(mid_rad);
            float tip_y = center.y + tip_radius * sinf(mid_rad);
            float perp_x = -sinf(mid_rad) * 4.0f;
            float perp_y = cosf(mid_rad) * 4.0f;
            float base_x = center.x + (inner_radius - 1.0f) * cosf(mid_rad);
            float base_y = center.y + (inner_radius - 1.0f) * sinf(mid_rad);
            render_draw_line_aa(surface, tip_x, tip_y, base_x + perp_x, base_y + perp_y, 1.3f, palette->signal_highlight, 0.95f);
            render_draw_line_aa(surface, tip_x, tip_y, base_x - perp_x, base_y - perp_y, 1.3f, palette->signal_highlight, 0.95f);

        }
    }
}

static void draw_shift_quadrant_icon(const struct framebuffer_surface *surface,
                                     const struct keyboard_controller *controller,
                                     const struct appearance_palette *palette, float center_x,
                                     float center_y) {
    if (controller->page == KEYBOARD_PAGE_NUM) {
        /* Simple '-' bar in 123 mode */
        render_draw_filled_rect_alpha(surface, center_x - 8.0f, center_y - 1.5f, 16.0f, 3.0f,
                                      palette->ink_primary, 0.95f);
        return;
    }
    if (controller->page == KEYBOARD_PAGE_SYM) {
        render_draw_filled_pill_aa(surface, center_x, center_y, 28.0f, 14.0f,
                                   palette->telemetry_cyan, 0.22f);
        draw_label(surface, FONT_STYLE_MONO_9, "#+=", center_x, center_y,
                               palette->telemetry_cyan,
                               0.98f);
        return;
    }

    /* ABC shift arrow geometry (hollow=lower, solid+pip=oneshot, solid+underline=caps) */
    bool is_oneshot = (controller->shift_state == KEYBOARD_SHIFT_ONESHOT);
    bool is_caps = (controller->shift_state == KEYBOARD_SHIFT_CAPS);
    uint32_t arrow_color = (is_oneshot || is_caps) ? palette->ink_primary : palette->ink_secondary;

    if (is_oneshot || is_caps) {
        struct point_2d head[3] = {
            {center_x, center_y - 9.0f},
            {center_x + 8.0f, center_y - 1.0f},
            {center_x - 8.0f, center_y - 1.0f},
        };
        render_draw_filled_convex_polygon_aa(surface, head, 3u, arrow_color, 0.98f);
        render_draw_filled_rect_alpha(surface, center_x - 3.5f, center_y - 1.0f, 7.0f, 7.0f,
                                      arrow_color, 0.98f);
    } else {
        render_draw_line_aa(surface, center_x, center_y - 8.0f, center_x + 7.0f, center_y - 1.0f, 1.3f, arrow_color, 0.95f);
        render_draw_line_aa(surface, center_x, center_y - 8.0f, center_x - 7.0f, center_y - 1.0f, 1.3f, arrow_color, 0.95f);
        render_draw_line_aa(surface, center_x - 7.0f, center_y - 1.0f, center_x - 3.0f,
                              center_y - 1.0f, 1.3f, arrow_color, 0.95f);
        render_draw_line_aa(surface, center_x + 7.0f, center_y - 1.0f, center_x + 3.0f,
                              center_y - 1.0f, 1.3f, arrow_color, 0.95f);
        render_draw_line_aa(surface, center_x - 3.0f, center_y - 1.0f, center_x - 3.0f,
                              center_y + 6.0f, 1.3f, arrow_color, 0.95f);
        render_draw_line_aa(surface, center_x + 3.0f, center_y - 1.0f, center_x + 3.0f,
                              center_y + 6.0f, 1.3f, arrow_color, 0.95f);
        render_draw_line_aa(surface, center_x - 3.0f, center_y + 6.0f, center_x + 3.0f,
                              center_y + 6.0f, 1.3f, arrow_color, 0.95f);
    }

    if (is_oneshot) {
        render_draw_filled_circle_aa(surface, center_x, center_y - 12.0f, 2.0f,
                                     palette->telemetry_cyan, 0.98f);
    } else if (is_caps) {
        render_draw_filled_rect_alpha(surface, center_x - 6.0f, center_y + 9.0f, 12.0f, 2.0f,
                                      palette->telemetry_cyan, 0.98f);
    }
}

static void draw_resting_center_iris(const struct framebuffer_surface *surface,
                                     const struct keyboard_controller *controller,
                                     const struct appearance_palette *palette) {
    struct utility_quad_spec {
        enum keyboard_utility_id id;
        float start_deg;
        float end_deg;
        float icon_x;
        float icon_y;
    };
    static const struct utility_quad_spec QUADS[4] = {
        {KEYBOARD_UTIL_MODE, 183.0f, 267.0f, KEYBOARD_UTILITY_CENTER_X - 42.0f,
         KEYBOARD_UTILITY_CENTER_Y - 40.0f},
        {KEYBOARD_UTIL_SHIFT, 273.0f, 357.0f, KEYBOARD_UTILITY_CENTER_X + 42.0f,
         KEYBOARD_UTILITY_CENTER_Y - 40.0f},
        {KEYBOARD_UTIL_BKSP, 3.0f, 87.0f, KEYBOARD_UTILITY_CENTER_X + 42.0f,
         KEYBOARD_UTILITY_CENTER_Y + 40.0f},
        {KEYBOARD_UTIL_SPACE, 93.0f, 177.0f, KEYBOARD_UTILITY_CENTER_X - 42.0f,
         KEYBOARD_UTILITY_CENTER_Y + 40.0f},
    };

    for (uint32_t quadrant_index = 0u; quadrant_index < 4u; quadrant_index++) {
        bool is_pressed = (controller->interaction_state == KEYBOARD_STATE_UTILITY_HOLD &&
                           controller->pressed_utility == QUADS[quadrant_index].id);
        uint32_t fill_color = palette->surface;
        float fill_alpha = 1.0f;
        if (is_pressed && QUADS[quadrant_index].id == KEYBOARD_UTIL_BKSP) {
            fill_color = palette->signal_alert;
            fill_alpha = 0.28f;
        } else if (is_pressed && QUADS[quadrant_index].id != KEYBOARD_UTIL_SHIFT) {
            fill_color = palette->signal_highlight;
            fill_alpha = 0.20f;
        }
        uint32_t border_color = palette->hairline_strong;
        if (is_pressed && QUADS[quadrant_index].id == KEYBOARD_UTIL_BKSP) {
            border_color = palette->signal_alert;
        } else if (is_pressed) {
            border_color = palette->signal_highlight;
        }
        float start_angle = QUADS[quadrant_index].start_deg * DEG_TO_RAD_FACTOR;
        float end_angle = QUADS[quadrant_index].end_deg * DEG_TO_RAD_FACTOR;
        struct key_projection plane = project_key(KEYBOARD_KEY_HEIGHT_PX, controller->utility_travel[QUADS[quadrant_index].id]);
        draw_sector(surface, KEYBOARD_UTILITY_CENTER_X, KEYBOARD_UTILITY_CENTER_Y,
                    KEYBOARD_UTILITY_INNER_RADIUS, KEYBOARD_UTILITY_OUTER_RADIUS, start_angle,
                    end_angle, fill_color, fill_alpha, border_color, 1, &plane, palette);

        struct point_2d icon = key_face_point(plane, QUADS[quadrant_index].icon_x, QUADS[quadrant_index].icon_y);
        float icon_x = icon.x;
        float icon_y = icon.y;
        if (QUADS[quadrant_index].id == KEYBOARD_UTIL_MODE) {
            bool alphabet = controller->page == KEYBOARD_PAGE_ABC;
            render_draw_stroked_rect_alpha(surface, icon_x - 15, icon_y - 12, 30, 14, 1, palette->hairline_strong, 1);
            draw_label(surface, FONT_STYLE_MONO_10, alphabet ? "ABC" : "123", icon_x, icon_y - 5,
                                   palette->ink_primary, 1);
            draw_label(surface, FONT_STYLE_MONO_8, alphabet ? "123" : "ABC", icon_x, icon_y + 9,
                                   palette->telemetry_cyan, 1);
        } else if (QUADS[quadrant_index].id == KEYBOARD_UTIL_SHIFT) {
            draw_shift_quadrant_icon(surface, controller, palette, icon_x, icon_y);
        } else if (QUADS[quadrant_index].id == KEYBOARD_UTIL_SPACE) {
            for (int32_t row = 0; row < 2; row++) {
                for (int32_t column = 0; column < 5; column++) {
                    render_draw_filled_rect_alpha(surface, icon_x - 10 + column * 5, icon_y - 10 + row * 4,
                                                  2, 2, palette->hairline_strong, 0.45f);
                }
            }
            render_draw_filled_rect_alpha(surface, icon_x - 10, icon_y + 5, 21, 2, palette->ink_primary, 1);
            render_draw_filled_rect_alpha(surface, icon_x - 10, icon_y, 2, 6, palette->ink_primary, 1);
            render_draw_filled_rect_alpha(surface, icon_x + 9, icon_y, 2, 6, palette->ink_primary, 1);
            if (is_pressed && controller->space_hold_seconds > 0.08f) {
                float hold_ratio = render_clamp_f32(
                    (controller->space_hold_seconds - 0.08f) /
                        (KEYBOARD_SPACE_HOLD_SECONDS - 0.08f),
                    0.0f, 1.0f);
                uint32_t total_cells = 6u;
                uint32_t lit_cells = (uint32_t)lroundf(hold_ratio * (float)total_cells);
                for (uint32_t cell = 0u; cell < total_cells; cell++) {
                    float cell_x = icon_x - 11.0f + (float)cell * 4.0f;
                    render_draw_filled_rect_alpha(surface, cell_x, icon_y + 6.0f, 3.0f, 3.0f,
                                                  (cell < lit_cells) ? palette->telemetry_cyan
                                                                     : palette->hairline,
                                                  (cell < lit_cells) ? 0.95f : 0.45f);
                }
            }
        } else if (QUADS[quadrant_index].id == KEYBOARD_UTIL_BKSP) {
            uint32_t icon_color = is_pressed ? palette->signal_alert : palette->ink_primary;
            render_draw_line_aa(surface, icon_x - 9.0f, icon_y, icon_x - 3.0f, icon_y - 6.0f, 1.3f, icon_color, 0.95f);
            render_draw_line_aa(surface, icon_x - 9.0f, icon_y, icon_x - 3.0f, icon_y + 6.0f, 1.3f, icon_color, 0.95f);
            render_draw_line_aa(surface, icon_x - 3.0f, icon_y - 6.0f, icon_x + 9.0f, icon_y - 6.0f, 1.3f, icon_color, 0.95f);
            render_draw_line_aa(surface, icon_x - 3.0f, icon_y + 6.0f, icon_x + 9.0f, icon_y + 6.0f, 1.3f, icon_color, 0.95f);
            render_draw_line_aa(surface, icon_x + 9.0f, icon_y - 6.0f, icon_x + 9.0f, icon_y + 6.0f, 1.3f, icon_color, 0.95f);
            render_draw_diagonal_mark(surface, icon_x + 3.0f, icon_y, 3.0f, 1.5f, icon_color, 0.95f);
        }
    }

    /* Center 45-degree Confirm octagon */
    struct key_projection confirm = project_key(KEYBOARD_CONFIRM_HEIGHT_PX, controller->utility_travel[KEYBOARD_UTIL_CONFIRM]);
    struct point_2d center = key_face_point(confirm, KEYBOARD_UTILITY_CENTER_X, KEYBOARD_UTILITY_CENTER_Y);
    const float radius = KEYBOARD_CONFIRM_HALF_SIZE, inset = radius - KEYBOARD_CONFIRM_CHAMFER;
    const struct point_2d offsets[] = {
        {-inset,-radius},{inset,-radius},{radius,-inset},{radius,inset},
        {inset,radius},{-inset,radius},{-radius,inset},{-radius,-inset}
    };
    for (size_t edge = 0; edge < 8; edge++) {
        struct point_2d start = {KEYBOARD_UTILITY_CENTER_X + offsets[edge].x, KEYBOARD_UTILITY_CENTER_Y + offsets[edge].y};
        struct point_2d end = {KEYBOARD_UTILITY_CENTER_X + offsets[(edge+1)%8].x, KEYBOARD_UTILITY_CENTER_Y + offsets[(edge+1)%8].y};
        draw_key_wall(surface, start, end, key_face_point(confirm, start.x, start.y),
                      key_face_point(confirm, end.x, end.y), palette);
    }
    float half_size = radius * confirm.scale;
    float confirm_left_x = center.x - half_size;
    float confirm_top_y = center.y - half_size;
    bool confirm_valid = controller->status.is_valid;
    uint32_t confirm_fill = confirm_valid ? palette->signal_highlight : palette->surface;
    uint32_t confirm_ink = confirm_valid ? palette->signal_highlight_ink : palette->ink_secondary;
    render_draw_chamfer_plate_filled_aa(surface, confirm_left_x, confirm_top_y, half_size * 2.0f,
                                        half_size * 2.0f, KEYBOARD_CONFIRM_CHAMFER, confirm_fill,
                                        confirm_valid ? 0.98f : 0.90f);
    render_draw_chamfer_plate_stroked_aa(surface, confirm_left_x, confirm_top_y, half_size * 2.0f,
                                         half_size * 2.0f, KEYBOARD_CONFIRM_CHAMFER, 1.2f,
                                         confirm_valid ? palette->signal_highlight
                                                       : palette->hairline_strong,
                                         0.95f);
    /* Checkmark glyph */
    render_draw_line_aa(surface, center.x - 9.0f, center.y + 1.0f,
                          center.x - 2.0f, center.y + 8.0f, 1.3f, confirm_ink, 1.0f);
    render_draw_line_aa(surface, center.x - 2.0f, center.y + 8.0f,
                          center.x + 10.0f, center.y - 6.0f, 1.3f, confirm_ink, 1.0f);
}

static void draw_double_chevron(const struct framebuffer_surface *surface, float center_x,
                                float center_y, int32_t direction_sign, uint32_t color,
                                float alpha) {
    float tip_offset = (float)direction_sign * 5.0f;
    for (int32_t pair_index = 0; pair_index < 2; pair_index++) {
        float shift_x = (float)pair_index * (float)direction_sign * 6.0f;
        float tip_x = center_x + shift_x + tip_offset;
        float tail_x = center_x + shift_x;
        render_draw_line_aa(surface, tail_x, center_y - 5.0f, tip_x, center_y, 1.3f, color, alpha);
        render_draw_line_aa(surface, tail_x, center_y + 5.0f, tip_x, center_y, 1.3f, color, alpha);
    }
}

static void draw_cursor_trackpad_overlay(const struct framebuffer_surface *surface,
                                         const struct keyboard_controller *controller,
                                         const struct appearance_palette *palette) {
    float deck_left_x = 52.0f;
    float deck_top_y = 138.0f;
    float deck_width = 256.0f;
    float deck_height = 124.0f;
    render_draw_chamfer_plate_filled_aa(surface, deck_left_x, deck_top_y, deck_width, deck_height,
                                        12.0f, palette->surface, 0.96f);
    render_draw_chamfer_plate_stroked_aa(surface, deck_left_x, deck_top_y, deck_width, deck_height,
                                         12.0f, 1.5f, palette->telemetry_cyan, 0.92f);
    render_draw_rect_corner_brackets(surface, deck_left_x, deck_top_y, deck_width, deck_height,
                                     10.0f, 1.2f, palette->ink_primary, 0.85f);

    /* Vernier trackpad ticks coupled 1:1 to background_carriage_position */
    float fractional = controller->background_carriage_position -
                       floorf(controller->background_carriage_position);
    float tick_spacing = 14.0f;
    float tick_offset = -fractional * tick_spacing;
    for (float tick_x = deck_left_x + 22.0f + tick_offset; tick_x <= deck_left_x + deck_width - 22.0f;
         tick_x += tick_spacing) {
        render_draw_line_aa(surface, tick_x, 186.0f, tick_x, 214.0f, 1.3f, palette->hairline_strong, 0.85f);
    }

    draw_double_chevron(surface, deck_left_x + 24.0f, 200.0f, -1, palette->telemetry_cyan, 0.95f);
    draw_double_chevron(surface, deck_left_x + deck_width - 24.0f, 200.0f, 1,
                        palette->telemetry_cyan, 0.95f);
    draw_label(surface, FONT_STYLE_MONO_11, "CURSOR", 180.0f, 162.0f,
                           palette->ink_primary, 0.95f);

    if (controller->cursor_auto_scroll_direction != 0) {
        float speed_ratio = render_clamp_f32(
            (KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS - controller->cursor_auto_scroll_interval) /
                (KEYBOARD_CURSOR_AUTO_STEP_SLOW_SECONDS - KEYBOARD_CURSOR_AUTO_STEP_FAST_SECONDS),
            0.0f, 1.0f);
        uint32_t total_bars = 8u;
        uint32_t lit_bars = 2u + (uint32_t)lroundf(speed_ratio * 6.0f);
        for (uint32_t bar_index = 0u; bar_index < total_bars; bar_index++) {
            float bar_x = 148.0f + (float)bar_index * 8.0f;
            render_draw_filled_rect_alpha(surface, bar_x, 236.0f, 5.0f, 6.0f,
                                          (bar_index < lit_bars) ? palette->telemetry_cyan
                                                               : palette->hairline,
                                          (bar_index < lit_bars) ? 0.95f : 0.45f);
        }
    }

    /* Each narrow segment is a chord. Draw its spans directly to avoid scanning the bezel. */
    const uint32_t segment_count = 24;
    const uint32_t quarter_turn_segments = segment_count / 4;
    const float pitch = FULL_CIRCLE_RADIANS / segment_count;
    for (uint32_t segment = 0; segment < segment_count; segment++) {
        bool cardinal = segment % quarter_turn_segments == 0;
        float start_angle = TOP_ANGLE_RADIANS + segment * pitch;
        float half_width = cardinal ? 1.5f : 0.75f;
        uint32_t color = cardinal ? palette->telemetry_cyan : palette->hairline;
        float opacity = cardinal ? 0.92f : 0.35f;
        draw_sector(surface, KEYBOARD_DIAL_CENTER_X, KEYBOARD_DIAL_CENTER_Y,
                    169 - half_width, 169 + half_width, start_angle, start_angle + pitch * 0.65f,
                    color, opacity, color, opacity, NULL, palette);
    }
}

static void draw_active_bloom(const struct framebuffer_surface *surface,
                              const struct keyboard_controller *controller,
                              const struct appearance_palette *palette) {
    char keys[4][8];
    uint32_t key_count = keyboard_get_bloom_keys(controller, keys);
    if (key_count == 0u) {
        return;
    }
    struct keyboard_rect rects[4];
    uint32_t rect_count = keyboard_get_bloom_rects(key_count, rects);
    float ease = render_ease_out_cubic(render_clamp_f32(controller->bloom_progress, 0.25f, 1.0f));

    for (uint32_t key_index = 0u; key_index < rect_count; key_index++) {
        float center_x = rects[key_index].x + rects[key_index].width * 0.5f;
        float center_y = rects[key_index].y + rects[key_index].height * 0.5f;
        float draw_w = rects[key_index].width * ease;
        float draw_h = rects[key_index].height * ease;
        float draw_x = center_x - draw_w * 0.5f;
        float draw_y = center_y - draw_h * 0.5f;

        bool is_hovered = (controller->hovered_key_index == (int32_t)key_index);
        uint32_t fill_color = is_hovered ? palette->signal_highlight : palette->surface;
        uint32_t ink_color = is_hovered ? palette->signal_highlight_ink : palette->ink_primary;
        render_draw_chamfer_plate_filled_aa(surface, draw_x, draw_y, draw_w, draw_h, 7.0f,
                                            fill_color, 0.96f);
        render_draw_chamfer_plate_stroked_aa(surface, draw_x, draw_y, draw_w, draw_h, 7.0f, 1.5f,
                                             is_hovered ? palette->signal_highlight
                                                        : palette->hairline_strong,
                                             0.96f);
        draw_label(surface, FONT_STYLE_MONO_18, keys[key_index], center_x, center_y,
                               ink_color, 1.0f);

        bool supports_accents = controller->page == KEYBOARD_PAGE_ABC &&
                                controller->diacritic_base_letter == '\0' &&
                                keyboard_has_diacritics(keys[key_index][0]);
        if (supports_accents) {
            render_draw_filled_circle_aa(surface, draw_x + draw_w - 7.0f, draw_y + 7.0f, 2.0f,
                                         is_hovered ? palette->signal_highlight_ink
                                                    : palette->telemetry_cyan,
                                         0.90f);
        }

        if (supports_accents && is_hovered &&
            controller->diacritic_hold_seconds >= KEYBOARD_DIACRITIC_CHARGE_START_SECONDS) {
            float charge_ratio = render_clamp_f32(
                (controller->diacritic_hold_seconds - KEYBOARD_DIACRITIC_CHARGE_START_SECONDS) /
                    (KEYBOARD_DIACRITIC_HOLD_SECONDS - KEYBOARD_DIACRITIC_CHARGE_START_SECONDS),
                0.0f, 1.0f);
            uint32_t cells = 8u;
            uint32_t lit = (uint32_t)lroundf(charge_ratio * (float)cells);
            float bar_start_x = draw_x + 6.0f;
            float cell_step = (draw_w - 12.0f) / (float)cells;
            for (uint32_t cell_index = 0u; cell_index < cells; cell_index++) {
                render_draw_filled_rect_alpha(surface, bar_start_x + (float)cell_index * cell_step,
                                              draw_y + 3.0f, cell_step - 1.5f, 3.0f,
                                              (cell_index < lit) ? palette->telemetry_cyan
                                                               : palette->hairline,
                                              (cell_index < lit) ? 0.98f : 0.45f);
            }
        }
    }
}

static void draw_back_swipe_indicator(const struct framebuffer_surface *surface,
                                      const struct keyboard_controller *controller,
                                      const struct appearance_palette *palette) {
    if (controller->back_swipe_progress <= 0.01f) {
        return;
    }
    float ratio = render_clamp_f32(controller->back_swipe_progress, 0.0f, 1.0f);
    float pull_x = 18.0f + ratio * 46.0f;
    uint32_t color = (ratio >= KEYBOARD_BACK_SWIPE_COMMIT_RATIO) ? palette->signal_highlight
                                                                 : palette->telemetry_cyan;
    render_draw_line_aa(surface, 12.0f, 140.0f, pull_x, 180.0f, 1.3f, color, 0.95f);
    render_draw_line_aa(surface, 12.0f, 220.0f, pull_x, 180.0f, 1.3f, color, 0.95f);
}

void render_draw_keyboard_frame(const struct framebuffer_surface *surface,
                                const struct keyboard_controller *controller,
                                enum appearance_mode appearance_mode) {
    if (surface == NULL || surface->pixels == NULL || controller == NULL) {
        return;
    }
    const struct appearance_palette *palette = theme_get_palette(appearance_mode);

    draw_switch_tape_background(surface, controller, palette);
    draw_orbital_rim_ticks(surface, controller, palette);
    draw_top_dome(surface, controller, palette);
    draw_outer_sectors(surface, controller, palette);

    if (controller->interaction_state == KEYBOARD_STATE_CURSOR_SCRUB) {
        draw_cursor_trackpad_overlay(surface, controller, palette);
    } else if (controller->bloom_progress > 0.05f ||
               controller->interaction_state == KEYBOARD_STATE_RIM_GLIDE ||
               controller->interaction_state == KEYBOARD_STATE_SLIDE_HOVER ||
               controller->interaction_state == KEYBOARD_STATE_STICKY_BLOOM ||
               controller->interaction_state == KEYBOARD_STATE_ACCENT_BLOOM) {
        draw_active_bloom(surface, controller, palette);
    } else {
        draw_resting_center_iris(surface, controller, palette);
    }

    for (size_t ripple_index = 0u; ripple_index < KEYBOARD_RIPPLE_CAPACITY; ripple_index++) {
        if (controller->ripples[ripple_index].active) {
            float progress = controller->ripples[ripple_index].progress;
            int32_t radius_px = (int32_t)lroundf(8.0f + progress * 38.0f);
            float alpha = (1.0f - progress) * 0.78f;
            uint32_t ripple_color = controller->ripples[ripple_index].is_accent
                                        ? palette->telemetry_cyan
                                        : palette->signal_highlight;
            draw_midpoint_circle_1px(surface, controller->ripples[ripple_index].center_x,
                                     controller->ripples[ripple_index].center_y, radius_px,
                                     ripple_color, alpha);
        }
    }

    draw_back_swipe_indicator(surface, controller, palette);
}
