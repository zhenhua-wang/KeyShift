/* SPDX-License-Identifier: MIT */
#include "keyshift.h"

#include <stdio.h>
#include <string.h>

#include "keynames.h" /* key_table[], generated from <linux/input-event-codes.h> */

const uint16_t mod_codes[8] = {
	KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTSHIFT, KEY_RIGHTSHIFT,
	KEY_LEFTALT,  KEY_RIGHTALT,  KEY_LEFTMETA,  KEY_RIGHTMETA,
};

#define NKEYS (sizeof key_table / sizeof *key_table)

/* the kernel's KEY_* name in lower case, without the prefix: "esc", "leftbrace", ... */
int key_from_name(const char *name)
{
	char buf[64];
	copy_str(buf, sizeof buf, name);
	lower(buf);
	for (size_t i = 0; i < NKEYS; i++)
		if (!strcmp(buf, key_table[i].name))
			return key_table[i].code;
	return -1;
}

const char *key_name(int code)
{
	for (size_t i = 0; i < NKEYS; i++)
		if (key_table[i].code == code)
			return key_table[i].name;
	return "?";
}

int mod_index(int code)
{
	for (int i = 0; i < 8; i++)
		if (mod_codes[i] == code)
			return i;
	return -1;
}

uint8_t mod_types(uint8_t state)
{
	uint8_t t = 0;
	for (int i = 0; i < 4; i++)
		if (state >> (2 * i) & 3)
			t |= (uint8_t)(1 << i);
	return t;
}
