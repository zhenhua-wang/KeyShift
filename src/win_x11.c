/* SPDX-License-Identifier: MIT
 * X11: the active window's WM_CLASS, following _NET_ACTIVE_WINDOW on the root.
 * On GNOME/KDE Wayland this goes through Xwayland and sees X11 apps only;
 * a focused native Wayland window reads as "" (like xremap's X11 build). */
#include "keyshift.h"

#ifdef HAVE_X11
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xcb/xcb.h>

static xcb_connection_t *conn;
static xcb_window_t root;
static xcb_atom_t active_atom;
static struct source src;

static xcb_get_property_reply_t *get(xcb_window_t w, xcb_atom_t prop, xcb_atom_t type, uint32_t len)
{
	return xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, prop, type, 0, len), NULL);
}

static void update(void)
{
	char app[256] = "";
	xcb_window_t win = 0;
	xcb_get_property_reply_t *r = get(root, active_atom, XCB_ATOM_WINDOW, 1);
	if (r && xcb_get_property_value_length(r) == 4)
		win = *(xcb_window_t *)xcb_get_property_value(r);
	free(r);
	if (win && (r = get(win, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 64))) {
		/* WM_CLASS is "instance\0class\0": use the class */
		const char *v = xcb_get_property_value(r), *end = v + xcb_get_property_value_length(r);
		const char *cls = memchr(v, 0, (size_t)(end - v));
		if (cls && ++cls < end)
			snprintf(app, sizeof app, "%.*s", (int)(end - cls), cls);
		free(r);
	}
	if (!ks.bus_app)
		set_app(app);
}

/* drains the event queue: did the active window change? */
static bool active_changed(void)
{
	bool changed = false;
	for (xcb_generic_event_t *ev; (ev = xcb_poll_for_event(conn)); free(ev))
		changed |= (ev->response_type & 0x7f) == XCB_PROPERTY_NOTIFY &&
			   ((xcb_property_notify_event_t *)ev)->atom == active_atom;
	return changed;
}

static void on_event(struct source *s, uint32_t events)
{
	/* events that arrive while update() waits for its replies are queued
	 * without waking epoll: look again until nothing changed */
	while (active_changed())
		update();
	if (xcb_connection_has_error(conn)) {
		info("lost the X server connection");
		x11_stop();
		backend_lost(&ks.win);
	}
}

int x11_start(void)
{
	int screen;
	conn = xcb_connect(NULL, &screen);
	if (xcb_connection_has_error(conn)) {
		xcb_disconnect(conn);
		conn = NULL;
		return 0;
	}
	xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
	while (screen--)
		xcb_screen_next(&it);
	root = it.data->root;
	xcb_intern_atom_reply_t *a =
		xcb_intern_atom_reply(conn, xcb_intern_atom(conn, 0, 18, "_NET_ACTIVE_WINDOW"), NULL);
	active_atom = a ? a->atom : XCB_ATOM_NONE;
	free(a);
	xcb_change_window_attributes(conn, root, XCB_CW_EVENT_MASK, (uint32_t[]){ XCB_EVENT_MASK_PROPERTY_CHANGE });
	xcb_flush(conn);
	src = (struct source){ xcb_get_file_descriptor(conn), on_event };
	source_add(&src);
	info("following the active window via X11");
	update();
	on_event(&src, 0); /* what came in meanwhile; it may also find the connection broken */
	return conn ? 1 : 0;
}

void x11_stop(void)
{
	if (conn) {
		source_del(&src);
		xcb_disconnect(conn);
		conn = NULL;
	}
}

#else
int x11_start(void) { return -1; }
void x11_stop(void) {}
#endif
