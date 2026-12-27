# ghost-box

A flight recorder for GTA San Andreas and SA-MP: shows where every frame goes and explains hitches, hangs and crashes.
It only measures. It does not change the game, has no network access and sends nothing to the server.

## Features

- **Ctrl+F12**: panel with the last 10 seconds. Game logic, streaming, world, HUD, overlays, waiting for the GPU, pause.
- **Ctrl+F11**: 60-second measurement, one line in `measures.csv`. Use it before and after installing a mod.
- **Ctrl+F10**: what one frame costs the video card, by model and by the code that draws. Also taken by itself every 4 seconds
  (up to 100 times per game) while a frame waits for the video card longer than 10 ms.
- **Hitches**: frames over 33 ms and twice the usual time, with the module that was running.
- **Hangs** (5 s without a frame) and **crashes**: a text report with the likely module, call chain and the last 10 seconds.
- **Timeline**: a `.csv` row every 10 seconds with FPS, frame stages, memory, nearby cars and people, map position, the
  modules the processor was busy with and the load of the computer (game, its helpers, everything else; no program names). Shows when and where the FPS drops and whether memory keeps growing.
- If the game disappears without an error, the report is written at the next launch.

Reports are in Russian, in `Documents\GTA San Andreas User Files\ghost-box\<date>`. Reports older than 30 days are deleted.
The working file is `%LOCALAPPDATA%\ghost-box\recorder.bin`.
Of the keyboard only the time of the last Enter or Alt+F4 is kept, to recognise a normal exit.
Reports contain no chat, dialogs, nicknames, passwords or full paths.

## Install

Only for `gta_sa.exe` 1.0 US. Copy `ghost-box.asi` next to it (an ASI loader is required) and restart the game.
To uninstall, delete the file. If something goes wrong, see `ghost-box.log` next to the plugin.

## Build

Requires MinGW-w64 (`g++-mingw-w64-i686-posix` on Debian and Ubuntu). There are no third-party libraries.

```sh
sh build.sh       # build/ghost-box.asi
sh test/run.sh    # unit test and Direct3D 9 test game, needs 32-bit Wine, Mesa and Xvfb
```

## How it works

- Five call instructions inside the frame loop lead through a time mark and then to their previous target,
  including targets set by other plugins. One Direct3D 9 function is hooked, `Present`.
- For the object cost, the four drawing functions of the device and the `Render` slots of the game classes are
  redirected for a single frame and then restored. The video card is asked for time marks, nobody waits for the answer.
- The game thread writes frames to a memory-mapped file. Windows keeps it even if the process is killed.
- A second thread does the rest. It looks at the game thread's stack only while a frame is taking too long.
