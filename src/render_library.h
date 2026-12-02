#ifndef DIALOS_RENDER_LIBRARY_H
#define DIALOS_RENDER_LIBRARY_H

#include "library_controller.h"
#include "render.h"
#include "theme.h"

void render_draw_library_frame(const struct framebuffer_surface *surface,
                               const struct library_controller *controller,
                               enum appearance_mode appearance_mode, float back_swipe_progress);

void render_library_hub_transition_layer(const struct framebuffer_surface *surface,
                                         const struct library_controller *controller,
                                         enum appearance_mode appearance_mode,
                                         float reveal_progress);

void render_draw_playlist_picker_sheet(
    const struct framebuffer_surface *surface, const char *track_title,
    const struct library_db_playlist_membership *items, uint32_t item_count, float scroll_position,
    int32_t pressed_row, float progress, float elapsed_seconds,
    enum appearance_mode appearance_mode);

#endif
