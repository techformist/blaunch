# BLaunch Agent Instructions

Keyboard-first Windows tray launcher and text expander built on **Blood (`0.0.25`)**.

- **Blood language docs:** consult the installed Blood skill (`C:\dev\prg\blood\share\blood\skill\SKILL.md`) and `blood guide` (`std`, `packages`, `ffi`, `ui`, `traps`). Do not duplicate Blood syntax/API rules here.
- **Boundary:** UI (`pkg/ui`), logic, validation, parsing, 1P plugins, atomic FS, zip extraction (`pkg/zip`), and the 3P stdio runner (`std.sys.spawn_io` / `IoChild`) live in `src/*.blood`. `native/{host,store,plugins,os_bridge}.c` holds only Windows OS shims Blood lacks (tray icon, global hotkeys, `WH_KEYBOARD_LL` + `SendInput`, Named Pipe IPC, `FOLDERID_AppsFolder` COM & shell icons, `EnumWindows`, power/autostart/`ShellExecuteW`, clipboard, `GetLocalTime`, GitHub HTTPS download, and file/folder/zip pickers while `ui.desktop` is blocked on Blood `0.0.25` Windows).
- **FFI sync:** mirror every `@export` / `extern service` symbol in `package.blood` (`ffi.symbols`), `native/blaunch.h`, and `docs/architecture.md`.
- **Security:** 1P plugins are compiled in Blood; 3P plugins always run out-of-process via JSON-RPC over stdio (never load 3P DLLs). Keep atomic UTF-8 config writes and zip-slip validation intact.
- **Verify:** run `blood check`, `blood lint`, `blood test`, and `.\scripts\build.ps1 -Verify` (plus `.\scripts\test-desktop.ps1` in an interactive desktop session).
- **Git:** never commit `.blood/`, `build/`, or compiled binaries.
