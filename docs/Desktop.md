# The desktop

The module draws a desktop on HDMI: the Flipper's screen, a file manager for its SD card, and its
apps. A computer on the module's USB-C port can show the same picture in a window and lend it a
keyboard and mouse, with either of

- [flipware-fw.dev/vgm](https://flipware-fw.dev/vgm/) in Chrome, Edge or another browser with WebSerial
- [`scripts/vgm_display.py`](https://github.com/calvingunther66/Flipware/blob/dev/scripts/vgm_display.py)
  from Flipware, on Linux, macOS and Windows

Without a computer the module shows the Flipper's screen alone, as its stock firmware does. The
desktop comes up when a computer opens the display port; *Start with* in the settings changes that.

While the Flipper is locked with a PIN, there is its screen and nothing else.

## Keys

| Key | |
|---|---|
| Tab, Shift+Tab | next window: Flipper, Files, Apps, the Flipper's screen alone |
| **On the Flipper** | |
| arrows, Enter, Esc | its buttons; with Shift a long press |
| characters, Backspace | go into its text fields (needs Flipware on the Flipper) |
| **In Files** | |
| Enter | open the folder, or the file in its app |
| Shift+Enter | menu: open, rename, delete, put under Apps, new folder |
| Backspace | the folder above |
| Left, Right | a page up or down; Up on the first entry goes to the last |
| Space | large list and back |
| other characters | go to the first file that starts with them |

Mouse: a click selects, another click on the same thing opens it, the right button is the menu. On
the Flipper's screen, the left button is OK, the right one Back, the middle one a long OK, and the
wheel Up and Down. A click on the title of the active Flipper or Files window enlarges it.

## Settings

The last tile under Apps. They are kept on the Flipper's SD card, in
`/ext/apps_data/vgm_desktop/desktop.cfg`.

| | |
|---|---|
| Colours | *Flipper*: what the Flipper sends, set there under Flipware > Misc > VGM Options; or a fixed one |
| Clock | 24 or 12 hours |
| Start with | *Auto*, *Desktop*, or *Flipper screen* |
| Files that start with a dot | shown or hidden |
| Mouse on the Flipper's screen | whether clicks there press its buttons |
| Apps, place 1 to 6 | Left and Right choose an app; any file goes there from its menu |

## For developers

- `app/desktop/desktop.c` draws, from `desktop_state_t` alone; `desktop_task.c` owns that state.
- A folder can have thousands of entries. `desktop_files.c` keeps 64 neighbours of the sorted folder
  and lists it again as you move; names are never cut short, so that no operation hits another file.
- The Flipper's `rename` replaces a file that has the new name, so the desktop asks for that name first.
- `desktop_view.h` lets another part of the firmware take over the picture and the input.
- The display port's protocol is in Flipware's
  [VgmUsbDisplay.md](https://github.com/calvingunther66/Flipware/blob/dev/documentation/VgmUsbDisplay.md).
