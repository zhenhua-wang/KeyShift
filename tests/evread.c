/* Test helper: waits for the input device NAME, grabs it (so the desktop never
 * sees its events), prints "grabbed", then prints "key value" for each key event
 * and "read" after every read() batch.  */
#define _GNU_SOURCE
#include "keyshift.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc != 2)
		return 2;
	/* find exactly one device with this name; refuse if there are several */
	char found[300] = "";
	int count = 0;
	for (int i = 0; i < 300 && !count; i++) {
		DIR *d = opendir("/dev/input");
		struct dirent *de;
		while (d && (de = readdir(d))) {
			if (strncmp(de->d_name, "event", 5))
				continue;
			char path[300], name[256] = "";
			snprintf(path, sizeof path, "/dev/input/%s", de->d_name);
			int f = open(path, O_RDONLY);
			if (f < 0)
				continue;
			ioctl(f, EVIOCGNAME(sizeof name - 1), name);
			close(f);
			if (!strcmp(name, argv[1])) {
				count++;
				copy_str(found, sizeof found, path);
			}
		}
		if (d)
			closedir(d);
		if (!count)
			sleep_ms(10);
	}
	if (count != 1) {
		printf("%s\n", count ? "ambiguous" : "not-found");
		return 1;
	}
	int fd = open(found, O_RDONLY);
	if (fd < 0 || ioctl(fd, EVIOCGRAB, 1) < 0) {
		printf("not-grabbed\n");
		return 1;
	}
	printf("grabbed\n");
	fflush(stdout);
	struct input_event ev[256];
	ssize_t n;
	while ((n = read(fd, ev, sizeof ev)) > 0) {
		for (size_t i = 0; i < (size_t)n / sizeof *ev; i++)
			if (ev[i].type == EV_KEY)
				printf("%s %d\n", key_name(ev[i].code), ev[i].value);
		printf("read\n");
		fflush(stdout);
	}
	return 0;
}
