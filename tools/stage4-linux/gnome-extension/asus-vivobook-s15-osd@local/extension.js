import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const DISPLAY_STATE = '/run/asus-s5507-display-brightness';
const KEYBOARD_STATE = '/run/asus-s5507-keyboard-backlight';

function readInteger(path) {
    try {
        const [, bytes] = GLib.file_get_contents(path);
        const text = Array.from(bytes, byte => String.fromCharCode(byte)).join('').trim();
        const value = Number.parseInt(text, 10);
        return Number.isFinite(value) ? value : null;
    } catch {
        return null;
    }
}

export default class AsusVivobookS15OSD extends Extension {
    enable() {
        this._monitors = [];
        this._timers = {};
        this._watch(DISPLAY_STATE, 'display');
        this._watch(KEYBOARD_STATE, 'keyboard');
    }

    disable() {
        for (const {monitor, id} of this._monitors)
            monitor.disconnect(id);
        this._monitors = [];

        for (const id of Object.values(this._timers))
            GLib.source_remove(id);
        this._timers = {};
    }

    _watch(path, kind) {
        const file = Gio.File.new_for_path(path);
        const monitor = file.monitor_file(Gio.FileMonitorFlags.NONE, null);
        const id = monitor.connect('changed', () => this._queue(kind));
        this._monitors.push({monitor, id});
    }

    _queue(kind) {
        if (this._timers[kind])
            return;
        this._timers[kind] = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 80, () => {
            delete this._timers[kind];
            this._show(kind);
            return GLib.SOURCE_REMOVE;
        });
    }

    _show(kind) {
        const manager = Main.osdWindowManager;
        if (!manager)
            return;
        const show = manager.showOne ?? manager.show;
        const monitorIndex = Main.layoutManager.primaryIndex;

        if (kind === 'display') {
            const percentage = readInteger(DISPLAY_STATE);
            if (percentage === null)
                return;
            const level = Math.max(0, Math.min(100, percentage)) / 100;
            show.call(manager, monitorIndex,
                Gio.Icon.new_for_string('display-brightness-symbolic'),
                `亮度 ${Math.max(0, Math.min(100, percentage))}%`, level);
            return;
        }

        const level = readInteger(KEYBOARD_STATE);
        if (level === null || level < 0 || level > 3)
            return;
        show.call(manager, monitorIndex,
            Gio.Icon.new_for_string('input-keyboard-symbolic'),
            level === 0 ? '键盘背光 关闭' : `键盘背光 ${level}/3`, level / 3);
    }
}
