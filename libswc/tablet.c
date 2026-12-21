/* swc: libswc/tablet.c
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

#include "tablet.h"
#include "compositor.h"
#include "input.h"
#include "internal.h"
#include "pointer.h"
#include "screen.h"
#include "seat.h"
#include "surface.h"
#include "swc.h"
#include "util.h"

#include "tablet-v2-server-protocol.h"

#include <libinput.h>
#include <linux/input.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * A graphics tablet is not a virtual device like the pointer. Clients bind
 * zwp_tablet_manager_v2 and ask it for a tablet seat, which then announces
 * each tablet, tool and pad. Tool events go to the client whose surface the
 * tool is over: swc follows the pointer focus it already maintains, so a pen
 * entering a window focuses it exactly like a mouse would, and the same
 * window's client receives pressure, tilt and the rest.
 *
 * Pads (express keys) are not positional. Their buttons, rings, strips and
 * dials are delivered to the client of the focused surface, which is where a
 * drawing application will have bound them.
 */

struct tablet_client {
	struct wl_resource *resource;
	struct wl_client *client;
	struct wl_list link;
};

struct tablet_device {
	struct wl_list link;
	struct libinput_device *device;
	char *name;
	char *path;
	uint32_t vid, pid, bustype;
	struct wl_list resources;
};

struct tablet_device_resource {
	struct wl_list link;
	struct wl_resource *resource;
	struct tablet_device *device;
	struct wl_client *client;
};

struct tablet_tool {
	struct wl_list link;
	struct tablet_device *device;
	struct libinput_tablet_tool *tool;
	uint32_t type;
	uint64_t serial;
	uint64_t hardware_id;
	uint32_t capabilities;
	bool in_proximity;
	bool tip_down;
	uint32_t buttons_down;
	struct compositor_view *focus_view;
	struct wl_client *focus_client;
	wl_fixed_t x, y;
	struct wl_list resources;
};

struct tablet_tool_resource {
	struct wl_list link;
	struct wl_resource *resource;
	struct tablet_tool *tool;
	struct wl_client *client;
	bool proximity;
	/* Serial of the last proximity_in or down sent here. set_cursor must
	 * quote one of them. */
	uint32_t cursor_serial;
};

/* A mode group is libinput's split of a pad into buttons, rings, strips and
 * dials that share one mode. Pads always have at least one; pads without
 * mode switching report a single group with a single mode. */
struct tablet_pad_group {
	struct libinput_tablet_pad_mode_group *mode_group;
	uint32_t num_modes;
	uint32_t mode;
};

struct tablet_pad {
	struct wl_list link;
	struct libinput_device *device;
	char *path;
	uint32_t nbuttons, nrings, nstrips, ndials;
	uint32_t ngroups;
	struct tablet_pad_group *groups;
	struct wl_list resources;
	struct surface *focus_surface;
	struct wl_client *focus_client;
	struct wl_listener surface_destroy;
};

struct tablet_pad_resource {
	struct wl_list link;
	struct wl_resource *resource;
	struct tablet_pad *pad;
	struct wl_client *client;
	/* Group objects announced to this client, one per mode group. */
	struct wl_resource **groups;
	/* Ring, strip and dial objects announced in this client's pad group. */
	struct wl_resource **rings;
	struct wl_resource **strips;
	struct wl_resource **dials;
};

struct tablet_pad_group_resource {
	struct tablet_pad_resource *pad_resource;
	uint32_t index;
};

struct tablet_pad_axis {
	struct tablet_pad_resource *pad_resource;
	enum { PAD_AXIS_RING, PAD_AXIS_STRIP, PAD_AXIS_DIAL } kind;
	uint32_t index;
};

static struct wl_global *tablet_manager;
static struct pointer *pointer;
static struct wl_list tablet_clients;
static struct wl_list tablet_devices;
static struct wl_list tablet_tools;
static struct wl_list tablet_pads;
static struct wl_listener pointer_focus_listener;
static bool pointer_focus_listening;

static void
pad_update_focus(void);
static struct wl_resource **
pad_axis_slot(struct tablet_pad_resource *pad_resource, int kind,
              uint32_t index);
static struct wl_resource **
pad_group_slot(struct tablet_pad_resource *pad_resource, uint32_t index);

static char *
device_path(struct libinput_device *device)
{
	const char *sysname = libinput_device_get_sysname(device);
	char path[256];

	if (!sysname) {
		return NULL;
	}
	if (snprintf(path, sizeof(path), "/dev/input/%s", sysname) >=
	    (int)sizeof(path)) {
		return NULL;
	}

	return strdup(path);
}

static struct tablet_device *
find_device(struct libinput_device *device)
{
	struct tablet_device *tablet_device;

	wl_list_for_each(tablet_device, &tablet_devices, link)
	{
		if (tablet_device->device == device) {
			return tablet_device;
		}
	}

	return NULL;
}

static struct tablet_tool *
find_tool(struct libinput_tablet_tool *libinput_tool)
{
	struct tablet_tool *tool;

	wl_list_for_each(tool, &tablet_tools, link)
	{
		if (tool->tool == libinput_tool) {
			return tool;
		}
	}

	return NULL;
}

static struct tablet_pad *
find_pad(struct libinput_device *device)
{
	struct tablet_pad *pad;

	wl_list_for_each(pad, &tablet_pads, link)
	{
		if (pad->device == device) {
			return pad;
		}
	}

	return NULL;
}

static struct tablet_device_resource *
device_resource_for(struct tablet_device *device, struct wl_client *client)
{
	struct tablet_device_resource *resource;

	wl_list_for_each(resource, &device->resources, link)
	{
		if (resource->client == client) {
			return resource;
		}
	}

	return NULL;
}

static struct tablet_device_resource *
any_device_resource(struct wl_client *client)
{
	struct tablet_device *device;
	struct tablet_device_resource *resource;

	wl_list_for_each(device, &tablet_devices, link)
	{
		resource = device_resource_for(device, client);
		if (resource) {
			return resource;
		}
	}

	return NULL;
}

/* ------------------------------------------------------------- resources */

static void
destroy_device_resource(struct wl_resource *resource)
{
	struct tablet_device_resource *device_resource =
	    wl_resource_get_user_data(resource);

	if (!device_resource) {
		return;
	}
	wl_list_remove(&device_resource->link);
	free(device_resource);
}

static void
destroy_tool_resource(struct wl_resource *resource)
{
	struct tablet_tool_resource *tool_resource =
	    wl_resource_get_user_data(resource);

	if (!tool_resource) {
		return;
	}
	if (pointer) {
		pointer_clear_tool_cursor(pointer, resource);
	}
	wl_list_remove(&tool_resource->link);
	free(tool_resource);
}

static void
free_pad_axes(struct wl_resource **axes, uint32_t count)
{
	struct tablet_pad_axis *axis;
	uint32_t i;

	for (i = 0; i < count; ++i) {
		if (!axes[i]) {
			continue;
		}
		axis = wl_resource_get_user_data(axes[i]);
		if (axis) {
			/* The resource outlives this pad; detach it first. */
			axis->pad_resource = NULL;
		}
		axes[i] = NULL;
	}
	free(axes);
}

static struct wl_resource **
pad_group_slot(struct tablet_pad_resource *pad_resource, uint32_t index)
{
	if (index < pad_resource->pad->ngroups && pad_resource->groups) {
		return &pad_resource->groups[index];
	}

	return NULL;
}

static void
destroy_pad_resource(struct wl_resource *resource)
{
	struct tablet_pad_resource *pad_resource =
	    wl_resource_get_user_data(resource);
	struct tablet_pad_group_resource *group_resource;
	uint32_t i;

	if (!pad_resource) {
		return;
	}
	for (i = 0; i < pad_resource->pad->ngroups; ++i) {
		if (!pad_resource->groups || !pad_resource->groups[i]) {
			continue;
		}
		/* The group resource outlives the pad; detach it first. */
		group_resource =
		    wl_resource_get_user_data(pad_resource->groups[i]);
		if (group_resource) {
			group_resource->pad_resource = NULL;
		}
	}
	free(pad_resource->groups);
	free_pad_axes(pad_resource->rings, pad_resource->pad->nrings);
	free_pad_axes(pad_resource->strips, pad_resource->pad->nstrips);
	free_pad_axes(pad_resource->dials, pad_resource->pad->ndials);
	wl_list_remove(&pad_resource->link);
	free(pad_resource);
}

static void
destroy_client(struct wl_resource *resource)
{
	struct tablet_client *tablet_client = wl_resource_get_user_data(resource);

	if (!tablet_client) {
		return;
	}
	wl_list_remove(&tablet_client->link);
	free(tablet_client);
}

static const struct zwp_tablet_v2_interface tablet_impl = {
    .destroy = destroy_resource,
};

static const struct zwp_tablet_seat_v2_interface tablet_seat_impl = {
    .destroy = destroy_resource,
};

static void
tool_set_cursor(struct wl_client *client, struct wl_resource *resource,
                uint32_t serial, struct wl_resource *surface_resource,
                int32_t hotspot_x, int32_t hotspot_y)
{
	struct tablet_tool_resource *tool_resource =
	    wl_resource_get_user_data(resource);
	struct surface *surface = NULL;

	/* The serial is one the client saw on this tool; without proximity it
	 * has no cursor to replace. */
	if (!tool_resource || !tool_resource->proximity ||
	    serial != tool_resource->cursor_serial || !pointer) {
		return;
	}

	if (surface_resource) {
		if (wl_resource_get_client(surface_resource) != client) {
			return;
		}
		surface = wl_resource_get_user_data(surface_resource);
		if (!surface) {
			return;
		}
		if (surface->role && surface->role != resource) {
			wl_resource_post_error(
			    resource, ZWP_TABLET_TOOL_V2_ERROR_ROLE,
			    "surface already has another role");
			return;
		}
		if (!surface_set_role(surface, resource)) {
			wl_resource_post_error(
			    resource, ZWP_TABLET_TOOL_V2_ERROR_ROLE,
			    "surface already has another role");
			return;
		}
	}

	pointer_set_tool_cursor(pointer, resource, surface, hotspot_x, hotspot_y);
}

static const struct zwp_tablet_tool_v2_interface tool_impl = {
    .set_cursor = tool_set_cursor,
    .destroy = destroy_resource,
};

/* Ring, strip and dial objects all live in a pad group and share the same
 * feedback request: an on-screen description the compositor may choose to
 * show. swc has no such display, so it only needs the request to exist. */
static void
pad_axis_set_feedback(struct wl_client *client, struct wl_resource *resource,
                      const char *description, uint32_t serial)
{
	(void)client;
	(void)resource;
	(void)description;
	(void)serial;
}

static void
pad_set_feedback(struct wl_client *client, struct wl_resource *resource,
                 uint32_t button, const char *description, uint32_t serial)
{
	(void)client;
	(void)resource;
	(void)button;
	(void)description;
	(void)serial;
}

static const struct zwp_tablet_pad_ring_v2_interface pad_ring_impl = {
    .set_feedback = pad_axis_set_feedback,
    .destroy = destroy_resource,
};

static const struct zwp_tablet_pad_strip_v2_interface pad_strip_impl = {
    .set_feedback = pad_axis_set_feedback,
    .destroy = destroy_resource,
};

static const struct zwp_tablet_pad_dial_v2_interface pad_dial_impl = {
    .set_feedback = pad_axis_set_feedback,
    .destroy = destroy_resource,
};

static const struct zwp_tablet_pad_group_v2_interface pad_group_impl = {
    .destroy = destroy_resource,
};

static const struct zwp_tablet_pad_v2_interface pad_impl = {
    .set_feedback = pad_set_feedback,
    .destroy = destroy_resource,
};

static void
send_device_metadata(struct tablet_device_resource *device_resource)
{
	struct wl_resource *resource = device_resource->resource;
	struct tablet_device *device = device_resource->device;

	if (device->name) {
		zwp_tablet_v2_send_name(resource, device->name);
	}
	zwp_tablet_v2_send_id(resource, device->vid, device->pid);
	if (device->path) {
		zwp_tablet_v2_send_path(resource, device->path);
	}
	if (wl_resource_get_version(resource) >=
	    ZWP_TABLET_V2_BUSTYPE_SINCE_VERSION) {
		zwp_tablet_v2_send_bustype(resource, device->bustype);
	}
	zwp_tablet_v2_send_done(resource);
}

static void
send_tool_metadata(struct tablet_tool_resource *tool_resource)
{
	struct wl_resource *resource = tool_resource->resource;
	struct tablet_tool *tool = tool_resource->tool;
	uint32_t capabilities[] = {
	    ZWP_TABLET_TOOL_V2_CAPABILITY_TILT,
	    ZWP_TABLET_TOOL_V2_CAPABILITY_PRESSURE,
	    ZWP_TABLET_TOOL_V2_CAPABILITY_DISTANCE,
	    ZWP_TABLET_TOOL_V2_CAPABILITY_ROTATION,
	    ZWP_TABLET_TOOL_V2_CAPABILITY_SLIDER,
	    ZWP_TABLET_TOOL_V2_CAPABILITY_WHEEL,
	};
	size_t i;

	zwp_tablet_tool_v2_send_type(resource, tool->type);

	if (tool->serial) {
		zwp_tablet_tool_v2_send_hardware_serial(
		    resource, (uint32_t)(tool->serial >> 32),
		    (uint32_t)(tool->serial & 0xffffffffu));
	}
	if (tool->hardware_id) {
		zwp_tablet_tool_v2_send_hardware_id_wacom(
		    resource, (uint32_t)(tool->hardware_id >> 32),
		    (uint32_t)(tool->hardware_id & 0xffffffffu));
	}

	for (i = 0; i < ARRAY_LENGTH(capabilities); ++i) {
		if (tool->capabilities & capabilities[i]) {
			zwp_tablet_tool_v2_send_capability(resource,
			                                   capabilities[i]);
		}
	}

	zwp_tablet_tool_v2_send_done(resource);
}

static struct wl_resource **
pad_axis_slot(struct tablet_pad_resource *pad_resource, int kind,
              uint32_t index)
{
	switch (kind) {
	case PAD_AXIS_RING:
		if (index < pad_resource->pad->nrings) {
			return &pad_resource->rings[index];
		}
		break;
	case PAD_AXIS_STRIP:
		if (index < pad_resource->pad->nstrips) {
			return &pad_resource->strips[index];
		}
		break;
	case PAD_AXIS_DIAL:
		if (index < pad_resource->pad->ndials) {
			return &pad_resource->dials[index];
		}
		break;
	}

	return NULL;
}

static void
destroy_pad_axis(struct wl_resource *resource)
{
	struct tablet_pad_axis *axis = wl_resource_get_user_data(resource);
	struct wl_resource **slot;

	if (!axis) {
		return;
	}

	/* The pad may already be gone; destroy_pad_resource detached the axis
	 * objects before it freed their arrays. */
	if (axis->pad_resource) {
		slot = pad_axis_slot(axis->pad_resource, axis->kind, axis->index);
		if (slot && *slot == resource) {
			*slot = NULL;
		}
	}
	free(axis);
}

static struct wl_resource *
create_pad_axis(struct tablet_pad_resource *pad_resource, int kind,
                uint32_t index, const struct wl_interface *interface,
                const void *implementation)
{
	struct tablet_pad_axis *axis;
	struct wl_resource *resource, **slot;

	axis = calloc(1, sizeof(*axis));
	if (!axis) {
		return NULL;
	}
	axis->pad_resource = pad_resource;
	axis->kind = kind;
	axis->index = index;

	resource = wl_resource_create(
	    pad_resource->client, interface,
	    wl_resource_get_version(pad_resource->resource), 0);
	if (!resource) {
		free(axis);
		return NULL;
	}

	slot = pad_axis_slot(pad_resource, kind, index);
	if (!slot) {
		wl_resource_destroy(resource);
		free(axis);
		return NULL;
	}
	*slot = resource;
	wl_resource_set_implementation(resource, implementation, axis,
	                               destroy_pad_axis);

	return resource;
}

static void
destroy_pad_group_resource(struct wl_resource *resource)
{
	struct tablet_pad_group_resource *group_resource =
	    wl_resource_get_user_data(resource);
	struct wl_resource **slot;

	if (!group_resource) {
		return;
	}

	/* The pad may already be gone; destroy_pad_resource detached the group
	 * objects before it freed their array. */
	if (group_resource->pad_resource) {
		slot = pad_group_slot(group_resource->pad_resource,
		                      group_resource->index);
		if (slot && *slot == resource) {
			*slot = NULL;
		}
	}
	free(group_resource);
}

static struct wl_resource *
create_pad_group(struct tablet_pad_resource *pad_resource, uint32_t index)
{
	struct tablet_pad_group_resource *group_resource;
	struct wl_resource *resource, **slot;

	group_resource = calloc(1, sizeof(*group_resource));
	if (!group_resource) {
		return NULL;
	}

	resource = wl_resource_create(
	    pad_resource->client, &zwp_tablet_pad_group_v2_interface,
	    wl_resource_get_version(pad_resource->resource), 0);
	if (!resource) {
		free(group_resource);
		return NULL;
	}

	slot = pad_group_slot(pad_resource, index);
	if (!slot) {
		wl_resource_destroy(resource);
		free(group_resource);
		return NULL;
	}
	group_resource->pad_resource = pad_resource;
	group_resource->index = index;
	*slot = resource;
	wl_resource_set_implementation(resource, &pad_group_impl, group_resource,
	                               destroy_pad_group_resource);

	return resource;
}

/* A pad without libinput mode groups has one implicit group holding every
 * feature. */
static bool
group_has_button(struct tablet_pad_group *group, uint32_t index)
{
	return !group->mode_group ||
	       libinput_tablet_pad_mode_group_has_button(group->mode_group, index);
}

static bool
group_has_ring(struct tablet_pad_group *group, uint32_t index)
{
	return !group->mode_group ||
	       libinput_tablet_pad_mode_group_has_ring(group->mode_group, index);
}

static bool
group_has_strip(struct tablet_pad_group *group, uint32_t index)
{
	return !group->mode_group ||
	       libinput_tablet_pad_mode_group_has_strip(group->mode_group, index);
}

static bool
group_has_dial(struct tablet_pad_group *group, uint32_t index)
{
#ifdef HAVE_LIBINPUT_TABLET_PAD_DIAL
	return !group->mode_group ||
	       libinput_tablet_pad_mode_group_has_dial(group->mode_group, index);
#else
	(void)group; (void)index; return false;
#endif
}

static void
send_pad_metadata(struct tablet_pad_resource *pad_resource)
{
	struct tablet_pad *pad = pad_resource->pad;
	struct wl_resource *resource = pad_resource->resource;
	struct tablet_pad_group *pad_group;
	struct wl_resource *group, *axis;
	struct wl_array buttons;
	uint32_t i, j;

	for (i = 0; i < pad->ngroups; ++i) {
		pad_group = &pad->groups[i];

		group = create_pad_group(pad_resource, i);
		if (!group) {
			continue;
		}

		wl_array_init(&buttons);
		for (j = 0; j < pad->nbuttons; ++j) {
			uint32_t *button;

			if (!group_has_button(pad_group, j)) {
				continue;
			}
			button = wl_array_add(&buttons, sizeof(*button));
			if (!button) {
				break;
			}
			*button = j;
		}
		zwp_tablet_pad_group_v2_send_buttons(group, &buttons);
		wl_array_release(&buttons);

		for (j = 0; j < pad->nrings; ++j) {
			if (!group_has_ring(pad_group, j)) {
				continue;
			}
			axis = create_pad_axis(pad_resource, PAD_AXIS_RING, j,
			                       &zwp_tablet_pad_ring_v2_interface,
			                       &pad_ring_impl);
			if (axis) {
				zwp_tablet_pad_group_v2_send_ring(group, axis);
			}
		}
		for (j = 0; j < pad->nstrips; ++j) {
			if (!group_has_strip(pad_group, j)) {
				continue;
			}
			axis = create_pad_axis(pad_resource, PAD_AXIS_STRIP, j,
			                       &zwp_tablet_pad_strip_v2_interface,
			                       &pad_strip_impl);
			if (axis) {
				zwp_tablet_pad_group_v2_send_strip(group, axis);
			}
		}

		/* The protocol sends this event only when the group can switch
		 * between modes. */
		if (pad_group->num_modes > 1) {
			zwp_tablet_pad_group_v2_send_modes(group,
			                                   pad_group->num_modes);
		}

		if (wl_resource_get_version(group) >=
		    ZWP_TABLET_PAD_GROUP_V2_DIAL_SINCE_VERSION) {
			for (j = 0; j < pad->ndials; ++j) {
				if (!group_has_dial(pad_group, j)) {
					continue;
				}
				axis = create_pad_axis(pad_resource, PAD_AXIS_DIAL, j,
				                       &zwp_tablet_pad_dial_v2_interface,
				                       &pad_dial_impl);
				if (axis) {
					zwp_tablet_pad_group_v2_send_dial(group, axis);
				}
			}
		}

		zwp_tablet_pad_group_v2_send_done(group);
		zwp_tablet_pad_v2_send_group(resource, group);
	}

	if (pad->path) {
		zwp_tablet_pad_v2_send_path(resource, pad->path);
	}
	zwp_tablet_pad_v2_send_buttons(resource, pad->nbuttons);
	zwp_tablet_pad_v2_send_done(resource);
}

static struct tablet_device_resource *
create_device_resource(struct tablet_device *device, struct wl_client *client,
                       uint32_t version)
{
	struct tablet_device_resource *device_resource;
	struct wl_resource *resource;

	device_resource = calloc(1, sizeof(*device_resource));
	if (!device_resource) {
		return NULL;
	}
	resource = wl_resource_create(client, &zwp_tablet_v2_interface, version, 0);
	if (!resource) {
		free(device_resource);
		return NULL;
	}
	device_resource->resource = resource;
	device_resource->device = device;
	device_resource->client = client;
	wl_resource_set_implementation(resource, &tablet_impl, device_resource,
	                               destroy_device_resource);
	wl_list_insert(&device->resources, &device_resource->link);

	return device_resource;
}

static struct tablet_tool_resource *
create_tool_resource(struct tablet_tool *tool, struct wl_client *client,
                     uint32_t version)
{
	struct tablet_tool_resource *tool_resource;
	struct wl_resource *resource;

	tool_resource = calloc(1, sizeof(*tool_resource));
	if (!tool_resource) {
		return NULL;
	}
	resource = wl_resource_create(client, &zwp_tablet_tool_v2_interface,
	                              version, 0);
	if (!resource) {
		free(tool_resource);
		return NULL;
	}
	tool_resource->resource = resource;
	tool_resource->tool = tool;
	tool_resource->client = client;
	wl_resource_set_implementation(resource, &tool_impl, tool_resource,
	                               destroy_tool_resource);
	wl_list_insert(&tool->resources, &tool_resource->link);

	return tool_resource;
}

static struct tablet_pad_resource *
create_pad_resource(struct tablet_pad *pad, struct wl_client *client,
                    uint32_t version)
{
	struct tablet_pad_resource *pad_resource;
	struct wl_resource *resource;

	pad_resource = calloc(1, sizeof(*pad_resource));
	if (!pad_resource) {
		return NULL;
	}

	if (pad->nrings) {
		pad_resource->rings =
		    calloc(pad->nrings, sizeof(*pad_resource->rings));
		if (!pad_resource->rings) {
			goto error;
		}
	}
	if (pad->nstrips) {
		pad_resource->strips =
		    calloc(pad->nstrips, sizeof(*pad_resource->strips));
		if (!pad_resource->strips) {
			goto error;
		}
	}
	if (pad->ndials) {
		pad_resource->dials =
		    calloc(pad->ndials, sizeof(*pad_resource->dials));
		if (!pad_resource->dials) {
			goto error;
		}
	}
	if (pad->ngroups) {
		pad_resource->groups =
		    calloc(pad->ngroups, sizeof(*pad_resource->groups));
		if (!pad_resource->groups) {
			goto error;
		}
	}

	resource =
	    wl_resource_create(client, &zwp_tablet_pad_v2_interface, version, 0);
	if (!resource) {
		goto error;
	}
	pad_resource->resource = resource;
	pad_resource->pad = pad;
	pad_resource->client = client;
	wl_resource_set_implementation(resource, &pad_impl, pad_resource,
	                               destroy_pad_resource);
	wl_list_insert(&pad->resources, &pad_resource->link);

	return pad_resource;

error:
	free(pad_resource->groups);
	free(pad_resource->dials);
	free(pad_resource->strips);
	free(pad_resource->rings);
	free(pad_resource);
	return NULL;
}

/* ------------------------------------------------------- tool focus state */

static void
tool_send_motion(struct tablet_tool *tool)
{
	struct compositor_view *view = tool->focus_view;
	struct tablet_tool_resource *tool_resource;
	wl_fixed_t x, y;
	int32_t origin_x, origin_y;

	if (!view) {
		return;
	}

	origin_x = view->base.geometry.x - view->buffer_offset_x;
	origin_y = view->base.geometry.y - view->buffer_offset_y;
	x = tool->x - wl_fixed_from_int(origin_x);
	y = tool->y - wl_fixed_from_int(origin_y);

	wl_list_for_each(tool_resource, &tool->resources, link)
	{
		if (tool_resource->proximity) {
			zwp_tablet_tool_v2_send_motion(tool_resource->resource, x,
			                               y);
		}
	}
}

static void
tool_send_frame(struct tablet_tool *tool, uint32_t time);

static void
tool_leave(struct tablet_tool *tool, uint32_t time)
{
	struct tablet_tool_resource *tool_resource;

	wl_list_for_each(tool_resource, &tool->resources, link)
	{
		if (tool_resource->proximity) {
			zwp_tablet_tool_v2_send_proximity_out(
			    tool_resource->resource);
			zwp_tablet_tool_v2_send_frame(tool_resource->resource,
			                              time);
			tool_resource->proximity = false;
			if (pointer) {
				pointer_clear_tool_cursor(pointer,
				                          tool_resource->resource);
			}
		}
	}

	tool->focus_view = NULL;
	tool->focus_client = NULL;
}

static void
tool_update_focus(struct tablet_tool *tool)
{
	struct compositor_view *view;
	struct tablet_device_resource *device_resource;
	struct tablet_tool_resource *tool_resource;
	struct wl_client *client;
	uint32_t serial;
	bool entered = false;

	if (!tool->in_proximity) {
		return;
	}

	/* Like a held pointer button, a pen in contact owns the surface it
	 * started on: moving past the edge keeps the stroke going until the
	 * tip or the last tool button is released. */
	if ((tool->tip_down || tool->buttons_down) && tool->focus_view) {
		return;
	}

	view = pointer->focus.view;
	if (view == tool->focus_view) {
		return;
	}

	/* A tool moving between windows keeps its proximity, but each client
	 * only sees the surface it owns. */
	tool_leave(tool, 0);
	if (!view) {
		return;
	}

	client = wl_resource_get_client(view->surface->resource);
	device_resource = device_resource_for(tool->device, client);
	if (!device_resource) {
		/* The client has not bound the tablet manager, so it has no
		 * tablet object to name in proximity_in. */
		return;
	}

	serial = wl_display_next_serial(swc.display);
	wl_list_for_each(tool_resource, &tool->resources, link)
	{
		if (tool_resource->client != client) {
			continue;
		}
		zwp_tablet_tool_v2_send_proximity_in(
		    tool_resource->resource, serial, device_resource->resource,
		    view->surface->resource);
		tool_resource->proximity = true;
		tool_resource->cursor_serial = serial;
		entered = true;
	}

	if (entered) {
		tool->focus_view = view;
		tool->focus_client = client;
		tool_send_motion(tool);
	}
}

static void
tool_send_frame(struct tablet_tool *tool, uint32_t time)
{
	struct tablet_tool_resource *tool_resource;

	wl_list_for_each(tool_resource, &tool->resources, link)
	{
		if (tool_resource->proximity) {
			zwp_tablet_tool_v2_send_frame(tool_resource->resource, time);
		}
	}
}

/*
 * A pad has no position of its own, so its focus follows the surface that the
 * pointer focus is on. Express keys then reach the application the user is
 * working in, which is the one a drawing program will have bound them for.
 */
static void
pad_surface_destroyed(struct wl_listener *listener, void *data)
{
	struct tablet_pad *pad =
	    wl_container_of(listener, pad, surface_destroy);

	(void)data;
	pad->focus_surface = NULL;
	pad->focus_client = NULL;
	/* The surface's signal list is going away with it. */
	wl_list_init(&pad->surface_destroy.link);
}

static void
pad_update_focus(void)
{
	struct compositor_view *view = pointer->focus.view;
	struct surface *surface = view ? view->surface : NULL;
	struct tablet_pad *pad;

	wl_list_for_each(pad, &tablet_pads, link)
	{
		struct tablet_pad_resource *pad_resource;
		struct tablet_device_resource *device_resource;
		struct wl_client *client;
		uint32_t serial, i;

		if (pad->focus_surface == surface) {
			continue;
		}

		serial = wl_display_next_serial(swc.display);
		if (pad->focus_surface) {
			wl_list_for_each(pad_resource, &pad->resources, link)
			{
				if (pad_resource->client == pad->focus_client) {
					zwp_tablet_pad_v2_send_leave(
					    pad_resource->resource, serial,
					    pad->focus_surface->resource);
				}
			}
			wl_list_remove(&pad->surface_destroy.link);
			wl_list_init(&pad->surface_destroy.link);
		}

		pad->focus_surface = surface;
		pad->focus_client =
		    surface ? wl_resource_get_client(surface->resource) : NULL;
		if (!surface) {
			continue;
		}

		client = pad->focus_client;
		device_resource = any_device_resource(client);
		if (device_resource) {
			wl_list_for_each(pad_resource, &pad->resources, link)
			{
				if (pad_resource->client == client) {
					zwp_tablet_pad_v2_send_enter(
					    pad_resource->resource, serial,
					    device_resource->resource,
					    surface->resource);
					/* The protocol asks for the current mode of every
					 * group right after enter. */
					for (i = 0; i < pad->ngroups; ++i) {
						struct wl_resource *group_resource =
						    pad_resource->groups
						        ? pad_resource->groups[i]
						        : NULL;

						if (group_resource) {
							zwp_tablet_pad_group_v2_send_mode_switch(
							    group_resource, 0, serial,
							    pad->groups[i].mode);
						}
					}
				}
			}
		}

		wl_signal_add(&surface->signal.destroy, &pad->surface_destroy);
	}
}

/* A focus change outside a tool event needs its own frame. */
static void
tool_refocus(struct tablet_tool *tool, uint32_t time)
{
	tool_update_focus(tool);
	tool_send_frame(tool, time);
}

static void
handle_pointer_focus(struct wl_listener *listener, void *data)
{
	struct tablet_tool *tool;

	(void)listener;
	(void)data;

	wl_list_for_each(tool, &tablet_tools, link)
	{
		if (tool->in_proximity) {
			tool_update_focus(tool);
			tool_send_frame(tool, 0);
		}
	}

	pad_update_focus();
}

/* -------------------------------------------------------------- metadata */

static void
announce_device(struct tablet_device *device)
{
	struct tablet_client *client;
	struct tablet_device_resource *device_resource;

	wl_list_for_each(client, &tablet_clients, link)
	{
		device_resource =
		    create_device_resource(device, client->client,
		                           wl_resource_get_version(client->resource));
		if (!device_resource) {
			continue;
		}
		zwp_tablet_seat_v2_send_tablet_added(client->resource,
		                                     device_resource->resource);
		send_device_metadata(device_resource);
	}
}

static void
announce_tool(struct tablet_tool *tool)
{
	struct tablet_client *client;
	struct tablet_tool_resource *tool_resource;

	wl_list_for_each(client, &tablet_clients, link)
	{
		tool_resource =
		    create_tool_resource(tool, client->client,
		                         wl_resource_get_version(client->resource));
		if (!tool_resource) {
			continue;
		}
		zwp_tablet_seat_v2_send_tool_added(client->resource,
		                                   tool_resource->resource);
		send_tool_metadata(tool_resource);
	}
}

static void
announce_pad(struct tablet_pad *pad)
{
	struct tablet_client *client;
	struct tablet_pad_resource *pad_resource;

	wl_list_for_each(client, &tablet_clients, link)
	{
		pad_resource =
		    create_pad_resource(pad, client->client,
		                        wl_resource_get_version(client->resource));
		if (!pad_resource) {
			continue;
		}
		zwp_tablet_seat_v2_send_pad_added(client->resource,
		                                  pad_resource->resource);
		send_pad_metadata(pad_resource);
	}
}

static void
destroy_pad(struct tablet_pad *pad)
{
	struct tablet_pad_resource *pad_resource, *tmp;
	uint32_t i;

	if (pad->focus_surface) {
		wl_list_remove(&pad->surface_destroy.link);
	}

	wl_list_for_each_safe(pad_resource, tmp, &pad->resources, link)
	{
		zwp_tablet_pad_v2_send_removed(pad_resource->resource);
		wl_resource_destroy(pad_resource->resource);
	}

	for (i = 0; i < pad->ngroups; ++i) {
		if (pad->groups[i].mode_group) {
			libinput_tablet_pad_mode_group_unref(
			    pad->groups[i].mode_group);
		}
	}
	free(pad->groups);
	wl_list_remove(&pad->link);
	free(pad->path);
	free(pad);
}

static void
destroy_tool(struct tablet_tool *tool)
{
	struct tablet_tool_resource *tool_resource, *tmp;

	tool_leave(tool, 0);
	wl_list_for_each_safe(tool_resource, tmp, &tool->resources, link)
	{
		zwp_tablet_tool_v2_send_removed(tool_resource->resource);
		wl_resource_destroy(tool_resource->resource);
	}

	wl_list_remove(&tool->link);
	free(tool);
}

static void
destroy_device(struct tablet_device *device)
{
	struct tablet_device_resource *device_resource, *tmp;
	struct tablet_tool *tool, *tool_tmp;

	wl_list_for_each_safe(tool, tool_tmp, &tablet_tools, link)
	{
		if (tool->device == device) {
			destroy_tool(tool);
		}
	}

	wl_list_for_each_safe(device_resource, tmp, &device->resources, link)
	{
		zwp_tablet_v2_send_removed(device_resource->resource);
		wl_resource_destroy(device_resource->resource);
	}

	wl_list_remove(&device->link);
	free(device->name);
	free(device->path);
	free(device);
}

static struct tablet_device *
create_device(struct libinput_device *libinput_device)
{
	struct tablet_device *device;
	const char *name = libinput_device_get_name(libinput_device);

	device = calloc(1, sizeof(*device));
	if (!device) {
		return NULL;
	}
	device->device = libinput_device;
	device->name = strdup(name ? name : "graphics tablet");
	device->path = device_path(libinput_device);
	device->vid = libinput_device_get_id_vendor(libinput_device);
	device->pid = libinput_device_get_id_product(libinput_device);
#ifdef HAVE_LIBINPUT_DEVICE_GET_ID_BUSTYPE
	device->bustype = libinput_device_get_id_bustype(libinput_device);
#else
	device->bustype = 0;
#endif
	wl_list_init(&device->resources);
	wl_list_insert(&tablet_devices, &device->link);

	announce_device(device);

	return device;
}

static void
create_pad_groups(struct tablet_pad *pad,
                  struct libinput_device *libinput_device)
{
	struct libinput_tablet_pad_mode_group *mode_group;
	uint32_t i, num_groups;

	num_groups =
	    libinput_device_tablet_pad_get_num_mode_groups(libinput_device);
	pad->groups = calloc(num_groups ? num_groups : 1,
	                     sizeof(*pad->groups));
	if (!pad->groups) {
		return;
	}

	if (!num_groups) {
		/* libinput always provides one group, but a pad without mode
		 * groups still has to be described to clients. */
		pad->ngroups = 1;
		pad->groups[0].num_modes = 1;
		return;
	}

	pad->ngroups = num_groups;
	for (i = 0; i < num_groups; ++i) {
		mode_group =
		    libinput_device_tablet_pad_get_mode_group(libinput_device, i);
		if (!mode_group) {
			continue;
		}
		pad->groups[i].mode_group =
		    libinput_tablet_pad_mode_group_ref(mode_group);
		pad->groups[i].num_modes =
		    libinput_tablet_pad_mode_group_get_num_modes(mode_group);
		if (!pad->groups[i].num_modes) {
			pad->groups[i].num_modes = 1;
		}
		pad->groups[i].mode =
		    libinput_tablet_pad_mode_group_get_mode(mode_group);
	}
}

static struct tablet_pad *
create_pad(struct libinput_device *libinput_device)
{
	struct tablet_pad *pad;

	pad = calloc(1, sizeof(*pad));
	if (!pad) {
		return NULL;
	}
	pad->device = libinput_device;
	pad->path = device_path(libinput_device);
	pad->nbuttons =
	    libinput_device_tablet_pad_get_num_buttons(libinput_device);
	pad->nrings = libinput_device_tablet_pad_get_num_rings(libinput_device);
	pad->nstrips = libinput_device_tablet_pad_get_num_strips(libinput_device);
#ifdef HAVE_LIBINPUT_TABLET_PAD_DIAL
	pad->ndials = libinput_device_tablet_pad_get_num_dials(libinput_device);
#else
	pad->ndials = 0;
#endif
	create_pad_groups(pad, libinput_device);
	pad->surface_destroy.notify = pad_surface_destroyed;
	wl_list_init(&pad->surface_destroy.link);
	wl_list_init(&pad->resources);
	wl_list_insert(&tablet_pads, &pad->link);

	announce_pad(pad);
	if (pointer) {
		pad_update_focus();
	}

	return pad;
}

/* ------------------------------------------------------------ event input */

static void
tool_set_position(struct tablet_tool *tool,
                  struct libinput_event_tablet_tool *event, uint32_t time)
{
	struct screen *screen = seat_screen_for_device(tool->device->device);
	struct swc_rectangle rectangle;

	/* A pen display reports the coordinates of the monitor under it; when
	 * libinput knows that output, calibrate the tablet against it. */
	if (!screen) {
		return;
	}
	rectangle = screen->base.geometry;
	if (!rectangle.width || !rectangle.height) {
		return;
	}
	tool->x = wl_fixed_from_double(
	              libinput_event_tablet_tool_get_x_transformed(
	                  event, rectangle.width)) +
	          wl_fixed_from_int(rectangle.x);
	tool->y = wl_fixed_from_double(
	              libinput_event_tablet_tool_get_y_transformed(
	                  event, rectangle.height)) +
	          wl_fixed_from_int(rectangle.y);

	pointer_handle_absolute_motion(pointer, time, tool->x, tool->y);
}

static uint32_t
tool_type(enum libinput_tablet_tool_type type)
{
	switch (type) {
	case LIBINPUT_TABLET_TOOL_TYPE_ERASER:
		return ZWP_TABLET_TOOL_V2_TYPE_ERASER;
	case LIBINPUT_TABLET_TOOL_TYPE_BRUSH:
		return ZWP_TABLET_TOOL_V2_TYPE_BRUSH;
	case LIBINPUT_TABLET_TOOL_TYPE_PENCIL:
		return ZWP_TABLET_TOOL_V2_TYPE_PENCIL;
	case LIBINPUT_TABLET_TOOL_TYPE_AIRBRUSH:
		return ZWP_TABLET_TOOL_V2_TYPE_AIRBRUSH;
	case LIBINPUT_TABLET_TOOL_TYPE_MOUSE:
		return ZWP_TABLET_TOOL_V2_TYPE_MOUSE;
	case LIBINPUT_TABLET_TOOL_TYPE_LENS:
		return ZWP_TABLET_TOOL_V2_TYPE_LENS;
	case LIBINPUT_TABLET_TOOL_TYPE_TOTEM:
		/* The protocol has no totem type; it behaves like a pen. */
	case LIBINPUT_TABLET_TOOL_TYPE_PEN:
	default:
		return ZWP_TABLET_TOOL_V2_TYPE_PEN;
	}
}

static uint32_t
tool_capabilities(struct libinput_tablet_tool *libinput_tool)
{
	uint32_t capabilities = 0;

	if (libinput_tablet_tool_has_tilt(libinput_tool)) {
		capabilities |= ZWP_TABLET_TOOL_V2_CAPABILITY_TILT;
	}
	if (libinput_tablet_tool_has_pressure(libinput_tool)) {
		capabilities |= ZWP_TABLET_TOOL_V2_CAPABILITY_PRESSURE;
	}
	if (libinput_tablet_tool_has_distance(libinput_tool)) {
		capabilities |= ZWP_TABLET_TOOL_V2_CAPABILITY_DISTANCE;
	}
	if (libinput_tablet_tool_has_rotation(libinput_tool)) {
		capabilities |= ZWP_TABLET_TOOL_V2_CAPABILITY_ROTATION;
	}
	if (libinput_tablet_tool_has_slider(libinput_tool)) {
		capabilities |= ZWP_TABLET_TOOL_V2_CAPABILITY_SLIDER;
	}
	if (libinput_tablet_tool_has_wheel(libinput_tool)) {
		capabilities |= ZWP_TABLET_TOOL_V2_CAPABILITY_WHEEL;
	}

	return capabilities;
}

static uint32_t
normalized(double value)
{
	if (!(value > 0.0)) {
		return 0;
	}
	if (value >= 1.0) {
		return 65535;
	}

	return (uint32_t)(value * 65535.0 + 0.5);
}

/*
 * libinput reports every tablet tool axis change as one AXIS event, with a
 * per-axis "changed" flag. Translate only the axes that moved; the protocol
 * has no equivalent of the flags.
 */
static void
tool_send_axes(struct tablet_tool *tool,
               struct libinput_event_tablet_tool *event)
{
	struct tablet_tool_resource *tool_resource;
	bool pressure, distance, tilt, rotation, slider, wheel;
	double pressure_value, distance_value, slider_value, wheel_value;
	double tilt_x, tilt_y;
	int32_t clicks;

	pressure =
	    libinput_event_tablet_tool_pressure_has_changed(event) != 0;
	distance =
	    libinput_event_tablet_tool_distance_has_changed(event) != 0;
	tilt = libinput_event_tablet_tool_tilt_x_has_changed(event) != 0 ||
	       libinput_event_tablet_tool_tilt_y_has_changed(event) != 0;
	rotation =
	    libinput_event_tablet_tool_rotation_has_changed(event) != 0;
	slider = libinput_event_tablet_tool_slider_has_changed(event) != 0;
	wheel = libinput_event_tablet_tool_wheel_has_changed(event) != 0;

	pressure_value = libinput_event_tablet_tool_get_pressure(event);
	distance_value = libinput_event_tablet_tool_get_distance(event);
	tilt_x = libinput_event_tablet_tool_get_tilt_x(event);
	tilt_y = libinput_event_tablet_tool_get_tilt_y(event);
	slider_value = libinput_event_tablet_tool_get_slider_position(event);
	wheel_value = libinput_event_tablet_tool_get_wheel_delta(event);
	clicks = libinput_event_tablet_tool_get_wheel_delta_discrete(event);

	wl_list_for_each(tool_resource, &tool->resources, link)
	{
		if (!tool_resource->proximity) {
			continue;
		}
		if (pressure) {
			zwp_tablet_tool_v2_send_pressure(tool_resource->resource,
			                                 normalized(pressure_value));
		}
		if (distance) {
			zwp_tablet_tool_v2_send_distance(tool_resource->resource,
			                                 normalized(distance_value));
		}
		if (tilt) {
			zwp_tablet_tool_v2_send_tilt(
			    tool_resource->resource, wl_fixed_from_double(tilt_x),
			    wl_fixed_from_double(tilt_y));
		}
		if (rotation) {
			zwp_tablet_tool_v2_send_rotation(
			    tool_resource->resource,
			    wl_fixed_from_double(
			        libinput_event_tablet_tool_get_rotation(event)));
		}
		if (slider) {
			zwp_tablet_tool_v2_send_slider(
			    tool_resource->resource,
			    (int32_t)((slider_value + 1.0) * 32767.5 + 0.5));
		}
		if (wheel) {
			zwp_tablet_tool_v2_send_wheel(
			    tool_resource->resource,
			    wl_fixed_from_double(wheel_value), clicks);
		}
	}
}

static struct tablet_tool *
ensure_tool(struct libinput_event_tablet_tool *tool_event)
{
	struct libinput_device *libinput_device =
	    libinput_event_get_device(
	        libinput_event_tablet_tool_get_base_event(tool_event));
	struct libinput_tablet_tool *libinput_tool =
	    libinput_event_tablet_tool_get_tool(tool_event);
	struct tablet_device *device;
	struct tablet_tool *tool;

	tool = find_tool(libinput_tool);
	if (tool) {
		return tool;
	}

	device = find_device(libinput_device);
	if (!device) {
		device = create_device(libinput_device);
		if (!device) {
			return NULL;
		}
	}

	tool = calloc(1, sizeof(*tool));
	if (!tool) {
		return NULL;
	}
	tool->device = device;
	tool->tool = libinput_tool;
	tool->type = tool_type(libinput_tablet_tool_get_type(libinput_tool));
	tool->serial = libinput_tablet_tool_get_serial(libinput_tool);
	tool->hardware_id = libinput_tablet_tool_get_tool_id(libinput_tool);
	tool->capabilities = tool_capabilities(libinput_tool);
	wl_list_init(&tool->resources);
	wl_list_insert(&tablet_tools, &tool->link);

	announce_tool(tool);

	return tool;
}

void
tablet_handle_device_added(struct libinput_device *libinput_device)
{
	/* Announce the tablet as soon as its device exists. Tools only become
	 * known when they enter proximity, but applications expect to see the
	 * tablet itself when they start, before the pen is used. */
	if (libinput_device_has_capability(libinput_device,
	                                   LIBINPUT_DEVICE_CAP_TABLET_TOOL) &&
	    !find_device(libinput_device)) {
		create_device(libinput_device);
	}

	if (libinput_device_has_capability(libinput_device,
	                                   LIBINPUT_DEVICE_CAP_TABLET_PAD) &&
	    !find_pad(libinput_device)) {
		create_pad(libinput_device);
	}
}

void
tablet_handle_device_removed(struct libinput_device *libinput_device)
{
	struct tablet_pad *pad, *pad_tmp;
	struct tablet_device *device, *device_tmp;

	wl_list_for_each_safe(pad, pad_tmp, &tablet_pads, link)
	{
		if (pad->device == libinput_device) {
			destroy_pad(pad);
		}
	}

	wl_list_for_each_safe(device, device_tmp, &tablet_devices, link)
	{
		if (device->device == libinput_device) {
			destroy_device(device);
		}
	}
}

void
tablet_handle_tool_event(struct libinput_event *event)
{
	struct libinput_event_tablet_tool *tool_event =
	    libinput_event_get_tablet_tool_event(event);
	struct tablet_tool *tool;
	struct tablet_tool_resource *tool_resource;
	struct compositor_view *previous;
	uint32_t time, serial, state;
	bool moved;

	tool = ensure_tool(tool_event);
	if (!tool) {
		return;
	}
	time = libinput_event_tablet_tool_get_time(tool_event);

	switch (libinput_event_get_type(event)) {
	case LIBINPUT_EVENT_TABLET_TOOL_PROXIMITY:
		if (libinput_event_tablet_tool_get_proximity_state(tool_event) ==
		    LIBINPUT_TABLET_TOOL_PROXIMITY_STATE_IN) {
			tool->in_proximity = true;
			tool_set_position(tool, tool_event, time);
			tool_update_focus(tool);
			tool_send_axes(tool, tool_event);
			tool_send_frame(tool, time);
		} else {
			tool_leave(tool, time);
			tool->in_proximity = false;
			tool->tip_down = false;
			tool->buttons_down = 0;
		}
		break;
	case LIBINPUT_EVENT_TABLET_TOOL_AXIS:
		moved = libinput_event_tablet_tool_x_has_changed(tool_event) ||
		        libinput_event_tablet_tool_y_has_changed(tool_event);
		if (moved) {
			tool_set_position(tool, tool_event, time);
		}
		previous = tool->focus_view;
		tool_update_focus(tool);
		/* A change of focus already sent the motion that must follow
		 * proximity_in. */
		if (moved && tool->focus_view == previous) {
			tool_send_motion(tool);
		}
		tool_send_axes(tool, tool_event);
		tool_send_frame(tool, time);
		break;
	case LIBINPUT_EVENT_TABLET_TOOL_TIP:
		moved = libinput_event_tablet_tool_x_has_changed(tool_event) ||
		        libinput_event_tablet_tool_y_has_changed(tool_event);
		if (moved) {
			tool_set_position(tool, tool_event, time);
		}
		previous = tool->focus_view;
		tool_update_focus(tool);
		if (moved && tool->focus_view == previous) {
			tool_send_motion(tool);
		}
		tool_send_axes(tool, tool_event);
		if (libinput_event_tablet_tool_get_tip_state(tool_event) ==
		    LIBINPUT_TABLET_TOOL_TIP_DOWN) {
			tool->tip_down = true;
			serial = wl_display_next_serial(swc.display);
			wl_list_for_each(tool_resource, &tool->resources, link)
			{
				if (!tool_resource->proximity) {
					continue;
				}
				zwp_tablet_tool_v2_send_down(tool_resource->resource,
				                             serial);
				tool_resource->cursor_serial = serial;
				input_record_serial(tool_resource->client, serial);
			}
			raise_window_from_click(pointer->focus.view);
		} else {
			tool->tip_down = false;
			wl_list_for_each(tool_resource, &tool->resources, link)
			{
				if (tool_resource->proximity) {
					zwp_tablet_tool_v2_send_up(
					    tool_resource->resource);
				}
			}
		}
		tool_send_frame(tool, time);
		if (!tool->tip_down && !tool->buttons_down) {
			tool_refocus(tool, time);
		}
		break;
	case LIBINPUT_EVENT_TABLET_TOOL_BUTTON:
		serial = wl_display_next_serial(swc.display);
		state = libinput_event_tablet_tool_get_button_state(tool_event) ==
		                LIBINPUT_BUTTON_STATE_PRESSED
		            ? ZWP_TABLET_TOOL_V2_BUTTON_STATE_PRESSED
		            : ZWP_TABLET_TOOL_V2_BUTTON_STATE_RELEASED;
		if (state == ZWP_TABLET_TOOL_V2_BUTTON_STATE_PRESSED) {
			tool->buttons_down++;
		} else if (tool->buttons_down) {
			tool->buttons_down--;
		}
		wl_list_for_each(tool_resource, &tool->resources, link)
		{
			if (!tool_resource->proximity) {
				continue;
			}
			zwp_tablet_tool_v2_send_button(
			    tool_resource->resource, serial,
			    libinput_event_tablet_tool_get_button(tool_event),
			    state);
			input_record_serial(tool_resource->client, serial);
		}
		tool_send_frame(tool, time);
		if (state == ZWP_TABLET_TOOL_V2_BUTTON_STATE_RELEASED &&
		    !tool->buttons_down && !tool->tip_down) {
			tool_refocus(tool, time);
		}
		break;
	default:
		break;
	}
}

/* Ring, strip and dial delivery. The libinput handlers below only read the
 * values out of an event and hand them here, so the protocol side can be
 * exercised without a device. */
static void
pad_send_ring(struct tablet_pad *pad, struct wl_client *client, uint32_t time,
              uint32_t index, double value, bool finger)
{
	struct tablet_pad_resource *pad_resource;

	if (index >= pad->nrings) {
		return;
	}
	wl_list_for_each(pad_resource, &pad->resources, link)
	{
		struct wl_resource *ring = pad_resource->rings
		                               ? pad_resource->rings[index]
		                               : NULL;

		if (pad_resource->client != client || !ring) {
			continue;
		}
		if (finger) {
			zwp_tablet_pad_ring_v2_send_source(
			    ring, ZWP_TABLET_PAD_RING_V2_SOURCE_FINGER);
		}
		if (value < 0) {
			zwp_tablet_pad_ring_v2_send_stop(ring);
		} else {
			zwp_tablet_pad_ring_v2_send_angle(
			    ring, wl_fixed_from_double(value));
		}
		zwp_tablet_pad_ring_v2_send_frame(ring, time);
	}
}

static void
pad_send_strip(struct tablet_pad *pad, struct wl_client *client,
               uint32_t time, uint32_t index, double value, bool finger)
{
	struct tablet_pad_resource *pad_resource;

	if (index >= pad->nstrips) {
		return;
	}
	wl_list_for_each(pad_resource, &pad->resources, link)
	{
		struct wl_resource *strip = pad_resource->strips
		                                ? pad_resource->strips[index]
		                                : NULL;

		if (pad_resource->client != client || !strip) {
			continue;
		}
		if (finger) {
			zwp_tablet_pad_strip_v2_send_source(
			    strip, ZWP_TABLET_PAD_STRIP_V2_SOURCE_FINGER);
		}
		if (value < 0) {
			zwp_tablet_pad_strip_v2_send_stop(strip);
		} else {
			uint32_t position = (uint32_t)(value * 65535.0 + 0.5);

			zwp_tablet_pad_strip_v2_send_position(strip, position);
		}
		zwp_tablet_pad_strip_v2_send_frame(strip, time);
	}
}

static void
pad_send_dial(struct tablet_pad *pad, struct wl_client *client,
              uint32_t time, uint32_t index, double value_v120)
{
	struct tablet_pad_resource *pad_resource;

	if (index >= pad->ndials) {
		return;
	}
	wl_list_for_each(pad_resource, &pad->resources, link)
	{
		struct wl_resource *dial = pad_resource->dials
		                               ? pad_resource->dials[index]
		                               : NULL;
		int32_t delta;

		if (pad_resource->client != client || !dial) {
			continue;
		}
		delta = (int32_t)(value_v120 < 0 ? value_v120 - 0.5
		                                 : value_v120 + 0.5);
		zwp_tablet_pad_dial_v2_send_delta(dial, delta);
		zwp_tablet_pad_dial_v2_send_frame(dial, time);
	}
}

/* A mode belongs to the device, not to the focused surface: every client
 * holding the group learns about it, so its mappings follow the switch. */
static void
pad_broadcast_mode(struct tablet_pad *pad, uint32_t index, uint32_t mode,
                   uint32_t time)
{
	struct tablet_pad_resource *pad_resource;
	struct wl_resource *group_resource;
	uint32_t serial;

	if (index >= pad->ngroups || mode == pad->groups[index].mode) {
		return;
	}
	pad->groups[index].mode = mode;
	serial = wl_display_next_serial(swc.display);

	wl_list_for_each(pad_resource, &pad->resources, link)
	{
		group_resource = pad_resource->groups
		                     ? pad_resource->groups[index]
		                     : NULL;
		if (group_resource) {
			zwp_tablet_pad_group_v2_send_mode_switch(
			    group_resource, time, serial, mode);
		}
	}
}

/* libinput switches modes on the pad's toggle buttons itself and reports the
 * new mode with the event that caused it. */
static void
pad_notify_mode(struct tablet_pad *pad,
                struct libinput_event_tablet_pad *pad_event, uint32_t time)
{
	struct libinput_tablet_pad_mode_group *mode_group;

	mode_group = libinput_event_tablet_pad_get_mode_group(pad_event);
	if (!mode_group) {
		return;
	}
	pad_broadcast_mode(
	    pad, libinput_tablet_pad_mode_group_get_index(mode_group),
	    libinput_event_tablet_pad_get_mode(pad_event), time);
}

void
tablet_handle_pad_event(struct libinput_event *event)
{
	struct libinput_event_tablet_pad *pad_event =
	    libinput_event_get_tablet_pad_event(event);
	struct tablet_pad *pad = find_pad(libinput_event_get_device(event));
	struct tablet_pad_resource *pad_resource;
	struct wl_client *client;
	enum libinput_event_type type = libinput_event_get_type(event);
	uint32_t time, state;

	if (!pad || !pointer || !pointer->focus.client) {
		return;
	}

	client = pointer->focus.client;
	time = libinput_event_tablet_pad_get_time(pad_event);

	switch (type) {
	case LIBINPUT_EVENT_TABLET_PAD_BUTTON:
	case LIBINPUT_EVENT_TABLET_PAD_RING:
	case LIBINPUT_EVENT_TABLET_PAD_STRIP:
#ifdef HAVE_LIBINPUT_TABLET_PAD_DIAL
	case LIBINPUT_EVENT_TABLET_PAD_DIAL:
#endif
		/* Pad keys are not part of a mode group; everything else is. */
		pad_notify_mode(pad, pad_event, time);
		break;
	default:
		break;
	}

	switch (type) {
	case LIBINPUT_EVENT_TABLET_PAD_BUTTON:
		state = libinput_event_tablet_pad_get_button_state(pad_event) ==
		                LIBINPUT_BUTTON_STATE_PRESSED
		            ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED
		            : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED;
		wl_list_for_each(pad_resource, &pad->resources, link)
		{
			if (pad_resource->client == client) {
				zwp_tablet_pad_v2_send_button(
				    pad_resource->resource, time,
				    libinput_event_tablet_pad_get_button_number(
				        pad_event),
				    state);
			}
		}
		break;
	case LIBINPUT_EVENT_TABLET_PAD_RING:
		pad_send_ring(pad, client, time,
		              libinput_event_tablet_pad_get_ring_number(pad_event),
		              libinput_event_tablet_pad_get_ring_position(pad_event),
		              libinput_event_tablet_pad_get_ring_source(pad_event) ==
		                  LIBINPUT_TABLET_PAD_RING_SOURCE_FINGER);
		break;
	case LIBINPUT_EVENT_TABLET_PAD_STRIP:
		pad_send_strip(pad, client, time,
		               libinput_event_tablet_pad_get_strip_number(pad_event),
		               libinput_event_tablet_pad_get_strip_position(pad_event),
		               libinput_event_tablet_pad_get_strip_source(pad_event) ==
		                   LIBINPUT_TABLET_PAD_STRIP_SOURCE_FINGER);
		break;
#ifdef HAVE_LIBINPUT_TABLET_PAD_DIAL
	case LIBINPUT_EVENT_TABLET_PAD_DIAL:
		pad_send_dial(pad, client, time,
		              libinput_event_tablet_pad_get_dial_number(pad_event),
		              libinput_event_tablet_pad_get_dial_delta_v120(pad_event));
		break;
#endif
	default:
		break;
	}
}

/* ---------------------------------------------------------- initialisation */

static void
get_tablet_seat(struct wl_client *client, struct wl_resource *manager,
                uint32_t id, struct wl_resource *seat)
{
	struct tablet_client *tablet_client;
	struct tablet_device *device;
	struct tablet_tool *tool;
	struct tablet_pad *pad;
	struct wl_resource *resource;
	uint32_t version = wl_resource_get_version(manager);

	(void)seat;

	resource = wl_resource_create(client, &zwp_tablet_seat_v2_interface,
	                              version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	tablet_client = calloc(1, sizeof(*tablet_client));
	if (!tablet_client) {
		wl_resource_destroy(resource);
		wl_client_post_no_memory(client);
		return;
	}
	tablet_client->resource = resource;
	tablet_client->client = client;
	wl_resource_set_implementation(resource, &tablet_seat_impl, tablet_client,
	                               destroy_client);

	wl_list_for_each(device, &tablet_devices, link)
	{
		struct tablet_device_resource *device_resource =
		    create_device_resource(device, client, version);

		if (!device_resource) {
			continue;
		}
		zwp_tablet_seat_v2_send_tablet_added(resource,
		                                     device_resource->resource);
		send_device_metadata(device_resource);
	}
	wl_list_for_each(tool, &tablet_tools, link)
	{
		struct tablet_tool_resource *tool_resource =
		    create_tool_resource(tool, client, version);

		if (!tool_resource) {
			continue;
		}
		zwp_tablet_seat_v2_send_tool_added(resource,
		                                   tool_resource->resource);
		send_tool_metadata(tool_resource);
	}
	wl_list_for_each(pad, &tablet_pads, link)
	{
		struct tablet_pad_resource *pad_resource =
		    create_pad_resource(pad, client, version);

		if (!pad_resource) {
			continue;
		}
		zwp_tablet_seat_v2_send_pad_added(resource,
		                                  pad_resource->resource);
		send_pad_metadata(pad_resource);
	}

	wl_list_insert(&tablet_clients, &tablet_client->link);
}

static const struct zwp_tablet_manager_v2_interface manager_impl = {
    .get_tablet_seat = get_tablet_seat,
    .destroy = destroy_resource,
};

static void
bind_manager(struct wl_client *client, void *data, uint32_t version,
             uint32_t id)
{
	struct wl_resource *resource;

	(void)data;

	resource = wl_resource_create(client, &zwp_tablet_manager_v2_interface,
	                              version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, NULL, NULL);
}

bool
tablet_initialize(struct wl_display *display, struct pointer *seat_pointer)
{
	pointer = seat_pointer;
	wl_list_init(&tablet_clients);
	wl_list_init(&tablet_devices);
	wl_list_init(&tablet_tools);
	wl_list_init(&tablet_pads);

	tablet_manager =
	    wl_global_create(display, &zwp_tablet_manager_v2_interface, 2, NULL,
	                     bind_manager);
	if (!tablet_manager) {
		return false;
	}

	pointer_focus_listener.notify = handle_pointer_focus;
	wl_signal_add(&pointer->focus.event_signal, &pointer_focus_listener);
	pointer_focus_listening = true;

	return true;
}

void
tablet_finalize(void)
{
	struct tablet_client *tablet_client, *client_tmp;
	struct tablet_pad *pad, *pad_tmp;
	struct tablet_device *device, *device_tmp;

	if (pointer_focus_listening) {
		wl_list_remove(&pointer_focus_listener.link);
		pointer_focus_listening = false;
	}
	if (tablet_manager) {
		wl_global_destroy(tablet_manager);
		tablet_manager = NULL;
	}

	wl_list_for_each_safe(tablet_client, client_tmp, &tablet_clients, link)
	{
		wl_resource_destroy(tablet_client->resource);
	}
	wl_list_for_each_safe(pad, pad_tmp, &tablet_pads, link)
	    destroy_pad(pad);
	wl_list_for_each_safe(device, device_tmp, &tablet_devices, link)
	    destroy_device(device);

	/* Every tool belongs to a device, so destroying the devices removed
	 * them as well. */
	wl_list_init(&tablet_tools);
}
