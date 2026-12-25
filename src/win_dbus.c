/* SPDX-License-Identifier: MIT
 *
 * D-Bus service org.keyshift.Daemon with one method, SetActiveWindow(s app).
 * The GNOME Shell extension calls it on every focus change; on KDE Plasma a
 * KWin script that does the same is loaded at start-up.
 */
#include "keyshift.h"

#ifdef HAVE_SDBUS
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

#define KS_DBUS_NAME  "org.keyshift.Daemon"
#define KS_DBUS_PATH  "/org/keyshift/Daemon"
#define KS_DBUS_IFACE "org.keyshift.Daemon"

static sd_bus *bus;
static struct source src;
static bool kwin_loaded;

static const char kwin_script[] =
	"function send(w) {\n"
	"    callDBus('" KS_DBUS_NAME "', '" KS_DBUS_PATH "', '" KS_DBUS_IFACE "', 'SetActiveWindow',\n"
	"             w ? String(w.resourceClass) : '');\n"
	"}\n"
	"var activated = workspace.windowActivated || workspace.clientActivated; // KWin 6 || 5\n"
	"activated.connect(send);\n"
	"send(workspace.activeWindow || workspace.activeClient);\n";

static int set_active_window(sd_bus_message *m, void *userdata, sd_bus_error *error)
{
	const char *app;
	int r = sd_bus_message_read(m, "s", &app);
	if (r < 0)
		return r;
	ks.bus_app = true;
	set_app(app);
	return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("SetActiveWindow", "s", "", set_active_window, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END,
};

static int kwin(const char *method, const char *types, const char *a, const char *b)
{
	sd_bus_error e = SD_BUS_ERROR_NULL;
	int r = sd_bus_call_method(bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", method, &e, NULL,
				   types, a, b);
	if (r < 0 && strcmp(method, "unloadScript"))
		info("KWin %s: %s", method, e.message ? e.message : strerror(-r));
	sd_bus_error_free(&e);
	return r;
}

static void kwin_load(void)
{
	char path[512];
	const char *dir = getenv("XDG_RUNTIME_DIR");
	snprintf(path, sizeof path, "%s/keyshift-kwin.js", dir ? dir : "/tmp");
	FILE *f = fopen(path, "w");
	if (!f || fputs(kwin_script, f) < 0) {
		info("cannot write %s", path);
		if (f)
			fclose(f);
		return;
	}
	fclose(f);
	kwin("unloadScript", "s", "keyshift", NULL);
	kwin_loaded = kwin("loadScript", "ss", path, "keyshift") >= 0 && kwin("start", "", NULL, NULL) >= 0;
	if (kwin_loaded)
		info("following the active window via a KWin script");
}

static void on_message(struct source *s, uint32_t events)
{
	int r;
	while ((r = sd_bus_process(bus, NULL)) > 0)
		;
	if (r < 0) {
		info("lost the D-Bus connection: %s", strerror(-r));
		dbus_stop();
		backend_lost(&ks.bus);
		return;
	}
	sd_bus_flush(bus); /* the replies */
}

int dbus_start(void)
{
	int r;
	if (sd_bus_open_user(&bus) < 0) {
		bus = NULL;
		return 0;
	}
	/* queued: an instance that is still exiting hands the name over */
	if ((r = sd_bus_add_object_vtable(bus, NULL, KS_DBUS_PATH, KS_DBUS_IFACE, vtable, NULL)) < 0 ||
	    (r = sd_bus_request_name(bus, KS_DBUS_NAME, SD_BUS_NAME_QUEUE)) < 0) {
		info("cannot own %s: %s", KS_DBUS_NAME, strerror(-r));
		bus = sd_bus_unref(bus);
		return 0;
	}
	src = (struct source){ sd_bus_get_fd(bus), on_message };
	source_add(&src);
	if (!strcmp(ks.desktop, "kde"))
		kwin_load();
	on_message(&src, 0); /* the script's first report may have come in during those calls */
	return bus ? 1 : 0;
}

void dbus_stop(void)
{
	if (!bus)
		return;
	if (kwin_loaded)
		kwin("unloadScript", "s", "keyshift", NULL);
	kwin_loaded = false;
	source_del(&src);
	bus = sd_bus_flush_close_unref(bus);
}

#else
int dbus_start(void) { return -1; }
void dbus_stop(void) {}
#endif
