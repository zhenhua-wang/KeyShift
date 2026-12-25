/* KeyShift - key remapper for Linux (X11 / Wayland / GNOME / KDE / wlroots)
 * SPDX-License-Identifier: MIT */
#ifndef KEYSHIFT_H
#define KEYSHIFT_H

#define _GNU_SOURCE
#include <linux/input.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KS_VKBD_NAME "KeyShift virtual keyboard"

/* util.c */
extern bool verbose;
void info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t now_ms(void);
void sleep_ms(int ms);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t size);
char *xstrdup(const char *s);
char *trim(char *s);
void lower(char *s);
void copy_str(char *dst, size_t n, const char *src);
void spawn(const char *cmd);

struct strlist {
	int n;
	char **v;
};
void strlist_add(struct strlist *l, const char *s);
bool strlist_has(const struct strlist *l, const char *s);
void strlist_free(struct strlist *l);

/* keys.c - modifier state is one bit per modifier key, in mod_codes[] order:
 * bit 2t is the left and 2t+1 the right key of type t (ctrl, shift, alt, meta).
 * Combos use one bit per type instead (C-, Shift-, M-, Super-). */
enum { T_CTRL = 1, T_SHIFT = 2, T_ALT = 4, T_META = 8 };
extern const uint16_t mod_codes[8];
int key_from_name(const char *name); /* <= 0 if unknown */
const char *key_name(int code);
int mod_index(int code);             /* 0..7, -1 if not a modifier */
uint8_t mod_types(uint8_t state);

/* config.c */
enum action_type { ACT_KEY, ACT_WITH_MARK, ACT_SET_MARK, ACT_MODE, ACT_LAUNCH };

struct action {
	enum action_type type;
	uint8_t mods; /* ACT_KEY, ACT_WITH_MARK: combo modifier types */
	uint16_t key;
	bool mark;    /* ACT_SET_MARK */
	char *str;    /* ACT_MODE, ACT_LAUNCH */
};

struct actlist {
	int n;
	struct action *v;
};

struct binding {
	uint16_t key, sec;   /* sec: the [keymap] it belongs to */
	uint8_t mods;        /* matched exactly */
	struct actlist acts;
	int nsub;            /* > 0: first key of a sequence like "C-x C-s", */
	struct binding *sub; /* and these are the bindings for the next key */
};

struct mm_entry {
	uint16_t to, tap, sec;
	int hold; /* > 0: hold(to, ms, tap): `to` once held alone this long, else `tap` (tapped
	           * or pressed with another key); without tap a tap does nothing */
};

struct section { /* just the filters: what keys do is in config.key[] */
	bool keymap; /* else modmap */
	struct strlist app, not_app, device, not_device, modes;
};

#define MAX_SECTIONS 1024
#define MASK_WORDS (MAX_SECTIONS / 64) /* section masks have one bit per section */

struct config {
	int key_delay, nsec;
	struct section *sec;
	struct key { /* everything bound to one key, in section order */
		int nmm, nb;
		struct mm_entry *mm;
		struct binding *b;
	} key[KEY_CNT];
};

struct config *config_load(const char *path);
struct config *config_parse(const char *text, const char *name);
void config_free(struct config *c);
void config_device_mask(const struct config *c, const char *device, uint64_t on[MASK_WORDS]);

/* output.c - the virtual keyboard */
struct output {
	int fd;
	int delay_ms;
	uint8_t down[KEY_CNT];
	uint8_t mods;  /* modifiers down, one bit per key in mod_codes[] order */
	uint8_t alone; /* the modifier pressed last, if no key event followed */
	int n;
	struct input_event buf[128]; /* queued until output_flush() */
};

int output_open(struct output *o);
void output_close(struct output *o);
void output_key(struct output *o, uint16_t code, int value);
void output_flush(struct output *o);

/* engine.c */
struct device;

struct engine {
	const struct config *cfg;
	struct output *out;
	char app[256], mode[64];
	uint64_t on[MASK_WORDS]; /* sections whose @app/@not_app/@mode filters match */
	uint8_t mods;    /* modifiers held, after modmap */
	bool mark;
	bool transient;  /* mode entered with modifiers held: ends when they are all up */
	const struct binding *prefix;         /* pending key sequence, or NULL */
	uint8_t held[KEY_CNT];                /* physical keys holding each key down */
	const struct binding *bound[KEY_CNT]; /* binding run on press, NULL = passed through */
	struct {
		const struct mm_entry *m; /* the hold() key still undecided, or NULL */
		struct device *dev;
		uint16_t code;
		uint64_t deadline;
	} hold;
};

void engine_init(struct engine *e, const struct config *c, struct output *o);
void engine_key(struct engine *e, struct device *d, uint16_t code, int value, uint64_t now);
void engine_tick(struct engine *e, uint64_t now);
uint64_t engine_deadline(const struct engine *e);
void engine_set_app(struct engine *e, const char *app);

/* main.c / device.c / backends */
struct source {
	int fd;
	void (*cb)(struct source *s, uint32_t events);
};

enum { DOWN, UP, FAILED };

struct backend {
	int (*start)(void); /* 1 up, 0 retry later, -1 give up */
	int state;
	uint64_t retry_at;
};

struct device {
	struct source src; /* first member: epoll hands us a struct source * */
	char path[64], name[256];
	bool grabbed, dropped;
	uint64_t since;            /* found at; grabbing waits for its keys to come up */
	uint64_t on[MASK_WORDS];   /* sections whose @device/@not_device filters match */
	uint8_t keys[KEY_CNT / 8]; /* physical keys down */
	uint16_t map[KEY_CNT];     /* engine: what each key was mapped to when pressed */
	struct device *next;
};

struct ks {
	int epfd;
	struct config *cfg;
	struct engine eng;
	struct output out;
	struct device *devs;
	const char *only_device;
	const char *desktop; /* x11 | gnome | kde | wlroots */
	uint64_t rescan_at;
	struct backend win, bus;
	bool bus_app; /* the GNOME extension / KWin script reports windows; X11 then stays quiet */
	int leds;     /* LED_NUML.. bits the compositor set on the virtual keyboard, -1 until known */
};

extern struct ks ks;

void source_add(struct source *s);
void source_del(struct source *s);
void backend_lost(struct backend *b);
void set_app(const char *app);

void devices_scan(void);
void devices_close(void);
void devices_leds(void);

int x11_start(void);
void x11_stop(void);
int wlr_start(void);
void wlr_stop(void);
int dbus_start(void);
void dbus_stop(void);

#endif
