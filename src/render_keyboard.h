#ifndef DIALOS_RENDER_KEYBOARD_H
#define DIALOS_RENDER_KEYBOARD_H

#include "keyboard_controller.h"
#include "render.h"
#include "theme.h"

void render_draw_keyboard_frame(const struct framebuffer_surface *surface,
                                const struct keyboard_controller *controller,
                                enum appearance_mode appearance_mode);

#endif
