/* Engine tests against examples/config.conf.
 * Script syntax: +key press, -key release, =key repeat, ~N advance N ms,
 * @laptop / @apple: the keyboard the following keys come from. */
#include "keyshift.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static struct output out; /* writes into a pipe instead of /dev/uinput */
static int pipe_rd;
static struct engine eng;
static struct config *cfg;
static uint64_t T = 1000;
static int total, fails;
static struct device *laptop, *apple, *dev; /* dev: where the keys come from */

static struct device *make_dev(const char *name)
{
	struct device *d = xcalloc(1, sizeof *d);
	copy_str(d->name, sizeof d->name, name);
	config_device_mask(cfg, name, d->on);
	return d;
}

static void run(const char *script)
{
	char buf[1024];
	copy_str(buf, sizeof buf, script);
	for (char *tok = strtok(buf, " "); tok; tok = strtok(NULL, " ")) {
		if (*tok == '~') {
			T += (uint64_t)atoi(tok + 1);
			engine_tick(&eng, T);
			continue;
		}
		if (*tok == '@') {
			dev = !strcmp(tok + 1, "apple") ? apple : laptop;
			continue;
		}
		int k = key_from_name(tok + 1);
		if (k <= 0) {
			printf("FATAL: bad key in script: %s\n", tok);
			exit(1);
		}
		T += 1;
		engine_key(&eng, dev, (uint16_t)k, *tok == '+' ? 1 : *tok == '-' ? 0 : 2, T);
	}
}

/* everything written so far, as "name:value " per key event */
static const char *drain(void)
{
	static char got[4096];
	struct input_event ev[256];
	ssize_t n;
	size_t len = 0;
	got[0] = 0;
	output_flush(&out);
	while ((n = read(pipe_rd, ev, sizeof ev)) > 0)
		for (size_t i = 0; i < (size_t)n / sizeof *ev; i++)
			if (ev[i].type == EV_KEY)
				len += (size_t)snprintf(got + len, sizeof got - len, "%s%s:%d", len ? " " : "",
							key_name(ev[i].code), ev[i].value);
	return got;
}

static void expect(const char *name, const char *script, const char *want)
{
	drain();
	run(script);
	const char *got = drain();
	total++;
	if (strcmp(got, want)) {
		fails++;
		printf("FAIL %s\n  script: %s\n  want:   %s\n  got:    %s\n", name, script, want, got);
	} else {
		printf("ok   %s\n", name);
	}
}

static void check(const char *name, bool cond)
{
	total++;
	if (!cond)
		fails++;
	printf("%s %s\n", cond ? "ok  " : "FAIL", name);
}

/* a config that fails to load (its error messages are hidden) */
static bool rejected(const char *text)
{
	FILE *saved = stderr;
	stderr = fopen("/dev/null", "w");
	struct config *c = config_parse(text, "t");
	fclose(stderr);
	stderr = saved;
	config_free(c);
	return !c;
}

/* switch the engine to a small config of its own */
static struct config *use(const char *text)
{
	struct config *c = config_parse(text, "t");
	engine_init(&eng, c, &out);
	config_device_mask(c, laptop->name, laptop->on);
	dev = laptop;
	return c;
}

int main(void)
{
	setenv("PATH", "/nonexistent", 1); /* a test that hits launch() by mistake runs nothing */
	cfg = config_load("examples/config.conf");
	int p[2];
	if (!cfg || pipe2(p, O_NONBLOCK) < 0)
		return 1;
	pipe_rd = p[0];
	out.fd = p[1];
	engine_init(&eng, cfg, &out);
	laptop = make_dev("AT Translated Set 2 keyboard");
	apple = make_dev("Apple Inc. Magic Keyboard");
	dev = laptop;
	engine_set_app(&eng, "firefox");

	/* ---- modmap */
	expect("capslock -> leftctrl", "+capslock -capslock", "leftctrl:1 leftctrl:0");
	expect("rightctrl tap is rightctrl", "+rightctrl ~100 -rightctrl", "rightctrl:1 rightctrl:0");
	expect("rightctrl held 400ms is still a tap", "+rightctrl ~400 -rightctrl", "rightctrl:1 rightctrl:0");
	expect("rightctrl held alone 500ms -> capslock", "+rightctrl =rightctrl ~550 -rightctrl", "capslock:1 capslock:0");
	expect("rightctrl with another key is Ctrl at once", "+rightctrl +t -t -rightctrl",
	       "rightctrl:1 t:1 t:0 rightctrl:0");
	expect("rightctrl-b runs the C-b binding", "+rightctrl +b =b -b -rightctrl",
	       "rightctrl:1 rightctrl:0 left:1 left:0 rightctrl:1 rightctrl:0 left:1 left:0 rightctrl:1 rightctrl:0");
	expect("rightctrl tap under Super is Super+Ctrl, not a lone Super", "+leftalt +rightctrl ~100 -rightctrl -leftalt",
	       "leftmeta:1 rightctrl:1 rightctrl:0 leftmeta:0");
	expect("leftmeta -> leftalt (non-Apple)", "+leftmeta -leftmeta", "leftalt:1 leftalt:0");
	expect("rightalt untouched on non-Apple", "+rightalt -rightalt", "rightalt:1 rightalt:0");
	expect("Apple: rightalt held alone 500ms -> capslock", "@apple +rightalt ~550 -rightalt", "capslock:1 capslock:0");
	expect("Apple: rightalt with another key is Ctrl", "+rightalt +t -t -rightalt", "rightctrl:1 t:1 t:0 rightctrl:0");
	expect("Apple: leftmeta stays leftmeta", "+leftmeta -leftmeta", "leftmeta:1 leftmeta:0");
	expect("Apple: leftalt stays leftalt", "+leftalt -leftalt @laptop", "leftalt:1 leftalt:0");

	/* ---- several physical keys for one key */
	expect("capslock + leftctrl held together: one Ctrl", "+capslock +leftctrl -capslock -leftctrl",
	       "leftctrl:1 leftctrl:0");
	expect("same key on two keyboards", "@laptop +a @apple +a @laptop -a @apple -a @laptop", "a:1 a:0");
	expect("leftmeta on both keyboards, mapped differently: nothing stuck",
	       "@apple +leftmeta @laptop +leftmeta @apple -leftmeta @laptop -leftmeta",
	       "leftmeta:1 leftalt:1 leftmeta:0 leftalt:0");

	/* ---- Super (physical leftalt) and the app switcher */
	expect("Super-c -> C-c without triggering the overview", "+leftalt +c -c -leftalt",
	       "leftmeta:1 leftctrl:1 leftmeta:0 c:1 c:0 leftmeta:1 leftctrl:0 leftmeta:0");
	expect("Super-5 -> M-5 (Super-{1..9})", "+leftalt +5 -5 -leftalt",
	       "leftmeta:1 leftalt:1 leftmeta:0 5:1 5:0 leftmeta:1 leftalt:0 leftmeta:0");
	expect("Super-minus -> C-minus (Super-{w,...})", "+leftalt +minus -minus -leftalt",
	       "leftmeta:1 leftctrl:1 leftmeta:0 minus:1 minus:0 leftmeta:1 leftctrl:0 leftmeta:0");
	expect("app switcher: Super-tab, Super-grave; Super-esc passes through (cancels in GNOME)",
	       "+leftalt +tab -tab +grave -grave +esc -esc -leftalt",
	       "leftmeta:1 tab:1 tab:0 leftshift:1 tab:1 tab:0 leftshift:0 esc:1 esc:0 leftmeta:0");
	check("mode back to default", !strcmp(eng.mode, "default"));
	run("+leftalt +tab -tab");
	check("Super-tab enters app_switcher", !strcmp(eng.mode, "app_switcher"));
	expect("releasing Super ends the mode", "-leftalt", "leftmeta:0");
	check("mode is default after release", !strcmp(eng.mode, "default"));
	expect("holding Super-tab keeps switching", "+leftalt +tab =tab -tab -leftalt",
	       "leftmeta:1 tab:1 tab:0 tab:1 tab:0 leftmeta:0");
	expect("Super let go first: Tab's autorepeat stops switching", "+leftalt +tab =tab -leftalt =tab =tab -tab",
	       "leftmeta:1 tab:1 tab:0 tab:1 tab:0 leftmeta:0");
	check("...and the mode doesn't get stuck", !strcmp(eng.mode, "default"));
	expect("Super-grave inactive outside app_switcher", "+leftalt +grave -grave -leftalt",
	       "leftmeta:1 grave:1 grave:0 leftmeta:0");

	/* ---- Emacs keymap */
	expect("C-b -> left", "+capslock +b -b -capslock", "leftctrl:1 leftctrl:0 left:1 left:0 leftctrl:1 leftctrl:0");
	expect("key repeat repeats the mapping", "+capslock +b =b -b -capslock",
	       "leftctrl:1 leftctrl:0 left:1 left:0 leftctrl:1 leftctrl:0 left:1 left:0 leftctrl:1 leftctrl:0");
	expect("exact match: C-Shift-b passes through", "+capslock +leftshift +b -b -leftshift -capslock",
	       "leftctrl:1 leftshift:1 b:1 b:0 leftshift:0 leftctrl:0");
	expect("M-b (physical leftmeta) -> C-left", "+leftmeta +b -b -leftmeta",
	       "leftalt:1 leftctrl:1 leftalt:0 left:1 left:0 leftalt:1 leftctrl:0 leftalt:0");
	expect("C-m -> enter (C-{m,j})", "+capslock +m -m -capslock",
	       "leftctrl:1 leftctrl:0 enter:1 enter:0 leftctrl:1 leftctrl:0");
	expect("C-o -> enter, left", "+capslock +o -o -capslock",
	       "leftctrl:1 leftctrl:0 enter:1 enter:0 left:1 left:0 leftctrl:1 leftctrl:0");
	expect("C-k -> Shift-end, C-x", "+capslock +k -k -capslock",
	       "leftctrl:1 leftshift:1 leftctrl:0 end:1 end:0 leftctrl:1 leftshift:0 x:1 x:0 leftctrl:0");
	expect("mark: C-space, C-f selects, C-g cancels", "+capslock +space -space +f -f +g -g +f -f -capslock",
	       "leftctrl:1 leftshift:1 leftctrl:0 right:1 right:0 leftctrl:1 leftshift:0 leftctrl:0 esc:1 esc:0 "
	       "leftctrl:1 leftctrl:0 right:1 right:0 leftctrl:1 leftctrl:0");
	expect("mark: plain up selects", "+capslock +space -space -capslock +up -up +esc -esc",
	       "leftctrl:1 leftctrl:0 leftshift:1 up:1 up:0 leftshift:0 esc:1 esc:0");
	expect("mark cleared by esc", "+up -up", "up:1 up:0");
	expect("C-x C-s", "+capslock +x -x +s -s -capslock", "leftctrl:1 s:1 s:0 leftctrl:0");
	expect("C-x h", "+capslock +x -x -capslock +h -h",
	       "leftctrl:1 leftctrl:0 leftctrl:1 home:1 home:0 a:1 a:0 leftctrl:0");
	check("C-x h sets the mark", eng.mark);
	expect("C-x u", "+capslock +x -x -capslock +u -u",
	       "leftctrl:1 leftctrl:0 leftctrl:1 z:1 z:0 leftctrl:0");
	check("C-x u clears the mark", !eng.mark);
	expect("C-x then an unbound key types it", "+capslock +x -x -capslock +q -q",
	       "leftctrl:1 leftctrl:0 q:1 q:0");

	/* ---- switching windows */
	run("+capslock +x -x -capslock");
	engine_set_app(&eng, "org.gnome.TextEditor");
	expect("a window switch cancels a half-typed C-x", "+h -h", "h:1 h:0");
	run("+capslock +space -space -capslock");
	engine_set_app(&eng, "firefox");
	expect("a window switch clears the mark", "+right -right", "right:1 right:0");

	/* ---- application filters */
	engine_set_app(&eng, "kitty");
	expect("kitty: Emacs keymap disabled", "+capslock +b -b -capslock", "leftctrl:1 b:1 b:0 leftctrl:0");
	expect("kitty: Rime C-backslash -> Super-backslash", "+capslock +backslash -backslash -capslock",
	       "leftctrl:1 leftmeta:1 leftctrl:0 backslash:1 backslash:0 leftctrl:1 leftmeta:0 leftctrl:0");
	expect("kitty: Mac keymap disabled", "+leftalt +c -c -leftalt", "leftmeta:1 c:1 c:0 leftmeta:0");
	engine_set_app(&eng, "Emacs");
	expect("Emacs (X11 class): Emacs keymap disabled", "+capslock +f -f -capslock", "leftctrl:1 f:1 f:0 leftctrl:0");
	engine_set_app(&eng, "emacs");
	expect("emacs (Wayland app_id): Mac keymap disabled", "+leftalt +c -c -leftalt", "leftmeta:1 c:1 c:0 leftmeta:0");
	engine_set_app(&eng, "firefox");
	expect("firefox: Rime inactive", "+capslock +backslash -backslash -capslock",
	       "leftctrl:1 backslash:1 backslash:0 leftctrl:0");

	/* ---- batched writes: the whole combo is one write(), one SYN per key */
	{
		struct input_event ev[64];
		run("+capslock");
		drain();
		run("+b"); /* C-b -> left */
		ssize_t before = read(pipe_rd, ev, sizeof ev);
		check("nothing written before flush", before < 0 && errno == EAGAIN);
		output_flush(&out);
		ssize_t n = read(pipe_rd, ev, sizeof ev);
		static const struct { uint16_t c; int v; } want[] = {
			{ KEY_LEFTCTRL, 0 }, { KEY_LEFT, 1 }, { KEY_LEFT, 0 }, { KEY_LEFTCTRL, 1 } };
		bool ok = n == 8 * (ssize_t)sizeof *ev;
		for (int i = 0; ok && i < 4; i++)
			ok = ev[2 * i].type == EV_KEY && ev[2 * i].code == want[i].c && ev[2 * i].value == want[i].v &&
			     ev[2 * i + 1].type == EV_SYN && ev[2 * i + 1].code == SYN_REPORT;
		check("C-b -> left arrives as one write", ok);
		run("-b -capslock");
		drain();
	}

	/* ---- small configs of their own */
	struct config *c2 = use("[keymap]\nSuper-x = esc\n");
	expect("Super-x -> esc: no lone Super press/release", "+leftmeta +x -x -leftmeta",
	       "leftmeta:1 leftctrl:1 leftctrl:0 leftmeta:0 esc:1 esc:0 leftmeta:1 leftctrl:1 leftctrl:0 leftmeta:0");
	expect("a real Super tap still goes through", "+leftmeta -leftmeta", "leftmeta:1 leftmeta:0");
	config_free(c2);
	c2 = use("[modmap]\nrightctrl = hold(capslock, 300)\n");
	expect("hold() without a tap key: a tap does nothing", "+rightctrl ~100 -rightctrl", "");
	expect("...other keys don't interrupt it", "+rightctrl +a -a ~350 -rightctrl", "a:1 a:0 capslock:1 capslock:0");
	expect("...and a tap under Super doesn't leave Super tapped alone", "+leftmeta +rightctrl ~100 -rightctrl -leftmeta",
	       "leftmeta:1 leftctrl:1 leftctrl:0 leftmeta:0");
	config_free(c2);
	c2 = use("[keymap]\nM-x = mode(foo)\nSuper-k c = x\n");
	expect("a binding that types nothing doesn't leave Alt tapped alone", "+leftalt +x -x -leftalt",
	       "leftalt:1 leftctrl:1 leftctrl:0 leftalt:0");
	expect("nor does a sequence's first key leave Super tapped alone", "+leftmeta +k -k -leftmeta",
	       "leftmeta:1 leftctrl:1 leftctrl:0 leftmeta:0");
	config_free(c2);
	c2 = use("[keymap]\nf12 = mode(vim)\n");
	run("+f12 -f12 +leftctrl -leftctrl");
	check("a mode entered without modifiers stays", !strcmp(eng.mode, "vim"));
	config_free(c2);
	c2 = use("[keymap]\n{1..3} = a\nC-x C-r t = b\n");
	check("{1..3} makes three bindings, C-x C-r t nests",
	      c2 && c2->key[KEY_1].nb == 1 && c2->key[KEY_2].nb == 1 && c2->key[KEY_3].nb == 1 &&
		      c2->key[KEY_X].nb == 1 && c2->key[KEY_X].b[0].nsub == 1 && c2->key[KEY_X].b[0].sub[0].nsub == 1);
	expect("three-key sequence", "+leftctrl +x -x +r -r -leftctrl +t -t",
	       "leftctrl:1 leftctrl:0 b:1 b:0");
	config_free(c2);

	/* 69 sections that bind a for app "x", then one for every app: the masks
	 * are arrays of 64-bit words, so this crosses into the second word */
	static char many[(MAX_SECTIONS + 1) * 32];
	size_t len = 0;
	for (int i = 0; i < 69; i++)
		len += (size_t)sprintf(many + len, "[keymap]\n@app = x\na = b\n");
	sprintf(many + len, "[keymap]\na = c\n");
	c2 = use(many);
	expect("section 70 applies when the first 69 don't", "+a -a", "c:1 c:0");
	engine_set_app(&eng, "x");
	expect("the first section that applies wins", "+a -a", "b:1 b:0");
	config_free(c2);
	for (len = 0; len < MAX_SECTIONS * 9;)
		len += (size_t)sprintf(many + len, "[keymap]\n");
	check("accepts 1024 sections", (c2 = config_parse(many, "t")) != NULL);
	config_free(c2);
	strcat(many, "[keymap]\n");
	check("rejects 1025 sections", rejected(many));

	/* ---- config errors */
	check("kernel alias key names: screenlock = coffee", key_from_name("screenlock") == KEY_COFFEE &&
							  !strcmp(key_name(KEY_COFFEE), "coffee"));
	check("rejects unknown key", rejected("[keymap]\nC-foo = left\n"));
	check("rejects combo in modmap", rejected("[modmap]\na = C-b\n"));
	check("rejects hold() without a time", rejected("[modmap]\na = hold(b)\n"));
	check("rejects hold() with four arguments", rejected("[modmap]\na = hold(b, 100, c, d)\n"));
	check("rejects unknown action", rejected("[keymap]\nC-a = type(x)\n"));
	check("rejects entry outside a section", rejected("a = b\n"));
	check("rejects [prefix] sections", rejected("[prefix C-x]\nh = a\n"));
	check("rejects a combo that is also a sequence start", rejected("[keymap]\nC-x = left\nC-x h = a\n"));
	check("rejects a sequence start that is also a combo", rejected("[keymap]\nC-x h = a\nC-x = left\n"));
	check("rejects a sequence bound twice", rejected("[keymap]\nC-x h = a\nC-x h = b\n"));
	check("rejects a missing '}'", rejected("[keymap]\nC-{a,b = x\n"));
	check("rejects two {...} on one line", rejected("[keymap]\nC-{a,b}-{c,d} = x\n"));
	check("rejects undefined list", rejected("[keymap]\n@app = $nope\n"));
	check("rejects a list defined twice", rejected("[global]\n$a = x\n$a = y\n"));
	struct config *lc = config_parse("[global]\n$l = a, b\n[keymap]\n@not_app = x, $l\n", "t");
	check("expands $lists", lc && lc->sec[0].not_app.n == 3 && !strcmp(lc->sec[0].not_app.v[2], "b"));
	config_free(lc);
	lc = config_parse("[global]\n$a = x\n$b = $a, y\n[keymap]\n@app = $b\n", "t");
	check("a list can use an earlier list", lc && lc->sec[0].app.n == 2 && !strcmp(lc->sec[0].app.v[0], "x"));
	config_free(lc);

	output_close(&out);
	close(pipe_rd);
	config_free(cfg);
	free(laptop);
	free(apple);
	printf("\n%d/%d passed\n", total - fails, total);
	return fails ? 1 : 0;
}
