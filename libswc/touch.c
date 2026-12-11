/* swc: libswc/touch.c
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

#include "touch.h"
#include "compositor.h"
#include "input.h"
#include "internal.h"
#include "pointer.h"
#include "surface.h"
#include "util.h"

#include <stdlib.h>

struct touch_point {
	int32_t slot;
	struct wl_list link;
};

static void
surface_coordinates(struct compositor_view *view, wl_fixed_t x, wl_fixed_t y,
                    wl_fixed_t *sx, wl_fixed_t *sy)
{
	int32_t origin_x = view->base.geometry.x - view->buffer_offset_x;
	int32_t origin_y = view->base.geometry.y - view->buffer_offset_y;

	*sx = x - wl_fixed_from_int(origin_x);
	*sy = y - wl_fixed_from_int(origin_y);
}

static struct touch_point *
find_point(struct touch *touch, int32_t slot)
{
	struct touch_point *point;

	wl_list_for_each(point, &touch->points, link)
	{
		if (point->slot == slot) {
			return point;
		}
	}

	return NULL;
}

/* The surface can be unmapped without being destroyed; a touch sequence that
 * outlived its window ends there, like one on a destroyed surface. */
static bool
focus_is_gone(struct touch *touch)
{
	struct compositor_view *view = touch->focus.view;

	if (view && view->visible) {
		return false;
	}
	if (view) {
		input_focus_set(&touch->focus, NULL);
	}

	return true;
}

static void
clear_points(struct touch *touch)
{
	struct touch_point *point, *tmp;

	wl_list_for_each_safe(point, tmp, &touch->points, link)
	{
		wl_list_remove(&point->link);
		free(point);
	}
}

/*
 * A wl_touch client only ever hears about points it was sent a down for.
 * When the sequence moves to another surface, or that surface goes away, the
 * old client must be told that its points are gone; otherwise it keeps a
 * finger down forever.
 */
static void
cancel_points(struct touch *touch)
{
	struct wl_resource *resource;

	if (wl_list_empty(&touch->points)) {
		return;
	}

	wl_resource_for_each(resource, &touch->focus.active)
	    wl_touch_send_cancel(resource);
	wl_resource_for_each(resource, &touch->focus.active)
	    wl_touch_send_frame(resource);

	clear_points(touch);
}

static void
enter(struct input_focus_handler *handler, struct wl_list *resources,
      struct compositor_view *view)
{
	/* wl_touch has no enter event; the first down names the surface. */
	(void)handler;
	(void)resources;
	(void)view;
}

static void
leave(struct input_focus_handler *handler, struct wl_list *resources,
      struct compositor_view *view)
{
	struct touch *touch = wl_container_of(handler, touch, focus_handler);

	(void)resources;
	(void)view;
	cancel_points(touch);
}

bool
touch_initialize(struct touch *touch, struct pointer *pointer)
{
	touch->pointer = pointer;
	touch->focus_handler.enter = enter;
	touch->focus_handler.leave = leave;
	wl_list_init(&touch->points);

	return input_focus_initialize(&touch->focus, &touch->focus_handler);
}

void
touch_finalize(struct touch *touch)
{
	clear_points(touch);
	input_focus_finalize(&touch->focus);
	orphan_resources(&touch->focus.active);
	orphan_resources(&touch->focus.inactive);
}

static void
unbind(struct wl_resource *resource)
{
	struct touch *touch = wl_resource_get_user_data(resource);

	if (touch) {
		input_focus_remove_resource(&touch->focus, resource);
	}
}

static const struct wl_touch_interface touch_impl = {
    .release = destroy_resource,
};

struct wl_resource *
touch_bind(struct touch *touch, struct wl_client *client, uint32_t version,
           uint32_t id)
{
	struct wl_resource *resource;

	/* The seat may advertise a newer version than wl_touch itself has. */
	if (version > (uint32_t)wl_touch_interface.version) {
		version = wl_touch_interface.version;
	}

	resource = wl_resource_create(client, &wl_touch_interface, version, id);
	if (!resource) {
		return NULL;
	}
	wl_resource_set_implementation(resource, &touch_impl, touch, &unbind);
	input_focus_add_resource(&touch->focus, resource);

	return resource;
}

void
touch_handle_down(struct touch *touch, uint32_t time, int32_t slot,
                  wl_fixed_t x, wl_fixed_t y)
{
	struct compositor_view *view;
	struct touch_point *point;
	struct wl_resource *resource;
	wl_fixed_t sx, sy;
	uint32_t serial;

	if (find_point(touch, slot)) {
		return;
	}

	view = compositor_view_at(wl_fixed_to_int(x), wl_fixed_to_int(y));
	if (!view) {
		return;
	}

	if (view != touch->focus.view) {
		/* The previous sequence cannot continue on another surface. */
		cancel_points(touch);
		input_focus_set(&touch->focus, view);

		/* Touching a window is a click as far as the window manager is
		 * concerned: move the pointer there so the client gets an enter
		 * with coordinates that match, then focus and raise it. */
		pointer_warp(touch->pointer, x, y);
		compositor_refocus_pointer();
		raise_window_from_click(view);
	}

	serial = wl_display_next_serial(swc.display);
	input_record_serial(touch->focus.client, serial);
	surface_coordinates(view, x, y, &sx, &sy);
	wl_resource_for_each(resource, &touch->focus.active)
	    wl_touch_send_down(resource, serial, time, view->surface->resource,
	                       slot, sx, sy);

	point = malloc(sizeof(*point));
	if (!point) {
		return;
	}
	point->slot = slot;
	wl_list_insert(&touch->points, &point->link);
}

void
touch_handle_motion(struct touch *touch, uint32_t time, int32_t slot,
                    wl_fixed_t x, wl_fixed_t y)
{
	struct wl_resource *resource;
	struct compositor_view *view = touch->focus.view;
	wl_fixed_t sx, sy;

	if (!view || !find_point(touch, slot) || focus_is_gone(touch)) {
		return;
	}

	surface_coordinates(view, x, y, &sx, &sy);
	wl_resource_for_each(resource, &touch->focus.active)
	    wl_touch_send_motion(resource, time, slot, sx, sy);
}

void
touch_handle_up(struct touch *touch, uint32_t time, int32_t slot)
{
	struct touch_point *point;
	struct wl_resource *resource;
	uint32_t serial;

	point = find_point(touch, slot);
	if (!point) {
		return;
	}
	if (focus_is_gone(touch)) {
		return;
	}

	serial = wl_display_next_serial(swc.display);
	wl_resource_for_each(resource, &touch->focus.active)
	    wl_touch_send_up(resource, serial, time, slot);

	wl_list_remove(&point->link);
	free(point);
}

void
touch_handle_cancel(struct touch *touch)
{
	cancel_points(touch);
}

void
touch_handle_frame(struct touch *touch)
{
	struct wl_resource *resource;

	/* libinput delivers one frame per device sample; every down, motion and
	 * up since the previous frame belongs to this one. */
	wl_resource_for_each(resource, &touch->focus.active)
	    wl_touch_send_frame(resource);
}
