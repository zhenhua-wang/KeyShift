/* SPDX-License-Identifier: MIT
 *
 * Config parser. Format (see examples/config.conf):
 *
 *   [global]        key_delay = MS
 *                   $NAME = value, ...    a list, written $NAME in filters
 *   [modmap NAME]   key = key | hold(key, MS[, key])
 *   [keymap NAME]   combo [combo ...] = action, ...    ("C-x C-s" is a sequence)
 *
 *   filters         @app, @not_app, @device, @not_device, @mode (keymap only)
 *   actions         combo, with_mark(combo), set_mark(true|false),
 *                   mode(NAME), launch(COMMAND)
 *   {a,b} {1..9}    in a key: one entry per item; {} on the right is the item
 */
#include "keyshift.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LEN(a) (sizeof(a) / sizeof *(a))

struct parser {
	struct config *c;
	int sec;             /* current section, -1 in [global] or before any */
	bool global;
	const char *file;
	int line, errors;
	int nlists;
	struct strlist *lists; /* [global] $NAME lists; v[0] is the name */
};

static bool __attribute__((format(printf, 2, 3))) error(struct parser *p, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "%s:%d: ", p->file, p->line);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	p->errors++;
	return false;
}

/* split at commas outside parentheses; returns the count, -1 if more than max */
static int split(char *s, char **out, int max)
{
	int n = 0, depth = 0;
	for (char *start = s;; s++) {
		depth += (*s == '(') - (*s == ')');
		if (*s && (*s != ',' || depth))
			continue;
		if (n == max)
			return -1;
		bool end = !*s;
		*s = 0;
		out[n++] = trim(start);
		if (end)
			return n;
		start = s + 1;
	}
}

/* "name(arg)" -> lower-cased "name" and *arg; NULL if `s` is not a call */
static char *call(char *s, char **arg)
{
	char *open = strchr(s, '(');
	size_t len = strlen(s);
	if (!open || s[len - 1] != ')')
		return NULL;
	s[len - 1] = *open = 0;
	*arg = trim(open + 1);
	lower(s = trim(s));
	return s;
}

static bool parse_ms(struct parser *p, const char *s, int *out)
{
	char *end;
	errno = 0;
	long v = strtol(s, &end, 10);
	if (!*s || *end || errno || v < 0 || v > 60000)
		return error(p, "expected milliseconds, got '%s'", s);
	*out = (int)v;
	return true;
}

static bool parse_key(struct parser *p, const char *s, uint16_t *key)
{
	int k = key_from_name(s);
	if (k <= 0)
		return error(p, "unknown key '%s'", s);
	*key = (uint16_t)k;
	return true;
}

/* "C-Shift-a" */
static bool parse_combo(struct parser *p, char *s, uint16_t *key, uint8_t *mods)
{
	static const struct {
		const char *name;
		uint8_t type;
	} mod[] = {
		{ "c", T_CTRL },   { "ctrl", T_CTRL }, { "s", T_SHIFT },  { "shift", T_SHIFT },
		{ "m", T_ALT },    { "alt", T_ALT },   { "w", T_META },   { "super", T_META },
	};
	char *dash;
	*mods = 0;
	while ((dash = strchr(s, '-'))) {
		*dash = 0;
		char *tok = trim(s);
		lower(tok);
		size_t i = 0;
		while (i < LEN(mod) && strcmp(tok, mod[i].name))
			i++;
		if (i == LEN(mod))
			return error(p, "unknown modifier '%s' (expected C, Shift, M/Alt, Super)", tok);
		*mods |= mod[i].type;
		s = dash + 1;
	}
	return parse_key(p, trim(s), key);
}

static bool parse_action(struct parser *p, char *s, struct action *a)
{
	char *arg, *fn = call(s, &arg);
	*a = (struct action){ .type = ACT_KEY };
	if (!fn)
		return parse_combo(p, s, &a->key, &a->mods);
	if (!strcmp(fn, "with_mark")) {
		a->type = ACT_WITH_MARK;
		return parse_combo(p, arg, &a->key, &a->mods);
	}
	if (!strcmp(fn, "set_mark")) {
		a->type = ACT_SET_MARK;
		a->mark = !strcmp(arg, "true");
		return a->mark || !strcmp(arg, "false") || error(p, "set_mark() takes true or false");
	}
	if (strcmp(fn, "mode") && strcmp(fn, "launch"))
		return error(p, "unknown action %s()", fn);
	if (!*arg)
		return error(p, "%s() needs an argument", fn);
	a->type = !strcmp(fn, "mode") ? ACT_MODE : ACT_LAUNCH;
	a->str = xstrdup(arg);
	return true;
}

static void actlist_free(struct actlist *l)
{
	for (int i = 0; i < l->n; i++)
		free(l->v[i].str);
	free(l->v);
}

static void binding_free(struct binding *b)
{
	actlist_free(&b->acts);
	for (int i = 0; i < b->nsub; i++)
		binding_free(&b->sub[i]);
	free(b->sub);
}

static bool parse_actions(struct parser *p, char *s, struct actlist *l)
{
	char *items[64];
	int n = split(s, items, LEN(items));
	if (n < 0)
		return error(p, "too many actions");
	l->v = xcalloc((size_t)n, sizeof *l->v);
	for (l->n = 0; l->n < n; l->n++)
		if (!parse_action(p, items[l->n], &l->v[l->n])) {
			actlist_free(l);
			return false;
		}
	return true;
}

static void parse_modmap(struct parser *p, char *lhs, char *rhs)
{
	struct mm_entry m = { .sec = (uint16_t)p->sec };
	uint16_t from;
	char *args[3], *arg, *fn = call(rhs, &arg);
	int n;

	if (!parse_key(p, lhs, &from))
		return;
	struct key *k = &p->c->key[from];
	for (int i = 0; i < k->nmm; i++)
		if (k->mm[i].sec == m.sec) {
			error(p, "'%s' is mapped twice", lhs);
			return;
		}
	if (!fn) {
		if (!parse_key(p, rhs, &m.to))
			return;
	} else if (strcmp(fn, "hold") || (n = split(arg, args, LEN(args))) < 2) {
		error(p, "expected key or hold(key, ms[, key])");
		return;
	} else if (!parse_key(p, args[0], &m.to) || !parse_ms(p, args[1], &m.hold) ||
		   (n == 3 && !parse_key(p, args[2], &m.tap))) {
		return;
	}
	k->mm = xrealloc(k->mm, sizeof *k->mm * (size_t)(k->nmm + 1));
	k->mm[k->nmm++] = m;
}

static struct binding *find(struct binding *v, int n, const struct binding *b)
{
	for (int i = 0; i < n; i++)
		if (v[i].key == b->key && v[i].mods == b->mods && v[i].sec == b->sec)
			return &v[i];
	return NULL;
}

/* "C-x C-s = ...": the first key's binding goes to its table in config.key[];
 * each key but the last leads to the bindings for the next one */
static void parse_binding(struct parser *p, char *lhs, char *rhs)
{
	struct binding **v = NULL;
	int *n = NULL;
	char *save, *combo = strtok_r(lhs, " \t", &save);
	while (combo) {
		struct binding new = { .sec = (uint16_t)p->sec }, *b;
		char *next = strtok_r(NULL, " \t", &save);
		if (!parse_combo(p, combo, &new.key, &new.mods))
			return;
		if (mod_index(new.key) >= 0) {
			error(p, "a modifier key can't trigger a keymap binding");
			return;
		}
		if (!v) {
			v = &p->c->key[new.key].b;
			n = &p->c->key[new.key].nb;
		}
		if ((b = find(*v, *n, &new)) && (!next || !b->nsub)) {
			error(p, b->nsub ? "this combo already starts a key sequence" : "this combo is already bound");
			return;
		}
		if (!b) {
			if (!next && !parse_actions(p, rhs, &new.acts))
				return;
			*v = xrealloc(*v, sizeof **v * (size_t)(*n + 1));
			b = &(*v)[(*n)++];
			*b = new;
		}
		v = &b->sub;
		n = &b->nsub;
		combo = next;
	}
}

static void parse_entry(struct parser *p, char *lhs, char *rhs)
{
	if (strchr(lhs, '{'))
		error(p, "only one {...} per line");
	else if (p->c->sec[p->sec].keymap)
		parse_binding(p, lhs, rhs);
	else
		parse_modmap(p, lhs, rhs);
}

/* copy of `s` with every "{}" replaced by `item` */
static char *subst(const char *s, const char *item)
{
	size_t len = strlen(s) + 1;
	for (const char *q = s; (q = strstr(q, "{}")); q += 2)
		len += strlen(item);
	char *r = xcalloc(len, 1), *w = r;
	for (const char *q; (q = strstr(s, "{}")); s = q + 2)
		w += sprintf(w, "%.*s%s", (int)(q - s), s, item);
	strcpy(w, s);
	return r;
}

static void expand_one(struct parser *p, const char *lhs, const char *rhs, const char *item)
{
	char *l = subst(lhs, item), *r = subst(rhs, item);
	parse_entry(p, l, r);
	free(l);
	free(r);
}

/* "Super-{w,t} = C-{}" -> "Super-w = C-w", "Super-t = C-t"; {1..9} is a range */
static void expand(struct parser *p, char *lhs, char *rhs)
{
	char *open = strchr(lhs, '{'), *close = open ? strchr(open, '}') : NULL, *items[64];
	if (!open) {
		parse_entry(p, lhs, rhs);
		return;
	}
	if (!close) {
		error(p, "missing '}'");
		return;
	}
	*close = 0;
	char *list = xstrdup(open + 1);
	memmove(open + 2, close + 1, strlen(close + 1) + 1); /* lhs is now "Super-{}" */
	open[1] = '}';
	int n = split(list, items, LEN(items));
	if (n < 0)
		error(p, "too many items in {...}");
	for (int i = 0; i < n; i++) {
		const char *it = items[i];
		if (strlen(it) == 4 && !strncmp(it + 1, "..", 2) && it[0] <= it[3])
			for (int c = it[0]; c <= it[3]; c++)
				expand_one(p, lhs, rhs, (char[]){ (char)c, 0 });
		else
			expand_one(p, lhs, rhs, it);
	}
	free(list);
}

static const struct strlist *find_list(const struct parser *p, const char *name)
{
	for (int i = 0; i < p->nlists; i++)
		if (!strcmp(p->lists[i].v[0], name))
			return &p->lists[i];
	return NULL;
}

/* comma-separated values into `l`; $NAME expands to that list */
static void add_values(struct parser *p, struct strlist *l, char *val)
{
	char *items[64];
	int n = split(val, items, LEN(items));
	if (n < 0)
		error(p, "too many values");
	for (int i = 0; i < n; i++) {
		const struct strlist *list = *items[i] == '$' ? find_list(p, items[i]) : NULL;
		if (*items[i] == '$' && !list)
			error(p, "undefined list %s (define it in [global] first)", items[i]);
		else if (list)
			for (int j = 1; j < list->n; j++)
				strlist_add(l, list->v[j]);
		else if (*items[i])
			strlist_add(l, items[i]);
	}
}

static void define_list(struct parser *p, const char *name, char *val)
{
	if (find_list(p, name)) {
		error(p, "list %s defined twice", name);
		return;
	}
	struct strlist l = { 0 };
	strlist_add(&l, name);
	add_values(p, &l, val);
	p->lists = xrealloc(p->lists, sizeof *p->lists * (size_t)(p->nlists + 1));
	p->lists[p->nlists++] = l;
}

static void parse_filter(struct parser *p, const char *key, char *val)
{
	struct section *s = &p->c->sec[p->sec];
	static const struct {
		const char *key;
		size_t offset;
	} filters[] = {
		{ "@app", offsetof(struct section, app) },
		{ "@not_app", offsetof(struct section, not_app) },
		{ "@device", offsetof(struct section, device) },
		{ "@not_device", offsetof(struct section, not_device) },
		{ "@mode", offsetof(struct section, modes) },
	};
	size_t i = 0;
	while (i < LEN(filters) && strcmp(key, filters[i].key))
		i++;
	if (i == LEN(filters) || (!strcmp(key, "@mode") && !s->keymap)) {
		error(p, "unknown option '%s' here", key);
		return;
	}
	add_values(p, (struct strlist *)((char *)s + filters[i].offset), val);
}

static void parse_header(struct parser *p, char *line)
{
	struct config *c = p->c;
	char *end = strchr(line, ']');
	p->sec = -1;
	p->global = false;
	if (!end || end[1]) {
		error(p, "malformed section header");
		return;
	}
	*end = 0;
	char *type = trim(line + 1);
	type[strcspn(type, " \t")] = 0; /* what follows is just a name */
	lower(type);
	if (!strcmp(type, "global")) {
		p->global = true;
		return;
	}
	if (strcmp(type, "modmap") && strcmp(type, "keymap")) {
		error(p, "unknown section [%s]", type);
		return;
	}
	if (c->nsec == MAX_SECTIONS) {
		error(p, "too many sections (max %d)", MAX_SECTIONS);
		return;
	}
	c->sec = xrealloc(c->sec, sizeof *c->sec * (size_t)(c->nsec + 1));
	c->sec[c->nsec] = (struct section){ .keymap = !strcmp(type, "keymap") };
	p->sec = c->nsec++;
}

static void parse_line(struct parser *p, char *line)
{
	for (char *c = line; *c; c++) /* comments: '#' at line start or after a space */
		if (*c == '#' && (c == line || isspace((unsigned char)c[-1]))) {
			*c = 0;
			break;
		}
	line = trim(line);
	if (!*line)
		return;
	if (*line == '[') {
		parse_header(p, line);
		return;
	}
	char *eq = strchr(line, '=');
	if (!eq) {
		error(p, "expected 'key = value'");
		return;
	}
	*eq = 0;
	char *lhs = trim(line), *rhs = trim(eq + 1);
	if (!*lhs || !*rhs)
		error(p, "expected 'key = value'");
	else if (p->global && *lhs == '$')
		define_list(p, lhs, rhs);
	else if (p->global && strcmp(lhs, "key_delay"))
		error(p, "unknown setting '%s'", lhs);
	else if (p->global)
		parse_ms(p, rhs, &p->c->key_delay);
	else if (p->sec < 0)
		error(p, "entry outside of a section");
	else if (*lhs == '@')
		parse_filter(p, lhs, rhs);
	else
		expand(p, lhs, rhs);
}

static struct config *parse(FILE *f, const char *file)
{
	struct parser p = { .c = xcalloc(1, sizeof *p.c), .sec = -1, .file = file };
	char *line = NULL;
	size_t cap = 0;
	while (getline(&line, &cap, f) >= 0) {
		p.line++;
		parse_line(&p, line);
	}
	free(line);
	for (int i = 0; i < p.nlists; i++)
		strlist_free(&p.lists[i]);
	free(p.lists);
	if (!p.errors)
		return p.c;
	config_free(p.c);
	return NULL;
}

struct config *config_load(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		info("cannot open %s: %s", path, strerror(errno));
		return NULL;
	}
	struct config *c = parse(f, path);
	fclose(f);
	return c;
}

struct config *config_parse(const char *text, const char *name)
{
	FILE *f = fmemopen((void *)text, strlen(text), "r");
	struct config *c = parse(f, name);
	fclose(f);
	return c;
}

void config_free(struct config *c)
{
	if (!c)
		return;
	for (int i = 0; i < c->nsec; i++) {
		struct section *s = &c->sec[i];
		strlist_free(&s->app);
		strlist_free(&s->not_app);
		strlist_free(&s->device);
		strlist_free(&s->not_device);
		strlist_free(&s->modes);
	}
	for (struct key *k = c->key; k < c->key + KEY_CNT; k++) {
		for (int j = 0; j < k->nb; j++)
			binding_free(&k->b[j]);
		free(k->b);
		free(k->mm);
	}
	free(c->sec);
	free(c);
}

void config_device_mask(const struct config *c, const char *device, uint64_t on[MASK_WORDS])
{
	memset(on, 0, MASK_WORDS * sizeof *on);
	for (int i = 0; i < c->nsec; i++) {
		const struct section *s = &c->sec[i];
		if ((!s->device.n || strlist_has(&s->device, device)) && !strlist_has(&s->not_device, device))
			on[i / 64] |= 1ull << i % 64;
	}
}
