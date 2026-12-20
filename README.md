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

Every NC1020 key is on the PC key with the same label:

| Key | NC1020 |
|---|---|
| Arrows, Page Up / Page Down | same |
| Enter | 输入 (confirm) |
| Esc | 跳出 (back) |
| F1–F4 | F1–F4 (飞行, ..., menu) |
| A–Z, 0, `.`, `=` | same |
| Tab, Shift, Caps Lock | 求助, Shift, Caps Lock |
| Home / End | main screen / 应用程序 |
| Ctrl+P | power |

Frontend commands use Ctrl (Cmd also works on macOS), so they never reach the machine:

| Key | Emulator |
|---|---|
| `/` (`?`) | key help (pauses the game; any key closes it) |
| `` ` `` (hold) | fast-forward |
| 1–9 | pick the save slot (shows when it was saved) |
| Ctrl+S | save to the slot |
| Ctrl+L | load the slot |
| Ctrl+Z | undo the last load or restart (press again to redo) |
| Ctrl+R | restart straight into the game |
| Ctrl+T | next LCD color theme |
| Ctrl+G | pixel grid on/off (shown when each LCD pixel is at least 3x3) |
| Ctrl+B | sound on/off |
| F11 / Alt+Enter / Ctrl+F | fullscreen |
| Ctrl+Q or closing the window | save and quit |

Gamepads: D-pad or left stick = arrows, A/B = 输入/跳出, X/Y = F1/F4, Start/Back = main screen/应用程序,
shoulders = page up/down, right trigger = fast-forward, Guide = key help.

Bindings are tables at the top of `main.cpp`.

### Saves

The running machine lives in `nc1020.sts` + `nc1020.fls` and is written on quit and about a
second after the game's own 存档. Save slots are extra snapshots in `slots/slotN.sts` +
`slots/slotN.fls`. Before a load or restart the running machine is copied to `slots/slotundo.*`,
which is what Ctrl+Z goes back to.

### Sound

The beeper (bit 7 of I/O port `$18`, toggled by the OS in timed loops) is emulated: key clicks
and the game's sound effects play. It is silent while fast-forwarding.

### Display

Saves, loads and autosaves are confirmed by a short message at the bottom of the window.
The window opens at the largest whole-number scale that fits about 60% of the screen
(`--scale N` overrides it) and keeps LCD pixels square at any size. Theme, pixel grid, sound,
the current slot and fullscreen are remembered in `settings.ini` in the per-user preference
directory (`~/Library/Application Support/nc1020/NC1020/` on macOS).

## Tests

```sh
make test
```

This runs Klaus Dormann's 6502 functional test against the CPU core (downloaded on first use)
and a scripted boot-and-play session whose LCD hashes must match `tests/regress.expected`.
`tools/headless.cpp` is the script-driven, UI-less driver used for that; see the comment at its top.

The project is already fully functional and I have no plan to add additional features.

With that said, PRs are very welcomed --- if you have great new features implemented, feel free to let me know and I'll be happy to merge your code.



Tips: 

1. You can also install it on your PC, and mount your GameShell as sshfs/NFS/samba drive so you can access the flash and state files on both machines. Hold `` ` `` to fast-forward when you 打坐.

2. The game's own 存档 works: it writes GMUDSAVEFILE to the emulated flash, and the frontend
   writes flash and state to disk about a second after the game stops writing flash (and again on quit),
   so an in-game save survives a crash or power-off. Keep `nc1020.fls` and `nc1020.sts` together:
   the OS caches filesystem pointers in RAM, so restoring a state file next to a different flash file
   makes the next 存档 report 存档失败. Save slots always store both files as a pair.

3. You can slightly modify the code to enable key bindings to do `git commit` and `git reset` for the flash and state files, so you can save your playing history and quickly jump among all previous stages.

![GameShell running NC1020](/GameShell.png?raw=true)
