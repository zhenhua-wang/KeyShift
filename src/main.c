/* SPDX-License-Identifier: MIT
 * KeyShift daemon: event loop, signals, keyboard hotplug, window backends. */
#include "keyshift.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <unistd.h>

struct ks ks;
static bool quit;

void source_add(struct source *s)
{
	struct epoll_event ev = { .events = EPOLLIN, .data.ptr = s };
	epoll_ctl(ks.epfd, EPOLL_CTL_ADD, s->fd, &ev);
}

void source_del(struct source *s)
{
	epoll_ctl(ks.epfd, EPOLL_CTL_DEL, s->fd, NULL);
}

void set_app(const char *app)
{
	if (strcmp(ks.eng.app, app)) {
		engine_set_app(&ks.eng, app);
		debug("app: \"%s\"", app);
	}
}

void backend_lost(struct backend *b)
{
	b->state = DOWN;
	b->retry_at = now_ms() + 3000;
}

static void backend_poll(struct backend *b, uint64_t now)
{
	if (b->state != DOWN || now < b->retry_at)
		return;
	int r = b->start ? b->start() : 1;
	b->state = r > 0 ? UP : r < 0 ? FAILED : DOWN;
	b->retry_at = now + 3000;
}

static void on_signal(struct source *s, uint32_t events)
{
	struct signalfd_siginfo si;
	while (read(s->fd, &si, sizeof si) == sizeof si)
		quit = true;
}

/* a /dev/input/event* node appeared or got its permissions: rescan shortly */
static void on_inotify(struct source *s, uint32_t events)
{
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	while ((n = read(s->fd, buf, sizeof buf)) > 0)
		ks.rescan_at = now_ms() + 300;
}

/* the compositor sets Caps/Num/Scroll Lock on the virtual keyboard: mirror them */
static void on_leds(struct source *s, uint32_t events)
{
	struct input_event ev[16];
	ssize_t n;
	int leds = ks.leds < 0 ? 0 : ks.leds;
	bool seen = false;
	while ((n = read(s->fd, ev, sizeof ev)) > 0)
		for (int i = 0; i < n / (ssize_t)sizeof *ev; i++)
			if (ev[i].type == EV_LED && ev[i].code <= LED_SCROLLL) {
				leds = ev[i].value ? leds | 1 << ev[i].code : leds & ~(1 << ev[i].code);
				seen = true;
			}
	if (seen) {
		ks.leds = leds;
		devices_leds();
	}
}

/* a second instance couldn't grab the keyboards anyway */
static bool first_instance(void)
{
	char path[PATH_MAX];
	const char *dir = getenv("XDG_RUNTIME_DIR");
	if (dir)
		snprintf(path, sizeof path, "%s/keyshift.lock", dir);
	else
		snprintf(path, sizeof path, "/tmp/keyshift-%u.lock", getuid());
	int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600); /* stays open (and locked) until exit */
	return fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0;
}

static const char *detect_desktop(void)
{
	const char *wayland = getenv("WAYLAND_DISPLAY"), *desktop = getenv("XDG_CURRENT_DESKTOP");
	if (!wayland || !*wayland)
		return "x11";
	if (desktop && strcasestr(desktop, "gnome"))
		return "gnome";
	if (desktop && strcasestr(desktop, "kde"))
		return "kde";
	return "wlroots";
}

static uint64_t earliest(uint64_t a, uint64_t b)
{
	return !a ? b : !b ? a : a < b ? a : b;
}

/* the earliest pending timer; 0 if none, and then a key press never reads the clock */
static uint64_t next_timer(void)
{
	uint64_t next = earliest(engine_deadline(&ks.eng), ks.rescan_at);
	if (ks.win.state == DOWN)
		next = earliest(next, ks.win.retry_at);
	if (ks.bus.state == DOWN)
		next = earliest(next, ks.bus.retry_at);
	return next;
}

static void run_timers(uint64_t now)
{
	engine_tick(&ks.eng, now);
	backend_poll(&ks.win, now);
	backend_poll(&ks.bus, now);
	if (ks.rescan_at && now >= ks.rescan_at) {
		ks.rescan_at = 0;
		devices_scan();
	}
}

static void usage(FILE *f)
{
	fputs("usage: keyshift [-C] [-d DEVICE] [-v] [CONFIG]\n"
	      "  CONFIG     default: ~/.config/keyshift/config.conf\n"
	      "  -C         check the config and exit\n"
	      "  -d DEVICE  only grab the device with this name\n"
	      "  -v         verbose (shows the active app)\n",
	      f);
}

int main(int argc, char **argv)
{
	bool check = false;
	for (int o; (o = getopt(argc, argv, "Cd:vh")) != -1;) {
		switch (o) {
		case 'C': check = true; break;
		case 'd': ks.only_device = optarg; break;
		case 'v': verbose = true; break;
		case 'h': usage(stdout); return 0;
		default: usage(stderr); return 2;
		}
	}
	char path[PATH_MAX];
	if (optind < argc)
		copy_str(path, sizeof path, argv[optind]);
	else
		snprintf(path, sizeof path, "%s/.config/keyshift/config.conf", getenv("HOME"));
	if (!(ks.cfg = config_load(path)))
		return 1;
	if (check) {
		printf("%s: OK\n", path);
		return 0;
	}
	if (!first_instance()) {
		info("keyshift is already running");
		return 0; /* not a failure: systemd must not keep restarting us */
	}

	signal(SIGCHLD, SIG_IGN); /* launch() children are reaped automatically */
	signal(SIGPIPE, SIG_IGN); /* a dead X server or log pipe is an error, not our death */
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGHUP); /* terminal closed: still release everything */
	sigprocmask(SIG_BLOCK, &mask, NULL);

	ks.epfd = epoll_create1(EPOLL_CLOEXEC);
	struct source sig = { signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC), on_signal };
	struct source ino = { inotify_init1(IN_NONBLOCK | IN_CLOEXEC), on_inotify };
	inotify_add_watch(ino.fd, "/dev/input", IN_CREATE | IN_ATTRIB);
	source_add(&sig);
	source_add(&ino);

	if (output_open(&ks.out) < 0)
		return 1;
	struct source leds = { ks.out.fd, on_leds };
	source_add(&leds);
	ks.leds = -1;
	engine_init(&ks.eng, ks.cfg, &ks.out);
	sleep_ms(100); /* let the compositor pick up the virtual keyboard first */
	devices_scan();

	/* GNOME and KDE: X11 apps via Xwayland; all apps once the GNOME extension
	 * or the KWin script reports over D-Bus */
	ks.desktop = detect_desktop();
	if (!strcmp(ks.desktop, "wlroots"))
		ks.win.start = wlr_start;
	else if (getenv("DISPLAY"))
		ks.win.start = x11_start;
	ks.bus.start = dbus_start;
	info("started on %s", ks.desktop);

	run_timers(now_ms()); /* starts the window backends */
	while (!quit) {
		uint64_t next = next_timer(), now = next ? now_ms() : 0;
		struct epoll_event evs[32];
		int n = epoll_wait(ks.epfd, evs, 32, !next ? -1 : next <= now ? 0 : (int)(next - now));
		for (int i = 0; i < n; i++) {
			struct source *s = evs[i].data.ptr;
			s->cb(s, evs[i].events);
		}
		if (n == 0) /* timed out, so no input is waiting: a key let go before a hold's timeout came first */
			run_timers(now_ms());
		output_flush(&ks.out);
	}

	devices_close();
	output_close(&ks.out);
	x11_stop();
	wlr_stop();
	dbus_stop();
	config_free(ks.cfg);
	return 0;
}
