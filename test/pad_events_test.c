/* Pad ring, strip, dial and mode dispatch, with the protocol transport
 * replaced so no server, socket or input device is needed. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tablet-v2-server-protocol.h"

#include "../libswc/input.c"
#include "../libswc/tablet.c"

enum resource_kind {
	PAD_RING_RESOURCE,
	PAD_STRIP_RESOURCE,
	PAD_DIAL_RESOURCE,
	PAD_GROUP_RESOURCE,
	PAD_RESOURCE,
};

/* A wl_resource stand-in. It starts with the link because the protocol
 * iteration helpers only ever see it through wl_resource_get_link(). */
struct resource {
	struct wl_list link;
	struct wl_client *client;
	enum resource_kind kind;
	unsigned sources, angles, stops, positions, deltas, frames;
	unsigned switches, buttons;
	wl_fixed_t angle;
	int32_t position, delta, mode, button, button_state;
	uint32_t serial, time;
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
	case PAD_RING_RESOURCE:
		switch (opcode) {
		case ZWP_TABLET_PAD_RING_V2_SOURCE:
			(void)va_arg(args, uint32_t);
			record->sources++;
			break;
		case ZWP_TABLET_PAD_RING_V2_ANGLE:
			record->angle = va_arg(args, wl_fixed_t);
			record->angles++;
			break;
		case ZWP_TABLET_PAD_RING_V2_STOP:
			record->stops++;
			break;
		case ZWP_TABLET_PAD_RING_V2_FRAME:
			(void)va_arg(args, uint32_t);
			record->frames++;
			break;
		default:
			break;
		}
		break;
	case PAD_STRIP_RESOURCE:
		switch (opcode) {
		case ZWP_TABLET_PAD_STRIP_V2_SOURCE:
			(void)va_arg(args, uint32_t);
			record->sources++;
			break;
		case ZWP_TABLET_PAD_STRIP_V2_POSITION:
			record->position = (int32_t)va_arg(args, uint32_t);
			record->positions++;
			break;
		case ZWP_TABLET_PAD_STRIP_V2_STOP:
			record->stops++;
			break;
		case ZWP_TABLET_PAD_STRIP_V2_FRAME:
			(void)va_arg(args, uint32_t);
			record->frames++;
			break;
		default:
			break;
		}
		break;
	case PAD_DIAL_RESOURCE:
		switch (opcode) {
		case ZWP_TABLET_PAD_DIAL_V2_DELTA:
			record->delta = (int32_t)va_arg(args, int32_t);
			record->deltas++;
			break;
		case ZWP_TABLET_PAD_DIAL_V2_FRAME:
			(void)va_arg(args, uint32_t);
			record->frames++;
			break;
		default:
			break;
		}
		break;
	case PAD_RESOURCE:
		switch (opcode) {
		case ZWP_TABLET_PAD_V2_BUTTON:
			record->time = va_arg(args, uint32_t);
			record->button = (int32_t)va_arg(args, uint32_t);
			record->button_state = (int32_t)va_arg(args, uint32_t);
			record->buttons++;
			break;
		default:
			break;
		}
		break;
	case PAD_GROUP_RESOURCE:
		switch (opcode) {
		case ZWP_TABLET_PAD_GROUP_V2_MODE_SWITCH:
			record->time = va_arg(args, uint32_t);
			record->serial = va_arg(args, uint32_t);
			record->mode = (int32_t)va_arg(args, uint32_t);
			record->switches++;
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
struct compositor_view *
compositor_view_at(int32_t x, int32_t y)
{
	(void)x;
	(void)y;
	return NULL;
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

/* A fabricated libinput pad event. libinput's handles are opaque, so the
 * stubs below read this structure through casts; they replace the library's
 * accessors for this executable only. */
struct fake_pad_event {
	enum libinput_event_type type;
	struct libinput_device *device;
	uint32_t time, button, ring, strip, dial;
	unsigned group_index, mode;
	double position, delta;
	enum libinput_button_state button_state;
	enum libinput_tablet_pad_ring_axis_source ring_source;
	enum libinput_tablet_pad_strip_axis_source strip_source;
	bool have_mode_group;
};

enum libinput_event_type
libinput_event_get_type(struct libinput_event *event)
{
	return ((struct fake_pad_event *)event)->type;
}

struct libinput_event_tablet_pad *
libinput_event_get_tablet_pad_event(struct libinput_event *event)
{
	return (struct libinput_event_tablet_pad *)event;
}

struct libinput_device *
libinput_event_get_device(struct libinput_event *event)
{
	return ((struct fake_pad_event *)event)->device;
}

uint32_t
libinput_event_tablet_pad_get_time(struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->time;
}

uint32_t
libinput_event_tablet_pad_get_button_number(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->button;
}

enum libinput_button_state
libinput_event_tablet_pad_get_button_state(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->button_state;
}

uint32_t
libinput_event_tablet_pad_get_ring_number(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->ring;
}

double
libinput_event_tablet_pad_get_ring_position(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->position;
}

enum libinput_tablet_pad_ring_axis_source
libinput_event_tablet_pad_get_ring_source(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->ring_source;
}

uint32_t
libinput_event_tablet_pad_get_strip_number(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->strip;
}

double
libinput_event_tablet_pad_get_strip_position(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->position;
}

enum libinput_tablet_pad_strip_axis_source
libinput_event_tablet_pad_get_strip_source(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->strip_source;
}

uint32_t
libinput_event_tablet_pad_get_dial_number(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->dial;
}

double
libinput_event_tablet_pad_get_dial_delta_v120(
    struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->delta;
}

struct libinput_tablet_pad_mode_group *
libinput_event_tablet_pad_get_mode_group(
    struct libinput_event_tablet_pad *event)
{
	struct fake_pad_event *fake = (struct fake_pad_event *)event;

	return fake->have_mode_group
	           ? (struct libinput_tablet_pad_mode_group *)fake
	           : NULL;
}

unsigned int
libinput_event_tablet_pad_get_mode(struct libinput_event_tablet_pad *event)
{
	return ((struct fake_pad_event *)event)->mode;
}

unsigned int
libinput_tablet_pad_mode_group_get_index(
    struct libinput_tablet_pad_mode_group *group)
{
	return ((struct fake_pad_event *)group)->group_index;
}

static void
test_ring_strip_dial(void)
{
	int tag_a, tag_b;
	struct wl_client *client_a = (struct wl_client *)&tag_a;
	struct wl_client *client_b = (struct wl_client *)&tag_b;
	struct tablet_pad pad = {0};
	struct tablet_pad_resource pad_a = {.pad = &pad, .client = client_a};
	struct tablet_pad_resource pad_b = {.pad = &pad, .client = client_b};
	struct resource ring_a = {.client = client_a, .kind = PAD_RING_RESOURCE};
	struct resource ring_b = {.client = client_b, .kind = PAD_RING_RESOURCE};
	struct resource strip_a = {.client = client_a,
	                           .kind = PAD_STRIP_RESOURCE};
	struct resource dial_a = {.client = client_a, .kind = PAD_DIAL_RESOURCE};
	struct wl_resource *rings_a[] = {(struct wl_resource *)&ring_a};
	struct wl_resource *rings_b[] = {(struct wl_resource *)&ring_b};
	struct wl_resource *strips_a[] = {(struct wl_resource *)&strip_a};
	struct wl_resource *dials_a[] = {(struct wl_resource *)&dial_a};

	pad.nrings = pad.nstrips = pad.ndials = 1;
	pad_a.rings = rings_a;
	pad_a.strips = strips_a;
	pad_a.dials = dials_a;
	pad_b.rings = rings_b;
	wl_list_init(&pad.resources);
	wl_list_insert(&pad.resources, &pad_a.link);
	wl_list_insert(&pad.resources, &pad_b.link);

	/* A finger on the ring reports its source, the angle and a frame. */
	pad_send_ring(&pad, client_a, 100, 0, 45.0, true);
	assert(ring_a.sources == 1);
	assert(ring_a.angles == 1);
	assert(wl_fixed_to_double(ring_a.angle) == 45.0);
	assert(ring_a.frames == 1);
	/* The other client did not receive the pad event. */
	assert(ring_b.frames == 0);

	/* Lifting the finger sends stop, not an angle. */
	pad_send_ring(&pad, client_a, 101, 0, -1.0, false);
	assert(ring_a.stops == 1);
	assert(ring_a.angles == 1);
	assert(ring_a.frames == 2);

	/* An index the pad does not have is dropped. */
	pad_send_ring(&pad, client_a, 102, 1, 90.0, true);
	assert(ring_a.sources == 1 && ring_a.frames == 2);

	/* Strips report a 16-bit position in the middle of the range. */
	pad_send_strip(&pad, client_a, 200, 0, 0.5, true);
	assert(strip_a.sources == 1);
	assert(strip_a.positions == 1);
	assert(strip_a.position == 32768);
	assert(strip_a.frames == 1);

	/* Lifting the finger sends stop here too. */
	pad_send_strip(&pad, client_a, 201, 0, -1.0, false);
	assert(strip_a.stops == 1);
	assert(strip_a.positions == 1);
	assert(strip_a.frames == 2);

	/* Dials report a delta in 120ths of a turn. */
	pad_send_dial(&pad, client_a, 300, 0, 3.0);
	assert(dial_a.deltas == 1 && dial_a.delta == 3);
	assert(dial_a.frames == 1);
	pad_send_dial(&pad, client_a, 301, 0, -2.0);
	assert(dial_a.deltas == 2 && dial_a.delta == -2);
	assert(dial_a.frames == 2);
}

static void
test_pad_modes(void)
{
	int tag_a, tag_b;
	struct wl_client *client_a = (struct wl_client *)&tag_a;
	struct wl_client *client_b = (struct wl_client *)&tag_b;
	struct tablet_pad_group group = {.num_modes = 3, .mode = 0};
	struct tablet_pad pad = {.ngroups = 1, .groups = &group};
	struct tablet_pad_resource pad_a = {.pad = &pad, .client = client_a};
	struct tablet_pad_resource pad_b = {.pad = &pad, .client = client_b};
	struct resource group_a = {.client = client_a,
	                           .kind = PAD_GROUP_RESOURCE};
	struct resource group_b = {.client = client_b,
	                           .kind = PAD_GROUP_RESOURCE};
	struct wl_resource *groups_a[] = {(struct wl_resource *)&group_a};
	struct wl_resource *groups_b[] = {(struct wl_resource *)&group_b};

	pad_a.groups = groups_a;
	pad_b.groups = groups_b;
	wl_list_init(&pad.resources);
	wl_list_insert(&pad.resources, &pad_a.link);
	wl_list_insert(&pad.resources, &pad_b.link);

	/* A mode switch is device state: every client holding the group is
	 * told, even though only one of them has the focus. */
	pad_broadcast_mode(&pad, 0, 1, 500);
	assert(group_a.switches == 1 && group_a.mode == 1);
	assert(group_b.switches == 1 && group_b.mode == 1);
	assert(group_a.serial == group_b.serial && group_a.serial != 0);
	assert(group_a.time == 500);
	assert(pad.groups[0].mode == 1);

	/* The mode that is already active is not announced again. */
	pad_broadcast_mode(&pad, 0, 1, 501);
	assert(group_a.switches == 1 && group_b.switches == 1);

	pad_broadcast_mode(&pad, 0, 2, 502);
	assert(group_a.switches == 2 && group_a.mode == 2);
	assert(pad.groups[0].mode == 2);

	/* An index the pad does not have is ignored. */
	pad_broadcast_mode(&pad, 1, 0, 503);
	assert(group_a.switches == 2);
}

static void
test_button_and_mode_toggle(void)
{
	int tag_a, tag_b;
	struct wl_client *client_a = (struct wl_client *)&tag_a;
	struct wl_client *client_b = (struct wl_client *)&tag_b;
	static char device_storage;
	struct libinput_device *device =
	    (struct libinput_device *)&device_storage;
	struct tablet_pad_group group = {.num_modes = 3, .mode = 0};
	struct tablet_pad pad = {
	    .device = device,
	    .nbuttons = 1,
	    .ngroups = 1,
	    .groups = &group,
	};
	struct tablet_pad_resource pad_a = {.pad = &pad, .client = client_a};
	struct tablet_pad_resource pad_b = {.pad = &pad, .client = client_b};
	struct resource button_a = {.client = client_a, .kind = PAD_RESOURCE};
	struct resource button_b = {.client = client_b, .kind = PAD_RESOURCE};
	struct resource group_a = {.client = client_a,
	                           .kind = PAD_GROUP_RESOURCE};
	struct wl_resource *groups_a[] = {(struct wl_resource *)&group_a};
	struct pointer pointer_state = {0};
	struct fake_pad_event event = {
	    .type = LIBINPUT_EVENT_TABLET_PAD_BUTTON,
	    .device = device,
	    .time = 700,
	    .button = 0,
	    .button_state = LIBINPUT_BUTTON_STATE_PRESSED,
	    .group_index = 0,
	    .mode = 1,
	    .have_mode_group = true,
	};

	pad_a.resource = (struct wl_resource *)&button_a;
	pad_b.resource = (struct wl_resource *)&button_b;
	pad_a.groups = groups_a;
	wl_list_init(&pad.resources);
	wl_list_insert(&pad.resources, &pad_a.link);
	wl_list_insert(&pad.resources, &pad_b.link);
	wl_list_init(&tablet_pads);
	wl_list_insert(&tablet_pads, &pad.link);

	pointer = &pointer_state;
	pointer_state.focus.client = client_a;

	/* A mode-toggle button switches the mode first, then is delivered as
	 * a button to the focused client. */
	tablet_handle_pad_event((struct libinput_event *)&event);
	assert(group_a.switches == 1 && group_a.mode == 1);
	assert(pad.groups[0].mode == 1);
	assert(button_a.buttons == 1 && button_a.button == 0);
	assert(button_a.button_state == ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED);
	assert(button_b.buttons == 0);

	/* Releasing the button does not switch the mode again. */
	event.button_state = LIBINPUT_BUTTON_STATE_RELEASED;
	event.time = 701;
	tablet_handle_pad_event((struct libinput_event *)&event);
	assert(group_a.switches == 1);
	assert(button_a.buttons == 2);
	assert(button_a.button_state == ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED);

	/* Buttons follow the focused client, not the pad's first client. */
	pointer_state.focus.client = client_b;
	event.button_state = LIBINPUT_BUTTON_STATE_PRESSED;
	tablet_handle_pad_event((struct libinput_event *)&event);
	assert(button_b.buttons == 1 && button_b.button == 0);
	assert(button_a.buttons == 2);
	assert(group_a.switches == 1);

	wl_list_remove(&pad.link);
	pointer = NULL;
}

int
main(void)
{
	test_ring_strip_dial();
	test_pad_modes();
	test_button_and_mode_toggle();
	puts("pad events: ring, strip, dial, button and mode dispatch passed");
	return 0;
}
