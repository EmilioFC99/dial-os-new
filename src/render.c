#include "render.h"

#include "constants.h"
#include "font_atlas.h"
#include "render_primitives.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define RIM_SEGMENT_COUNT 48u
#define MATRIX_GRID_SIZE 5
#define MATRIX_CELL_SIZE_PX 18.0f
#define MATRIX_CELL_GAP_PX 5.0f
#define BUFFER_EXIT_HOLD_RATIO 0.43f
#define SUBCUBE_TOTAL_COUNT 27u
#define CUBE_FACE_COUNT 6u
#define ISO_COS_30 0.8660254f
#define ISO_SIN_30 0.5f
#define ISO_BG_CONTRAST_ALPHA 0.14f

struct subcube_spec {
    int8_t grid_x;
    int8_t grid_y;
    int8_t grid_z;
    int8_t diagonal_layer;
    uint8_t fill_order;
};

enum subcube_visual_state {
    SUBCUBE_WIRE = 0,
    SUBCUBE_HIGHLIGHT = 1,
    SUBCUBE_INK = 2
};

struct projected_subcube {
    struct point_3d rotated_center;
    enum subcube_visual_state visual_state;
    float pop_scale;
};

static const float CUBE_LOCAL_VERTICES[8][3] = {
    {-1.0f, -1.0f, -1.0f},
    {1.0f, -1.0f, -1.0f},
    {1.0f, 1.0f, -1.0f},
    {-1.0f, 1.0f, -1.0f},
    {-1.0f, -1.0f, 1.0f},
    {1.0f, -1.0f, 1.0f},
    {1.0f, 1.0f, 1.0f},
    {-1.0f, 1.0f, 1.0f},
};

static const uint8_t CUBE_FACE_INDICES[CUBE_FACE_COUNT][4] = {
    {4u, 5u, 6u, 7u},
    {1u, 0u, 3u, 2u},
    {5u, 1u, 2u, 6u},
    {0u, 4u, 7u, 3u},
    {0u, 1u, 5u, 4u},
    {7u, 6u, 2u, 3u},
};

static const float CUBE_FACE_NORMALS[CUBE_FACE_COUNT][3] = {
    {0.0f, 0.0f, 1.0f},
    {0.0f, 0.0f, -1.0f},
    {1.0f, 0.0f, 0.0f},
    {-1.0f, 0.0f, 0.0f},
    {0.0f, -1.0f, 0.0f},
    {0.0f, 1.0f, 0.0f},
};

/* 5x5 Wake Matrix pattern: 1 = signal highlight square, 2 = structural disc cell */
static const uint8_t WAKE_MATRIX_PATTERN[MATRIX_GRID_SIZE][MATRIX_GRID_SIZE] = {
    {0u, 2u, 2u, 2u, 0u},
    {2u, 0u, 0u, 1u, 2u},
    {2u, 0u, 1u, 0u, 2u},
    {2u, 0u, 0u, 0u, 2u},
    {0u, 2u, 2u, 2u, 0u},
};

static struct subcube_spec LATTICE_SUBCUBE_OFFSETS[SUBCUBE_TOTAL_COUNT];
static bool lattice_offsets_initialized = false;

static void ensure_lattice_offsets_initialized(void) {
    if (lattice_offsets_initialized) {
        return;
    }

    uint32_t count = 0u;
    for (int8_t grid_z = -1; grid_z <= 1; grid_z++) {
        for (int8_t grid_y = -1; grid_y <= 1; grid_y++) {
            for (int8_t grid_x = -1; grid_x <= 1; grid_x++) {
                int8_t diagonal_layer = (int8_t)((grid_x + 1) + (1 - grid_y) + (grid_z + 1));
                LATTICE_SUBCUBE_OFFSETS[count++] = (struct subcube_spec){
                    .grid_x = grid_x,
                    .grid_y = grid_y,
                    .grid_z = grid_z,
                    .diagonal_layer = diagonal_layer,
                    .fill_order = 0u,
                };
            }
        }
    }

    for (uint32_t left = 0u; left < SUBCUBE_TOTAL_COUNT; left++) {
        for (uint32_t right = left + 1u; right < SUBCUBE_TOTAL_COUNT; right++) {
            const struct subcube_spec first = LATTICE_SUBCUBE_OFFSETS[left];
            const struct subcube_spec second = LATTICE_SUBCUBE_OFFSETS[right];
            bool should_swap = false;
            if (first.diagonal_layer != second.diagonal_layer) {
                should_swap = second.diagonal_layer < first.diagonal_layer;
            } else if (first.grid_y != second.grid_y) {
                should_swap = second.grid_y > first.grid_y;
            } else if (first.grid_x != second.grid_x) {
                should_swap = second.grid_x < first.grid_x;
            } else {
                should_swap = second.grid_z < first.grid_z;
            }
            if (should_swap) {
                LATTICE_SUBCUBE_OFFSETS[left] = second;
                LATTICE_SUBCUBE_OFFSETS[right] = first;
            }
        }
    }

    for (uint32_t order_index = 0u; order_index < SUBCUBE_TOTAL_COUNT; order_index++) {
        LATTICE_SUBCUBE_OFFSETS[order_index].fill_order = (uint8_t)order_index;
    }
    lattice_offsets_initialized = true;
}

static bool surface_is_valid(const struct framebuffer_surface *surface) {
    return surface != NULL && surface->pixels != NULL && surface->stride_pixels >= SCREEN_WIDTH;
}

uint32_t render_map_coordinate_180(uint32_t logical_coordinate) {
    if (logical_coordinate > SCREEN_COORDINATE_MAX) {
        return 0u;
    }
    return SCREEN_COORDINATE_MAX - logical_coordinate;
}

bool render_is_inside_bezel_circle(int32_t logical_x, int32_t logical_y) {
    int32_t delta_x = logical_x - SCREEN_CENTER_X;
    int32_t delta_y = logical_y - SCREEN_CENTER_Y;
    return (delta_x * delta_x + delta_y * delta_y) <=
           (DISPLAY_BEZEL_RADIUS * DISPLAY_BEZEL_RADIUS);
}

bool render_is_inside_safe_circle(int32_t logical_x, int32_t logical_y) {
    int32_t delta_x = logical_x - SCREEN_CENTER_X;
    int32_t delta_y = logical_y - SCREEN_CENTER_Y;
    return (delta_x * delta_x + delta_y * delta_y) <= (SAFE_CIRCLE_RADIUS * SAFE_CIRCLE_RADIUS);
}

static uint32_t resolve_face_tone(struct point_3d rotated_normal,
                                  const struct cube_face_palette *face_palette) {
    if (rotated_normal.y < -0.35f) {
        return face_palette->top;
    }
    if (rotated_normal.x >= 0.0f) {
        return face_palette->right;
    }
    return face_palette->left;
}

static struct point_2d project_iso_point(float u_coord, float v_coord, float z_coord) {
    struct point_2d point = {
        .x = (float)SCREEN_CENTER_X + (u_coord - v_coord) * ISO_COS_30,
        .y = (float)SCREEN_CENTER_Y + (u_coord + v_coord) * ISO_SIN_30 - z_coord,
    };
    return point;
}

static void draw_iso_quad(const struct framebuffer_surface *surface, float u_start, float v_start,
                          float u_end, float v_end, float z_coord, uint32_t fill_color,
                          float alpha) {
    if (alpha <= ALPHA_VISIBILITY_THRESHOLD) {
        return;
    }
    struct point_2d quad[4] = {
        project_iso_point(u_start, v_start, z_coord),
        project_iso_point(u_end, v_start, z_coord),
        project_iso_point(u_end, v_end, z_coord),
        project_iso_point(u_start, v_end, z_coord),
    };
    render_draw_filled_convex_polygon_fast(surface, quad, 4u, fill_color, alpha);
}

static void draw_iso_box(const struct framebuffer_surface *surface, float u_origin, float v_origin,
                         float u_span, float v_span, float z_base, float z_height,
                         uint32_t top_color, uint32_t right_color, uint32_t left_color,
                         uint32_t stroke_color, float alpha) {
    if (alpha <= ALPHA_VISIBILITY_THRESHOLD) {
        return;
    }
    struct point_2d top0 = project_iso_point(u_origin, v_origin, z_base + z_height);
    struct point_2d top1 = project_iso_point(u_origin + u_span, v_origin, z_base + z_height);
    struct point_2d top2 =
        project_iso_point(u_origin + u_span, v_origin + v_span, z_base + z_height);
    struct point_2d top3 = project_iso_point(u_origin, v_origin + v_span, z_base + z_height);
    struct point_2d bottom1 = project_iso_point(u_origin + u_span, v_origin, z_base);
    struct point_2d bottom2 = project_iso_point(u_origin + u_span, v_origin + v_span, z_base);
    struct point_2d bottom3 = project_iso_point(u_origin, v_origin + v_span, z_base);

    struct point_2d left_face[4] = {top3, top2, bottom2, bottom3};
    render_draw_filled_convex_polygon_fast(surface, left_face, 4u, left_color, alpha);
    render_draw_line_fast(surface, top3.x, top3.y, top2.x, top2.y, stroke_color, alpha);
    render_draw_line_fast(surface, top2.x, top2.y, bottom2.x, bottom2.y, stroke_color, alpha);
    render_draw_line_fast(surface, bottom2.x, bottom2.y, bottom3.x, bottom3.y, stroke_color, alpha);
    render_draw_line_fast(surface, bottom3.x, bottom3.y, top3.x, top3.y, stroke_color, alpha);

    struct point_2d right_face[4] = {top1, top2, bottom2, bottom1};
    render_draw_filled_convex_polygon_fast(surface, right_face, 4u, right_color, alpha);
    render_draw_line_fast(surface, top1.x, top1.y, top2.x, top2.y, stroke_color, alpha);
    render_draw_line_fast(surface, bottom2.x, bottom2.y, bottom1.x, bottom1.y, stroke_color, alpha);
    render_draw_line_fast(surface, bottom1.x, bottom1.y, top1.x, top1.y, stroke_color, alpha);

    struct point_2d top_face[4] = {top0, top1, top2, top3};
    render_draw_filled_convex_polygon_fast(surface, top_face, 4u, top_color, alpha);
    render_draw_line_fast(surface, top0.x, top0.y, top1.x, top1.y, stroke_color, alpha);
    render_draw_line_fast(surface, top1.x, top1.y, top2.x, top2.y, stroke_color, alpha);
    render_draw_line_fast(surface, top3.x, top3.y, top0.x, top0.y, stroke_color, alpha);
}

static void draw_thin_circle_fast(const struct framebuffer_surface *surface, float center_x,
                                  float center_y, float radius, uint32_t color, float alpha) {
    if (alpha <= ALPHA_VISIBILITY_THRESHOLD || radius < 1.0f) {
        return;
    }
    int32_t cx = (int32_t)lroundf(center_x);
    int32_t cy = (int32_t)lroundf(center_y);
    int32_t rad = (int32_t)lroundf(radius);
    if (rad <= 0) {
        return;
    }
    float clamped_alpha = render_clamp_f32(alpha, 0.0f, 1.0f);
    uint8_t alpha_u8 = (uint8_t)lroundf(clamped_alpha * 255.0f);
    if (alpha_u8 == 0u) {
        return;
    }

    int32_t offset_x = rad;
    int32_t offset_y = 0;
    int32_t decision = 1 - offset_x;
    while (offset_x >= offset_y) {
        int32_t pts[8][2] = {
            {cx + offset_x, cy + offset_y},
            {cx + offset_y, cy + offset_x},
            {cx - offset_y, cy + offset_x},
            {cx - offset_x, cy + offset_y},
            {cx - offset_x, cy - offset_y},
            {cx - offset_y, cy - offset_x},
            {cx + offset_y, cy - offset_x},
            {cx + offset_x, cy - offset_y},
        };
        for (uint32_t idx = 0u; idx < 8u; idx++) {
            int32_t px = pts[idx][0];
            int32_t py = pts[idx][1];
            if (px >= 0 && px < (int32_t)SCREEN_WIDTH && py >= 0 && py < (int32_t)SCREEN_HEIGHT) {
                render_blend_pixel(surface, px, py, color, alpha_u8);
            }
        }
        offset_y++;
        if (decision < 0) {
            decision += 2 * offset_y + 1;
        } else {
            offset_x--;
            decision += 2 * (offset_y - offset_x) + 1;
        }
    }
}

void render_draw_boot_iso_background(const struct framebuffer_surface *surface, float elapsed_seconds,
                                     float reveal_ratio, bool include_monoliths,
                                     const struct appearance_palette *palette) {
    if (!surface_is_valid(surface) || palette == NULL) {
        return;
    }
    float clamped_reveal = render_clamp_f32(reveal_ratio, 0.0f, 1.0f);
    if (clamped_reveal <= 0.01f) {
        return;
    }

    float base_alpha = ISO_BG_CONTRAST_ALPHA * clamped_reveal;
    float spacing = 48.0f;
    float drift_u = fmodf(elapsed_seconds * 8.0f, spacing);
    float drift_v = fmodf(elapsed_seconds * 3.2f, spacing);
    if (drift_u < 0.0f) {
        drift_u += spacing;
    }
    if (drift_v < 0.0f) {
        drift_v += spacing;
    }

    float wave_pos = -9999.0f;
    float wave_cycle = fmodf(elapsed_seconds, 6.5f);
    if (wave_cycle < 2.0f) {
        wave_pos = -320.0f + (wave_cycle / 2.0f) * 640.0f;
    }

    float max_radius_sq = (clamped_reveal * 200.0f) * (clamped_reveal * 200.0f);
    for (int32_t index_u = -4; index_u <= 4; index_u++) {
        for (int32_t index_v = -4; index_v <= 4; index_v++) {
            float u_coord = (float)index_u * spacing + drift_u;
            float v_coord = (float)index_v * spacing + drift_v;
            struct point_2d pt = project_iso_point(u_coord, v_coord, 0.0f);
            int32_t center_px = (int32_t)lroundf(pt.x);
            int32_t center_py = (int32_t)lroundf(pt.y);
            if (center_px < 4 || center_px > (int32_t)SCREEN_COORDINATE_MAX - 4 ||
                center_py < 4 || center_py > (int32_t)SCREEN_COORDINATE_MAX - 4) {
                continue;
            }
            float dx = pt.x - (float)SCREEN_CENTER_X;
            float dy = pt.y - (float)SCREEN_CENTER_Y;
            if ((dx * dx + dy * dy) > max_radius_sq) {
                continue;
            }
            float wave_dist = fabsf((u_coord + v_coord) - wave_pos);
            float boost = wave_dist < 34.0f ? (1.0f - wave_dist / 34.0f) : 0.0f;
            uint32_t mark_color = boost > 0.15f ? palette->telemetry_cyan : palette->ink_secondary;
            float mark_alpha = base_alpha * (0.85f + boost * 1.15f);
            if (mark_alpha > 0.28f) {
                mark_alpha = 0.28f;
            }
            uint8_t mark_alpha_u8 = (uint8_t)lroundf(mark_alpha * 255.0f);
            if (mark_alpha_u8 == 0u) {
                continue;
            }
            if (((index_u + index_v) & 1) == 0) {
                for (int32_t step = -2; step <= 2; step++) {
                    render_blend_pixel(surface, center_px + step, center_py, mark_color,
                                       mark_alpha_u8);
                    if (step != 0) {
                        render_blend_pixel(surface, center_px, center_py + step, mark_color,
                                           mark_alpha_u8);
                    }
                }
            } else {
                render_blend_pixel(surface, center_px - 1, center_py - 1, mark_color,
                                   mark_alpha_u8);
                render_blend_pixel(surface, center_px, center_py - 1, mark_color, mark_alpha_u8);
                render_blend_pixel(surface, center_px - 1, center_py, mark_color, mark_alpha_u8);
                render_blend_pixel(surface, center_px, center_py, mark_color, mark_alpha_u8);
            }
        }
    }

    if (!include_monoliths) {
        return;
    }

    /* Peripheral breathing stepped isometric stacks outside r=112 inner stage */
    float breathe_primary = sinf(elapsed_seconds * 0.72f) * 3.5f;
    float breathe_secondary = sinf(elapsed_seconds * 0.64f + 2.1f) * 3.5f;
    for (uint32_t layer = 0u; layer < 3u; layer++) {
        uint32_t top_color = (layer == 2u) ? palette->ink_primary : palette->hairline_strong;
        float layer_alpha = base_alpha * (0.5f + 0.14f * (float)layer);
        float inset = (float)layer * 3.0f;
        float span_u = 66.0f - (float)layer * 6.0f;
        float span_v = 52.0f - (float)layer * 6.0f;
        draw_iso_box(surface, -178.0f + inset, -156.0f + inset, span_u, span_v,
                     breathe_primary + (float)layer * 4.5f, 4.0f, top_color, palette->surface,
                     palette->hairline, palette->ink_secondary, layer_alpha);
        draw_iso_box(surface, 108.0f + inset, 114.0f + inset, span_u, span_v,
                     breathe_secondary + (float)layer * 4.5f, 4.0f, top_color, palette->surface,
                     palette->hairline, palette->ink_secondary, layer_alpha);
    }

    /* Two subtle transit dashes along outer u/v avenues */
    float travel_u = fmodf(elapsed_seconds * 36.0f + 40.0f, 440.0f);
    if (travel_u < 0.0f) {
        travel_u += 440.0f;
    }
    float head_u = -220.0f + travel_u;
    float travel_v = fmodf(elapsed_seconds * 30.0f + 170.0f, 440.0f);
    if (travel_v < 0.0f) {
        travel_v += 440.0f;
    }
    float head_v = 220.0f - travel_v;

    for (uint32_t seg = 0u; seg < 4u; seg++) {
        float seg_alpha = base_alpha * (1.25f - (float)seg * 0.28f);
        float pos_u = head_u - (float)seg * 11.0f;
        draw_iso_quad(surface, pos_u, 108.0f, pos_u + 7.0f, 111.0f, 1.0f, palette->signal_highlight,
                      seg_alpha);
        float pos_v = head_v + (float)seg * 11.0f;
        draw_iso_quad(surface, -128.0f, pos_v, -125.0f, pos_v + 7.0f, 1.0f, palette->telemetry_cyan,
                      seg_alpha);
    }
}

static void draw_split_telemetry_line(const struct framebuffer_surface *surface,
                                      const char *readout_text, float center_y, float alpha,
                                      float elapsed_seconds,
                                      const struct appearance_palette *palette) {
    if (alpha <= ALPHA_VISIBILITY_THRESHOLD || readout_text == NULL) {
        return;
    }
    const struct bitmap_font *mono_font = font_atlas_get(FONT_STYLE_MONO_10);
    float total_width = (float)font_atlas_measure_width(mono_font, readout_text);
    float cursor_width = 6.0f;
    float cursor_gap = 6.0f;
    float origin_x = (float)SCREEN_CENTER_X - (total_width + cursor_gap + cursor_width) * 0.5f;

    const char *slash_pos = strstr(readout_text, "//");
    if (slash_pos != NULL) {
        size_t prefix_len = (size_t)(slash_pos - readout_text) + 2u;
        char prefix_buf[32];
        if (prefix_len >= sizeof(prefix_buf)) {
            prefix_len = sizeof(prefix_buf) - 1u;
        }
        memcpy(prefix_buf, readout_text, prefix_len);
        prefix_buf[prefix_len] = '\0';

        float prefix_width = (float)font_atlas_measure_width(mono_font, prefix_buf);
        render_draw_text_alpha(surface, FONT_STYLE_MONO_10, prefix_buf, origin_x, center_y,
                               TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE, palette->telemetry_cyan,
                               alpha);
        render_draw_text_alpha(surface, FONT_STYLE_MONO_10, readout_text + prefix_len,
                               origin_x + prefix_width, center_y, TEXT_ALIGN_LEFT,
                               TEXT_BASELINE_MIDDLE, palette->ink_primary, alpha);
    } else {
        render_draw_text_alpha(surface, FONT_STYLE_MONO_10, readout_text, origin_x, center_y,
                               TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE, palette->ink_primary, alpha);
    }

    bool cursor_visible = (((int32_t)floorf(elapsed_seconds * 6.0f)) % 2) == 0;
    if (cursor_visible) {
        render_draw_filled_rect_alpha(surface, origin_x + total_width + cursor_gap, center_y - 5.0f,
                                      cursor_width, 10.0f, palette->signal_highlight, alpha);
    }
}

static void draw_rotating_matrix_cube(const struct framebuffer_surface *surface, float center_x,
                                      float center_y, float cube_scale, float fill_progress,
                                      float elapsed_seconds, float snap_align_ratio,
                                      const struct appearance_palette *palette, float alpha) {
    if (alpha <= ALPHA_VISIBILITY_THRESHOLD || cube_scale <= 0.01f) {
        return;
    }

    ensure_lattice_offsets_initialized();

    float angle_y = render_lerp_f32(elapsed_seconds * 1.15f + 0.65f, 0.785f, snap_align_ratio);
    float angle_x =
        render_lerp_f32(0.56f + sinf(elapsed_seconds * 0.85f) * 0.16f, 0.615f, snap_align_ratio);
    float angle_z = render_lerp_f32(0.10f, 0.0f, snap_align_ratio);
    struct rotation_matrix_3x3 rotation = render_build_rotation_matrix_3d(angle_x, angle_y, angle_z);
    float cell_pitch = 28.0f * cube_scale;
    float half_cube_size = 10.2f * cube_scale;
    float clamped_fill = render_clamp_f32(fill_progress, 0.0f, 1.0f);
    float fill_cursor = clamped_fill * (float)SUBCUBE_TOTAL_COUNT;
    int32_t active_layer_threshold = (int32_t)floorf(clamped_fill * 7.0f);
    if (active_layer_threshold > 6) {
        active_layer_threshold = 6;
    }

    struct projected_subcube sorted_subcubes[SUBCUBE_TOTAL_COUNT];
    for (uint32_t cube_index = 0u; cube_index < SUBCUBE_TOTAL_COUNT; cube_index++) {
        const struct subcube_spec spec = LATTICE_SUBCUBE_OFFSETS[cube_index];
        struct point_3d rotated_center = render_apply_rotation_matrix_3d(
            &rotation, (float)spec.grid_x * cell_pitch, (float)spec.grid_y * cell_pitch,
            (float)spec.grid_z * cell_pitch);

        float activation = render_clamp_f32(fill_cursor - (float)spec.fill_order, 0.0f, 1.0f);
        bool is_filled = activation > 0.0f;
        bool is_leading_wave =
            is_filled && ((int32_t)spec.diagonal_layer == active_layer_threshold ||
                          (float)spec.fill_order >= (fill_cursor - 3.0f));
        enum subcube_visual_state visual_state =
            !is_filled ? SUBCUBE_WIRE : (is_leading_wave ? SUBCUBE_HIGHLIGHT : SUBCUBE_INK);
        float pop_scale =
            is_filled ? render_lerp_f32(0.45f, 1.0f, render_ease_out_expo(activation)) : 1.0f;

        sorted_subcubes[cube_index] = (struct projected_subcube){
            .rotated_center = rotated_center,
            .visual_state = visual_state,
            .pop_scale = pop_scale,
        };
    }

    for (uint32_t left = 0u; left < SUBCUBE_TOTAL_COUNT; left++) {
        for (uint32_t right = left + 1u; right < SUBCUBE_TOTAL_COUNT; right++) {
            if (sorted_subcubes[right].rotated_center.z < sorted_subcubes[left].rotated_center.z) {
                struct projected_subcube swap_cube = sorted_subcubes[left];
                sorted_subcubes[left] = sorted_subcubes[right];
                sorted_subcubes[right] = swap_cube;
            }
        }
    }

    struct point_3d rotated_normals[CUBE_FACE_COUNT];
    for (uint32_t face_index = 0u; face_index < CUBE_FACE_COUNT; face_index++) {
        rotated_normals[face_index] = render_apply_rotation_matrix_3d(
            &rotation, CUBE_FACE_NORMALS[face_index][0], CUBE_FACE_NORMALS[face_index][1],
            CUBE_FACE_NORMALS[face_index][2]);
    }

    struct point_3d rotated_corners[8];
    for (uint32_t vertex_index = 0u; vertex_index < 8u; vertex_index++) {
        rotated_corners[vertex_index] = render_apply_rotation_matrix_3d(
            &rotation, CUBE_LOCAL_VERTICES[vertex_index][0] * half_cube_size,
            CUBE_LOCAL_VERTICES[vertex_index][1] * half_cube_size,
            CUBE_LOCAL_VERTICES[vertex_index][2] * half_cube_size);
    }

    float wire_alpha = ((float)palette->cube_wireframe_alpha / 255.0f) * alpha;

    for (uint32_t sorted_index = 0u; sorted_index < SUBCUBE_TOTAL_COUNT; sorted_index++) {
        const struct projected_subcube subcube = sorted_subcubes[sorted_index];
        float origin_x = center_x + subcube.rotated_center.x;
        float origin_y = center_y + subcube.rotated_center.y;
        bool is_lit = (subcube.visual_state != SUBCUBE_WIRE);
        float scale_factor = subcube.pop_scale;
        const struct cube_face_palette *face_palette =
            (subcube.visual_state == SUBCUBE_HIGHLIGHT) ? &palette->cube_highlight_faces
                                                        : &palette->cube_ink_faces;

        if (is_lit) {
            for (uint32_t face_index = 0u; face_index < CUBE_FACE_COUNT; face_index++) {
                struct point_3d rotated_normal = rotated_normals[face_index];
                if (rotated_normal.z <= 0.01f) {
                    continue;
                }

                struct point_2d face_vertices[4];
                for (uint32_t corner_index = 0u; corner_index < 4u; corner_index++) {
                    struct point_3d corner_offset =
                        rotated_corners[CUBE_FACE_INDICES[face_index][corner_index]];
                    face_vertices[corner_index].x = origin_x + corner_offset.x * scale_factor;
                    face_vertices[corner_index].y = origin_y + corner_offset.y * scale_factor;
                }

                uint32_t face_color = resolve_face_tone(rotated_normal, face_palette);
                render_draw_filled_convex_polygon_edged_aa(
                    surface, face_vertices, 4u, face_color, palette->cube_edge_stroke, 0.85f,
                    alpha);
            }
        } else {
            uint8_t drawn_edge_mask[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
            for (uint32_t face_index = 0u; face_index < CUBE_FACE_COUNT; face_index++) {
                if (rotated_normals[face_index].z <= 0.01f) {
                    continue;
                }
                for (uint32_t edge_index = 0u; edge_index < 4u; edge_index++) {
                    uint8_t vertex_a = CUBE_FACE_INDICES[face_index][edge_index];
                    uint8_t vertex_b = CUBE_FACE_INDICES[face_index][(edge_index + 1u) % 4u];
                    uint8_t low_v = vertex_a < vertex_b ? vertex_a : vertex_b;
                    uint8_t high_v = vertex_a < vertex_b ? vertex_b : vertex_a;
                    uint8_t bit = (uint8_t)(1u << high_v);
                    if ((drawn_edge_mask[low_v] & bit) != 0u) {
                        continue;
                    }
                    drawn_edge_mask[low_v] |= bit;

                    render_draw_line_aa(surface, origin_x + rotated_corners[vertex_a].x,
                                        origin_y + rotated_corners[vertex_a].y,
                                        origin_x + rotated_corners[vertex_b].x,
                                        origin_y + rotated_corners[vertex_b].y, 0.85f,
                                        palette->cube_wireframe, wire_alpha);
                }
            }
        }
    }
}

static void render_act_wake_matrix(const struct framebuffer_surface *surface, float act_progress,
                                   float elapsed_seconds,
                                   const struct appearance_palette *palette) {
    float bg_reveal = render_normalize_range(act_progress, 0.58f, 1.0f);
    render_draw_boot_iso_background(surface, elapsed_seconds, bg_reveal, true, palette);

    /* Laser slit + opposing telemetry_cyan aperture hairlines + ignition ripple */
    if (act_progress < 0.28f) {
        float slit_progress = render_ease_out_expo(render_normalize_range(act_progress, 0.0f, 0.16f));
        float slit_alpha = 1.0f - render_normalize_range(act_progress, 0.14f, 0.26f);
        float slit_half_width = render_lerp_f32(6.0f, 152.0f, slit_progress);
        render_draw_filled_rect_alpha(surface, (float)SCREEN_CENTER_X - slit_half_width,
                                      (float)SCREEN_CENTER_Y - 1.0f, slit_half_width * 2.0f, 2.0f,
                                      palette->signal_highlight, slit_alpha);

        float split_y = slit_progress * 68.0f;
        float aperture_half_w = slit_half_width * 0.75f;
        render_draw_line_fast(surface, (float)SCREEN_CENTER_X - aperture_half_w,
                              (float)SCREEN_CENTER_Y - split_y,
                              (float)SCREEN_CENTER_X + aperture_half_w,
                              (float)SCREEN_CENTER_Y - split_y, palette->telemetry_cyan, slit_alpha);
        render_draw_line_fast(surface, (float)SCREEN_CENTER_X - aperture_half_w,
                              (float)SCREEN_CENTER_Y + split_y,
                              (float)SCREEN_CENTER_X + aperture_half_w,
                              (float)SCREEN_CENTER_Y + split_y, palette->telemetry_cyan, slit_alpha);

        draw_thin_circle_fast(surface, (float)SCREEN_CENTER_X, (float)SCREEN_CENTER_Y,
                              12.0f + slit_progress * 148.0f, palette->signal_highlight,
                              (1.0f - slit_progress) * 0.85f);
    }

    float tick_reveal_progress =
        render_ease_out_cubic(render_normalize_range(act_progress, 0.08f, 0.72f));
    render_draw_perimeter_ticks(surface, RIM_SEGMENT_COUNT, (float)OUTER_TICK_RADIUS - 6.0f,
                                (float)OUTER_TICK_RADIUS, tick_reveal_progress, palette, 0.95f);

    float morph_progress =
        render_ease_in_out_cubic(render_normalize_range(act_progress, 0.72f, 1.0f));

    static const float CORNER_ANGLES[4] = {
        -HALF_CIRCLE_RADIANS * 0.75f,
        -HALF_CIRCLE_RADIANS * 0.25f,
        HALF_CIRCLE_RADIANS * 0.25f,
        HALF_CIRCLE_RADIANS * 0.75f,
    };
    for (uint32_t corner_index = 0u; corner_index < 4u; corner_index++) {
        float mark_progress =
            render_normalize_range(act_progress, 0.10f + (float)corner_index * 0.05f,
                                   0.24f + (float)corner_index * 0.05f);
        float angle_radians = CORNER_ANGLES[corner_index];
        float mark_radius = render_lerp_f32(84.0f, (float)REGISTRATION_MARK_RADIUS, morph_progress);
        float mark_x = (float)SCREEN_CENTER_X + cosf(angle_radians) * mark_radius;
        float mark_y = (float)SCREEN_CENTER_Y + sinf(angle_radians) * mark_radius;
        render_draw_diagonal_mark(
            surface, mark_x, mark_y, 4.5f, 1.4f,
            morph_progress > 0.2f ? palette->hairline_strong : palette->signal_highlight,
            render_ease_out_cubic(mark_progress) * (morph_progress > 0.2f ? 0.75f : 0.90f));
    }

    float total_grid_span = (float)MATRIX_GRID_SIZE * MATRIX_CELL_SIZE_PX +
                            (float)(MATRIX_GRID_SIZE - 1) * MATRIX_CELL_GAP_PX;
    float matrix_center_x = (float)SCREEN_CENTER_X;
    float matrix_center_y = render_lerp_f32(174.0f, 166.0f, morph_progress);

    float bracket_scale = render_lerp_f32(1.0f, 1.55f, morph_progress);
    float bracket_half_span = (total_grid_span * 0.5f + 12.0f) * bracket_scale;
    float bracket_alpha = (1.0f - morph_progress) *
                          render_ease_out_cubic(render_normalize_range(act_progress, 0.12f, 0.28f));
    if (bracket_alpha > 0.02f) {
        render_draw_rect_corner_brackets(
            surface, matrix_center_x - bracket_half_span, matrix_center_y - bracket_half_span,
            bracket_half_span * 2.0f, bracket_half_span * 2.0f, 10.0f, 1.8f,
            palette->signal_highlight, bracket_alpha);
    }

    bool polarity_flash = (act_progress >= 0.56f && act_progress < 0.64f);
    if (polarity_flash) {
        render_draw_filled_rect_alpha(
            surface, matrix_center_x - total_grid_span * 0.5f - 6.0f,
            matrix_center_y - total_grid_span * 0.5f - 6.0f, total_grid_span + 12.0f,
            total_grid_span + 12.0f, palette->signal_highlight, 1.0f);
    }

    float matrix_scale = render_lerp_f32(1.0f, 0.52f, morph_progress);
    float matrix_alpha = 1.0f - render_normalize_range(act_progress, 0.90f, 1.0f);
    float scaled_cell = MATRIX_CELL_SIZE_PX * matrix_scale;

    for (int32_t row_index = 0; row_index < MATRIX_GRID_SIZE; row_index++) {
        for (int32_t column_index = 0; column_index < MATRIX_GRID_SIZE; column_index++) {
            float local_x = -total_grid_span * 0.5f +
                            (float)column_index * (MATRIX_CELL_SIZE_PX + MATRIX_CELL_GAP_PX);
            float local_y = -total_grid_span * 0.5f +
                            (float)row_index * (MATRIX_CELL_SIZE_PX + MATRIX_CELL_GAP_PX);
            float iso_x = (local_x - local_y) * ISO_COS_30;
            float iso_y = (local_x + local_y) * ISO_SIN_30;
            float cell_x = matrix_center_x + render_lerp_f32(local_x, iso_x, morph_progress) * matrix_scale;
            float cell_y = matrix_center_y + render_lerp_f32(local_y, iso_y, morph_progress) * matrix_scale;

            if (!polarity_flash) {
                render_draw_stroked_rect_alpha(surface, cell_x + 0.5f, cell_y + 0.5f,
                                               scaled_cell - 1.0f, scaled_cell - 1.0f, 1.0f,
                                               palette->hairline_strong, matrix_alpha);
            }

            float diagonal_order = ((float)row_index + (float)column_index * 1.15f) / 9.0f;
            float cell_activate_time = 0.14f + diagonal_order * 0.38f;
            float cell_flash_delta = act_progress - cell_activate_time;
            if (cell_flash_delta >= 0.0f) {
                uint8_t cell_role = WAKE_MATRIX_PATTERN[row_index][column_index];
                if (polarity_flash) {
                    if (cell_role != 0u) {
                        render_draw_filled_rect_alpha(surface, cell_x, cell_y, scaled_cell,
                                                      scaled_cell, palette->signal_highlight_ink,
                                                      matrix_alpha);
                    }
                } else if (cell_flash_delta < 0.07f || cell_role == 1u) {
                    render_draw_filled_rect_alpha(surface, cell_x, cell_y, scaled_cell, scaled_cell,
                                                  palette->signal_highlight, matrix_alpha);
                } else if (cell_role == 2u) {
                    float inset = 2.0f * matrix_scale;
                    render_draw_filled_rect_alpha(surface, cell_x + inset, cell_y + inset,
                                                  scaled_cell - inset * 2.0f,
                                                  scaled_cell - inset * 2.0f, palette->ink_primary,
                                                  matrix_alpha);
                } else {
                    float inset = 6.0f * matrix_scale;
                    render_draw_filled_rect_alpha(surface, cell_x + inset, cell_y + inset,
                                                  scaled_cell - inset * 2.0f,
                                                  scaled_cell - inset * 2.0f,
                                                  palette->hairline_strong, matrix_alpha * 0.25f);
                }
            }
        }
    }

    float caption_alpha =
        render_ease_out_cubic(render_normalize_range(act_progress, 0.16f, 0.32f)) *
        (1.0f - render_normalize_range(act_progress, 0.86f, 1.0f));
    draw_split_telemetry_line(surface, "MEM // CHECK", 282.0f, caption_alpha, elapsed_seconds,
                              palette);
}

static void render_act_buffer_sweep(const struct framebuffer_surface *surface,
                                    const struct boot_render_snapshot *snapshot,
                                    const struct appearance_palette *palette) {
    float act_progress = snapshot->act_progress;
    float elapsed_seconds = snapshot->elapsed_seconds;
    float clamped_sweep = render_clamp_f32(snapshot->sweep_progress, 0.0f, 1.0f);
    float exit_progress = render_clamp_f32(snapshot->buffer_exit_progress, 0.0f, 1.0f);
    float exit_ease = render_ease_in_out_cubic(exit_progress);
    float exit_alpha = 1.0f - render_normalize_range(exit_progress, 0.55f, 1.0f);

    render_draw_boot_iso_background(surface, elapsed_seconds, 1.0f, false, palette);

    /* Single-pass Ordered-Dither Caliper Ring (r = 154 px, 48 segments) */
    uint32_t filled_segment_count = (uint32_t)lroundf(clamped_sweep * (float)RIM_SEGMENT_COUNT);
    uint32_t dither_tick = (uint32_t)floorf(elapsed_seconds * 12.0f);
    bool dither_active = (exit_progress <= 0.001f && clamped_sweep < 0.99f);

    struct segmented_ring_params rim_params = {
        .center_x = (float)SCREEN_CENTER_X,
        .center_y = (float)SCREEN_CENTER_Y,
        .radius = 154.0f,
        .start_angle_offset = TOP_ANGLE_RADIANS,
        .duty_ratio = 0.68f,
        .segment_count = RIM_SEGMENT_COUNT,
        .filled_count = filled_segment_count,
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
        .dither_count = dither_active ? 5u : 0u,
        .dither_phase = dither_tick,
        .dither_color = palette->telemetry_cyan,
        .dither_width = 4.0f,
    };
    render_draw_segmented_ring_aa(surface, &rim_params);

    /* Top safe-chord tabular percentage readout (Y = 50) */
    float pct_alpha = 1.0f - exit_progress;
    if (pct_alpha > ALPHA_VISIBILITY_THRESHOLD) {
        char pct_text[12];
        uint32_t pct_val = (uint32_t)lroundf(clamped_sweep * 100.0f);
        snprintf(pct_text, sizeof(pct_text), "%02u%%", (unsigned)pct_val);
        render_draw_text_alpha(
            surface, FONT_STYLE_MONO_11, pct_text, (float)SCREEN_CENTER_X, 50.0f,
            TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
            clamped_sweep >= 0.92f ? palette->signal_highlight : palette->telemetry_cyan,
            pct_alpha);
    }

    static const float CORNER_ANGLES[4] = {
        -HALF_CIRCLE_RADIANS * 0.75f,
        -HALF_CIRCLE_RADIANS * 0.25f,
        HALF_CIRCLE_RADIANS * 0.25f,
        HALF_CIRCLE_RADIANS * 0.75f,
    };
    static const float CORNER_THRESHOLDS[4] = {0.85f, 0.15f, 0.40f, 0.65f};

    for (uint32_t corner_index = 0u; corner_index < 4u; corner_index++) {
        float angle_radians = CORNER_ANGLES[corner_index];
        float mark_x = (float)SCREEN_CENTER_X + cosf(angle_radians) * (float)REGISTRATION_MARK_RADIUS;
        float mark_y = (float)SCREEN_CENTER_Y + sinf(angle_radians) * (float)REGISTRATION_MARK_RADIUS;
        bool is_reached = clamped_sweep >= CORNER_THRESHOLDS[corner_index];
        render_draw_diagonal_mark(surface, mark_x, mark_y, 4.5f, is_reached ? 1.8f : 1.3f,
                                  is_reached ? palette->signal_highlight : palette->hairline_strong,
                                  (is_reached ? 1.0f : 0.7f) * (1.0f - exit_progress * 0.5f));
    }

    if (snapshot->telemetry_ripple_active) {
        float ripple_ease = render_ease_out_expo(snapshot->telemetry_ripple_progress);
        draw_thin_circle_fast(surface, (float)SCREEN_CENTER_X, 166.0f,
                              36.0f + ripple_ease * 100.0f, palette->telemetry_cyan,
                              (1.0f - snapshot->telemetry_ripple_progress) * 0.65f);
    }

    if (snapshot->retry_ripple_active) {
        float ripple_ease = render_ease_out_expo(snapshot->retry_ripple_progress);
        draw_thin_circle_fast(surface, snapshot->retry_ripple_center_x,
                              snapshot->retry_ripple_center_y, 8.0f + ripple_ease * 58.0f,
                              palette->signal_highlight, 1.0f - snapshot->retry_ripple_progress);
    }

    float entry_scale = render_lerp_f32(
        0.56f, 1.0f, render_ease_out_expo(render_normalize_range(act_progress, 0.0f, 0.08f)));
    float implosion_scale = render_lerp_f32(1.0f, 0.22f, exit_ease);
    float cube_y = render_lerp_f32(166.0f, (float)SCREEN_CENTER_Y, exit_ease);
    draw_rotating_matrix_cube(surface, (float)SCREEN_CENTER_X, cube_y,
                              entry_scale * implosion_scale, clamped_sweep, elapsed_seconds,
                              exit_ease, palette, exit_alpha);

    const char *readout_text =
        (snapshot->status_label != NULL && snapshot->status_label[0] != '\0')
            ? snapshot->status_label
            : "INIT // SYSTEM";
    draw_split_telemetry_line(surface, readout_text, 282.0f, 1.0f - exit_progress, elapsed_seconds,
                              palette);
}

static void render_act_signal_lock(const struct framebuffer_surface *surface, float act_progress,
                                   float handoff_progress, float elapsed_seconds,
                                   const char *summary_line,
                                   const struct appearance_palette *palette) {
    float lock_settle = render_ease_out_expo(render_normalize_range(act_progress, 0.08f, 0.55f));
    float handoff_ease = render_ease_in_out_cubic(handoff_progress);

    render_draw_boot_iso_background(surface, elapsed_seconds, 1.0f, false, palette);

    /* Early subtle Home perspective floor hint during late Z-Portal (handoff 0.72..1.0) */
    if (handoff_progress > 0.72f) {
        float floor_hint = render_normalize_range(handoff_progress, 0.72f, 1.0f);
        static const float ROW_RATIOS[4] = {0.0f, 0.36f, 0.74f, 1.0f};
        for (uint32_t row = 0u; row < 4u; row++) {
            float ratio = ROW_RATIOS[row];
            float row_y = render_lerp_f32(202.0f, 232.0f, ratio);
            float half_span = render_lerp_f32(96.0f, 134.0f, ratio);
            render_draw_line_fast(surface, (float)SCREEN_CENTER_X - half_span, row_y,
                                  (float)SCREEN_CENTER_X + half_span, row_y,
                                  palette->ink_secondary, floor_hint * 0.03f);
        }
    }

    /* Dual concentric lock ripples on Act 03 entry */
    if (handoff_progress <= 0.001f && act_progress < 0.42f) {
        for (uint32_t ripple_index = 0u; ripple_index < 2u; ripple_index++) {
            float rp = render_normalize_range(act_progress, 0.02f + (float)ripple_index * 0.06f,
                                              0.34f + (float)ripple_index * 0.06f);
            if (rp > 0.0f && rp < 1.0f) {
                draw_thin_circle_fast(
                    surface, (float)SCREEN_CENTER_X, (float)SCREEN_CENTER_Y,
                    14.0f + render_ease_out_expo(rp) * 146.0f,
                    ripple_index == 0u ? palette->signal_highlight : palette->telemetry_cyan,
                    (1.0f - rp) * 0.85f);
            }
        }
    }

    float rim_radius = render_lerp_f32((float)OUTER_TICK_RADIUS, 204.0f, handoff_ease);
    float rim_alpha =
        (1.0f - handoff_ease) * render_ease_out_cubic(render_normalize_range(act_progress, 0.0f, 0.22f));

    if (rim_alpha > 0.01f) {
        render_draw_arc_aa(surface, (float)SCREEN_CENTER_X, (float)SCREEN_CENTER_Y, rim_radius, 1.0f,
                           0.0f, FULL_CIRCLE_RADIANS, palette->hairline, rim_alpha);

        render_draw_arc_aa(surface, (float)SCREEN_CENTER_X, (float)SCREEN_CENTER_Y, rim_radius, 4.0f,
                           TOP_ANGLE_RADIANS - HALF_CIRCLE_RADIANS * 0.42f,
                           TOP_ANGLE_RADIANS + HALF_CIRCLE_RADIANS * 0.14f, palette->ink_primary,
                           rim_alpha);

        render_draw_arc_aa(surface, (float)SCREEN_CENTER_X, (float)SCREEN_CENTER_Y, rim_radius, 4.0f,
                           HALF_CIRCLE_RADIANS * 0.16f, HALF_CIRCLE_RADIANS * 0.44f,
                           palette->signal_highlight, rim_alpha);

        static const float MARK_ANGLES[2] = {
            -HALF_CIRCLE_RADIANS * 0.22f,
            HALF_CIRCLE_RADIANS * 0.78f,
        };
        for (uint32_t mark_index = 0u; mark_index < 2u; mark_index++) {
            float angle_radians = MARK_ANGLES[mark_index];
            render_draw_diagonal_mark(
                surface, (float)SCREEN_CENTER_X + cosf(angle_radians) * (rim_radius - 14.0f),
                (float)SCREEN_CENTER_Y + sinf(angle_radians) * (rim_radius - 14.0f), 4.5f, 1.5f,
                palette->ink_secondary, rim_alpha);
        }
    }

    /* 3 staggered 45-deg chamfered octagonal Z-Axis Portal frames in Act 04 */
    if (handoff_progress > 0.001f) {
        const uint32_t portal_colors[3] = {
            palette->signal_highlight,
            palette->telemetry_cyan,
            palette->hairline_strong,
        };
        for (uint32_t frame_index = 0u; frame_index < 3u; frame_index++) {
            float frame_prog = render_normalize_range(handoff_progress, (float)frame_index * 0.12f,
                                                      0.72f + (float)frame_index * 0.12f);
            if (frame_prog > 0.0f && frame_prog < 1.0f) {
                float half_size = render_lerp_f32(24.0f, 198.0f, render_ease_out_expo(frame_prog));
                render_draw_chamfer_plate_stroked_aa(
                    surface, (float)SCREEN_CENTER_X - half_size,
                    (float)SCREEN_CENTER_Y - half_size, half_size * 2.0f, half_size * 2.0f,
                    half_size * 0.28f, frame_index == 0u ? 2.0f : 1.25f, portal_colors[frame_index],
                    (1.0f - frame_prog) * 0.90f);
            }
        }
    }

    float emblem_y = render_lerp_f32(122.0f, (float)SCREEN_CENTER_Y, handoff_ease);
    float emblem_radius = render_lerp_f32(28.0f, 38.0f, handoff_ease);
    float emblem_alpha =
        (handoff_progress > 0.001f)
            ? 1.0f
            : render_ease_out_cubic(render_normalize_range(act_progress, 0.08f, 0.26f));
    float detent_pop =
        (handoff_progress > 0.001f) ? 1.0f : render_normalize_range(act_progress, 0.20f, 0.52f);

    render_draw_dialos_emblem(surface, (float)SCREEN_CENTER_X, emblem_y, emblem_radius, palette,
                              emblem_alpha, detent_pop);

    if (handoff_progress > 0.15f) {
        float halo_progress = render_normalize_range(handoff_progress, 0.15f, 1.0f);
        float halo_radius = render_lerp_f32(42.0f, 68.0f, render_ease_out_cubic(halo_progress));
        render_draw_arc_aa(surface, (float)SCREEN_CENTER_X, (float)SCREEN_CENTER_Y, halo_radius,
                           2.0f, 0.0f, FULL_CIRCLE_RADIANS, palette->signal_highlight,
                           (1.0f - halo_progress) * 0.65f);
    }

    float content_exit_alpha = 1.0f - render_normalize_range(handoff_progress, 0.0f, 0.52f);
    float content_drift_y = render_lerp_f32(0.0f, 18.0f, handoff_ease);
    float wordmark_reveal = render_normalize_range(act_progress, 0.10f, 0.26f);
    float content_alpha = render_ease_out_cubic(wordmark_reveal) * content_exit_alpha;

    if (content_exit_alpha > 0.01f && wordmark_reveal > 0.01f) {
        float wordmark_y = 196.0f + content_drift_y;
        const struct bitmap_font *display_font = font_atlas_get(FONT_STYLE_DISPLAY_32);
        float dial_word_width = (float)font_atlas_measure_width(display_font, "DIAL");
        float badge_gap = 8.0f;
        float badge_width = 46.0f;
        float badge_height = 31.0f;
        float total_lockup_width = dial_word_width + badge_gap + badge_width;
        float lockup_origin_x = (float)SCREEN_CENTER_X - total_lockup_width * 0.5f;

        render_draw_text_alpha(surface, FONT_STYLE_DISPLAY_32, "DIAL", lockup_origin_x, wordmark_y,
                               TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE, palette->ink_primary,
                               content_alpha);

        float badge_x = lockup_origin_x + dial_word_width + badge_gap;
        float badge_y = wordmark_y - 16.0f;
        render_draw_filled_rect_alpha(surface, badge_x, badge_y, badge_width, badge_height,
                                      palette->signal_highlight, content_alpha);

        render_draw_text_alpha(surface, FONT_STYLE_MONO_18, "OS", badge_x + badge_width * 0.5f,
                               wordmark_y + 0.5f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                               palette->signal_highlight_ink, content_alpha);

        float divider_half_width = render_lerp_f32(0.0f, 76.0f, lock_settle);
        float divider_y = 228.0f + content_drift_y;
        render_draw_line_aa(surface, (float)SCREEN_CENTER_X - divider_half_width, divider_y,
                            (float)SCREEN_CENTER_X + divider_half_width, divider_y, 1.0f,
                            palette->hairline_strong, content_alpha);

        if (lock_settle > 0.4f) {
            render_draw_crosshair_mark(surface, (float)SCREEN_CENTER_X - divider_half_width - 6.0f,
                                       divider_y, 3.0f, 1.0f, palette->ink_secondary,
                                       content_exit_alpha);
            render_draw_crosshair_mark(surface, (float)SCREEN_CENTER_X + divider_half_width + 6.0f,
                                       divider_y, 3.0f, 1.0f, palette->ink_secondary,
                                       content_exit_alpha);
        }

        float status_alpha =
            render_ease_out_cubic(render_normalize_range(act_progress, 0.26f, 0.52f)) *
            content_exit_alpha;
        const struct bitmap_font *welcome_font = font_atlas_get(FONT_STYLE_MONO_11);
        const char *welcome_label = "WELCOME";
        float welcome_width = (float)font_atlas_measure_width(welcome_font, welcome_label);
        float indicator_size = 7.0f;
        float indicator_gap = 7.0f;
        float status_origin_x =
            (float)SCREEN_CENTER_X - (indicator_size + indicator_gap + welcome_width) * 0.5f;

        render_draw_filled_rect_alpha(surface, status_origin_x, 246.5f + content_drift_y,
                                      indicator_size, indicator_size, palette->signal_highlight,
                                      status_alpha);

        render_draw_text_alpha(surface, FONT_STYLE_MONO_11, welcome_label,
                               status_origin_x + indicator_size + indicator_gap,
                               250.0f + content_drift_y, TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE,
                               palette->ink_primary, status_alpha);

        const char *resolved_summary =
            (summary_line != NULL && summary_line[0] != '\0')
                ? summary_line
                : "V1.0 \xC2\xB7 AUDIO OK \xC2\xB7 NO SD";
        const struct bitmap_font *mono_10 = font_atlas_get(FONT_STYLE_MONO_10);
        const char *ok_token = strstr(resolved_summary, "LIB OK");
        size_t ok_len = 6u;
        if (ok_token == NULL) {
            ok_token = strstr(resolved_summary, "AUDIO OK");
            ok_len = 8u;
        }
        if (ok_token != NULL) {
            float full_summary_w = (float)font_atlas_measure_width(mono_10, resolved_summary);
            float summary_x = (float)SCREEN_CENTER_X - full_summary_w * 0.5f;
            size_t prefix_len = (size_t)(ok_token - resolved_summary);
            char prefix_part[32];
            char ok_part[16];
            if (prefix_len >= sizeof(prefix_part)) {
                prefix_len = sizeof(prefix_part) - 1u;
            }
            memcpy(prefix_part, resolved_summary, prefix_len);
            prefix_part[prefix_len] = '\0';
            memcpy(ok_part, ok_token, ok_len);
            ok_part[ok_len] = '\0';

            float prefix_w = (float)font_atlas_measure_width(mono_10, prefix_part);
            float ok_w = (float)font_atlas_measure_width(mono_10, ok_part);
            render_draw_text_alpha(surface, FONT_STYLE_MONO_10, prefix_part, summary_x,
                                   274.0f + content_drift_y, TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE,
                                   palette->ink_secondary, status_alpha);
            render_draw_text_alpha(surface, FONT_STYLE_MONO_10, ok_part, summary_x + prefix_w,
                                   274.0f + content_drift_y, TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE,
                                   palette->telemetry_cyan, status_alpha);
            render_draw_text_alpha(surface, FONT_STYLE_MONO_10, ok_token + ok_len,
                                   summary_x + prefix_w + ok_w, 274.0f + content_drift_y,
                                   TEXT_ALIGN_LEFT, TEXT_BASELINE_MIDDLE, palette->ink_secondary,
                                   status_alpha);
        } else {
            render_draw_text_alpha(surface, FONT_STYLE_MONO_10, resolved_summary,
                                   (float)SCREEN_CENTER_X, 274.0f + content_drift_y,
                                   TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_secondary,
                                   status_alpha);
        }
    }

    if (handoff_progress <= 0.001f && act_progress < 0.32f) {
        float slit_progress = render_normalize_range(act_progress, 0.0f, 0.28f);
        for (uint32_t column = 0u; column < 5u; column++) {
            float col_prog =
                render_clamp_f32((slit_progress - (float)column * 0.07f) / 0.6f, 0.0f, 1.0f);
            float slit_height = (1.0f - render_ease_out_expo(col_prog)) * 120.0f;
            if (slit_height > 1.0f) {
                render_draw_filled_rect_alpha(
                    surface, 70.0f + (float)column * 45.0f, 196.0f - slit_height * 0.5f, 40.0f,
                    slit_height, column == 2u ? palette->signal_highlight : palette->surface, 1.0f);
            }
        }
        float shutter_enter = render_normalize_range(act_progress, 0.0f, 0.14f);
        float shutter_exit = render_normalize_range(act_progress, 0.14f, 0.30f);
        float full_band_span = 280.0f;
        float left_edge_x = 40.0f + render_ease_in_out_cubic(shutter_exit) * full_band_span;
        float right_edge_x = 40.0f + render_ease_out_expo(shutter_enter) * full_band_span;
        float active_width = right_edge_x - left_edge_x;
        if (active_width > 1.0f) {
            render_draw_filled_rect_alpha(surface, left_edge_x, 168.0f, active_width, 56.0f,
                                          palette->signal_highlight, 1.0f);
        }
    }
}

static void render_warning_scenario(const struct framebuffer_surface *surface,
                                    const struct boot_render_snapshot *snapshot,
                                    const struct appearance_palette *palette) {
    float elapsed_seconds = snapshot->elapsed_seconds;
    float safe_warning_seconds =
        (isfinite(snapshot->warning_elapsed_seconds) && snapshot->warning_elapsed_seconds > 0.0f)
            ? snapshot->warning_elapsed_seconds
            : 0.0f;

    render_draw_boot_iso_background(surface, elapsed_seconds, 0.5f, true, palette);

    struct segmented_ring_params warning_ring = {
        .center_x = (float)SCREEN_CENTER_X,
        .center_y = (float)SCREEN_CENTER_Y,
        .radius = (float)ORBITAL_ARC_RADIUS,
        .start_angle_offset = elapsed_seconds * 0.45f,
        .duty_ratio = 0.56f,
        .segment_count = 24u,
        .filled_count = 0u,
        .major_stride = 3u,
        .alternating_colors = false,
        .filled_width = 5.0f,
        .leading_width = 5.0f,
        .unfilled_width = 2.5f,
        .highlight_color = palette->signal_alert,
        .primary_color = palette->signal_alert,
        .unfilled_color = palette->hairline_strong,
        .filled_alpha = 1.0f,
        .unfilled_alpha = 1.0f,
    };
    render_draw_segmented_ring_aa(surface, &warning_ring);

    render_draw_hazard_stripe_band(surface, (float)SCREEN_CENTER_X - 72.0f, 66.0f, 144.0f, 14.0f,
                                   elapsed_seconds * 28.0f, palette->signal_alert);

    float jitter_x = 0.0f;
    if (safe_warning_seconds < BOOT_WARNING_JITTER_DURATION_SECONDS) {
        float jitter_ratio = safe_warning_seconds / BOOT_WARNING_JITTER_DURATION_SECONDS;
        jitter_x = sinf(jitter_ratio * HALF_CIRCLE_RADIANS * 5.0f) * (1.0f - jitter_ratio) * 4.5f;
    }

    float plate_width = 208.0f;
    float plate_height = 34.0f;
    render_draw_chamfer_plate_filled_aa(surface, (float)SCREEN_CENTER_X - plate_width * 0.5f + jitter_x,
                                        102.0f, plate_width, plate_height, 6.0f,
                                        palette->signal_alert, 1.0f);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_13, "AUDIO ENGINE SLOW",
                           (float)SCREEN_CENTER_X + jitter_x, 119.0f, TEXT_ALIGN_CENTER,
                           TEXT_BASELINE_MIDDLE, palette->signal_alert_ink, 1.0f);

    char timer_text[24];
    snprintf(timer_text, sizeof(timer_text), "%.1fs", (double)safe_warning_seconds);
    render_draw_text_alpha(surface, FONT_STYLE_DISPLAY_40, timer_text, (float)SCREEN_CENTER_X,
                           186.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_primary,
                           1.0f);

    const char *bus_label = "POLLING /UI BUS";
    const struct bitmap_font *mono_10 = font_atlas_get(FONT_STYLE_MONO_10);
    float bus_label_width = (float)font_atlas_measure_width(mono_10, bus_label);
    float pulse_size = 6.0f;
    float pulse_gap = 8.0f;
    float bus_origin_x = (float)SCREEN_CENTER_X - (pulse_size + pulse_gap + bus_label_width) * 0.5f;
    bool led_on = sinf(elapsed_seconds * 5.2f) > 0.0f;

    render_draw_filled_rect_alpha(surface, bus_origin_x, 221.0f, pulse_size, pulse_size,
                                  led_on ? palette->telemetry_cyan : palette->hairline_strong,
                                  1.0f);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_10, bus_label,
                           bus_origin_x + pulse_size + pulse_gap, 224.5f, TEXT_ALIGN_LEFT,
                           TEXT_BASELINE_MIDDLE, palette->telemetry_cyan, 1.0f);

    bool pressed = snapshot->warning_retry_pressed;
    float action_left_x = (float)BOOT_WARNING_RETRY_BUTTON_LEFT_X;
    float action_top_y = (float)BOOT_WARNING_RETRY_BUTTON_TOP_Y;
    float action_center_y = action_top_y + BOOT_WARNING_RETRY_BUTTON_HEIGHT * 0.5f;

    render_draw_chamfer_plate_filled_aa(
        surface, action_left_x, action_top_y, BOOT_WARNING_RETRY_BUTTON_WIDTH,
        BOOT_WARNING_RETRY_BUTTON_HEIGHT, 8.0f,
        pressed ? palette->signal_highlight : palette->surface, 1.0f);
    render_draw_chamfer_plate_stroked_aa(
        surface, action_left_x, action_top_y, BOOT_WARNING_RETRY_BUTTON_WIDTH,
        BOOT_WARNING_RETRY_BUTTON_HEIGHT, 8.0f, 2.0f,
        pressed ? palette->signal_highlight : palette->ink_primary, 1.0f);
    render_draw_rect_corner_brackets(
        surface, action_left_x - 4.0f, action_top_y - 4.0f,
        BOOT_WARNING_RETRY_BUTTON_WIDTH + 8.0f, BOOT_WARNING_RETRY_BUTTON_HEIGHT + 8.0f, 8.0f, 1.5f,
        pressed ? palette->signal_highlight : palette->hairline_strong, 1.0f);

    render_draw_text_alpha(surface, FONT_STYLE_MONO_11, "TAP TO RETRY", (float)SCREEN_CENTER_X,
                           action_center_y + 0.5f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           pressed ? palette->signal_highlight_ink : palette->ink_primary, 1.0f);

    render_draw_text_alpha(surface, FONT_STYLE_MONO_9, "HOLD POWER TO SHUT DOWN",
                           (float)SCREEN_CENTER_X, 310.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           palette->ink_secondary, 1.0f);
}

void render_draw_boot_frame(const struct framebuffer_surface *surface,
                            const struct boot_render_snapshot *snapshot,
                            enum appearance_mode mode) {
    if (!surface_is_valid(surface) || snapshot == NULL) {
        return;
    }

    const struct appearance_palette *palette = theme_get_palette(mode);
    render_fill_canvas(surface, palette->canvas);

    if (snapshot->phase == BOOT_PHASE_WARNING) {
        render_warning_scenario(surface, snapshot, palette);
        return;
    }

    if (snapshot->phase == BOOT_PHASE_WAKE) {
        render_act_wake_matrix(surface, snapshot->act_progress, snapshot->elapsed_seconds, palette);
        return;
    }

    if (snapshot->phase == BOOT_PHASE_BUFFER) {
        render_act_buffer_sweep(surface, snapshot, palette);
        return;
    }

    render_act_signal_lock(surface, snapshot->act_progress, snapshot->handoff_progress,
                           snapshot->elapsed_seconds, snapshot->summary_line, palette);
}

void render_draw_ready_frame(const struct framebuffer_surface *surface,
                             const struct ready_screen_status *status,
                             enum appearance_mode mode) {
    if (!surface_is_valid(surface) || status == NULL) {
        return;
    }

    const struct appearance_palette *palette = theme_get_palette(mode);
    render_fill_canvas(surface, palette->canvas);

    render_draw_text_alpha(surface, FONT_STYLE_DISPLAY_18, "DialOS Ready", (float)SCREEN_CENTER_X,
                           112.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           palette->signal_highlight, 1.0f);

    char line_buffer[40];
    if (status->battery_valid) {
        snprintf(line_buffer, sizeof(line_buffer), "BATTERY: %u%%",
                 (unsigned)status->battery_percent);
    } else {
        snprintf(line_buffer, sizeof(line_buffer), "BATTERY: --");
    }
    render_draw_text_alpha(surface, FONT_STYLE_MONO_11, line_buffer, (float)SCREEN_CENTER_X, 166.0f,
                           TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_primary, 1.0f);

    snprintf(line_buffer, sizeof(line_buffer), "VOLUME: %u / %u", (unsigned)status->volume_level,
             (unsigned)status->max_volume);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_11, line_buffer, (float)SCREEN_CENTER_X, 194.0f,
                           TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_primary, 1.0f);

    render_draw_text_alpha(surface, FONT_STYLE_MONO_11,
                           status->sd_mounted ? "SD: MOUNTED" : "SD: NONE", (float)SCREEN_CENTER_X,
                           222.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_secondary,
                           1.0f);
}

void render_draw_crash_frame(const struct framebuffer_surface *surface, uint32_t crash_count,
                             enum appearance_mode mode) {
    if (!surface_is_valid(surface)) {
        return;
    }

    const struct appearance_palette *palette = theme_get_palette(mode);
    render_fill_canvas(surface, palette->canvas);

    render_draw_text_alpha(surface, FONT_STYLE_DISPLAY_18, "CRASH SCREEN", (float)SCREEN_CENTER_X,
                           116.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->signal_alert,
                           1.0f);

    char line_buffer[40];
    snprintf(line_buffer, sizeof(line_buffer), "%u CONSECUTIVE CRASHES", (unsigned)crash_count);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_11, line_buffer, (float)SCREEN_CENTER_X, 162.0f,
                           TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_primary, 1.0f);

    render_draw_text_alpha(surface, FONT_STYLE_MONO_10, "CHECK .DIAL-OS/CRASH.LOG",
                           (float)SCREEN_CENTER_X, 192.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           palette->ink_secondary, 1.0f);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_10, "HOLD POWER TO SHUT DOWN",
                           (float)SCREEN_CENTER_X, 220.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           palette->ink_secondary, 1.0f);
}

void render_draw_shutdown_frame(const struct framebuffer_surface *surface,
                                enum appearance_mode mode) {
    if (!surface_is_valid(surface)) {
        return;
    }

    const struct appearance_palette *palette = theme_get_palette(mode);
    render_fill_canvas(surface, palette->canvas);

    render_draw_text_alpha(surface, FONT_STYLE_DISPLAY_18, "SHUTTING DOWN", (float)SCREEN_CENTER_X,
                           168.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE, palette->ink_primary,
                           1.0f);
    render_draw_text_alpha(surface, FONT_STYLE_MONO_10, "SYNCING STORAGE...",
                           (float)SCREEN_CENTER_X, 206.0f, TEXT_ALIGN_CENTER, TEXT_BASELINE_MIDDLE,
                           palette->ink_secondary, 1.0f);
}
