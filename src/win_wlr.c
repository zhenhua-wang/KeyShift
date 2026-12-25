/* SPDX-License-Identifier: MIT
 * wlroots-based compositors (Sway, Hyprland, river, labwc, niri, ...): the
 * activated toplevel's app_id via wlr-foreign-toplevel-management. */
#include "keyshift.h"

#ifdef HAVE_WAYLAND
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

struct toplevel {
	struct zwlr_foreign_toplevel_handle_v1 *handle;
	char *app_id;
	bool activated;
	struct toplevel *next;
};

static struct wl_display *display;
static struct wl_registry *registry;
static struct zwlr_foreign_toplevel_manager_v1 *manager;
static struct toplevel *toplevels, *active; /* active: the one with the focus, if any */
static struct source src;

static void free_toplevel(struct toplevel *t)
{
	struct toplevel **pp = &toplevels;
	while (*pp != t)
		pp = &(*pp)->next;
	*pp = t->next;
	if (active == t)
		active = NULL;
	zwlr_foreign_toplevel_handle_v1_destroy(t->handle);
	free(t->app_id);
	free(t);
}

static void on_app_id(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app_id)
{
	struct toplevel *t = data;
	free(t->app_id);
	t->app_id = xstrdup(app_id);
}

static void on_state(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *state)
{
	struct toplevel *t = data;
	uint32_t *s;
	t->activated = false;
	wl_array_for_each(s, state) t->activated |= *s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED;
}

static void on_done(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	struct toplevel *t = data;
	if (t->activated)
		active = t;
	else if (active == t)
		active = NULL;
}

static void on_closed(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	free_toplevel(data);
}

static void ignore_str(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {}
static void ignore_output(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void ignore_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h,
			  struct zwlr_foreign_toplevel_handle_v1 *p) {}

static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
	.title = ignore_str,
	.app_id = on_app_id,
	.output_enter = ignore_output,
	.output_leave = ignore_output,
	.state = on_state,
	.done = on_done,
	.closed = on_closed,
	.parent = ignore_parent,
};

static void on_toplevel(void *data, struct zwlr_foreign_toplevel_manager_v1 *m,
			struct zwlr_foreign_toplevel_handle_v1 *handle)
{
	struct toplevel *t = xcalloc(1, sizeof *t);
	t->handle = handle;
	t->next = toplevels;
	toplevels = t;
	zwlr_foreign_toplevel_handle_v1_add_listener(handle, &toplevel_listener, t);
}

static void on_finished(void *data, struct zwlr_foreign_toplevel_manager_v1 *m)
{
	zwlr_foreign_toplevel_manager_v1_destroy(m);
	manager = NULL;
}

static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {
	.toplevel = on_toplevel,
	.finished = on_finished,
};

static void on_global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	if (strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name))
		return;
	manager = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface, version < 3 ? version : 3);
	zwlr_foreign_toplevel_manager_v1_add_listener(manager, &manager_listener, NULL);
}

static void on_global_remove(void *data, struct wl_registry *r, uint32_t name) {}

static const struct wl_registry_listener registry_listener = { on_global, on_global_remove };

/* after a batch of events, so that focus moving between windows isn't seen
 * half-way; no window focused reads as "", as on X11 */
static void report(void)
{
	set_app(active && active->app_id ? active->app_id : "");
}

static void on_event(struct source *s, uint32_t events)
{
	if (wl_display_dispatch(display) < 0) {
		info("lost the Wayland connection");
		wlr_stop();
		backend_lost(&ks.win);
		return;
	}
	wl_display_flush(display);
	report();
}

static void disconnect(void)
{
	while (toplevels)
		free_toplevel(toplevels);
	if (manager)
		zwlr_foreign_toplevel_manager_v1_destroy(manager);
	manager = NULL;
	wl_registry_destroy(registry);
	wl_display_disconnect(display); /* frees no objects that are still alive */
	display = NULL;
}

int wlr_start(void)
{
	if (!(display = wl_display_connect(NULL)))
		return 0;
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!manager) {
		info("this compositor lacks wlr-foreign-toplevel-management: @app rules disabled");
		disconnect();
		return -1;
	}
	wl_display_roundtrip(display); /* the toplevels and their state */
	src = (struct source){ wl_display_get_fd(display), on_event };
	source_add(&src);
	info("following the active window via wlr-foreign-toplevel");
	report();
	return 1;
}

void wlr_stop(void)
{
	if (!display)
		return;
	source_del(&src);
	disconnect();
}

#else
int wlr_start(void) { return -1; }
void wlr_stop(void) {}
#endif
