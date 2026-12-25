/* SPDX-License-Identifier: MIT
 * The virtual keyboard. Events are queued and written in one go by
 * output_flush(), so a whole remapped combo wakes the compositor only once. */
#include "keyshift.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* joystick/gamepad buttons would make udev treat the device as a joystick */
static bool is_button(int code)
{
	return (code >= BTN_MISC && code < KEY_OK) || (code >= BTN_DPAD_UP && code <= BTN_DPAD_RIGHT) ||
	       code >= BTN_TRIGGER_HAPPY;
}

int output_open(struct output *o)
{
	memset(o, 0, sizeof *o);
	o->fd = open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC); /* read: LED changes */
	if (o->fd < 0) {
		info("cannot open /dev/uinput: %s", strerror(errno));
		return -1;
	}
	ioctl(o->fd, UI_SET_EVBIT, EV_KEY);
	for (int k = 1; k < KEY_CNT; k++)
		if (!is_button(k))
			ioctl(o->fd, UI_SET_KEYBIT, k);
	ioctl(o->fd, UI_SET_EVBIT, EV_LED); /* the compositor sets Caps/Num Lock on us */
	for (int led = LED_NUML; led <= LED_SCROLLL; led++)
		ioctl(o->fd, UI_SET_LEDBIT, led);
	struct uinput_setup setup = { .id = { .bustype = BUS_USB, .vendor = 0x4b53, .product = 1, .version = 1 } };
	copy_str(setup.name, sizeof setup.name, KS_VKBD_NAME);
	if (ioctl(o->fd, UI_DEV_SETUP, &setup) < 0 || ioctl(o->fd, UI_DEV_CREATE) < 0) {
		info("cannot create the virtual keyboard: %s", strerror(errno));
		close(o->fd);
		return -1;
	}
	return 0;
}

void output_close(struct output *o)
{
	for (int k = 1; k < KEY_CNT; k++)
		output_key(o, (uint16_t)k, 0); /* release anything still held */
	output_flush(o);
	ioctl(o->fd, UI_DEV_DESTROY);
	close(o->fd);
}

void output_key(struct output *o, uint16_t code, int value)
{
	if (value != 1 && !o->down[code])
		return;
	if (value != 2) {
		int mi = mod_index(code);
		uint8_t bit = mi < 0 ? 0 : (uint8_t)(1 << mi);
		o->down[code] = (uint8_t)value;
		o->mods = value ? o->mods | bit : o->mods & ~bit;
		o->alone = value ? bit : 0; /* GNOME counts a release as "another key" too */
	}
	if (o->n + 2 > (int)(sizeof o->buf / sizeof *o->buf))
		output_flush(o);
	o->buf[o->n++] = (struct input_event){ .type = EV_KEY, .code = code, .value = value };
	o->buf[o->n++] = (struct input_event){ .type = EV_SYN, .code = SYN_REPORT }; /* one frame per key */
	if (o->delay_ms && value != 2) {
		output_flush(o);
		sleep_ms(o->delay_ms);
	}
}

/* uinput takes whole events at once: a write never blocks or comes up short */
void output_flush(struct output *o)
{
	if (o->n && write(o->fd, o->buf, (size_t)o->n * sizeof *o->buf) < 0)
		info("writing to uinput: %s", strerror(errno));
	o->n = 0;
}
