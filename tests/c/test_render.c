#include "test_runner.h"

#include "boot_sequence.h"
#include "constants.h"
#include "font_atlas.h"
#include "home_screen.h"
#include "library_controller.h"
#include "library_db.h"
#include "render.h"
#include "render_home.h"
#include "render_keyboard.h"
#include "render_library.h"
#include "render_now_playing.h"
#include "render_primitives.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void assert_full_canvas_and_content_present(const uint32_t *pixels, uint32_t stride_pixels,
                                                   uint32_t expected_canvas_color) {
    bool found_foreground = false;

    for (uint32_t logical_y = 0u; logical_y < SCREEN_HEIGHT; logical_y++) {
        uint32_t physical_y = render_map_coordinate_180(logical_y);
        for (uint32_t logical_x = 0u; logical_x < SCREEN_WIDTH; logical_x++) {
            uint32_t physical_x = render_map_coordinate_180(logical_x);
            uint32_t pixel = pixels[physical_y * stride_pixels + physical_x];

            if (pixel != expected_canvas_color) {
                found_foreground = true;
            }
        }
    }

    /* Corners must be opaque (no black software bezel cutout) */
    uint32_t corner_coords[4][2] = {{0u, 0u}, {359u, 0u}, {0u, 359u}, {359u, 359u}};
    for (uint32_t corner = 0u; corner < 4u; corner++) {
        uint32_t px = render_map_coordinate_180(corner_coords[corner][0]);
        uint32_t py = render_map_coordinate_180(corner_coords[corner][1]);
        TEST_ASSERT_TRUE(pixels[py * stride_pixels + px] != COLOR_OUTSIDE_BEZEL);
    }

    TEST_ASSERT_TRUE(found_foreground);
}

#define assert_bezel_clip_and_content_present assert_full_canvas_and_content_present

static void test_coordinate_mapping_and_circles(void) {
    TEST_ASSERT_EQ_U32(359u, render_map_coordinate_180(0u));
    TEST_ASSERT_EQ_U32(179u, render_map_coordinate_180(180u));
    TEST_ASSERT_EQ_U32(0u, render_map_coordinate_180(359u));

    TEST_ASSERT_TRUE(render_is_inside_bezel_circle(180, 180));
    TEST_ASSERT_TRUE(render_is_inside_bezel_circle(180 + DISPLAY_BEZEL_RADIUS, 180));
    TEST_ASSERT_FALSE(render_is_inside_bezel_circle(0, 0));

    TEST_ASSERT_TRUE(render_is_inside_safe_circle(180, 180));
    TEST_ASSERT_TRUE(render_is_inside_safe_circle(180 + SAFE_CIRCLE_RADIUS, 180));
    TEST_ASSERT_FALSE(render_is_inside_safe_circle(180 + SAFE_CIRCLE_RADIUS + 1, 180));
    TEST_ASSERT_FALSE(render_is_inside_safe_circle(0, 0));
}

static void test_theme_palettes_and_font_atlas(void) {
    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);
    const struct appearance_palette *light = theme_get_palette(APPEARANCE_MODE_LIGHT);
    TEST_ASSERT_TRUE(dark != NULL && light != NULL);
    TEST_ASSERT_EQ_U32(0xFF060709u, dark->canvas);
    TEST_ASSERT_EQ_U32(0xFFC0FE05u, dark->signal_highlight);
    TEST_ASSERT_EQ_U32(0xFFE6E8EBu, light->canvas);
    TEST_ASSERT_EQ_U32(0xFFE85A24u, light->signal_highlight);

    const struct bitmap_font *mono_10 = font_atlas_get(FONT_STYLE_MONO_10);
    const struct bitmap_font *display_32 = font_atlas_get(FONT_STYLE_DISPLAY_32);
    TEST_ASSERT_TRUE(mono_10 != NULL && display_32 != NULL);
    TEST_ASSERT_TRUE(font_atlas_measure_width(display_32, "DIAL") > 0);
    TEST_ASSERT_TRUE(font_atlas_measure_width(mono_10, "V1.0 \xC2\xB7 AUDIO OK") > 0);

    size_t offset = 0u;
    TEST_ASSERT_EQ_U32((uint32_t)'A', font_atlas_decode_utf8_next("A\xC2\xB7", &offset));
    TEST_ASSERT_EQ_U32(CODEPOINT_MIDDLE_DOT, font_atlas_decode_utf8_next("A\xC2\xB7", &offset));
    TEST_ASSERT_EQ_U32(0u, font_atlas_decode_utf8_next("A\xC2\xB7", &offset));

    /* Latin-1 Supplement + typographic punctuation + new Library font styles */
    const char *latin1_text = "\xC3\x89\xE2\x80\x93\xE2\x80\x94\xE2\x80\x99";
    size_t latin1_offset = 0u;
    TEST_ASSERT_EQ_U32(0x00C9u, font_atlas_decode_utf8_next(latin1_text, &latin1_offset));
    TEST_ASSERT_EQ_U32(0x2013u, font_atlas_decode_utf8_next(latin1_text, &latin1_offset));
    TEST_ASSERT_EQ_U32(0x2014u, font_atlas_decode_utf8_next(latin1_text, &latin1_offset));
    TEST_ASSERT_EQ_U32(0x2019u, font_atlas_decode_utf8_next(latin1_text, &latin1_offset));
    TEST_ASSERT_EQ_U32(0u, font_atlas_decode_utf8_next(latin1_text, &latin1_offset));

    const struct bitmap_font *mono_8 = font_atlas_get(FONT_STYLE_MONO_8);
    const struct bitmap_font *mono_9 = font_atlas_get(FONT_STYLE_MONO_9);
    const struct bitmap_font *display_11 = font_atlas_get(FONT_STYLE_DISPLAY_11);
    const struct bitmap_font *display_13 = font_atlas_get(FONT_STYLE_DISPLAY_13);
    const struct bitmap_font *display_15 = font_atlas_get(FONT_STYLE_DISPLAY_15);
    const struct bitmap_font *display_46 = font_atlas_get(FONT_STYLE_DISPLAY_46);
    TEST_ASSERT_TRUE(mono_8 != NULL && mono_9 != NULL);
    TEST_ASSERT_TRUE(display_11 != NULL && display_13 != NULL && display_15 != NULL &&
                     display_46 != NULL);
    TEST_ASSERT_EQ_U32(0x00C9u, font_atlas_lookup_glyph(display_15, 0x00C9u)->codepoint);
    TEST_ASSERT_EQ_U32(0x2013u, font_atlas_lookup_glyph(mono_9, 0x2013u)->codepoint);
    TEST_ASSERT_EQ_U32((uint32_t)'A', font_atlas_lookup_glyph(display_46, (uint32_t)'A')->codepoint);
    /* Unsupported codepoint falls back to '?' */
    TEST_ASSERT_EQ_U32((uint32_t)'?', font_atlas_lookup_glyph(display_15, 0x4E2Du)->codepoint);
}

static void test_all_screens_dark_and_light_with_custom_stride(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);

    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }

    struct framebuffer_surface surface = {pixels, stride_pixels};

    static const enum appearance_mode MODES[2] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};
    for (uint32_t mode_index = 0u; mode_index < 2u; mode_index++) {
        enum appearance_mode mode = MODES[mode_index];
        uint32_t canvas = theme_get_palette(mode)->canvas;

        struct boot_render_snapshot wake_snapshot = {
            .phase = BOOT_PHASE_WAKE,
            .act_progress = 0.45f,
            .elapsed_seconds = 0.43f,
            .status_label = "MEM // CHECK",
        };
        render_draw_boot_frame(&surface, &wake_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);

        struct boot_render_snapshot buffer_snapshot = {
            .phase = BOOT_PHASE_BUFFER,
            .act_progress = 0.55f,
            .buffer_exit_progress = 0.0f,
            .elapsed_seconds = 4.72f,
            .sweep_progress = 0.55f,
            .status_label = "WAIT // AUDIO ENGINE",
        };
        render_draw_boot_frame(&surface, &buffer_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot buffer_full_snapshot = {
            .phase = BOOT_PHASE_BUFFER,
            .act_progress = 1.0f,
            .buffer_exit_progress = 0.0f,
            .elapsed_seconds = 7.80f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
        };
        render_draw_boot_frame(&surface, &buffer_full_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot buffer_exit_snapshot = {
            .phase = BOOT_PHASE_BUFFER,
            .act_progress = 1.0f,
            .buffer_exit_progress = 0.7f,
            .elapsed_seconds = 8.05f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
        };
        render_draw_boot_frame(&surface, &buffer_exit_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot lock_snapshot = {
            .phase = BOOT_PHASE_SIGNAL_LOCK,
            .act_progress = 0.65f,
            .elapsed_seconds = 3.58f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
            .summary_line = "V1.0 \xC2\xB7 AUDIO OK \xC2\xB7 SD MOUNTED",
        };
        render_draw_boot_frame(&surface, &lock_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot handoff_snapshot = {
            .phase = BOOT_PHASE_HANDOFF,
            .act_progress = 1.0f,
            .handoff_progress = 0.6f,
            .elapsed_seconds = 4.28f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
            .summary_line = "V1.0 \xC2\xB7 AUDIO OK \xC2\xB7 NO SD",
        };
        render_draw_boot_frame(&surface, &handoff_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot warning_snapshot = {
            .phase = BOOT_PHASE_WARNING,
            .act_progress = 1.0f,
            .elapsed_seconds = 14.2f,
            .warning_elapsed_seconds = 2.2f,
            .sweep_progress = 0.92f,
            .status_label = "POLLING /UI BUS",
        };
        render_draw_boot_frame(&surface, &warning_snapshot, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct ready_screen_status ready_status = {true, 85u, 48u, 85u, true};
        render_draw_ready_frame(&surface, &ready_status, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        struct ready_screen_status ready_missing_battery = {false, 0u, 0u, 120u, false};
        render_draw_ready_frame(&surface, &ready_missing_battery, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        render_draw_crash_frame(&surface, 3u, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        render_draw_shutdown_frame(&surface, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
    }

    free(pixels);
}

static void test_new_primitives_and_clipping(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);

    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }

    struct framebuffer_surface surface = {pixels, stride_pixels};
    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);

    /* Clipped text must not write outside [clip_left_x, clip_right_x] */
    render_fill_canvas(&surface, dark->canvas);
    render_draw_text_clipped_alpha(&surface, FONT_STYLE_MONO_11, "CLIPPED TEXT TEST", 180.0f,
                                   180.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, 160, 200,
                                   dark->ink_primary, 1.0f);
    for (uint32_t logical_y = 160u; logical_y < 200u; logical_y++) {
        uint32_t physical_y = render_map_coordinate_180(logical_y);
        for (uint32_t logical_x = 120u; logical_x < 160u; logical_x++) {
            uint32_t physical_x = render_map_coordinate_180(logical_x);
            TEST_ASSERT_EQ_U32(dark->canvas, pixels[physical_y * stride_pixels + physical_x]);
        }
        for (uint32_t logical_x = 201u; logical_x < 240u; logical_x++) {
            uint32_t physical_x = render_map_coordinate_180(logical_x);
            TEST_ASSERT_EQ_U32(dark->canvas, pixels[physical_y * stride_pixels + physical_x]);
        }
    }

    /* Marquee text (both static and scrolling) + fast polygon + ellipse + 3D box */
    render_draw_marquee_text(&surface, FONT_STYLE_MONO_10, "SHORT", 180.0f, 120.0f, 232.0f, 0.5f,
                             dark->ink_secondary, 1.0f);
    render_draw_marquee_text(&surface, FONT_STYLE_MONO_10,
                             "VERY LONG MARQUEE SUBTITLE THAT EXCEEDS TWO HUNDRED THIRTY TWO PIXELS",
                             180.0f, 220.0f, 232.0f, 1.8f, dark->ink_secondary, 1.0f);

    struct point_2d subject[4] = {{140.0f, 140.0f}, {220.0f, 140.0f}, {220.0f, 220.0f}, {140.0f, 220.0f}};
    struct point_2d clip_quad[4] = {{160.0f, 160.0f}, {200.0f, 160.0f}, {200.0f, 200.0f}, {160.0f, 200.0f}};
    struct point_2d clipped[8];
    uint32_t clipped_count = render_clip_polygon_to_convex_quad(subject, 4u, clip_quad, clipped);
    TEST_ASSERT_EQ_U32(4u, clipped_count);

    render_draw_filled_convex_polygon_fast(&surface, clipped, clipped_count, dark->signal_highlight,
                                           0.45f);
    render_draw_line_fast(&surface, 80.0f, 80.0f, 280.0f, 280.0f, dark->hairline_strong, 0.6f);
    render_draw_filled_ellipse_aa(&surface, 180.0f, 180.0f, 30.0f, 14.0f, 0.25f, dark->surface,
                                  0.8f);
    render_draw_stroked_ellipse_aa(&surface, 180.0f, 180.0f, 30.0f, 14.0f, 0.25f, 1.5f,
                                   dark->signal_highlight, 0.9f);

    struct rotation_matrix_3x3 matrix = render_build_rotation_matrix_3d(0.2f, 0.4f, 0.05f);
    render_draw_projected_3d_box(&surface, &matrix, 0.0f, 0.0f, 0.0f, 14.0f, 14.0f, 8.0f,
                                 180.0f, 180.0f, &dark->cube_highlight_faces,
                                 dark->cube_edge_stroke, 1.0f);
    assert_bezel_clip_and_content_present(pixels, stride_pixels, dark->canvas);
    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);

    free(pixels);
}

static void test_home_screens_dark_and_light_with_custom_stride(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);

    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }

    struct framebuffer_surface surface = {pixels, stride_pixels};
    static const enum appearance_mode MODES[2] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};

    for (uint32_t mode_index = 0u; mode_index < 2u; mode_index++) {
        enum appearance_mode mode = MODES[mode_index];
        uint32_t canvas = theme_get_palette(mode)->canvas;

        struct home_render_snapshot snap;
        memset(&snap, 0, sizeof(snap));
        snap.appearance_mode = mode;
        snap.active_screen = ACTIVE_SCREEN_HOME;
        snap.entry_progress = 1.0f;
        snap.elapsed_seconds = 2.4f;
        snap.telemetry.volume_percent = 52u;
        snap.telemetry.volume_limit_percent = 85u;
        snap.telemetry.battery_valid = true;
        snap.telemetry.battery_percent = 94u;

        /* Boot -> Home cross-dissolve */
        snap.entry_progress = 0.25f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        /* All 4 wheel slots (including Playing, Paused, Idle, Storage) */
        snap.entry_progress = 1.0f;
        snap.telemetry.playback_mode = HOME_PLAYBACK_PLAYING;
        snprintf(snap.telemetry.track_title, sizeof(snap.telemetry.track_title), "Shakti Sound");
        snap.telemetry.elapsed_ms = 34000u;
        snap.telemetry.duration_ms = 154000u;
        snap.scroll_position = 0.0f;
        render_draw_home_frame(&surface, &snap);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);
        /* Top handle bar removed: pixel at (180, 25) must remain canvas */
        TEST_ASSERT_EQ_U32(
            canvas,
            pixels[render_map_coordinate_180(25u) * stride_pixels + render_map_coordinate_180(180u)]);

        snap.telemetry.playback_mode = HOME_PLAYBACK_PAUSED;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        snap.telemetry.playback_mode = HOME_PLAYBACK_STORAGE;
        snap.telemetry.sd_free_valid = true;
        snap.telemetry.sd_free_megabytes = 43622ull;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        for (uint32_t slot = 1u; slot <= 3u; slot++) {
            snap.scroll_position = (float)slot;
            render_draw_home_frame(&surface, &snap);
            assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        }

        /* Mid-drag state */
        snap.scroll_position = 0.45f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        /* Modes & Settings inline previews + left-edge back swipe arc */
        snap.scroll_position = 2.0f;
        snap.launched_app_id = HOME_APP_MODES;
        snap.launch_progress = 1.0f;
        snap.launch_target = 1.0f;
        snap.back_swipe_progress = 0.5f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        snap.scroll_position = 3.0f;
        snap.launched_app_id = HOME_APP_SETTINGS;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        /* Library Acrylic Cube Dive mid-transition + shell */
        snap.scroll_position = 1.0f;
        snap.launched_app_id = HOME_APP_LIBRARY;
        snap.launch_progress = 0.4f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        snap.active_screen = ACTIVE_SCREEN_LIBRARY_SHELL;
        snap.launch_progress = 1.0f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        /* Now Playing Direct Vinyl Zoom + Active Shell + Idle Shell */
        snap.active_screen = ACTIVE_SCREEN_HOME;
        snap.scroll_position = 0.0f;
        snap.launched_app_id = HOME_APP_NOW_PLAYING;
        snap.telemetry.playback_mode = HOME_PLAYBACK_PLAYING;
        snap.launch_progress = 0.55f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        snap.active_screen = ACTIVE_SCREEN_NOW_PLAYING_SHELL;
        snap.launch_progress = 1.0f;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        snap.telemetry.playback_mode = HOME_PLAYBACK_IDLE;
        render_draw_home_frame(&surface, &snap);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    }

    free(pixels);
}

static void test_library_2d_primitives_and_blits(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);

    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }

    struct framebuffer_surface surface = {pixels, stride_pixels};
    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);

    /* 1. Clipped text and marquee must stay strictly within clip_rect */
    render_fill_canvas(&surface, dark->canvas);
    struct clip_rect text_clip = {140, 170, 220, 190};
    render_draw_text_rect_clipped_alpha(&surface, FONT_STYLE_DISPLAY_15, "CLIPPED Y-BAND",
                                        180.0f, 180.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                                        &text_clip, dark->ink_primary, 1.0f);
    render_draw_marquee_text_rect_clipped(&surface, FONT_STYLE_MONO_9,
                                          "LONG MARQUEE INSIDE CLIP RECT TEST", 180.0f, 180.0f,
                                          70.0f, 1.4f, &text_clip, dark->signal_highlight, 1.0f);
    for (uint32_t logical_y = 150u; logical_y < 170u; logical_y++) {
        uint32_t physical_y = render_map_coordinate_180(logical_y);
        for (uint32_t logical_x = 120u; logical_x < 240u; logical_x++) {
            uint32_t physical_x = render_map_coordinate_180(logical_x);
            TEST_ASSERT_EQ_U32(dark->canvas, pixels[physical_y * stride_pixels + physical_x]);
        }
    }

    /* 2. Clipped rect, chamfer plate, corner brackets */
    struct clip_rect shape_clip = {100, 100, 200, 150};
    render_draw_filled_rect_clipped_alpha(&surface, 80.0f, 80.0f, 160.0f, 120.0f, &shape_clip,
                                          dark->surface, 0.9f);
    render_draw_chamfer_plate_filled_clipped_aa(&surface, 90.0f, 90.0f, 140.0f, 100.0f, 8.0f,
                                                &shape_clip, dark->signal_highlight, 0.3f);
    render_draw_rect_corner_brackets_clipped(&surface, 90.0f, 90.0f, 140.0f, 100.0f, 10.0f, 2.0f,
                                             &shape_clip, dark->signal_highlight, 1.0f);
    TEST_ASSERT_EQ_U32(dark->canvas,
                       pixels[render_map_coordinate_180(155u) * stride_pixels +
                              render_map_coordinate_180(150u)]);

    /* 3. Annular wedge and hearts */
    render_fill_canvas(&surface, dark->canvas);
    render_draw_annular_wedge_fast(&surface, 180.0f, 180.0f, 120.0f, 140.0f, -0.5f, 0.5f,
                                   dark->signal_highlight, 0.8f);
    render_draw_heart_filled_aa(&surface, 180.0f, 180.0f, 16.0f, dark->signal_highlight, 1.0f);
    render_draw_heart_stroked_aa(&surface, 220.0f, 180.0f, 14.0f, 1.8f, dark->ink_primary, 1.0f);
    assert_bezel_clip_and_content_present(pixels, stride_pixels, dark->canvas);

    /* 4. RGB565 scaled clipped blit (180-deg inverted + clip respected) */
    uint16_t cover_pixels[4 * 4];
    for (uint32_t idx = 0u; idx < 16u; idx++) {
        cover_pixels[idx] = 0xF800u; /* pure red in RGB565 */
    }
    render_fill_canvas(&surface, dark->canvas);
    struct clip_rect blit_clip = {160, 160, 190, 190};
    render_blit_rgb565_scaled_clipped(&surface, cover_pixels, 4u, 4u, 150.0f, 150.0f, 60.0f, 60.0f,
                                      &blit_clip, 1.0f);
    uint32_t inside_px = pixels[render_map_coordinate_180(175u) * stride_pixels +
                                render_map_coordinate_180(175u)];
    uint32_t outside_px = pixels[render_map_coordinate_180(155u) * stride_pixels +
                                 render_map_coordinate_180(155u)];
    TEST_ASSERT_EQ_U32(0xFFFF0000u, inside_px);
    TEST_ASSERT_EQ_U32(dark->canvas, outside_px);

    /* 5. RGB565 rotated circular blit */
    render_fill_canvas(&surface, dark->canvas);
    render_blit_rgb565_circle_rotated(&surface, cover_pixels, 4u, 4u, 180.0f, 180.0f, 32.0f,
                                      0.75f, 1.0f);
    uint32_t center_px = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                render_map_coordinate_180(180u)];
    uint32_t far_px = pixels[render_map_coordinate_180(120u) * stride_pixels +
                             render_map_coordinate_180(120u)];
    TEST_ASSERT_EQ_U32(0xFFFF0000u, center_px);
    TEST_ASSERT_EQ_U32(dark->canvas, far_px);
    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);

    /* 6. Pill filled & stroked AA (nominal, boundary, fallback) */
    render_fill_canvas(&surface, dark->canvas);
    render_draw_filled_pill_aa(&surface, 180.0f, 180.0f, 90.0f, 34.0f, 0xFFFFFFFFu, 0.5f);
    uint32_t pill_center = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                  render_map_coordinate_180(180u)];
    uint32_t pill_left_cap = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                    render_map_coordinate_180(145u)];
    uint32_t pill_outside = pixels[render_map_coordinate_180(155u) * stride_pixels +
                                   render_map_coordinate_180(180u)];
    TEST_ASSERT_EQ_U32(pill_center, pill_left_cap);
    TEST_ASSERT_TRUE((pill_center & 0xFFu) >= 120u && (pill_center & 0xFFu) <= 136u);
    TEST_ASSERT_EQ_U32(dark->canvas, pill_outside);

    render_fill_canvas(&surface, dark->canvas);
    render_draw_stroked_pill_aa(&surface, 180.0f, 180.0f, 90.0f, 34.0f, 1.5f,
                                dark->signal_highlight, 1.0f);
    uint32_t stroke_top = pixels[render_map_coordinate_180(163u) * stride_pixels +
                                 render_map_coordinate_180(180u)];
    uint32_t stroke_hollow = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                    render_map_coordinate_180(180u)];
    TEST_ASSERT_EQ_U32(dark->signal_highlight, stroke_top);
    TEST_ASSERT_EQ_U32(dark->canvas, stroke_hollow);
    /* Zero-size fallback must not crash or draw */
    render_draw_filled_pill_aa(&surface, 180.0f, 180.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 1.0f);
    render_draw_stroked_pill_aa(&surface, 180.0f, 180.0f, 90.0f, 34.0f, 0.0f, 0xFFFFFFFFu, 1.0f);

    /* 7. RGB565 rotated elliptical blit (nominal aspect ratio, zero-radius fallback, canary) */
    render_fill_canvas(&surface, dark->canvas);
    render_blit_rgb565_ellipse_rotated(&surface, cover_pixels, 4u, 4u, 180.0f, 180.0f, 12.0f,
                                       30.0f, 0.15f, 0.75f, 1.0f);
    uint32_t ell_center = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                 render_map_coordinate_180(180u)];
    uint32_t ell_vert = pixels[render_map_coordinate_180(202u) * stride_pixels +
                               render_map_coordinate_180(180u)];
    uint32_t ell_horiz_out = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                    render_map_coordinate_180(198u)];
    TEST_ASSERT_EQ_U32(0xFFFF0000u, ell_center);
    TEST_ASSERT_EQ_U32(0xFFFF0000u, ell_vert);
    TEST_ASSERT_EQ_U32(dark->canvas, ell_horiz_out);
    render_blit_rgb565_ellipse_rotated(&surface, cover_pixels, 4u, 4u, 180.0f, 180.0f, 0.0f,
                                       30.0f, 0.0f, 0.0f, 1.0f);
    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);

    free(pixels);
}

static void test_library_screens_dark_and_light_with_custom_stride(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }
    struct framebuffer_surface surface = {pixels, stride_pixels};

    char db_dir[128];
    snprintf(db_dir, sizeof(db_dir), "/tmp/dialos_render_test_%d", (int)getpid());
    char rm_cmd[160];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf \"%s\"", db_dir);
    (void)system(rm_cmd);
    mkdir(db_dir, 0755);
    struct library_db db;
    TEST_ASSERT_TRUE(library_db_open(&db, db_dir));
    struct library_db_track_input tracks[3] = {
        {.path = "/sd/1.flac", .title = "First Song", .artist = "Artist A", .album = "Prism LP",
         .genre = "House", .track_number = 1u, .duration_seconds = 120u,
         .mtime_seconds = 1700000000ll, .audio_fingerprint = 0x101ull},
        {.path = "/sd/2.flac", .title = "Second Song", .artist = "Artist B", .album = "Grid LP",
         .genre = "Dub", .track_number = 1u, .duration_seconds = 150u,
         .mtime_seconds = 1710000000ll, .audio_fingerprint = 0x102ull},
        {.path = "/sd/3.flac", .title = "Third Song", .artist = "Artist C", .album = "Tape LP",
         .genre = "Ambient", .track_number = 1u, .duration_seconds = 180u,
         .mtime_seconds = 1720000000ll, .audio_fingerprint = 0x103ull},
    };
    int64_t first_track_id = 0;
    for (uint32_t idx = 0u; idx < 3u; idx++) {
        int64_t inserted_id = 0;
        TEST_ASSERT_TRUE(library_db_upsert_track(&db, &tracks[idx], 0, &inserted_id));
        if (idx == 0u) {
            first_track_id = inserted_id;
        }
    }
    TEST_ASSERT_TRUE(library_db_recompute_aggregates(&db, NULL, 0u, NULL));
    const char *pl_paths[1] = {"/sd/1.flac"};
    TEST_ASSERT_TRUE(library_db_upsert_m3u_playlist(&db, "Mix 1", "/sd/mix1.m3u", pl_paths, 1u));
    struct library_db_collection albums_col = {LIBRARY_DB_COLLECTION_ALBUMS, 0};
    struct library_db_row album_rows[4];
    TEST_ASSERT_EQ_U32(3u, library_db_fetch_window(&db, &albums_col, LIBRARY_SORT_ALPHABETICAL, 0u,
                                                   4u, album_rows));
    TEST_ASSERT_TRUE(
        library_db_toggle_favorite(&db, LIBRARY_DB_FAVORITE_TRACK, first_track_id, NULL));
    TEST_ASSERT_TRUE(
        library_db_toggle_favorite(&db, LIBRARY_DB_FAVORITE_ALBUM, album_rows[0].id, NULL));

    struct library_controller ctrl;
    library_controller_initialize(&ctrl, &db, NULL);
    library_controller_set_active_playback(&ctrl, "/sd/1.flac", true);

    static const enum appearance_mode MODES[2] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};
    for (uint32_t m_idx = 0u; m_idx < 2u; m_idx++) {
        enum appearance_mode mode = MODES[m_idx];
        uint32_t canvas = theme_get_palette(mode)->canvas;

        /* Hub + Dive transition */
        library_controller_reset_to_hub(&ctrl, true);
        render_library_hub_transition_layer(&surface, &ctrl, mode, 0.7f);
        render_draw_library_frame(&surface, &ctrl, mode, 0.35f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        /* Albums Vinyl Crate + Sort Wheel + Sort Toast + Quick Actions */
        struct library_controller_action action;
        ctrl.view_stack[0].scroll_position = 1.0f;
        ctrl.view_stack[0].target_index = 1;
        struct touch_event d = {TOUCH_EVENT_DOWN, 244, 152, 100ull};
        struct touch_event u = {TOUCH_EVENT_UP, 244, 152, 140ull};
        library_controller_handle_touch(&ctrl, &d, &action);
        library_controller_handle_touch(&ctrl, &u, &action);
        ctrl.bloom_progress = 1.0f;
        ctrl.sort_wheel_open = true;
        ctrl.sort_wheel_progress = 1.0f;
        ctrl.sort_wheel_anchor_x = LIBRARY_CRATE_SORT_BTN_X;
        ctrl.sort_wheel_anchor_y = LIBRARY_CRATE_SORT_BTN_Y;
        ctrl.sort_wheel_hovered_slot = 2;
        ctrl.sort_toast_active = true;
        ctrl.sort_toast_remaining_seconds = 1.0f;
        snprintf(ctrl.sort_toast_text, sizeof(ctrl.sort_toast_text), "SORT \xC2\xB7 LIKED FIRST");
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        ctrl.sort_wheel_open = false;
        ctrl.sort_wheel_progress = 0.0f;
        ctrl.quick_actions_open = true;
        ctrl.quick_actions_progress = 1.0f;
        ctrl.quick_action_kind = LIB_QA_ALBUM;
        {
            const struct library_db_row *qa_row = library_controller_get_row(&ctrl, 0u);
            if (qa_row != NULL) {
                ctrl.quick_action_row = *qa_row;
            }
        }
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        ctrl.quick_actions_open = false;
        ctrl.quick_actions_progress = 0.0f;

        /* Album Tracklist Crystal Overlay + Track Quick Actions via Swipe Up */
        struct touch_event nd = {TOUCH_EVENT_DOWN, 180, 220, 200ull};
        struct touch_event nm = {TOUCH_EVENT_MOVE, 180, 150, 220ull};
        struct touch_event nu = {TOUCH_EVENT_UP, 180, 150, 240ull};
        library_controller_handle_touch(&ctrl, &nd, &action);
        library_controller_handle_touch(&ctrl, &nm, &action);
        library_controller_handle_touch(&ctrl, &nu, &action);
        ctrl.transition_progress = 1.0f;
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        ctrl.quick_actions_open = true;
        ctrl.quick_actions_progress = 1.0f;
        ctrl.quick_action_kind = LIB_QA_TRACK;
        {
            const struct library_db_row *qa_row = library_controller_get_row(&ctrl, 0u);
            if (qa_row != NULL) {
                ctrl.quick_action_row = *qa_row;
            }
        }
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        ctrl.quick_actions_open = false;
        ctrl.quick_actions_progress = 0.0f;

        /* Favorites -> ALBUMS with 4-slot Radial Sort Wheel */
        library_controller_reset_to_hub(&ctrl, true);
        struct touch_event fd = {TOUCH_EVENT_DOWN, 116, 152, 260ull};
        struct touch_event fu = {TOUCH_EVENT_UP, 116, 152, 290ull};
        library_controller_handle_touch(&ctrl, &fd, &action);
        library_controller_handle_touch(&ctrl, &fu, &action);
        ctrl.transition_progress = 1.0f;
        ctrl.sort_wheel_open = true;
        ctrl.sort_wheel_progress = 1.0f;
        ctrl.sort_wheel_anchor_x = LIBRARY_CRATE_SORT_BTN_X;
        ctrl.sort_wheel_anchor_y = LIBRARY_CRATE_SORT_BTN_Y;
        ctrl.sort_wheel_hovered_slot = 2;
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        ctrl.sort_wheel_open = false;
        ctrl.sort_wheel_progress = 0.0f;

        /* Playlists + Action Sheet + Hold-to-Delete arc */
        library_controller_reset_to_hub(&ctrl, true);
        struct touch_event pd = {TOUCH_EVENT_DOWN, 244, 152, 300ull};
        struct touch_event pu = {TOUCH_EVENT_UP, 244, 152, 340ull};
        library_controller_handle_touch(&ctrl, &pd, &action);
        library_controller_handle_touch(&ctrl, &pu, &action);
        ctrl.playlist_sheet_open = true;
        ctrl.playlist_sheet_progress = 1.0f;
        ctrl.delete_hold_progress = 0.55f;
        ctrl.seek_hud_alpha = 1.0f;
        ctrl.rim_slice_pulls[3] = 1.0f;
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    }

    library_controller_destroy(&ctrl);
    library_db_close(&db);
    (void)system(rm_cmd);
    free(pixels);
}

static void test_span_optimized_rect_and_circle_parity(void) {
    const uint32_t stride_pixels = 384u;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    struct framebuffer_surface surface = {pixels, stride_pixels};

    render_fill_canvas(&surface, 0xFF000000u);
    render_draw_filled_rect_alpha(&surface, 100.0f, 100.0f, 80.0f, 60.0f, 0xFFFFFFFFu, 0.5f);
    uint32_t center_pixel =
        pixels[render_map_coordinate_180(130u) * stride_pixels + render_map_coordinate_180(140u)];
    TEST_ASSERT_TRUE((center_pixel & 0xFFu) >= 126u && (center_pixel & 0xFFu) <= 130u);

    render_fill_canvas(&surface, 0xFF000000u);
    render_draw_filled_circle_aa(&surface, 180.0f, 180.0f, 40.0f, 0xFFFFFFFFu, 1.0f);
    uint32_t circle_center =
        pixels[render_map_coordinate_180(180u) * stride_pixels + render_map_coordinate_180(180u)];
    uint32_t circle_outside =
        pixels[render_map_coordinate_180(180u) * stride_pixels + render_map_coordinate_180(135u)];
    TEST_ASSERT_EQ_U32(0xFFFFFFFFu, circle_center);
    TEST_ASSERT_EQ_U32(0xFF000000u, circle_outside);
    free(pixels);
}

static void test_now_playing_screens_dark_and_light_with_custom_stride(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xCAFEBABEu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }
    struct framebuffer_surface surface = {pixels, stride_pixels};

    uint16_t *cover_rgb565 = malloc(64u * 64u * sizeof(uint16_t));
    TEST_ASSERT_TRUE(cover_rgb565 != NULL);
    for (uint32_t idx = 0u; idx < 64u * 64u; idx++) {
        cover_rgb565[idx] = 0xF800u; /* pure red */
    }
    render_fill_canvas(&surface, 0xFF000000u);
    render_blit_rgb565_circle_rotated(&surface, cover_rgb565, 64u, 64u, 180.0f, 180.0f, 60.0f,
                                      0.5f, 1.0f);
    uint32_t blit_center =
        pixels[render_map_coordinate_180(180u) * stride_pixels + render_map_coordinate_180(180u)];
    TEST_ASSERT_TRUE(((blit_center >> 16u) & 0xFFu) >= 240u);

    render_fill_canvas(&surface, 0xFF000000u);
    render_blit_rgb565_circle_rotated_shaded(&surface, cover_rgb565, 64u, 64u, 180.0f, 180.0f,
                                             60.0f, 0.5f, 1.0f, 64u, 0xFF000000u);
    uint32_t shaded_center =
        pixels[render_map_coordinate_180(180u) * stride_pixels + render_map_coordinate_180(180u)];
    uint32_t shaded_red = (shaded_center >> 16u) & 0xFFu;
    TEST_ASSERT_TRUE(shaded_red >= 55u && shaded_red <= 70u);
    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    free(cover_rgb565);

    struct playback_engine engine;
    playback_engine_initialize(&engine, NULL);
    struct now_playing_controller ctrl;
    now_playing_controller_initialize(&ctrl, &engine, NULL, NULL);

    for (uint32_t mode_idx = 0u; mode_idx < 2u; mode_idx++) {
        enum appearance_mode mode =
            (mode_idx == 0u) ? APPEARANCE_MODE_DARK : APPEARANCE_MODE_LIGHT;
        uint32_t canvas = theme_get_palette(mode)->canvas;

        /* Idle state */
        engine.has_active_track = false;
        render_draw_now_playing_frame(&surface, &ctrl, NULL, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        /* Active vinyl + Seek + Volume HUD + Quick Actions + Details + Lyrics */
        engine.has_active_track = true;
        engine.is_playing = true;
        engine.duration_ms = 180000u;
        engine.elapsed_ms = 45000u;
        snprintf(engine.active_track.title, sizeof(engine.active_track.title), "Shakti Sound");
        snprintf(engine.active_track.artist, sizeof(engine.active_track.artist), "A Hundred Drums");
        snprintf(engine.active_track.album, sizeof(engine.active_track.album), "A Hundred Drums");
        ctrl.is_seeking = true;
        ctrl.seek_expand_progress = 1.0f;
        ctrl.volume_hud_alpha = 1.0f;
        ctrl.volume_level = 110u; /* >85% High Output */
        ctrl.quick_actions_open = true;
        ctrl.quick_actions_progress = 1.0f;
        ctrl.lyrics_open = true;
        ctrl.lyrics_progress = 1.0f;
        render_draw_now_playing_frame(&surface, &ctrl, NULL, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);

        ctrl.details_sheet_open = true;
        ctrl.details_sheet_progress = 1.0f;
        ctrl.details_lyrics_banner_active = true;
        ctrl.details_lyrics_banner_alpha = 1.0f;
        render_draw_now_playing_frame(&surface, &ctrl, NULL, mode);
        assert_bezel_clip_and_content_present(pixels, stride_pixels, canvas);
        ctrl.details_lyrics_banner_active = false;
        ctrl.details_lyrics_banner_alpha = 0.0f;
        ctrl.details_sheet_open = false;
        ctrl.details_sheet_progress = 0.0f;
        TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    }
    free(pixels);
}

static void test_qol_visual_invariants(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }
    struct framebuffer_surface surface = {pixels, stride_pixels};

    /* 1. Now Playing: outer progress arc ONLY in Quick Actions; Info/Mix+ hide Quick Actions;
     * Queue removes bottom hint; Volume HUD removes right track and tints 85%+ zone */
    struct playback_engine engine;
    playback_engine_initialize(&engine, NULL);
    engine.has_active_track = true;
    engine.is_playing = true;
    engine.duration_ms = 180000u;
    engine.elapsed_ms = 90000u; /* 50% progress -> arc covers 3 o'clock (358, 180) */
    snprintf(engine.active_track.title, sizeof(engine.active_track.title), "Track");
    snprintf(engine.active_track.artist, sizeof(engine.active_track.artist), "Artist");
    snprintf(engine.active_track.album, sizeof(engine.active_track.album), "Album");

    struct now_playing_controller np;
    now_playing_controller_initialize(&np, &engine, NULL, NULL);
    now_playing_controller_enter(&np, NP_RETURN_HOME, NP_OPEN_FROM_HOME, true, 0.0f, 36u);
    np.interpolated_elapsed_ms = 90000.0f;

    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);

    /* Full Bleed: no outer progress arc at (358, 180) */
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t full_bleed_edge = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                      render_map_coordinate_180(358u)];
    TEST_ASSERT_TRUE(full_bleed_edge != dark->signal_highlight);

    /* Quick Actions open: outer progress arc visible at (358, 180) */
    np.quick_actions_open = true;
    np.quick_actions_progress = 1.0f;
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t qa_edge = pixels[render_map_coordinate_180(180u) * stride_pixels +
                              render_map_coordinate_180(358u)];
    TEST_ASSERT_EQ_U32(dark->signal_highlight, qa_edge);

    /* Info open: hides Quick Actions & outer progress arc */
    np.details_sheet_open = true;
    np.details_sheet_progress = 1.0f;
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t info_edge = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                render_map_coordinate_180(358u)];
    TEST_ASSERT_TRUE(info_edge != dark->signal_highlight);
    np.details_sheet_open = false;
    np.details_sheet_progress = 0.0f;

    /* Mix+ open: hides Quick Actions & outer progress arc */
    np.playlist_picker_open = true;
    np.playlist_picker_progress = 1.0f;
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t mix_edge = pixels[render_map_coordinate_180(180u) * stride_pixels +
                               render_map_coordinate_180(358u)];
    TEST_ASSERT_TRUE(mix_edge != dark->signal_highlight);
    np.playlist_picker_open = false;
    np.playlist_picker_progress = 0.0f;
    np.quick_actions_open = false;
    np.quick_actions_progress = 0.0f;

    /* Volume HUD: right-bezel track removed at (346, 180); 85%+ ring zone tinted red at 30% vol */
    np.volume_hud_active = true;
    np.volume_hud_alpha = 1.0f;
    np.volume_level = 36u;
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t right_track_px = pixels[render_map_coordinate_180(180u) * stride_pixels +
                                     render_map_coordinate_180(346u)];
    TEST_ASSERT_EQ_U32(0xFF141820u, right_track_px);
    uint32_t high_zone_px = pixels[render_map_coordinate_180(133u) * stride_pixels +
                                   render_map_coordinate_180(154u)];
    uint32_t hz_r = (high_zone_px >> 16u) & 0xFFu;
    uint32_t hz_g = (high_zone_px >> 8u) & 0xFFu;
    uint32_t hz_b = high_zone_px & 0xFFu;
    TEST_ASSERT_TRUE(hz_r > hz_g && hz_r > hz_b);
    np.volume_hud_active = false;
    np.volume_hud_alpha = 0.0f;

    /* Queue sheet: bottom hint text removed (y = 326 across x = 140..220 is uniform dimmed bg) */
    snprintf(engine.context_title, sizeof(engine.context_title), "Album");
    np.queue_sheet_open = true;
    np.queue_sheet_progress = 1.0f;
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t q_ref = pixels[render_map_coordinate_180(326u) * stride_pixels +
                            render_map_coordinate_180(140u)];
    for (uint32_t logical_x = 141u; logical_x <= 220u; logical_x++) {
        uint32_t px = pixels[render_map_coordinate_180(326u) * stride_pixels +
                             render_map_coordinate_180(logical_x)];
        TEST_ASSERT_EQ_U32(q_ref, px);
    }

    /* Queue header with context_title: tightened "TRACK ..." sits around y=78, clear at y=86..90 */
    uint32_t hdr_bg_78 = pixels[render_map_coordinate_180(78u) * stride_pixels +
                                render_map_coordinate_180(120u)];
    bool found_track_at_78 = false;
    for (uint32_t ly = 75u; ly <= 81u && !found_track_at_78; ly++) {
        for (uint32_t lx = 130u; lx <= 230u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            if (px != hdr_bg_78 && ((px >> 8u) & 0xFFu) > 0x20u) {
                found_track_at_78 = true;
                break;
            }
        }
    }
    TEST_ASSERT_TRUE(found_track_at_78);
    for (uint32_t ly = 86u; ly <= 90u; ly++) {
        for (uint32_t lx = 130u; lx <= 230u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            TEST_ASSERT_TRUE(((px >> 8u) & 0xFFu) < 0x20u);
        }
    }

    /* Queue header with empty context_title: collapses "TRACK ..." up to y=58, clearing y=75..81 */
    engine.context_title[0] = '\0';
    render_draw_now_playing_frame(&surface, &np, NULL, APPEARANCE_MODE_DARK);
    uint32_t hdr_bg_58 = pixels[render_map_coordinate_180(58u) * stride_pixels +
                                render_map_coordinate_180(120u)];
    bool found_track_at_58 = false;
    for (uint32_t ly = 55u; ly <= 61u && !found_track_at_58; ly++) {
        for (uint32_t lx = 130u; lx <= 230u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            if (px != hdr_bg_58 && ((px >> 8u) & 0xFFu) > 0x20u) {
                found_track_at_58 = true;
                break;
            }
        }
    }
    TEST_ASSERT_TRUE(found_track_at_58);
    for (uint32_t ly = 75u; ly <= 81u; ly++) {
        for (uint32_t lx = 130u; lx <= 230u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            TEST_ASSERT_TRUE(((px >> 8u) & 0xFFu) < 0x20u);
        }
    }

    /* 2. Home Menu: real album art stays visible at scroll=0.50f & battery icon colors */
    struct library_cover_cache cover_cache;
    library_cover_cache_initialize(&cover_cache, NULL);
    cover_cache.slots[0].occupied = true;
    cover_cache.slots[0].album_id = 42ull;
    cover_cache.slots[0].last_used_tick = 1ull;
    for (uint32_t idx = 0u; idx < LIBRARY_COVER_PIXEL_COUNT; idx++) {
        cover_cache.slots[0].pixels[idx] = 0x07E0u; /* pure green */
    }
    struct library_controller lib;
    library_controller_initialize(&lib, NULL, &cover_cache);
    lib.has_active_track = true;
    lib.active_album_uid = 42ull;

    struct home_render_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.active_screen = ACTIVE_SCREEN_HOME;
    snap.entry_progress = 1.0f;
    snap.scroll_position = 0.50f;
    snap.telemetry.playback_mode = HOME_PLAYBACK_PLAYING;
    snap.telemetry.volume_percent = 50u;
    snap.telemetry.battery_valid = true;

    static const enum appearance_mode MODES[2] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};
    for (uint32_t mode_idx = 0u; mode_idx < 2u; mode_idx++) {
        enum appearance_mode mode = MODES[mode_idx];
        const struct appearance_palette *palette = theme_get_palette(mode);
        snap.appearance_mode = mode;
        snap.telemetry.battery_percent = 80u;
        render_draw_home_with_library_frame(&surface, &snap, &lib);

        /* At scroll=0.50, Now Playing cube is centered around x=116, y=155; green cover must appear */
        bool found_green_cover = false;
        for (uint32_t ly = 120u; ly <= 185u && !found_green_cover; ly++) {
            for (uint32_t lx = 90u; lx <= 142u; lx++) {
                uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                     render_map_coordinate_180(lx)];
                uint32_t r = (px >> 16u) & 0xFFu;
                uint32_t g = (px >> 8u) & 0xFFu;
                uint32_t b = px & 0xFFu;
                if (g > 180u && r < 90u && b < 90u) {
                    found_green_cover = true;
                    break;
                }
            }
        }
        TEST_ASSERT_TRUE(found_green_cover);

        /* Battery icon color checks in top beacon (y=44..55, x=190..265) */
        uint8_t test_pcts[4] = {80u, 25u, 10u, 5u};
        for (uint32_t b_idx = 0u; b_idx < 4u; b_idx++) {
            snap.telemetry.battery_percent = test_pcts[b_idx];
            render_draw_home_with_library_frame(&surface, &snap, &lib);
            uint32_t expected_col =
                (test_pcts[b_idx] <= 10u)
                    ? palette->signal_alert
                    : ((test_pcts[b_idx] <= 25u)
                           ? (mode == APPEARANCE_MODE_DARK ? 0xFFFF8C1Au : 0xFFE86A14u)
                           : palette->ink_primary);
            bool found_bat_col = false;
            for (uint32_t ly = 43u; ly <= 55u && !found_bat_col; ly++) {
                for (uint32_t lx = 195u; lx <= 265u; lx++) {
                    if (pixels[render_map_coordinate_180(ly) * stride_pixels +
                               render_map_coordinate_180(lx)] == expected_col) {
                        found_bat_col = true;
                        break;
                    }
                }
            }
            TEST_ASSERT_TRUE(found_bat_col);
        }
    }

    /* 3. Albums crate: top counter "01 / 04" below "Albums", tightened title band, no bottom counter */
    lib.stack_depth = 2u;
    lib.transition_progress = 1.0f;
    lib.bloom_progress = 1.0f;
    struct library_view_frame *alb_view = &lib.view_stack[1];
    memset(alb_view, 0, sizeof(*alb_view));
    alb_view->kind = LIB_VIEW_ALBUMS;
    snprintf(alb_view->title, sizeof(alb_view->title), "Albums");
    snprintf(alb_view->subtitle, sizeof(alb_view->subtitle), "01 / 04");
    alb_view->item_count = 4u;
    lib.viewport_start = 0u;
    lib.viewport_count = 1u;
    memset(&lib.viewport_rows[0], 0, sizeof(lib.viewport_rows[0]));
    lib.viewport_rows[0].id = 1;
    lib.viewport_rows[0].uid = 42ull;
    lib.viewport_rows[0].count = 5u;
    snprintf(lib.viewport_rows[0].title, sizeof(lib.viewport_rows[0].title), "Test Album");
    snprintf(lib.viewport_rows[0].subtitle, sizeof(lib.viewport_rows[0].subtitle), "Test Artist");

    render_draw_library_frame(&surface, &lib, APPEARANCE_MODE_DARK, 0.0f);
    bool found_top_counter = false;
    for (uint32_t ly = 56u; ly <= 64u && !found_top_counter; ly++) {
        for (uint32_t lx = 150u; lx <= 210u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            if (px != dark->canvas) {
                found_top_counter = true;
                break;
            }
        }
    }
    TEST_ASSERT_TRUE(found_top_counter);

    bool found_tight_album_title = false;
    for (uint32_t ly = 228u; ly <= 242u && !found_tight_album_title; ly++) {
        for (uint32_t lx = 130u; lx <= 230u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            if (px == dark->ink_primary) {
                found_tight_album_title = true;
                break;
            }
        }
    }
    TEST_ASSERT_TRUE(found_tight_album_title);

    for (uint32_t ly = 282u; ly <= 292u; ly++) {
        for (uint32_t lx = 150u; lx <= 210u; lx++) {
            uint32_t px = pixels[render_map_coordinate_180(ly) * stride_pixels +
                                 render_map_coordinate_180(lx)];
            TEST_ASSERT_TRUE(((px >> 8u) & 0xFFu) < 0x35u);
        }
    }

    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    library_controller_destroy(&lib);
    library_cover_cache_destroy(&cover_cache);
    free(pixels);
}

static uint32_t keyboard_region_signature(const struct keyboard_controller *controller,
                                          uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
    static uint32_t pixels[SCREEN_HEIGHT * SCREEN_WIDTH];
    struct framebuffer_surface surface = {.pixels = pixels, .stride_pixels = SCREEN_WIDTH};
    render_draw_keyboard_frame(&surface, controller, APPEARANCE_MODE_DARK);
    uint32_t signature = 0;
    for (uint32_t row = top; row < top + height; row++) {
        for (uint32_t column = left; column < left + width; column++) {
            signature = signature * 31u + pixels[render_map_coordinate_180(row) * SCREEN_WIDTH +
                                                  render_map_coordinate_180(column)];
        }
    }
    return signature;
}

static void test_keyboard_clean_background_across_shift(void) {
    static uint32_t pixels[SCREEN_HEIGHT * SCREEN_WIDTH];
    static uint32_t reference[SCREEN_HEIGHT * SCREEN_WIDTH];
    struct framebuffer_surface surface = {.pixels = pixels, .stride_pixels = SCREEN_WIDTH};
    struct framebuffer_surface tile = {.pixels = reference, .stride_pixels = SCREEN_WIDTH};
    struct keyboard_controller keyboard;
    keyboard_controller_initialize(&keyboard);
    struct keyboard_config config = {.max_length = 48u};
    keyboard_controller_open(&keyboard, &config);
    keyboard.entry_progress = 1.0f;
    const enum keyboard_shift_state shifts[] = {
        KEYBOARD_SHIFT_LOWER, KEYBOARD_SHIFT_ONESHOT, KEYBOARD_SHIFT_CAPS, KEYBOARD_SHIFT_LOWER
    };
    for (int32_t mode = APPEARANCE_MODE_DARK; mode <= APPEARANCE_MODE_LIGHT; mode++) {
        const struct appearance_palette *palette = theme_get_palette(mode);
        render_fill_canvas(&tile, palette->canvas);
        render_draw_filled_rect_alpha(&tile, 97, 108.5f, 22, 15, palette->surface, 0.525f * 0.75f);
        uint32_t settled_edges[4];
        for (size_t phase = 0; phase < sizeof(shifts) / sizeof(shifts[0]); phase++) {
            keyboard.shift_state = shifts[phase];
            uint32_t first_edge = 0;
            for (int32_t frame = 0; frame < 60; frame++) {
                keyboard_controller_step(&keyboard, 1.0f / 60.0f);
                render_draw_keyboard_frame(&surface, &keyboard, mode);
                size_t center = render_map_coordinate_180(116) * SCREEN_WIDTH + render_map_coordinate_180(116);
                TEST_ASSERT_TRUE(memcmp(pixels + center, reference + center, 17 * sizeof(*pixels)) == 0);
                uint32_t edge = 0;
                for (uint32_t row = 104; row <= 110; row++) {
                    edge = edge * 31u + pixels[render_map_coordinate_180(row) * SCREEN_WIDTH +
                                              render_map_coordinate_180(108)];
                }
                if (frame == 0) {
                    first_edge = edge;
                }
                if (frame == 59) {
                    settled_edges[phase] = edge;
                    if (phase > 0) {
                        TEST_ASSERT_TRUE(first_edge != edge);
                        TEST_ASSERT_TRUE(settled_edges[phase - 1] != edge);
                    }
                }
            }
        }
        TEST_ASSERT_EQ_U32(settled_edges[0], settled_edges[3]);
    }
}

static void test_keyboard_confirm_relief_and_travel(void) {
    struct keyboard_controller keyboard;
    keyboard_controller_initialize(&keyboard);
    struct keyboard_config config = {.initial_text = "Music", .max_length = 48};
    keyboard_controller_open(&keyboard, &config);
    keyboard.entry_progress = 1;
    uint32_t top = keyboard_region_signature(&keyboard, 178, 170, 4, 1);
    uint32_t face = keyboard_region_signature(&keyboard, 178, 179, 4, 1);
    TEST_ASSERT_EQ_U32(face, top);
    keyboard.pointer_active = true;
    keyboard.interaction_state = KEYBOARD_STATE_UTILITY_HOLD;
    keyboard.pressed_utility = KEYBOARD_UTIL_CONFIRM;
    for (uint32_t frame = 0; frame < 20; frame++) keyboard_controller_step(&keyboard, 1.0f / 60.0f);
    TEST_ASSERT_TRUE(top != keyboard_region_signature(&keyboard, 178, 170, 4, 1));
    keyboard.pointer_active = false;
    keyboard.interaction_state = KEYBOARD_STATE_RESTING;
    for (uint32_t frame = 0; frame < 30; frame++) keyboard_controller_step(&keyboard, 1.0f / 60.0f);
    TEST_ASSERT_EQ_U32(top, keyboard_region_signature(&keyboard, 178, 170, 4, 1));
}

static void test_keyboard_control_polarity(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {.title = "EDIT", .max_length = 48u};
    keyboard_controller_open(&controller, &config);
    controller.entry_progress = 1.0f;
    const struct appearance_palette *palette = theme_get_palette(APPEARANCE_MODE_DARK);
    TEST_ASSERT_EQ_U32(palette->ink_primary, keyboard_region_signature(&controller, 138, 243, 1, 1));
    controller.status.is_valid = true;
    uint32_t upper_corner = keyboard_region_signature(&controller, 150, 170, 6, 6);
    uint32_t lower_corner = keyboard_region_signature(&controller, 205, 225, 6, 6);
    controller.status.is_valid = false;
    TEST_ASSERT_EQ_U32(upper_corner, keyboard_region_signature(&controller, 150, 170, 6, 6));
    TEST_ASSERT_EQ_U32(lower_corner, keyboard_region_signature(&controller, 205, 225, 6, 6));
    controller.active_sector_index = 0;
    TEST_ASSERT_EQ_U32(palette->signal_highlight, keyboard_region_signature(&controller, 43, 166, 1, 1));
}

static void test_keyboard_group_label_and_checkmark_edges(void) {
    static uint32_t pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    struct framebuffer_surface surface = {.pixels = pixels, .stride_pixels = SCREEN_WIDTH};
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {.initial_text = "Music", .max_length = 48};
    keyboard_controller_open(&controller, &config);
    controller.entry_progress = 1;
    render_draw_keyboard_frame(&surface, &controller, APPEARANCE_MODE_DARK);
    uint32_t ink = theme_get_palette(APPEARANCE_MODE_DARK)->signal_highlight_ink;
    uint32_t fill = pixels[render_map_coordinate_180(197) * SCREEN_WIDTH + render_map_coordinate_180(178)];
    bool partial_coverage = false;
    for (uint32_t row = 198; row <= 204; row++) {
        for (uint32_t column = 180; column <= 187; column++) {
            uint32_t color = pixels[render_map_coordinate_180(row) * SCREEN_WIDTH + render_map_coordinate_180(column)];
            if (color != ink && color != fill && ((color >> 8) & 255u) > 32u &&
                ((color >> 8) & 255u) < 200u) {
                partial_coverage = true;
            }
        }
    }
    TEST_ASSERT_TRUE(partial_coverage);
    /* Count empty columns between the three illuminated glyphs of the ABC sector. */
    int32_t last_ink = -1;
    uint32_t gaps = 0;
    for (int32_t column = 24; column <= 57; column++) {
        bool has_ink = false;
        for (uint32_t row = 154; row <= 166; row++) {
            uint32_t color = pixels[render_map_coordinate_180(row) * SCREEN_WIDTH + render_map_coordinate_180(column)];
            has_ink |= (color & 255u) > 45u;
        }
        if (has_ink) {
            if (last_ink >= 0 && column > last_ink + 1) {
                TEST_ASSERT_EQ_U32(2, column - last_ink - 1);
                gaps++;
            }
            last_ink = column;
        }
    }
    TEST_ASSERT_EQ_U32(2, gaps);
}

static void test_keyboard_letter_spacing_and_scroll(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {.initial_text = "M", .max_length = 48u};
    keyboard_controller_open(&controller, &config);
    const struct bitmap_glyph *letter = font_atlas_lookup_glyph(font_atlas_get(FONT_STYLE_MONO_13), 'M');
    uint32_t first = keyboard_region_signature(&controller, 86, 54, letter->width, 18);
    snprintf(controller.text, sizeof(controller.text), "MM");
    controller.cursor_codepoint_index = 2;
    TEST_ASSERT_EQ_U32(first, keyboard_region_signature(&controller, 86 + letter->width + 2,
                                                        54, letter->width, 18));
    memset(controller.text, 'M', 32);
    controller.text[32] = '\0';
    controller.cursor_codepoint_index = 32;
    TEST_ASSERT_EQ_U32(first, keyboard_region_signature(&controller, 86, 54, letter->width, 18));
}

static void test_keyboard_accent_progress_and_group_gap(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {.max_length = 48u};
    keyboard_controller_open(&controller, &config);
    controller.entry_progress = controller.bloom_progress = 1;
    controller.interaction_state = KEYBOARD_STATE_STICKY_BLOOM;
    controller.active_sector_index = 7;
    uint32_t gap = keyboard_region_signature(&controller, 82, 167, 19, 15);
    controller.active_sector_index = 0;
    TEST_ASSERT_EQ_U32(gap, keyboard_region_signature(&controller, 82, 167, 19, 15));
    controller.hovered_key_index = 0;
    controller.interaction_state = KEYBOARD_STATE_SLIDE_HOVER;
    struct keyboard_rect keys[4];
    keyboard_get_bloom_rects(3, keys);
    uint32_t left = (uint32_t)keys[0].x + 7;
    uint32_t top = (uint32_t)keys[0].y + 2;
    uint32_t bottom = (uint32_t)(keys[0].y + keys[0].height) - 8;
    uint32_t top_before = keyboard_region_signature(&controller, left, top, 32, 7);
    uint32_t bottom_before = keyboard_region_signature(&controller, left, bottom, 32, 7);
    controller.diacritic_hold_seconds = KEYBOARD_DIACRITIC_HOLD_SECONDS - 0.01f;
    TEST_ASSERT_TRUE(top_before != keyboard_region_signature(&controller, left, top, 32, 7));
    TEST_ASSERT_EQ_U32(bottom_before, keyboard_region_signature(&controller, left, bottom, 32, 7));
}

static void test_keyboard_long_text_caret(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {.initial_text = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
                                     .max_length = 48u};
    keyboard_controller_open(&controller, &config);
    /* The block caret fits before the 18 px lookahead at the right of the field. */
    uint32_t lit = keyboard_region_signature(&controller, 260, 56, 8, 16);
    controller.elapsed_seconds = 0.8f;
    TEST_ASSERT_TRUE(lit != keyboard_region_signature(&controller, 260, 56, 8, 16));
}

static void test_keyboard_edit_feedback(void) {
    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {.title = "EDIT", .initial_text = "aéz",
                                     .initial_mode = KEYBOARD_MODE_ALPHA_LOWER, .max_length = 48u};
    keyboard_controller_open(&controller, &config);
    controller.cursor_codepoint_index = 2;
    uint32_t resting = keyboard_region_signature(&controller, 80, 54, 140, 20);
    controller.active_sector_index = 0;
    controller.hovered_key_index = 1;
    controller.interaction_state = KEYBOARD_STATE_SLIDE_HOVER;
    TEST_ASSERT_TRUE(resting != keyboard_region_signature(&controller, 80, 54, 140, 20));
    controller.interaction_state = KEYBOARD_STATE_RESTING;
    controller.hovered_key_index = -1;
    uint32_t lowercase = keyboard_region_signature(&controller, 80, 20, 200, 22);
    controller.shift_state = KEYBOARD_SHIFT_CAPS;
    TEST_ASSERT_EQ_U32(lowercase, keyboard_region_signature(&controller, 80, 20, 200, 22));
    controller.page = KEYBOARD_PAGE_NUM;
    TEST_ASSERT_EQ_U32(lowercase, keyboard_region_signature(&controller, 80, 20, 200, 22));
    controller.page = KEYBOARD_PAGE_ABC;
    snprintf(controller.title, sizeof(controller.title), "RENAME PLAYLIST");
    uint32_t rename_title = keyboard_region_signature(&controller, 80, 20, 200, 22);
    controller.title[strlen(controller.title) - 1] = 'X';
    TEST_ASSERT_TRUE(rename_title != keyboard_region_signature(&controller, 80, 20, 200, 22));
    uint32_t divider = keyboard_region_signature(&controller, 80, 101, 200, 5);
    controller.background_strike_direction = -1;
    controller.background_strike_impulse = 1.0f;
    TEST_ASSERT_TRUE(divider != keyboard_region_signature(&controller, 80, 101, 200, 5));

    controller.mask_password = true;
    controller.password_reveal_remaining_seconds = KEYBOARD_PASSWORD_REVEAL_SECONDS;
    controller.password_reveal_codepoint_index = 1;
    uint32_t masked = keyboard_region_signature(&controller, 80, 54, 140, 20);
    controller.password_revealed = true;
    snprintf(controller.text, sizeof(controller.text), "*é*");
    TEST_ASSERT_EQ_U32(masked, keyboard_region_signature(&controller, 80, 54, 140, 20));
}

static void test_keyboard_screens_dark_and_light(void) {
    const uint32_t stride_pixels = 384u;
    uint32_t *pixels = malloc(stride_pixels * SCREEN_HEIGHT * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    struct framebuffer_surface surface = {.pixels = pixels, .stride_pixels = stride_pixels};

    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);
    const struct appearance_palette *light = theme_get_palette(APPEARANCE_MODE_LIGHT);

    struct keyboard_controller controller;
    keyboard_controller_initialize(&controller);
    struct keyboard_config config = {
        .title = "NEW PLAYLIST",
        .initial_text = "Late Night",
        .max_length = 48u,
        .initial_mode = KEYBOARD_MODE_ALPHA_SHIFT,
    };
    keyboard_controller_open(&controller, &config);

    /* 1. Resting Dark Mode */
    render_draw_keyboard_frame(&surface, &controller, APPEARANCE_MODE_DARK);
    assert_full_canvas_and_content_present(pixels, stride_pixels, dark->canvas);

    /* 2. Active Bloom + Hover Light Mode */
    controller.active_sector_index = 5;
    controller.hovered_key_index = 1;
    controller.interaction_state = KEYBOARD_STATE_SLIDE_HOVER;
    render_draw_keyboard_frame(&surface, &controller, APPEARANCE_MODE_LIGHT);
    assert_full_canvas_and_content_present(pixels, stride_pixels, light->canvas);

    /* 3. Accent Bloom + Back-Swipe Dark Mode */
    controller.diacritic_base_letter = 'A';
    controller.interaction_state = KEYBOARD_STATE_BACK_SWIPE;
    controller.back_swipe_progress = 0.6f;
    render_draw_keyboard_frame(&surface, &controller, APPEARANCE_MODE_DARK);
    assert_full_canvas_and_content_present(pixels, stride_pixels, dark->canvas);

    /* 4. Cursor Scrub + CAPS + Alert Banner Light & Dark Mode */
    controller.diacritic_base_letter = '\0';
    controller.back_swipe_progress = 0.0f;
    controller.interaction_state = KEYBOARD_STATE_CURSOR_SCRUB;
    controller.shift_state = KEYBOARD_SHIFT_CAPS;
    controller.cursor_codepoint_index = 4u;
    controller.status.is_alert = true;
    snprintf(controller.status.message, sizeof(controller.status.message), "NAME ALREADY EXISTS");
    render_draw_keyboard_frame(&surface, &controller, APPEARANCE_MODE_DARK);
    assert_full_canvas_and_content_present(pixels, stride_pixels, dark->canvas);

    controller.page = KEYBOARD_PAGE_NUM;
    render_draw_keyboard_frame(&surface, &controller, APPEARANCE_MODE_LIGHT);
    assert_full_canvas_and_content_present(pixels, stride_pixels, light->canvas);

    free(pixels);
}

static void test_render_playlists_and_picker_smoke(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xCAFEBABEu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }
    struct framebuffer_surface surface = {.pixels = pixels, .stride_pixels = stride_pixels};

    char db_directory[128];
    snprintf(db_directory, sizeof(db_directory), "/tmp/dialos_pl_render_test_%d", (int)getpid());
    char rm_cmd[160];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf \"%s\"", db_directory);
    (void)system(rm_cmd);
    mkdir(db_directory, 0755);

    struct library_db db;
    TEST_ASSERT_TRUE(library_db_open(&db, db_directory));
    struct library_db_track_input tracks[2] = {
        {.path = "/sd/p1.flac", .title = "Night Drive", .artist = "A1", .album = "LP1",
         .genre = "Synth", .track_number = 1u, .duration_seconds = 180u,
         .mtime_seconds = 1700000000ll, .audio_fingerprint = 0x201ull},
        {.path = "/sd/p2.flac", .title = "Dawn Pulse", .artist = "A2", .album = "LP2",
         .genre = "Ambient", .track_number = 1u, .duration_seconds = 200u,
         .mtime_seconds = 1710000000ll, .audio_fingerprint = 0x202ull},
    };
    for (uint32_t idx = 0u; idx < 2u; idx++) {
        TEST_ASSERT_TRUE(library_db_upsert_track(&db, &tracks[idx], 0, NULL));
    }
    TEST_ASSERT_TRUE(library_db_recompute_aggregates(&db, NULL, 0u, NULL));

    struct library_controller ctrl;
    library_controller_initialize(&ctrl, &db, NULL);
    struct library_controller_action action;

    static const enum appearance_mode MODES[2] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};
    for (uint32_t mode_idx = 0u; mode_idx < 2u; mode_idx++) {
        enum appearance_mode mode = MODES[mode_idx];
        uint32_t canvas = theme_get_palette(mode)->canvas;

        /* 1. Empty Playlists view (+ NEW PLAYLIST CTA + lower arc dock) */
        library_controller_reset_to_hub(&ctrl, true);
        struct touch_event pl_down = {TOUCH_EVENT_DOWN, 244, 152, 100ull};
        struct touch_event pl_up = {TOUCH_EVENT_UP, 244, 152, 140ull};
        library_controller_handle_touch(&ctrl, &pl_down, &action);
        library_controller_handle_touch(&ctrl, &pl_up, &action);
        ctrl.transition_progress = 1.0f;
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        /* 2. Shared Full-Circle ADD TO PLAYLIST Sheet (0 playlists trailing '+', then 3 items) */
        render_draw_playlist_picker_sheet(&surface, "Night Drive", NULL, 0u, 0.0f, 0, 1.0f, 0.5f,
                                          mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        struct library_db_playlist_membership items[3] = {
            {.playlist_id = 1, .name = "Late Mix", .contains_track = true},
            {.playlist_id = 2, .name = "Road Trip", .contains_track = false},
            {.playlist_id = 3, .name = "Focus", .contains_track = true},
        };
        render_draw_playlist_picker_sheet(&surface, "Night Drive", items, 3u, 0.0f, 1, 1.0f, 1.2f,
                                          mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);
    }

    /* 3. Populated Playlists + 2x2 Action Sheet + Edit Songs + Save Confirm + LIB_QA_TRACK */
    int64_t pl_id = 0;
    TEST_ASSERT_TRUE(library_db_create_playlist(&db, "Road Trip", 1500, &pl_id));
    library_controller_refresh_catalog_views(&ctrl);
    library_controller_reset_to_hub(&ctrl, true);
    struct touch_event pl_down2 = {TOUCH_EVENT_DOWN, 244, 152, 200ull};
    struct touch_event pl_up2 = {TOUCH_EVENT_UP, 244, 152, 240ull};
    library_controller_handle_touch(&ctrl, &pl_down2, &action);
    library_controller_handle_touch(&ctrl, &pl_up2, &action);
    ctrl.transition_progress = 1.0f;

    for (uint32_t mode_idx = 0u; mode_idx < 2u; mode_idx++) {
        enum appearance_mode mode = MODES[mode_idx];
        uint32_t canvas = theme_get_palette(mode)->canvas;

        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        ctrl.playlist_sheet_open = true;
        ctrl.playlist_sheet_progress = 1.0f;
        ctrl.playlist_sheet_id = pl_id;
        snprintf(ctrl.playlist_sheet_name, sizeof(ctrl.playlist_sheet_name), "Road Trip");
        ctrl.playlist_sheet_track_count = 1u;
        ctrl.delete_hold_progress = 0.5f;
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);
        ctrl.playlist_sheet_open = false;
        ctrl.playlist_sheet_progress = 0.0f;
        ctrl.delete_hold_progress = 0.0f;

        ctrl.quick_actions_open = true;
        ctrl.quick_actions_progress = 1.0f;
        ctrl.quick_action_kind = LIB_QA_TRACK;
        snprintf(ctrl.quick_action_row.title, sizeof(ctrl.quick_action_row.title), "Night Drive");
        snprintf(ctrl.quick_action_row.subtitle, sizeof(ctrl.quick_action_row.subtitle), "A1");
        ctrl.quick_action_pressed = true;
        ctrl.quick_action_pressed_button = 1;
        render_draw_library_frame(&surface, &ctrl, mode, 0.0f);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);
        ctrl.quick_actions_open = false;
        ctrl.quick_actions_progress = 0.0f;
        ctrl.quick_action_pressed = false;
    }

    /* Enter Edit Songs via 2x2 EDIT medallion and render ALL SONGS, IN MIX, and Save Confirm */
    struct touch_event hold_down = {TOUCH_EVENT_DOWN, 180, 126, 300ull};
    library_controller_handle_touch(&ctrl, &hold_down, &action);
    for (uint32_t tick = 0u; tick < 26u; tick++) {
        library_controller_step(&ctrl, 0.02f);
    }
    struct touch_event hold_up = {TOUCH_EVENT_UP, 180, 126, 820ull};
    library_controller_handle_touch(&ctrl, &hold_up, &action);
    struct touch_event edit_down = {TOUCH_EVENT_DOWN, 128, 216, 900ull};
    struct touch_event edit_up = {TOUCH_EVENT_UP, 128, 216, 940ull};
    library_controller_handle_touch(&ctrl, &edit_down, &action);
    library_controller_handle_touch(&ctrl, &edit_up, &action);
    ctrl.transition_progress = 1.0f;

    /* Stage 1 track */
    struct touch_event row_down = {TOUCH_EVENT_DOWN, 180, 126, 1000ull};
    struct touch_event row_up = {TOUCH_EVENT_UP, 180, 126, 1040ull};
    library_controller_handle_touch(&ctrl, &row_down, &action);
    library_controller_handle_touch(&ctrl, &row_up, &action);
    render_draw_library_frame(&surface, &ctrl, APPEARANCE_MODE_DARK, 0.0f);
    assert_full_canvas_and_content_present(pixels, stride_pixels,
                                           theme_get_palette(APPEARANCE_MODE_DARK)->canvas);

    /* Switch to IN MIX tab */
    struct touch_event tab_down = {TOUCH_EVENT_DOWN, 240, 28, 1100ull};
    struct touch_event tab_up = {TOUCH_EVENT_UP, 240, 28, 1140ull};
    library_controller_handle_touch(&ctrl, &tab_down, &action);
    library_controller_handle_touch(&ctrl, &tab_up, &action);
    ctrl.edit_tab_blend = 1.0f;
    render_draw_library_frame(&surface, &ctrl, APPEARANCE_MODE_LIGHT, 0.0f);
    assert_full_canvas_and_content_present(pixels, stride_pixels,
                                           theme_get_palette(APPEARANCE_MODE_LIGHT)->canvas);

    /* Save Confirm overlay */
    ctrl.edit_save_confirm_open = true;
    ctrl.edit_save_confirm_progress = 1.0f;
    ctrl.edit_save_hold_progress = 0.5f;
    render_draw_library_frame(&surface, &ctrl, APPEARANCE_MODE_DARK, 0.0f);
    assert_full_canvas_and_content_present(pixels, stride_pixels,
                                           theme_get_palette(APPEARANCE_MODE_DARK)->canvas);

    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    library_controller_destroy(&ctrl);
    library_db_close(&db);
    (void)system(rm_cmd);
    free(pixels);
}

static void test_boot_redesign_visual_invariants(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }

    struct framebuffer_surface surface = {pixels, stride_pixels};
    static const enum appearance_mode MODES[2] = {APPEARANCE_MODE_DARK, APPEARANCE_MODE_LIGHT};

    for (uint32_t mode_index = 0u; mode_index < 2u; mode_index++) {
        enum appearance_mode mode = MODES[mode_index];
        const struct appearance_palette *palette = theme_get_palette(mode);
        uint32_t canvas = palette->canvas;

        /* Act 01 Wake: laser slit (0.08), polarity inversion flash (0.60), and 30-deg iso morph (0.85) */
        struct boot_render_snapshot wake_slit = {
            .phase = BOOT_PHASE_WAKE,
            .act_progress = 0.08f,
            .elapsed_seconds = 0.07f,
            .status_label = "MEM // CHECK",
        };
        render_draw_boot_frame(&surface, &wake_slit, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot wake_flash = {
            .phase = BOOT_PHASE_WAKE,
            .act_progress = 0.60f,
            .elapsed_seconds = 0.51f,
            .status_label = "MEM // CHECK",
        };
        render_draw_boot_frame(&surface, &wake_flash, mode);
        uint32_t flash_center =
            pixels[render_map_coordinate_180(145u) * stride_pixels + render_map_coordinate_180(180u)];
        TEST_ASSERT_EQ_U32(palette->signal_highlight, flash_center);

        struct boot_render_snapshot wake_morph = {
            .phase = BOOT_PHASE_WAKE,
            .act_progress = 0.85f,
            .elapsed_seconds = 0.72f,
            .status_label = "MEM // CHECK",
        };
        render_draw_boot_frame(&surface, &wake_morph, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        /* Act 02 Buffer: ordered dither rim + telemetry/retry ripples + implosion exit */
        struct boot_render_snapshot buffer_active = {
            .phase = BOOT_PHASE_BUFFER,
            .act_progress = 0.62f,
            .buffer_exit_progress = 0.0f,
            .elapsed_seconds = 2.35f,
            .sweep_progress = 0.62f,
            .status_label = "SCAN // 1,240 TRACKS",
            .telemetry_ripple_active = true,
            .telemetry_ripple_progress = 0.40f,
            .retry_ripple_active = true,
            .retry_ripple_progress = 0.35f,
            .retry_ripple_center_x = 180.0f,
            .retry_ripple_center_y = 268.0f,
        };
        render_draw_boot_frame(&surface, &buffer_active, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        /* Single-pass ordered-dither segmented ring renders leading highlight and dither cyan */
        render_fill_canvas(&surface, canvas);
        struct segmented_ring_params dither_ring = {
            .center_x = (float)SCREEN_CENTER_X,
            .center_y = (float)SCREEN_CENTER_Y,
            .radius = 154.0f,
            .start_angle_offset = TOP_ANGLE_RADIANS,
            .duty_ratio = 0.68f,
            .segment_count = 48u,
            .filled_count = 24u,
            .major_stride = 0u,
            .alternating_colors = true,
            .filled_width = 5.5f,
            .leading_width = 7.5f,
            .unfilled_width = 2.2f,
            .highlight_color = palette->signal_highlight,
            .primary_color = palette->ink_primary,
            .secondary_color = palette->ink_secondary,
            .unfilled_color = palette->hairline,
            .filled_alpha = 1.0f,
            .unfilled_alpha = 0.90f,
            .dither_count = 5u,
            .dither_phase = 0u,
            .dither_color = palette->telemetry_cyan,
            .dither_width = 4.0f,
        };
        render_draw_segmented_ring_aa(&surface, &dither_ring);
        uint32_t lead_px =
            pixels[render_map_coordinate_180(333u) * stride_pixels + render_map_coordinate_180(193u)];
        uint32_t dither_px =
            pixels[render_map_coordinate_180(334u) * stride_pixels + render_map_coordinate_180(173u)];
        TEST_ASSERT_EQ_U32(palette->signal_highlight, lead_px);
        TEST_ASSERT_TRUE(dither_px != canvas && dither_px != palette->hairline);

        struct boot_render_snapshot buffer_implode = {
            .phase = BOOT_PHASE_BUFFER,
            .act_progress = 1.0f,
            .buffer_exit_progress = 0.65f,
            .elapsed_seconds = 3.45f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
        };
        render_draw_boot_frame(&surface, &buffer_implode, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        /* Act 03 Lock (stepped-slit shutter + settled) & Act 04 Z-Portal */
        struct boot_render_snapshot lock_shutter = {
            .phase = BOOT_PHASE_SIGNAL_LOCK,
            .act_progress = 0.12f,
            .elapsed_seconds = 3.68f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
            .summary_line = "V1.0 \xC2\xB7 LIB OK \xC2\xB7 1,240 TRACKS",
        };
        render_draw_boot_frame(&surface, &lock_shutter, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot lock_settled = {
            .phase = BOOT_PHASE_SIGNAL_LOCK,
            .act_progress = 0.75f,
            .elapsed_seconds = 4.35f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
            .summary_line = "V1.0 \xC2\xB7 LIB OK \xC2\xB7 1,240 TRACKS",
        };
        render_draw_boot_frame(&surface, &lock_settled, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot portal_mid = {
            .phase = BOOT_PHASE_HANDOFF,
            .act_progress = 1.0f,
            .handoff_progress = 0.50f,
            .elapsed_seconds = 4.88f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
            .summary_line = "V1.0 \xC2\xB7 LIB OK \xC2\xB7 1,240 TRACKS",
        };
        render_draw_boot_frame(&surface, &portal_mid, mode);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        struct boot_render_snapshot portal_end = {
            .phase = BOOT_PHASE_HANDOFF,
            .act_progress = 1.0f,
            .handoff_progress = 0.95f,
            .elapsed_seconds = 5.12f,
            .sweep_progress = 1.0f,
            .status_label = "LOCK // SYSTEM READY",
            .summary_line = "V1.0 \xC2\xB7 LIB OK \xC2\xB7 1,240 TRACKS",
        };
        render_draw_boot_frame(&surface, &portal_end, mode);
        /* Centered emblem remains visible at r=38 px on handoff end for pixel-matched Home Entry */
        uint32_t emblem_top =
            pixels[render_map_coordinate_180(142u) * stride_pixels + render_map_coordinate_180(180u)];
        TEST_ASSERT_EQ_U32(palette->ink_primary, emblem_top);

        /* Warning: entry micro-jitter, resting TAP TO RETRY, and pressed binary inversion */
        struct boot_render_snapshot warning_resting = {
            .phase = BOOT_PHASE_WARNING,
            .act_progress = 0.92f,
            .elapsed_seconds = 12.04f,
            .warning_elapsed_seconds = 0.04f,
            .sweep_progress = 0.92f,
            .status_label = "POLLING /UI BUS",
            .warning_retry_pressed = false,
        };
        render_draw_boot_frame(&surface, &warning_resting, mode);
        uint32_t btn_rest_px =
            pixels[render_map_coordinate_180(252u) * stride_pixels + render_map_coordinate_180(180u)];
        TEST_ASSERT_EQ_U32(palette->surface, btn_rest_px);

        struct boot_render_snapshot warning_pressed = warning_resting;
        warning_pressed.warning_retry_pressed = true;
        render_draw_boot_frame(&surface, &warning_pressed, mode);
        uint32_t btn_press_px =
            pixels[render_map_coordinate_180(252u) * stride_pixels + render_map_coordinate_180(180u)];
        TEST_ASSERT_EQ_U32(palette->signal_highlight, btn_press_px);

        /* Home Entry dissolve */
        struct home_render_snapshot home_entry = {0};
        home_entry.appearance_mode = mode;
        home_entry.active_screen = ACTIVE_SCREEN_HOME;
        home_entry.entry_progress = 0.15f;
        home_entry.elapsed_seconds = 0.12f;
        render_draw_home_frame(&surface, &home_entry);
        assert_full_canvas_and_content_present(pixels, stride_pixels, canvas);

        TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);
    }

    free(pixels);
}

static void test_home_rolling_sphere_cube_and_tracked_titles(void) {
    /* 1. True-cube perspective focal length */
    TEST_ASSERT_TRUE(fabsf(PERSPECTIVE_FOCAL_PX - 640.0f) < 0.01f);

    /* 2. Fade curve boundaries: subtitle fades out earlier than title, zero overlap at midpoint 0.50 */
    TEST_ASSERT_TRUE(fabsf(render_home_compute_title_fade(0.0f) - 1.0f) < 0.001f);
    TEST_ASSERT_TRUE(fabsf(render_home_compute_subtitle_fade(0.0f) - 1.0f) < 0.001f);
    TEST_ASSERT_TRUE(render_home_compute_subtitle_fade(0.20f) <
                     render_home_compute_title_fade(0.20f));
    TEST_ASSERT_TRUE(render_home_compute_subtitle_fade(0.34f) < 0.001f);
    TEST_ASSERT_TRUE(render_home_compute_title_fade(0.34f) > 0.10f);
    TEST_ASSERT_TRUE(render_home_compute_title_fade(0.48f) < 0.001f);
    TEST_ASSERT_TRUE(render_home_compute_title_fade(0.50f) < 0.001f);

    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels_a = malloc(buffer_pixels * sizeof(uint32_t));
    uint32_t *pixels_b = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels_a != NULL && pixels_b != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels_a[index] = canary_value;
        pixels_b[index] = canary_value;
    }

    struct framebuffer_surface surface_a = {pixels_a, stride_pixels};
    struct framebuffer_surface surface_b = {pixels_b, stride_pixels};
    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);

    struct home_render_snapshot snap_a = {0};
    snap_a.appearance_mode = APPEARANCE_MODE_DARK;
    snap_a.active_screen = ACTIVE_SCREEN_HOME;
    snap_a.entry_progress = 1.0f;
    snap_a.elapsed_seconds = 1.2f;
    snap_a.scroll_position = 0.0f;
    snap_a.detent_flash = 1.0f;
    snap_a.telemetry.playback_mode = HOME_PLAYBACK_PLAYING;
    snap_a.telemetry.battery_valid = true;
    snap_a.telemetry.battery_percent = 84u;

    struct home_render_snapshot snap_b = snap_a;
    snap_b.scroll_position = 0.5f;
    snap_b.sphere_roll_radians = -0.17f;

    render_draw_home_frame(&surface_a, &snap_a);
    render_draw_home_frame(&surface_b, &snap_b);

    /* Top handle-bar / polar-clearance check: (180, 25) stays pure canvas */
    TEST_ASSERT_EQ_U32(
        dark->canvas,
        pixels_a[render_map_coordinate_180(25u) * stride_pixels + render_map_coordinate_180(180u)]);

    /* Front-center detent lock pointer flashes signal_highlight around (180, 214..226) */
    bool found_detent_highlight = false;
    for (uint32_t y = 212u; y <= 228u; y++) {
        uint32_t px = pixels_a[render_map_coordinate_180(y) * stride_pixels +
                               render_map_coordinate_180(180u)];
        uint32_t green = (px >> 8u) & 0xFFu;
        uint32_t blue = px & 0xFFu;
        if (green > 200u && blue < 40u) {
            found_detent_highlight = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(found_detent_highlight);

    /* 1:1 scroll reactivity in the lower sphere band (y = 200..235) */
    uint32_t diff_count = 0u;
    for (uint32_t y = 200u; y <= 235u; y++) {
        uint32_t py = render_map_coordinate_180(y);
        for (uint32_t x = 60u; x <= 300u; x++) {
            uint32_t px = render_map_coordinate_180(x);
            if (pixels_a[py * stride_pixels + px] != pixels_b[py * stride_pixels + px]) {
                diff_count++;
            }
        }
    }
    TEST_ASSERT_TRUE(diff_count > 40u);

    /* Light Mode parity & canary integrity */
    snap_a.appearance_mode = APPEARANCE_MODE_LIGHT;
    render_draw_home_frame(&surface_a, &snap_a);
    assert_full_canvas_and_content_present(
        pixels_a, stride_pixels, theme_get_palette(APPEARANCE_MODE_LIGHT)->canvas);
    TEST_ASSERT_EQ_U32(canary_value, pixels_a[SCREEN_WIDTH]);

    /* Fallback / Negative: NULL guards */
    render_draw_home_frame(NULL, &snap_a);
    render_draw_home_frame(&surface_a, NULL);

    free(pixels_a);
    free(pixels_b);
}

static void test_library_dive_culls_stage_and_cube_overdraw(void) {
    const uint32_t stride_pixels = 384u;
    const uint32_t canary_value = 0xDEADBEEFu;
    size_t buffer_pixels = (size_t)stride_pixels * SCREEN_HEIGHT;
    uint32_t *pixels = malloc(buffer_pixels * sizeof(uint32_t));
    TEST_ASSERT_TRUE(pixels != NULL);
    for (size_t index = 0u; index < buffer_pixels; index++) {
        pixels[index] = canary_value;
    }

    struct framebuffer_surface surface = {pixels, stride_pixels};
    const struct appearance_palette *dark = theme_get_palette(APPEARANCE_MODE_DARK);

    struct home_render_snapshot snap = {0};
    snap.appearance_mode = APPEARANCE_MODE_DARK;
    snap.active_screen = ACTIVE_SCREEN_HOME;
    snap.entry_progress = 1.0f;
    snap.scroll_position = 1.0f;
    snap.launched_app_id = HOME_APP_LIBRARY;
    snap.launch_target = 1.0f;
    snap.launch_progress = 0.23f;
    snap.detent_flash = 1.0f;
    snap.telemetry.playback_mode = HOME_PLAYBACK_PLAYING;

    /* At launch_progress=0.23 (just before Library hub emerges at 0.24), Home stage is already gone */
    render_draw_home_frame(&surface, &snap);
    bool found_detent_highlight = false;
    for (uint32_t y = 212u; y <= 228u; y++) {
        uint32_t px = pixels[render_map_coordinate_180(y) * stride_pixels +
                             render_map_coordinate_180(180u)];
        uint32_t green = (px >> 8u) & 0xFFu;
        uint32_t blue = px & 0xFFu;
        if (green > 200u && blue < 40u) {
            found_detent_highlight = true;
            break;
        }
    }
    TEST_ASSERT_FALSE(found_detent_highlight);

    /* Mid-dive & late-dive render cleanly in Dark and Light Mode with zero canary overwrite */
    static const float DIVE_STEPS[3] = {0.15f, 0.28f, 0.45f};
    for (uint32_t step = 0u; step < 3u; step++) {
        snap.launch_progress = DIVE_STEPS[step];
        snap.appearance_mode = APPEARANCE_MODE_DARK;
        render_draw_home_frame(&surface, &snap);
        assert_full_canvas_and_content_present(pixels, stride_pixels, dark->canvas);

        snap.appearance_mode = APPEARANCE_MODE_LIGHT;
        render_draw_home_frame(&surface, &snap);
        assert_full_canvas_and_content_present(
            pixels, stride_pixels, theme_get_palette(APPEARANCE_MODE_LIGHT)->canvas);
    }
    TEST_ASSERT_EQ_U32(canary_value, pixels[SCREEN_WIDTH]);

    free(pixels);
}

/* Compare CPU work on the same host so the budget scales with the test machine. */
static clock_t measure_arc_batch(float sweep) {
    static uint32_t pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    struct framebuffer_surface surface = {pixels, SCREEN_WIDTH};
    clock_t start = clock();
    for (unsigned frame = 0; frame < 160; frame++) {
        float angle = (float)frame * 0.04f;
        render_draw_arc_aa(&surface, SCREEN_CENTER_X, SCREEN_CENTER_Y, 175.0f, 2.0f,
                           angle, angle + sweep, 0xFFFFFFFFu, 0.75f);
    }
    return clock() - start;
}

static void test_short_arc_render_cost(void) {
    clock_t full_circle = measure_arc_batch(FULL_CIRCLE_RADIANS);
    clock_t short_arc = measure_arc_batch(0.08f);
    TEST_ASSERT_TRUE(short_arc < full_circle / 2);
}

static bool write_albums_test_cover(struct library_cover_cache *cache, uint64_t album_uid) {
    char cover_path[400];
    if (!library_cover_cache_format_shard_path(cache, album_uid, cover_path, sizeof(cover_path))) {
        return false;
    }
    FILE *cover = fopen(cover_path, "wb");
    if (cover == NULL) {
        return false;
    }
    uint16_t cover_pixels[LIBRARY_COVER_PIXEL_COUNT];
    for (uint32_t pixel = 0u; pixel < LIBRARY_COVER_PIXEL_COUNT; pixel++) {
        cover_pixels[pixel] = (uint16_t)(album_uid * (pixel + 1u));
    }
    size_t written = fwrite(cover_pixels, sizeof(*cover_pixels), LIBRARY_COVER_PIXEL_COUNT, cover);
    return fclose(cover) == 0 && written == LIBRARY_COVER_PIXEL_COUNT;
}

static const uint16_t *wait_for_albums_test_cover(struct library_cover_cache *cache,
                                                 const uint64_t *window, uint32_t count,
                                                 uint64_t album_uid) {
    const uint32_t maximum_attempts = 500u;
    const struct timespec wait = {.tv_nsec = NANOSECONDS_PER_MILLISECOND};
    for (uint32_t attempt = 0u; attempt < maximum_attempts; attempt++) {
        library_cover_cache_prefetch(cache, window, count);
        const uint16_t *pixels = library_cover_cache_take_prefetched(cache, album_uid);
        if (pixels != NULL) {
            return pixels;
        }
        nanosleep(&wait, NULL);
    }
    return NULL;
}

static void assert_albums_prefetch_frame_parity(enum appearance_mode mode) {
    char covers_directory[] = "/tmp/dialos_albums_parity_XXXXXX";
    TEST_ASSERT_TRUE(mkdtemp(covers_directory) != NULL);
    char shard_directory[sizeof(covers_directory) + sizeof("/00")];
    snprintf(shard_directory, sizeof(shard_directory), "%s/00", covers_directory);
    TEST_ASSERT_EQ_I32(0, mkdir(shard_directory, 0755));

    struct library_cover_cache cache;
    library_cover_cache_initialize(&cache, covers_directory);
    const uint64_t album_uid = 1u;
    const uint64_t reversed_album_uid = 2u;
    const uint64_t final_album_uid = 3u;
    TEST_ASSERT_TRUE(write_albums_test_cover(&cache, album_uid));
    TEST_ASSERT_TRUE(write_albums_test_cover(&cache, reversed_album_uid));
    TEST_ASSERT_TRUE(write_albums_test_cover(&cache, final_album_uid));

    struct library_controller controller;
    library_controller_initialize(&controller, NULL, &cache);
    controller.view_stack[0] = (struct library_view_frame){.kind = LIB_VIEW_ALBUMS,
                                                          .item_count = 1u};
    controller.viewport_count = 1u;
    controller.viewport_rows[0] = (struct library_db_row){.id = 1, .uid = album_uid,
                                                           .title = "Album",
                                                           .cover_source_kind = LIBRARY_COVER_SIDECAR};
    controller.transition_progress = 1.0f;
    controller.has_active_track = true;
    controller.active_album_id = 1;
    static uint32_t fallback_pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    static uint32_t prefetched_pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    static uint32_t missing_pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    const struct framebuffer_surface fallback_surface = {fallback_pixels, SCREEN_WIDTH};
    const struct framebuffer_surface prefetched_surface = {prefetched_pixels, SCREEN_WIDTH};
    const struct framebuffer_surface missing_surface = {missing_pixels, SCREEN_WIDTH};

    render_draw_library_frame(&fallback_surface, &controller, mode, 0.0f);
    uint32_t fallback_disk_hits = cache.window_disk_hits;
    library_cover_cache_clear(&cache);
    library_cover_cache_prefetch(&cache, &reversed_album_uid, 1u);
    const uint64_t window[] = {album_uid, final_album_uid};
    bool prefetch_ready =
        wait_for_albums_test_cover(&cache, window, 2u, final_album_uid) != NULL;
    bool stale_discarded = library_cover_cache_take_prefetched(&cache, reversed_album_uid) == NULL;
    render_draw_library_frame(&prefetched_surface, &controller, mode, 0.0f);
    bool cover_removed = library_cover_cache_unlink_album(&cache, album_uid);
    uint32_t prefetched_disk_hits = cache.window_disk_hits;

    library_cover_cache_prefetch(&cache, &reversed_album_uid, 1u);
    library_cover_cache_clear(&cache);
    render_draw_library_frame(&missing_surface, &controller, mode, 0.0f);
    bool cleared = library_cover_cache_take_prefetched(&cache, reversed_album_uid) == NULL;
    (void)library_cover_cache_unlink_album(&cache, reversed_album_uid);
    (void)library_cover_cache_unlink_album(&cache, final_album_uid);
    library_controller_destroy(&controller);
    library_cover_cache_destroy(&cache);
    rmdir(shard_directory);
    rmdir(covers_directory);

    TEST_ASSERT_EQ_U32(1u, fallback_disk_hits);
    TEST_ASSERT_TRUE(prefetch_ready);
    TEST_ASSERT_TRUE(stale_discarded);
    TEST_ASSERT_TRUE(cover_removed);
    TEST_ASSERT_EQ_U32(0u, prefetched_disk_hits);
    TEST_ASSERT_TRUE(memcmp(fallback_pixels, prefetched_pixels, sizeof(fallback_pixels)) == 0);
    TEST_ASSERT_TRUE(memcmp(fallback_pixels, missing_pixels, sizeof(fallback_pixels)) != 0);
    TEST_ASSERT_TRUE(cleared);
}

static void test_albums_prefetch_keeps_fallback_frames_byte_identical(void) {
    assert_albums_prefetch_frame_parity(APPEARANCE_MODE_DARK);
    assert_albums_prefetch_frame_parity(APPEARANCE_MODE_LIGHT);
}

static uint64_t queue_test_clock(void *context) {
    uint64_t *nanoseconds = context;
    *nanoseconds += NANOSECONDS_PER_MICROSECOND;
    return *nanoseconds;
}

static void test_now_playing_cover_miss_avoids_disk(void) {
    static uint32_t pixels[SCREEN_WIDTH * SCREEN_HEIGHT];
    const struct framebuffer_surface surface = {pixels, SCREEN_WIDTH};
    struct playback_engine engine = {.has_active_track = true};
    engine.active_track.album_uid = 42u;
    struct now_playing_controller controller = {
        .engine = &engine, .open_transition_progress = 1.0f, .skip_slide_active = true,
        .skip_outgoing_album_uid = 41u, .queue_sheet_progress = 0.5f,
        .details_sheet_progress = 0.5f,
    };
    uint64_t clock = 0;
    struct library_cover_disk_timing timing = {.monotonic_ns = queue_test_clock, .context = &clock};
    struct library_cover_cache covers = {.disk_timing = &timing};
    render_draw_now_playing_frame(&surface, &controller, &covers, APPEARANCE_MODE_DARK);
    TEST_ASSERT_EQ_U32(0u, timing.disk_attempts);
    TEST_ASSERT_EQ_U64(NANOSECONDS_PER_MICROSECOND, timing.vinyl_nanoseconds);
    TEST_ASSERT_EQ_U64(NANOSECONDS_PER_MICROSECOND, timing.queue_sheet_nanoseconds);
    uint32_t cover_size = 99u;
    TEST_ASSERT_TRUE(now_playing_media_get_active_cover(NULL, 0u, &covers, &cover_size) == NULL);
    TEST_ASSERT_EQ_U32(0u, cover_size);
    static struct library_cover_slot slots[LIBRARY_COVER_LRU_SLOTS];
    covers.slots = slots;
    slots[0].occupied = true;
    slots[0].album_id = engine.active_track.album_uid;
    TEST_ASSERT_TRUE(now_playing_media_get_active_cover(NULL, engine.active_track.album_uid,
                                                        &covers, &cover_size) == slots[0].pixels);
    TEST_ASSERT_EQ_U32(LIBRARY_COVER_SIZE_PX, cover_size);

    struct now_playing_media media = {.mutex = PTHREAD_MUTEX_INITIALIZER,
                                      .active_cover_ready = true, .active_cover_album_uid = 41u,
                                      .active_cover_pixels = slots[1].pixels};
    TEST_ASSERT_TRUE(now_playing_media_get_active_cover(&media, 42u, &covers, &cover_size) ==
                     slots[0].pixels);
    media.active_cover_album_uid = 42u;
    TEST_ASSERT_TRUE(now_playing_media_get_active_cover(&media, 42u, &covers, &cover_size) ==
                     media.active_cover_pixels);
    TEST_ASSERT_EQ_U32(NOW_PLAYING_COVER_SIZE_PX, cover_size);
    pthread_mutex_destroy(&media.mutex);
}

void run_render_tests(void) {
    RUN_TEST(test_now_playing_cover_miss_avoids_disk);
    printf("Suite: render\n");
    RUN_TEST(test_albums_prefetch_keeps_fallback_frames_byte_identical);
    RUN_TEST(test_short_arc_render_cost);
    RUN_TEST(test_coordinate_mapping_and_circles);
    RUN_TEST(test_theme_palettes_and_font_atlas);
    RUN_TEST(test_all_screens_dark_and_light_with_custom_stride);
    RUN_TEST(test_new_primitives_and_clipping);
    RUN_TEST(test_home_screens_dark_and_light_with_custom_stride);
    RUN_TEST(test_library_2d_primitives_and_blits);
    RUN_TEST(test_library_screens_dark_and_light_with_custom_stride);
    RUN_TEST(test_span_optimized_rect_and_circle_parity);
    RUN_TEST(test_now_playing_screens_dark_and_light_with_custom_stride);
    RUN_TEST(test_qol_visual_invariants);
    RUN_TEST(test_keyboard_clean_background_across_shift);
    RUN_TEST(test_keyboard_confirm_relief_and_travel);
    RUN_TEST(test_keyboard_control_polarity);
    RUN_TEST(test_keyboard_group_label_and_checkmark_edges);
    RUN_TEST(test_keyboard_letter_spacing_and_scroll);
    RUN_TEST(test_keyboard_accent_progress_and_group_gap);
    RUN_TEST(test_keyboard_long_text_caret);
    RUN_TEST(test_keyboard_edit_feedback);
    RUN_TEST(test_keyboard_screens_dark_and_light);
    RUN_TEST(test_render_playlists_and_picker_smoke);
    RUN_TEST(test_boot_redesign_visual_invariants);
    RUN_TEST(test_home_rolling_sphere_cube_and_tracked_titles);
    RUN_TEST(test_library_dive_culls_stage_and_cube_overdraw);
}
