/* Test helper: creates a fake uinput keyboard and types keys read from stdin.
 * Keys are only sent after someone else (keyshift) has grabbed the device, so
 * nothing ever reaches the desktop session.
 *   commands: wait-grab | +KEY | -KEY | sleep MS | quit */
#include "keyshift.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static char node[300];

static bool grabbed_by_other(void)
{
	int fd = open(node, O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return false;
	int r = ioctl(fd, EVIOCGRAB, 1);
	if (r == 0)
		ioctl(fd, EVIOCGRAB, 0);
	bool busy = r < 0 && errno == EBUSY;
	close(fd);
	return busy;
}

static void send(int fd, int type, int code, int value)
{
	struct input_event ev = { 0 };
	ev.type = (uint16_t)type;
	ev.code = (uint16_t)code;
	ev.value = value;
	if (write(fd, &ev, sizeof ev) < 0)
		perror("write");
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "kstest fake keyboard";
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		perror("/dev/uinput");
		return 1;
	}
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	/* Only the keys the tests use. Deliberately no KEY_A/KEY_Z/KEY_SPACE, so
	 * that other remappers watching for new keyboards (xremap --watch=device,
	 * keyd, ...) do not treat this device as a keyboard and grab it. */
	static const int keys[] = { KEY_CAPSLOCK, KEY_B, KEY_RIGHTCTRL };
	for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
		ioctl(fd, UI_SET_KEYBIT, keys[i]);
	struct uinput_setup us = { 0 };
	us.id.bustype = BUS_VIRTUAL;
	copy_str(us.name, sizeof us.name, name);
	ioctl(fd, UI_DEV_SETUP, &us);
	ioctl(fd, UI_DEV_CREATE);
	char sys[64] = "", path[256];
	ioctl(fd, UI_GET_SYSNAME(sizeof sys), sys);
	snprintf(path, sizeof path, "/sys/devices/virtual/input/%s", sys);
	for (int i = 0; i < 100 && !*node; i++) {
		DIR *d = opendir(path);
		struct dirent *de;
		while (d && (de = readdir(d)))
			if (!strncmp(de->d_name, "event", 5))
				snprintf(node, sizeof node, "/dev/input/%s", de->d_name);
		if (d)
			closedir(d);
		if (!*node)
			sleep_ms(10);
	}
	printf("ready %s\n", node);
	fflush(stdout);

	char line[128];
	bool may_send = false;
	while (fgets(line, sizeof line, stdin)) {
		char *l = trim(line);
		if (!strcmp(l, "allow")) {
			/* the test script confirmed from keyshift's log that keyshift owns the grab */
			may_send = grabbed_by_other();
			printf("%s\n", may_send ? "allowed" : "not-grabbed");
			fflush(stdout);
		} else if (!strcmp(l, "wait-grab")) {
			bool g = false;
			for (int i = 0; i < 500 && !(g = grabbed_by_other()); i++)
				sleep_ms(10);
			printf("%s\n", g ? "grabbed" : "not-grabbed");
			fflush(stdout);
		} else if (!strncmp(l, "sleep ", 6)) {
			sleep_ms(atoi(l + 6));
		} else if (!strcmp(l, "quit")) {
			break;
		} else if ((*l == '+' || *l == '-') && may_send && grabbed_by_other()) {
			int k = key_from_name(l + 1);
			if (k > 0) {
				send(fd, EV_KEY, k, *l == '+');
				send(fd, EV_SYN, SYN_REPORT, 0);
				sleep_ms(5);
			}
		}
	}
	ioctl(fd, UI_DEV_DESTROY);
	close(fd);
	return 0;
}
