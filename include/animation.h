#ifndef ANIMATION_H
#define ANIMATION_H

#include "graphics.h"

/* Hardware-independent renderer, also built on the PC for previews/tests. */
void animation_init(void);
void animation_render(canvas_t *canvas, uint32_t time_ms, unsigned scene, unsigned fps);
/* Fine presentation time avoids integer time steps in moving effects. */
void animation_render_us(canvas_t *canvas, uint64_t time_us, unsigned scene, unsigned fps);

#endif
