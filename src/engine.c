/* SPDX-License-Identifier: MIT
 *
 * The remapping engine. Each key goes through two stages:
 *
 *   physical key --modmap--> logical key --keymap--> virtual keyboard
 *
 * modmap  key -> key, or hold(key, ms[, tap])
 * keymap  tracks the modifiers held, matches combos exactly against the
 *         [keymap] sections (or a pending key sequence) and runs the actions;
 *         keys without a binding pass through unchanged.
 */
#include "keyshift.h"

#include <string.h>

#define ALT_META 0xf0 /* modifier state bits of leftalt..rightmeta */

/* @app/@not_app/@mode are evaluated once per window or mode change, so a
 * key press only has to test a bit */
static void update_filters(struct engine *e)
{
	memset(e->on, 0, sizeof e->on);
	for (int i = 0; i < e->cfg->nsec; i++) {
		const struct section *s = &e->cfg->sec[i];
		if ((!s->app.n || strlist_has(&s->app, e->app)) && !strlist_has(&s->not_app, e->app) &&
		    (!s->modes.n || strlist_has(&s->modes, e->mode)))
			e->on[i / 64] |= 1ull << i % 64;
	}
}

void engine_init(struct engine *e, const struct config *c, struct output *o)
{
	memset(e, 0, sizeof *e);
	e->cfg = c;
	e->out = o;
	copy_str(e->mode, sizeof e->mode, "default");
	o->delay_ms = c->key_delay;
	update_filters(e);
}

void engine_set_app(struct engine *e, const char *app)
{
	copy_str(e->app, sizeof e->app, app);
	e->prefix = NULL; /* a half-typed sequence or a selection stays with its window */
	e->mark = false;
	update_filters(e);
}

static void engine_set_mode(struct engine *e, const char *mode)
{
	e->transient = false;
	if (!strcmp(e->mode, mode))
		return;
	debug("mode: %s", mode);
	copy_str(e->mode, sizeof e->mode, mode);
	update_filters(e);
}

uint64_t engine_deadline(const struct engine *e)
{
	return e->hold.m ? e->hold.deadline : 0;
}

static bool applies(const struct engine *e, const struct device *d, int sec)
{
	return (e->on[sec / 64] & d->on[sec / 64]) >> sec % 64 & 1;
}

/* ------------------------------------------------------------- actions */

/* An Alt/Super pressed and released with no key event in between opens the
 * GNOME overview or a menu bar. A Ctrl tap in between prevents that. */
static void disarm(struct output *o)
{
	if (!(o->alone & ALT_META))
		return;
	uint16_t ctrl = o->down[KEY_LEFTCTRL] ? KEY_RIGHTCTRL : KEY_LEFTCTRL;
	output_key(o, ctrl, 1);
	output_key(o, ctrl, 0);
}

/* Move the virtual keyboard's modifiers to `target`, pressing before
 * releasing so that the presses already break up an Alt/Super tap. */
static void set_mods(struct engine *e, uint8_t target)
{
	struct output *o = e->out;
	uint8_t up = o->mods & ~target, down = target & ~o->mods;
	for (int i = 0; i < 8; i++)
		if (down >> i & 1)
			output_key(o, mod_codes[i], 1);
	if (up & o->alone)
		disarm(o);
	for (int i = 0; i < 8; i++)
		if (up >> i & 1)
			output_key(o, mod_codes[i], 0);
}

/* combo modifier types -> modifier keys, reusing the side the user holds */
static uint8_t mods_for(uint8_t types, uint8_t held)
{
	uint8_t r = 0;
	for (int t = 0; t < 4; t++) {
		uint8_t pair = (uint8_t)(3 << 2 * t), left = (uint8_t)(1 << 2 * t);
		if (types >> t & 1)
			r |= (held & pair) ? held & pair : left;
	}
	return r;
}

/* auto-repeat runs a binding again, except for launch() */
static void run(struct engine *e, const struct actlist *l, bool repeat)
{
	bool sent = false;
	for (const struct action *a = l->v; a < l->v + l->n; a++) {
		switch (a->type) {
		case ACT_KEY:
		case ACT_WITH_MARK:
			set_mods(e, mods_for(a->mods | (a->type == ACT_WITH_MARK && e->mark ? T_SHIFT : 0), e->mods));
			output_key(e->out, a->key, 1);
			output_key(e->out, a->key, 0);
			sent = true;
			break;
		case ACT_SET_MARK:
			e->mark = a->mark;
			break;
		case ACT_MODE:
			engine_set_mode(e, a->str);
			e->transient = e->mods != 0;
			break;
		case ACT_LAUNCH:
			if (!repeat)
				spawn(a->str);
			break;
		}
	}
	if (sent)
		set_mods(e, e->mods); /* back to what the user is holding */
	disarm(e->out); /* the key was used up, so a held (or re-pressed) Super mustn't count as tapped */
}

/* -------------------------------------------------------------- keymap */

/* the binding for a key press: in the pending key sequence, else the first
 * one in the key's own table whose [keymap] applies */
static const struct binding *find_binding(struct engine *e, const struct device *d, uint16_t code)
{
	uint8_t mods = mod_types(e->mods);
	const struct binding *b = NULL, *p = e->prefix;
	for (int i = 0; p && !b && i < p->nsub; i++)
		if (p->sub[i].key == code && p->sub[i].mods == mods)
			b = &p->sub[i];
	const struct key *k = &e->cfg->key[code];
	for (int i = 0; !b && i < k->nb; i++)
		if (k->b[i].mods == mods && applies(e, d, k->b[i].sec))
			b = &k->b[i];
	e->prefix = b && b->nsub ? b : NULL; /* a sequence's first key waits for the next */
	return b;
}

static void keymap(struct engine *e, const struct device *d, uint16_t code, int value)
{
	int mi = mod_index(code);
	if (mi >= 0) {
		if (value != 2)
			e->mods = value ? e->mods | 1 << mi : e->mods & ~(1 << mi);
		output_key(e->out, code, value);
		if (!e->mods && e->transient) /* like Alt-Tab: the mode ends with the modifiers */
			engine_set_mode(e, "default");
		return;
	}
	if (value == 1)
		e->bound[code] = find_binding(e, d, code);
	const struct binding *b = e->bound[code];
	if (!b)
		output_key(e->out, code, value);
	else if (value == 1 || (value == 2 && b->mods == mod_types(e->mods)))
		run(e, &b->acts, value == 2); /* autorepeat only while its combo is still held */
	if (value == 0)
		e->bound[code] = NULL;
}

/* Several physical keys can stand for one key (capslock and leftctrl, or the
 * same key on two keyboards): it is down while any of them is. */
static void logical(struct engine *e, const struct device *d, uint16_t code, int value)
{
	if (value == 1 && e->held[code]++)
		return;
	if (value == 0 && (!e->held[code] || --e->held[code]))
		return;
	keymap(e, d, code, value);
}

/* -------------------------------------------------------------- modmap */

static const struct mm_entry *find_modmap(const struct engine *e, const struct device *d, uint16_t code)
{
	const struct key *k = &e->cfg->key[code];
	for (int i = 0; i < k->nmm; i++)
		if (applies(e, d, k->mm[i].sec))
			return &k->mm[i];
	return NULL;
}

/* the undecided hold() key goes down as `to` */
static void hold_fire(struct engine *e, uint16_t to)
{
	e->hold.m = NULL;
	e->hold.dev->map[e->hold.code] = to;
	logical(e, e->hold.dev, to, 1);
}

void engine_tick(struct engine *e, uint64_t now)
{
	if (e->hold.m && now >= e->hold.deadline)
		hold_fire(e, e->hold.m->to); /* held alone long enough */
}

void engine_key(struct engine *e, struct device *d, uint16_t code, int value, uint64_t now)
{
	if (!code || code >= KEY_CNT)
		return;
	engine_tick(e, now);

	const struct mm_entry *h = e->hold.m;
	if (h && e->hold.dev == d && e->hold.code == code) {
		if (value) /* autorepeat: still undecided */
			return;
		if (!h->tap) { /* let go before the timeout, and a tap does nothing, */
			e->hold.m = NULL;
			disarm(e->out); /* not even complete a Super/Alt tap */
			return;
		}
		hold_fire(e, h->tap); /* a tap: down here, up below */
	} else if (value == 1) {
		if (d->map[code])
			return; /* already down */
		if (h && h->tap)
			hold_fire(e, h->tap); /* pressed with another key: Ctrl for C-c */
		const struct mm_entry *m = find_modmap(e, d, code);
		if (m && m->hold) {
			if (e->hold.m)
				hold_fire(e, e->hold.m->to); /* one undecided hold() at a time */
			e->hold.m = m;
			e->hold.dev = d;
			e->hold.code = code;
			e->hold.deadline = now + (uint64_t)m->hold;
			return;
		}
		d->map[code] = m ? m->to : code;
	}
	/* repeat and release follow the mapping chosen at press time */
	uint16_t to = d->map[code];
	if (value == 0)
		d->map[code] = 0;
	if (to)
		logical(e, d, to, value);
}
