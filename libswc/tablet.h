/* swc: libswc/tablet.h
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

#ifndef SWC_TABLET_H
#define SWC_TABLET_H

#include <stdbool.h>

struct libinput_device;
struct libinput_event;
struct pointer;
struct wl_display;

/* Graphics tablets are announced to clients through zwp_tablet_manager_v2.
 * The tool that is in proximity decides which client receives tool events,
 * following the pointer focus that the compositor already maintains. */
bool
tablet_initialize(struct wl_display *display, struct pointer *pointer);
void
tablet_finalize(void);

void
tablet_handle_device_added(struct libinput_device *device);
void
tablet_handle_device_removed(struct libinput_device *device);
void
tablet_handle_tool_event(struct libinput_event *event);
void
tablet_handle_pad_event(struct libinput_event *event);

#endif
