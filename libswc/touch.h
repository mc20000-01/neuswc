/* swc: libswc/touch.h
 *
 * Copyright (c) 2026 charaWC contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef SWC_TOUCH_H
#define SWC_TOUCH_H

#include "input.h"

#include <wayland-server.h>

struct pointer;

struct touch {
	struct input_focus focus;
	struct input_focus_handler focus_handler;

	/* One entry per finger currently on the surface. A touch sequence
	 * belongs to whichever surface it started on; moving to another
	 * surface cancels it rather than handing it to a different client. */
	struct wl_list points;

	struct pointer *pointer;
};

bool
touch_initialize(struct touch *touch, struct pointer *pointer);
void
touch_finalize(struct touch *touch);

struct wl_resource *
touch_bind(struct touch *touch, struct wl_client *client, uint32_t version,
           uint32_t id);

void
touch_handle_down(struct touch *touch, uint32_t time, int32_t slot,
                  wl_fixed_t x, wl_fixed_t y);
void
touch_handle_motion(struct touch *touch, uint32_t time, int32_t slot,
                    wl_fixed_t x, wl_fixed_t y);
void
touch_handle_up(struct touch *touch, uint32_t time, int32_t slot);
void
touch_handle_cancel(struct touch *touch);
void
touch_handle_frame(struct touch *touch);

#endif
