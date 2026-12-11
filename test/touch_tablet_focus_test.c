/* Touch and pen focus routing, with protocol transport replaced so no
 * server, socket or input device is needed. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tablet-v2-server-protocol.h"

#include "../libswc/input.c"
#include "../libswc/touch.c"
#include "../libswc/tablet.c"

enum resource_kind {
	TOUCH_RESOURCE,
	TOOL_RESOURCE,
	TABLET_RESOURCE,
	SURFACE_RESOURCE,
};

/* A wl_resource stand-in. It starts with the link because the protocol
 * iteration helpers only ever see it through wl_resource_get_link(). */
struct resource {
	struct wl_list link;
	struct wl_client *client;
	enum resource_kind kind;
	unsigned downs, motions, ups, cancels, frames;
	unsigned prox_in, prox_out;
	int32_t slot;
	wl_fixed_t x, y;
	struct wl_resource *surface;
};

struct swc swc;

uint32_t
wl_display_next_serial(struct wl_display *display)
{
	static uint32_t serial;

	(void)display;
	return ++serial;
}

struct wl_list *
wl_resource_get_link(struct wl_resource *resource)
{
	return &((struct resource *)resource)->link;
}

struct wl_resource *
wl_resource_from_link(struct wl_list *link)
{
	struct resource *record = wl_container_of(link, record, link);

	return (struct wl_resource *)record;
}

struct wl_client *
wl_resource_get_client(struct wl_resource *resource)
{
	return ((struct resource *)resource)->client;
}

void
wl_resource_post_event(struct wl_resource *resource, uint32_t opcode, ...)
{
	struct resource *record = (struct resource *)resource;
	va_list args;

	va_start(args, opcode);
	switch (record->kind) {
	case TOUCH_RESOURCE:
		switch (opcode) {
		case WL_TOUCH_DOWN:
			(void)va_arg(args, uint32_t);
			(void)va_arg(args, uint32_t);
			record->surface = va_arg(args, struct wl_resource *);
			record->slot = va_arg(args, int32_t);
			record->x = va_arg(args, wl_fixed_t);
			record->y = va_arg(args, wl_fixed_t);
			record->downs++;
			break;
		case WL_TOUCH_MOTION:
			(void)va_arg(args, uint32_t);
			record->slot = va_arg(args, int32_t);
			record->x = va_arg(args, wl_fixed_t);
			record->y = va_arg(args, wl_fixed_t);
			record->motions++;
			break;
		case WL_TOUCH_UP:
			(void)va_arg(args, uint32_t);
			(void)va_arg(args, uint32_t);
			record->slot = va_arg(args, int32_t);
			record->ups++;
			break;
		case WL_TOUCH_CANCEL:
			record->cancels++;
			break;
		case WL_TOUCH_FRAME:
			record->frames++;
			break;
		default:
			break;
		}
		break;
	case TOOL_RESOURCE:
		switch (opcode) {
		case ZWP_TABLET_TOOL_V2_PROXIMITY_IN:
			(void)va_arg(args, uint32_t);
			(void)va_arg(args, struct wl_resource *);
			record->surface = va_arg(args, struct wl_resource *);
			record->prox_in++;
			break;
		case ZWP_TABLET_TOOL_V2_PROXIMITY_OUT:
			record->prox_out++;
			break;
		case ZWP_TABLET_TOOL_V2_MOTION:
			record->x = va_arg(args, wl_fixed_t);
			record->y = va_arg(args, wl_fixed_t);
			record->motions++;
			break;
		case ZWP_TABLET_TOOL_V2_FRAME:
			(void)va_arg(args, uint32_t);
			record->frames++;
			break;
		default:
			break;
		}
		break;
	default:
		break;
	}
	va_end(args);
}

/* The compositor and pointer bits the routing code talks to. */
static struct compositor_view *view_left, *view_right;

struct compositor_view *
compositor_view_at(int32_t x, int32_t y)
{
	(void)y;
	return x < 800 ? view_left : view_right;
}

void
pointer_warp(struct pointer *pointer, wl_fixed_t x, wl_fixed_t y)
{
	(void)pointer;
	(void)x;
	(void)y;
}

void
compositor_refocus_pointer(void)
{
}

void
raise_window_from_click(struct compositor_view *view)
{
	(void)view;
}

void
orphan_resources(struct wl_list *resources)
{
	(void)resources;
}

void
pointer_clear_tool_cursor(struct pointer *pointer, struct wl_resource *owner)
{
	(void)pointer;
	(void)owner;
}

void
pointer_set_tool_cursor(struct pointer *pointer, struct wl_resource *owner,
                        struct surface *surface, int32_t hotspot_x,
                        int32_t hotspot_y)
{
	(void)pointer;
	(void)owner;
	(void)surface;
	(void)hotspot_x;
	(void)hotspot_y;
}

void
pointer_handle_absolute_motion(struct pointer *pointer, uint32_t time,
                               wl_fixed_t x, wl_fixed_t y)
{
	(void)pointer;
	(void)time;
	(void)x;
	(void)y;
}

struct screen *
seat_screen_for_device(struct libinput_device *device)
{
	(void)device;
	return NULL;
}

static struct compositor_view *
make_view(struct resource *surface_resource, int32_t x, int32_t y,
          int32_t width, int32_t height)
{
	struct compositor_view *view = calloc(1, sizeof(*view));
	struct surface *surface = calloc(1, sizeof(*surface));

	assert(view && surface);
	surface->resource = (struct wl_resource *)surface_resource;
	view->surface = surface;
	view->visible = true;
	view->base.geometry = (struct swc_rectangle){x, y, width, height};
	wl_signal_init(&view->destroy_signal);

	return view;
}

static void
test_touch(void)
{
	int tag_a, tag_b;
	struct wl_client *client_a = (struct wl_client *)&tag_a;
	struct wl_client *client_b = (struct wl_client *)&tag_b;
	struct pointer pointer = {0};
	struct touch touch;
	struct resource touch_a = {.client = client_a, .kind = TOUCH_RESOURCE};
	struct resource touch_b = {.client = client_b, .kind = TOUCH_RESOURCE};
	struct resource surface_a = {.client = client_a,
	                             .kind = SURFACE_RESOURCE};
	struct resource surface_b = {.client = client_b,
	                             .kind = SURFACE_RESOURCE};

	view_left = make_view(&surface_a, 0, 0, 800, 600);
	view_right = make_view(&surface_b, 800, 0, 800, 600);

	assert(touch_initialize(&touch, &pointer));
	input_focus_add_resource(&touch.focus,
	                         (struct wl_resource *)&touch_a);
	input_focus_add_resource(&touch.focus,
	                         (struct wl_resource *)&touch_b);

	/* A down names the surface and moves the pointer there. */
	touch_handle_down(&touch, 1, 0, wl_fixed_from_int(100),
	                  wl_fixed_from_int(100));
	assert(touch.focus.view == view_left);
	assert(touch_a.downs == 1 && touch_b.downs == 0);
	assert(touch_a.slot == 0);
	assert(touch_a.surface == (struct wl_resource *)&surface_a);
	assert(wl_fixed_to_int(touch_a.x) == 100);

	touch_handle_frame(&touch);
	assert(touch_a.frames == 1);

	/* A sequence stays on its surface even when the finger moves off it. */
	touch_handle_motion(&touch, 2, 0, wl_fixed_from_int(900),
	                    wl_fixed_from_int(100));
	assert(touch.focus.view == view_left);
	assert(touch_a.motions == 1 && touch_b.motions == 0);
	assert(wl_fixed_to_int(touch_a.x) == 900);

	/* A new sequence on another surface cancels the old one first. */
	touch_handle_down(&touch, 3, 1, wl_fixed_from_int(900),
	                  wl_fixed_from_int(100));
	assert(touch.focus.view == view_right);
	assert(touch_a.cancels == 1);
	assert(touch_a.frames == 2); /* cancel + its frame */
	assert(touch_b.downs == 1);
	assert(touch_b.surface == (struct wl_resource *)&surface_b);

	touch_handle_up(&touch, 4, 1);
	assert(touch_b.ups == 1);

	/* The cancelled point cannot be moved or lifted any more. */
	touch_handle_motion(&touch, 5, 1, wl_fixed_from_int(950),
	                    wl_fixed_from_int(120));
	touch_handle_up(&touch, 6, 0);
	assert(touch_b.motions == 0 && touch_a.ups == 0);

	/* Unmapping the surface ends its sequence with cancel, not motion. */
	touch_handle_down(&touch, 7, 2, wl_fixed_from_int(900),
	                  wl_fixed_from_int(100));
	assert(touch_b.downs == 2);
	view_right->visible = false;
	touch_handle_motion(&touch, 8, 2, wl_fixed_from_int(950),
	                    wl_fixed_from_int(120));
	assert(touch.focus.view == NULL);
	assert(touch_b.cancels == 1);
	assert(touch_b.motions == 0);
	touch_handle_up(&touch, 9, 2);
	assert(touch_b.ups == 1);
	view_right->visible = true;

	/* With no points left, another surface can take a fresh sequence. */
	touch_handle_down(&touch, 10, 3, wl_fixed_from_int(100),
	                  wl_fixed_from_int(100));
	assert(touch.focus.view == view_left);
	assert(touch_a.downs == 2);
	assert(touch_b.cancels == 1);
	touch_handle_up(&touch, 11, 3);
	assert(touch_a.ups == 1);
}

static void
test_tablet(void)
{
	int tag_a, tag_b, tag_c;
	struct wl_client *client_a = (struct wl_client *)&tag_a;
	struct wl_client *client_b = (struct wl_client *)&tag_b;
	struct wl_client *client_c = (struct wl_client *)&tag_c;
	static struct pointer pointer_state;
	struct compositor_view *view_client_c;
	struct tablet_device device = {0};
	struct tablet_device_resource device_a = {
	    .device = &device,
	    .client = client_a,
	    .resource = NULL,
	};
	struct tablet_device_resource device_b = {
	    .device = &device,
	    .client = client_b,
	    .resource = NULL,
	};
	struct tablet_tool tool = {0};
	struct tablet_tool_resource tool_a = {
	    .tool = &tool,
	    .client = client_a,
	};
	struct tablet_tool_resource tool_b = {
	    .tool = &tool,
	    .client = client_b,
	};
	struct resource tool_a_events = {
	    .client = client_a,
	    .kind = TOOL_RESOURCE,
	};
	struct resource tool_b_events = {
	    .client = client_b,
	    .kind = TOOL_RESOURCE,
	};
	struct resource device_events = {
	    .client = client_a,
	    .kind = TABLET_RESOURCE,
	};
	struct resource surface_a = {.client = client_a,
	                             .kind = SURFACE_RESOURCE};
	struct resource surface_b = {.client = client_b,
	                             .kind = SURFACE_RESOURCE};
	struct resource surface_c = {.client = client_c,
	                             .kind = SURFACE_RESOURCE};

	view_left = make_view(&surface_a, 0, 0, 800, 600);
	view_right = make_view(&surface_b, 800, 0, 800, 600);
	view_client_c = make_view(&surface_c, 1600, 0, 800, 600);

	wl_list_init(&tablet_devices);
	wl_list_init(&tablet_tools);
	wl_list_init(&tablet_pads);
	tool.device = &device;
	wl_list_init(&device.resources);
	wl_list_init(&tool.resources);
	wl_list_init(&tool_a.link);
	wl_list_init(&tool_b.link);
	wl_list_insert(&device.resources, &device_a.link);
	wl_list_insert(&device.resources, &device_b.link);
	wl_list_insert(&tool.resources, &tool_a.link);
	wl_list_insert(&tool.resources, &tool_b.link);
	tool_a.resource = (struct wl_resource *)&tool_a_events;
	tool_b.resource = (struct wl_resource *)&tool_b_events;
	device_a.resource = (struct wl_resource *)&device_events;
	device_b.resource = (struct wl_resource *)&device_events;

	pointer = &pointer_state;

	pointer_state.focus.view = view_left;
	tool.in_proximity = true;
	tool_update_focus(&tool);
	assert(tool.focus_view == view_left);
	assert(tool_a_events.prox_in == 1 && tool_b_events.prox_in == 0);
	assert(tool_a_events.motions == 1 && tool_b_events.motions == 0);

	/* A held tip keeps the stroke on the surface it started on. */
	tool.tip_down = true;
	pointer_state.focus.view = view_right;
	tool_update_focus(&tool);
	assert(tool.focus_view == view_left);
	assert(tool_a_events.prox_out == 0 && tool_b_events.prox_in == 0);
	assert(tool_a_events.frames == 0);

	/* Releasing it hands the tool to the surface now under the pen. */
	tool.tip_down = false;
	tool_refocus(&tool, 20);
	assert(tool.focus_view == view_right);
	assert(tool_a_events.prox_out == 1 && tool_a_events.frames == 1);
	assert(tool_b_events.prox_in == 1 && tool_b_events.motions == 1);
	assert(tool_b_events.frames == 1);

	/* A tool button grabs the tool the same way. */
	tool.buttons_down = 1;
	pointer_state.focus.view = view_left;
	tool_update_focus(&tool);
	assert(tool.focus_view == view_right);
	assert(tool_b_events.prox_out == 0 && tool_a_events.prox_in == 1);
	tool.buttons_down = 0;
	tool_refocus(&tool, 21);
	assert(tool.focus_view == view_left);
	assert(tool_b_events.prox_out == 1 && tool_a_events.prox_in == 2);

	/* A client that never bound the manager gets no proximity_in. */
	pointer_state.focus.view = view_client_c;
	tool_refocus(&tool, 22);
	assert(tool.focus_view == NULL);
	assert(tool_a_events.prox_out == 2);
	assert(tool_a_events.prox_in == 2);

	/* Leaving proximity ends the tool and clears the focus. */
	tool_leave(&tool, 23);
	assert(tool.focus_view == NULL);

	(void)tool_b_events;
}

int
main(void)
{
	test_touch();
	test_tablet();
	puts("touch/tablet focus: surface sequences, cancellation, implicit "
	     "grabs and proximity routing passed");
	return 0;
}
