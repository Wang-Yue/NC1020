# NC1020

A 文曲星 Simulator that you can play 黄金英雄坛说. 

This is a cross platform port where SDL3 is the only dependency.

## Build and run

```sh
brew install sdl3        # or your platform's SDL3 package
make
./nc1020                 # options: --scale N, --data DIR
```

`obj_lu.bin` and `nc1020.fls` must be in the current directory (or in `--data DIR`).

On first start (no `nc1020.sts` yet) the emulator boots straight into 黄金英雄坛说.
On later starts it resumes the saved state.

## Keys

| Key | NC1020 |
|---|---|
| Arrows | arrows |
| J / Enter | 输入 (confirm) |
| K / Esc | 跳出 (back) |
| U | F1 (飞行) |
| I | F4 (menu) |
| Space | 应用程序 |
| Keypad Enter | main screen |
| Y / 0 | X / Y |
| H / L | Page Up / Page Down |
| F12 | power (Esc used to be power; it is now back, so it can't switch the machine off by accident) |

| Key | Emulator |
|---|---|
| F1 | key help (pauses the game; any key closes it) |
| Tab (hold) | fast-forward |
| F2 | save state (RAM + flash) |
| F3 | next LCD color theme |
| F4 | load state |
| F5 | restart straight into the game (the previous state is backed up to `nc1020.sts.bak`) |
| F6 | pixel grid on/off (shown when each LCD pixel is at least 3x3) |
| F11 / Alt+Enter | fullscreen |
| Backspace | save and quit |

Gamepads work too: D-pad, A/B = confirm/back, X/Y = 飞行/menu, Start/Back = main screen/应用程序,
shoulders = page up/down, right trigger = fast-forward, Guide = key help.

Saves, loads and autosaves are confirmed by a short message at the bottom of the window.
The window opens at the largest whole-number scale that fits about 60% of the screen
(`--scale N` overrides it) and keeps LCD pixels square at any size. Theme, pixel grid and
fullscreen are remembered in `settings.ini` in the per-user preference directory
(`~/Library/Application Support/nc1020/NC1020/` on macOS).

Bindings are tables at the top of `main.cpp`.

## Tests

```sh
make test
```

This runs Klaus Dormann's 6502 functional test against the CPU core (downloaded on first use)
and a scripted boot-and-play session whose LCD hashes must match `tests/regress.expected`.
`tools/headless.cpp` is the script-driven, UI-less driver used for that; see the comment at its top.

This keybinding is optimized for the GameShell console offered from ClockworkPi.

The project is already fully functional and I have no plan to add additional features.

With that said, PRs are very welcomed --- if you have great new features implemented, feel free to let me know and I'll be happy to merge your code.



Tips: 

1. You can also install it on your PC, and mount your GameShell as sshfs/NFS/samba drive so you can access the flash and state files on both machines. Hold Tab to fast-forward when you 打坐.

2. The game's own 存档 works: it writes GMUDSAVEFILE to the emulated flash, and the frontend
   writes flash and state to disk about a second after the game stops writing flash (and again on quit),
   so an in-game save survives a crash or power-off. Keep `nc1020.fls` and `nc1020.sts` together:
   the OS caches filesystem pointers in RAM, so restoring a state file next to a different flash file
   makes the next 存档 report 存档失败. F2/F4 save and load both files as a pair.

3. You can slightly modify the code to enable key bindings to do `git commit` and `git reset` for the flash and state files, so you can save your playing history and quickly jump among all previous stages.

![GameShell running NC1020](/GameShell.png?raw=true)
