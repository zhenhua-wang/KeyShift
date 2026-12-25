// KeyShift GNOME Shell extension
//
// Tells the KeyShift daemon which application is focused (WM_CLASS for X11
// windows, app_id for Wayland windows) by calling
// org.keyshift.Daemon.SetActiveWindow(s) on the session bus. Updates are sent
// on focus changes, and again whenever the daemon (re)appears on the bus.

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const BUS_NAME = 'org.keyshift.Daemon';
const OBJECT_PATH = '/org/keyshift/Daemon';
const INTERFACE = 'org.keyshift.Daemon';

export default class KeyShiftExtension extends Extension {
    enable() {
        this._present = false;
        this._last = null;
        this._focusId = global.display.connect('notify::focus-window', () => this._send());
        this._watchId = Gio.bus_watch_name(Gio.BusType.SESSION, BUS_NAME,
            Gio.BusNameWatcherFlags.NONE,
            () => {
                this._present = true;
                this._last = null;
                this._send();
            },
            () => {
                this._present = false;
            });
    }

    disable() {
        global.display.disconnect(this._focusId);
        Gio.bus_unwatch_name(this._watchId);
        this._focusId = 0;
        this._watchId = 0;
        this._present = false;
    }

    _send() {
        if (!this._present)
            return;
        const w = global.display.focus_window;
        const app = w ? (w.get_wm_class() || w.get_gtk_application_id() || '') : '';
        if (app === this._last)
            return;
        this._last = app;
        Gio.DBus.session.call(BUS_NAME, OBJECT_PATH, INTERFACE, 'SetActiveWindow',
            new GLib.Variant('(s)', [app]), null,
            Gio.DBusCallFlags.NO_AUTO_START, 1000, null, null);
    }
}
