/* SPDX-License-Identifier: MIT
 * Keyboards: discovery, exclusive grab, reading, hotplug, lock LEDs. */
#include "keyshift.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define LONGS(bits) (((bits) + 8 * sizeof(long) - 1) / (8 * sizeof(long)))
#define BIT(arr, b) ((arr)[(b) / (8 * sizeof(long))] >> ((b) % (8 * sizeof(long))) & 1)

static bool test_key(const uint8_t *keys, int k) { return keys[k / 8] >> (k % 8) & 1; }

static void set_key(uint8_t *keys, int k, bool down)
{
	keys[k / 8] = (uint8_t)(down ? keys[k / 8] | 1 << (k % 8) : keys[k / 8] & ~(1 << (k % 8)));
}

static bool is_keyboard(int fd)
{
	unsigned long keys[LONGS(KEY_CNT)] = { 0 };
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
	return BIT(keys, KEY_ESC) && BIT(keys, KEY_A) && BIT(keys, KEY_Z) && BIT(keys, KEY_SPACE) &&
	       BIT(keys, KEY_ENTER);
}

/* also a mouse or touchpad: only key events get passed on, so never grab it */
static bool is_pointer(int fd)
{
	unsigned long rel[LONGS(REL_CNT)] = { 0 }, abs[LONGS(ABS_CNT)] = { 0 };
	ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
	return BIT(rel, REL_X) || BIT(abs, ABS_X);
}

static bool any_key_down(int fd)
{
	unsigned long keys[LONGS(KEY_CNT)] = { 0 };
	ioctl(fd, EVIOCGKEY(sizeof keys), keys);
	for (size_t i = 0; i < LONGS(KEY_CNT); i++)
		if (keys[i])
			return true;
	return false;
}

/* show the lock LEDs the compositor set on the virtual keyboard */
static void set_leds(struct device *d)
{
	struct input_event ev[4] = { [3] = { .type = EV_SYN, .code = SYN_REPORT } };
	for (int i = 0; i < 3; i++) /* LED_NUML, LED_CAPSL, LED_SCROLLL */
		ev[i] = (struct input_event){ .type = EV_LED, .code = (uint16_t)i, .value = ks.leds >> i & 1 };
	ssize_t r = write(d->src.fd, ev, sizeof ev); /* fails harmlessly: no LEDs or read-only */
	(void)r;
}

void devices_leds(void)
{
	for (struct device *d = ks.devs; d; d = d->next)
		if (d->grabbed)
			set_leds(d);
}

static void device_remove(struct device *d)
{
	uint64_t now = now_ms();
	for (int k = 0; k < KEY_CNT; k++) /* release whatever is still held */
		if (test_key(d->keys, k))
			engine_key(&ks.eng, d, (uint16_t)k, 0, now);
	if (d->grabbed)
		source_del(&d->src);
	close(d->src.fd);
	struct device **pp = &ks.devs;
	while (*pp != d)
		pp = &(*pp)->next;
	*pp = d->next;
	free(d);
}

/* the kernel dropped events: bring our key state in line with the device */
static void resync(struct device *d)
{
	unsigned long keys[LONGS(KEY_CNT)] = { 0 };
	ioctl(d->src.fd, EVIOCGKEY(sizeof keys), keys);
	for (int k = 1; k < KEY_CNT; k++)
		if ((bool)BIT(keys, k) != test_key(d->keys, k)) {
			set_key(d->keys, k, BIT(keys, k));
			engine_key(&ks.eng, d, (uint16_t)k, (int)BIT(keys, k), now_ms());
		}
}

static void device_read(struct source *s, uint32_t events)
{
	struct device *d = (struct device *)s;
	struct input_event ev[64];
	ssize_t n;
	do {
		n = read(s->fd, ev, sizeof ev);
		for (struct input_event *e = ev; e < ev + n / (ssize_t)sizeof *ev; e++) {
			if (e->type == EV_SYN && e->code == SYN_DROPPED) {
				d->dropped = true;
			} else if (d->dropped && e->type == EV_SYN) {
				d->dropped = false;
				resync(d);
			} else if (!d->dropped && e->type == EV_KEY && e->code < KEY_CNT) {
				uint64_t t = (uint64_t)e->input_event_sec * 1000 + (uint64_t)e->input_event_usec / 1000;
				if (e->value != 2)
					set_key(d->keys, e->code, e->value);
				engine_key(&ks.eng, d, e->code, e->value, t); /* when it happened, not when we got it */
			}
		}
	} while (n == sizeof ev); /* a short read emptied the queue */
	if (n == 0 || (n < 0 && errno != EAGAIN) || (events & (EPOLLHUP | EPOLLERR))) {
		info("removed %s", d->name);
		device_remove(d);
	}
}

/* Grabbing while a key is down would leave it stuck in the compositor, so
 * wait for the keys to come up: rechecked every 50 ms, for at most 3 s. */
static void grab(struct device *d)
{
	uint64_t now = now_ms();
	if (any_key_down(d->src.fd) && now < d->since + 3000) {
		if (!ks.rescan_at || ks.rescan_at > now + 50)
			ks.rescan_at = now + 50;
		return;
	}
	if (ioctl(d->src.fd, EVIOCGRAB, 1) < 0) {
		info("cannot grab %s: %s", d->name, strerror(errno));
		device_remove(d);
		return;
	}
	struct input_event ev[64];
	while (read(d->src.fd, ev, sizeof ev) > 0)
		; /* typed while we waited: the compositor already has it */
	d->grabbed = true;
	source_add(&d->src);
	if (ks.leds >= 0)
		set_leds(d);
	info("grabbed %s (%s)", d->name, d->path);
}

static void try_add(const char *path)
{
	char name[256] = "";
	int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC); /* writable for the LEDs */
	if (fd < 0)
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return;
	ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
	/* not our own virtual keyboard or xremap's ("xremap pid=N"): that would remap twice */
	bool wanted = ks.only_device ? !strcmp(name, ks.only_device)
				     : is_keyboard(fd) && strcmp(name, KS_VKBD_NAME) && strncmp(name, "xremap", 6);
	if (!wanted || is_pointer(fd)) {
		close(fd);
		return;
	}
	ioctl(fd, EVIOCSCLOCKID, &(int){ CLOCK_MONOTONIC }); /* event times on now_ms()'s clock */
	struct device *d = xcalloc(1, sizeof *d);
	d->src = (struct source){ fd, device_read };
	copy_str(d->path, sizeof d->path, path);
	copy_str(d->name, sizeof d->name, name);
	d->since = now_ms();
	config_device_mask(ks.cfg, name, d->on);
	d->next = ks.devs;
	ks.devs = d;
	grab(d);
}

void devices_scan(void)
{
	for (struct device *d = ks.devs, *next; d; d = next) {
		next = d->next;
		if (!d->grabbed)
			grab(d);
	}
	DIR *dir = opendir("/dev/input");
	struct dirent *de;
	while (dir && (de = readdir(dir))) {
		char path[64];
		snprintf(path, sizeof path, "/dev/input/%.40s", de->d_name);
		bool known = false;
		for (struct device *d = ks.devs; d; d = d->next)
			known |= !strcmp(d->path, path);
		if (!known && !strncmp(de->d_name, "event", 5))
			try_add(path);
	}
	if (dir)
		closedir(dir);
}

void devices_close(void)
{
	while (ks.devs)
		device_remove(ks.devs);
}
