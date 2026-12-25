# KeyShift

[English](README.md) | 简体中文

Linux 键盘改键守护进程，用 C 编写，支持 X11、Wayland（GNOME / KDE / wlroots）。

基于 [xremap](https://github.com/xremap/xremap)，用 vibe coding 以 C 重写，并做了优化和精简。

## 功能

| 功能 | 写法 |
|---|---|
| 单键改单键 | `capslock = leftctrl` |
| 单独按住满 N 毫秒才生效，单击无动作，按其它键不打断 | `rightctrl = hold(capslock, 500)` |
| 同上，但单击或和其它键一起按时是另一个键（立即生效） | `rightctrl = hold(capslock, 500, rightctrl)` |
| 组合键 → 组合键 / 多个按键（精确匹配修饰键） | `C-k = Shift-end, C-x` |
| 按键序列 | `C-x C-s = C-s` |
| 一行写多个 | `Super-{w,t,n} = C-{}`、`Super-{1..9} = M-{}` |
| Emacs mark 选区 | `with_mark(C-left)`、`set_mark(true)` / `set_mark(false)` |
| 模式（按着修饰键进入的，松开即退出，类似 Alt-Tab） | `mode(app_switcher)` 加 `@mode = app_switcher` |
| 执行命令 | `launch(gnome-session-quit)` |
| 按应用 / 设备过滤 | `@app`、`@not_app`、`@device`、`@not_device` |
| 命名名单（应用或设备） | `[global] $terminals = kitty`，过滤里写 `@not_app = $emacs, $terminals` |
| 输出按键延迟 | `[global] key_delay = 20` |

另外：键盘热插拔自动接管（同时带鼠标或触摸板的设备除外，因为只转发按键）；Caps/Num Lock 指示灯跟随系统状态；
临时松开 Super/Alt 时自动防止弹出 GNOME 概览或应用菜单。

完整配置见 [`examples/config.conf`](examples/config.conf)，它由原来的 xremap `keymap.yml` 转换而来。

## 配置语法

```ini
[global]
key_delay = 0                   # 可选
$名单 = 值, ...                 # 可选：命名名单，在过滤条件里写 $名单

[modmap 名称]                   # 单键映射，先于 keymap
@device = 设备名, ...           # 可选
@not_device = 设备名, ...
键 = 键 | hold(键, 毫秒[, 键])

[keymap 名称]                   # 按文件顺序，第一个匹配的 section 生效
@app = 应用, ...                # 可选：X11 的 WM_CLASS / Wayland 的 app_id，精确匹配
@not_app = 应用, ...
@mode = 模式, ...
组合键 [组合键 ...] = 动作, 动作, ...
```

- **组合键**：`C-`（Ctrl）、`Shift-`/`S-`、`M-`/`Alt-`、`Super-`/`W-` 加按键名。修饰键必须完全一致才匹配。
- **按键序列**：左边用空格分隔多个组合键，如 `C-x C-s`。按了 `C-x` 后，下一个键先在这个序列里找，找不到就按普通键处理；切换应用会取消。
- **`{...}`**：左边的 `{a,b,c}` 或 `{1..9}` 展开成多行，右边的 `{}` 换成对应的那一项。每行只能有一组。
- **按键名**：内核 `KEY_*` 的小写名，如 `esc`、`grave`、`leftbrace`、`comma`、`dot`、`ro`、`f3`。
- **动作**：组合键、`with_mark(组合键)`、`set_mark(true|false)`、`mode(名称)`、`launch(命令)`。按住不放时动作会重复（组合里的修饰键松开就停），`launch` 除外。
- **模式**：启动时为 `default`。按着修饰键时进入的模式，所有修饰键松开后自动回到 `default`；不按修饰键进入的模式一直保持。
- **mark**：切换应用时自动清除。

## 构建与安装

```sh
make                       # 可选依赖自动检测：libxcb（X11）、wayland-client（wlroots）、libsystemd（D-Bus）
make test                  # 用 examples/config.conf 跑引擎测试
sudo make install          # 二进制、systemd 用户服务、udev 规则、libinput quirk
sudo usermod -aG input "$USER"   # 读键盘、建虚拟键盘都要 input 组；重新登录后生效
mkdir -p ~/.config/keyshift && cp examples/config.conf ~/.config/keyshift/config.conf
keyshift -C
pkill xremap               # 不能和 xremap 同时运行
systemctl --user enable --now keyshift
```

- **GNOME / KDE Wayland**：X11 应用（经 Xwayland）直接可用，和 xremap 的 X11 版一样；
  原生 Wayland 窗口识别为空名字。要识别所有应用：GNOME 安装附带扩展
  （`make install-gnome-extension` 后注销重新登录），KDE 会自动加载 KWin 脚本。
- **X11 和 wlroots**：直接可用。

## 命令行

```
keyshift [CONFIG]     运行（默认 ~/.config/keyshift/config.conf）
keyshift -C [CONFIG]  检查配置
keyshift -v           调试日志，会显示当前识别到的应用名（用于填写 @app）
keyshift -d NAME      只接管这个名称的设备
```

同一时间只能运行一个 keyshift（第二个会提示已在运行并退出）。

修改配置后执行 `systemctl --user restart keyshift` 生效。
