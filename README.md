# KeyShift

English | [简体中文](README.zh-CN.md)

A key remapping daemon for Linux, written in C, for X11 and Wayland (GNOME / KDE / wlroots).

Based on [xremap](https://github.com/xremap/xremap), rewritten in C with vibe coding, then optimized and trimmed down.

## Features

| Feature | Syntax |
|---|---|
| Remap one key to another | `capslock = leftctrl` |
| Takes effect only when held alone for N ms; a tap does nothing; other keys don't interrupt it | `rightctrl = hold(capslock, 500)` |
| Same, but a tap, or pressing it with another key, gives another key (at once) | `rightctrl = hold(capslock, 500, rightctrl)` |
| Combo → combo / several keys (modifiers must match exactly) | `C-k = Shift-end, C-x` |
| Key sequences | `C-x C-s = C-s` |
| Several bindings in one line | `Super-{w,t,n} = C-{}`, `Super-{1..9} = M-{}` |
| Emacs mark selection | `with_mark(C-left)`, `set_mark(true)` / `set_mark(false)` |
| Modes (entered while holding a modifier, left on release, like Alt-Tab) | `mode(app_switcher)` with `@mode = app_switcher` |
| Run a command | `launch(gnome-session-quit)` |
| Filter by app / device | `@app`, `@not_app`, `@device`, `@not_device` |
| Named lists (apps or devices) | `[global] $terminals = kitty`, then `@not_app = $emacs, $terminals` in a filter |
| Delay between output keys | `[global] key_delay = 20` |

Also: hot-plugged keyboards are grabbed automatically (except devices that also have a mouse or touchpad, since only keys are forwarded);
the Caps/Num Lock LEDs follow the system state; briefly releasing Super/Alt doesn't pop up the GNOME overview or an app menu.

See [`examples/config.conf`](examples/config.conf) for a complete config, converted from the original xremap `keymap.yml`.

## Config syntax

```ini
[global]
key_delay = 0                   # optional
$list = value, ...              # optional: a named list, written $list in filters

[modmap NAME]                   # single-key mappings, applied before keymaps
@device = device name, ...      # optional
@not_device = device name, ...
key = key | hold(key, ms[, key])

[keymap NAME]                   # in file order; the first matching section wins
@app = app, ...                 # optional: X11 WM_CLASS / Wayland app_id, exact match
@not_app = app, ...
@mode = mode, ...
combo [combo ...] = action, action, ...
```

- **Combos**: `C-` (Ctrl), `Shift-`/`S-`, `M-`/`Alt-`, `Super-`/`W-` plus a key name. Modifiers must match exactly.
- **Key sequences**: several space-separated combos on the left, e.g. `C-x C-s`. After `C-x`, the next key is looked up in the sequence first, and handled as a normal key if not found; switching apps cancels it.
- **`{...}`**: `{a,b,c}` or `{1..9}` on the left expands into one line per item, and `{}` on the right becomes that item. One group per line.
- **Key names**: lowercase kernel `KEY_*` names, e.g. `esc`, `grave`, `leftbrace`, `comma`, `dot`, `ro`, `f3`.
- **Actions**: a combo, `with_mark(combo)`, `set_mark(true|false)`, `mode(name)`, `launch(command)`. Holding a key repeats its action (until a modifier of the combo is released), except `launch`.
- **Modes**: the mode starts as `default`. A mode entered while holding modifiers returns to `default` once all modifiers are released; a mode entered without modifiers stays.
- **Mark**: cleared when switching apps.

## Build and install

```sh
make                       # optional dependencies are detected: libxcb (X11), wayland-client (wlroots), libsystemd (D-Bus)
make test                  # engine tests with examples/config.conf
sudo make install          # binary, systemd user service, udev rule, libinput quirk
sudo usermod -aG input "$USER"   # needed to read keyboards and create the virtual keyboard; log in again
mkdir -p ~/.config/keyshift && cp examples/config.conf ~/.config/keyshift/config.conf
keyshift -C
pkill xremap               # can't run together with xremap
systemctl --user enable --now keyshift
```

- **GNOME / KDE Wayland**: X11 apps (through Xwayland) work directly, like xremap's X11 build;
  native Wayland windows show up with an empty name. To recognize all apps: on GNOME install the bundled extension
  (`make install-gnome-extension`, then log out and back in); on KDE the KWin script is loaded automatically.
- **X11 and wlroots**: work directly.

## Command line

```
keyshift [CONFIG]     run (default ~/.config/keyshift/config.conf)
keyshift -C [CONFIG]  check the config
keyshift -v           debug log, shows the app name currently detected (for @app)
keyshift -d NAME      only grab the device with this name
```

Only one keyshift can run at a time (a second one says it's already running and exits).

After changing the config, run `systemctl --user restart keyshift`.
