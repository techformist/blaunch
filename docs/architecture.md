# BLaunch Architecture

BLaunch (`0.1.0`) is a **Blood-first** Windows tray launcher and text expander.
UI (`pkg/ui` over Direct3D 12 + DirectWrite), ranking, validation, parsing,
JSON/JSON-RPC codecs, atomic config writes, zip extraction (`pkg/zip`), the
out-of-process 3P stdio runner (`std.sys.spawn_io` / `IoChild`), CLI/IPC
parsing, and 1P plugin helpers live in **Blood (`src/*.blood`)**.

A shrinking **Win32 C shim (`native/*.c`)** holds only the Windows OS
integrations that Blood does not provide natively yet—plus legacy orchestration
code slated to move into Blood next.

## Blood vs C codebase snapshot

Measured across source files (excluding `.git`, `.blood`, `build`, scripts, and
markdown):

| Category | Files | Total lines | Non-empty lines | Share (total) |
| --- | ---: | ---: | ---: | ---: |
| **Blood (`.blood`)** — all | 33 | 10,956 | 10,330 | **58.8%** |
| — Production (`src/*.blood` + `package.blood`) | 20 | 9,494 | 9,051 | — |
| — Tests (`src/*_tests.blood`) | 13 | 1,462 | 1,279 | — |
| **C / H (`.c` + `.h`)** | 5 | 7,666 | 7,126 | **41.2%** |
| — [native/os_bridge.c](../native/os_bridge.c) | 1 | 3,044 | 2,846 | 16.3% |
| — [native/plugins.c](../native/plugins.c) | 1 | 2,502 | 2,302 | 13.4% |
| — [native/store.c](../native/store.c) | 1 | 1,293 | 1,209 | 6.9% |
| — [native/blaunch.h](../native/blaunch.h) | 1 | 502 | 472 | 2.7% |
| — [native/host.c](../native/host.c) | 1 | 325 | 297 | 1.7% |
| **Total (Blood + C/H)** | **38** | **18,622** | **17,456** | **100.0%** |

*(If also counting `scripts/*.ps1` (316 lines) and `scripts/*.py` (188 lines),
Blood is 57.3%, C/H is 40.1%, and scripts are 2.6%.)*

### High-level architecture

```mermaid
flowchart TB
    subgraph Blood["Blood (src/*.blood — 10,956 lines / 58.8%)"]
        UI["pkg/ui Windows (D3D12 + DirectWrite)\napp, palette_ui, settings_ui, manager_ui, ui_theme"]
        Logic["Pure Logic & Codecs\nmain, config, plugins, plugins_1p, plugin_runtime,\nthemes, hotkeys, cli_cmd, json_manifest"]
        IO["Blood Std / Package IO\nstore_io (std.sys.Fs atomic writes),\nhistory_usage, plugin_zip (pkg/zip),\nplugin_stdio (std.sys.spawn_io + Job Object)"]
    end

    FFI["FFI Boundary (package.blood ffi.symbols)\n69 extern service BLaunchOs (Blood -> C)\n61 @export functions (C -> Blood)"]

    subgraph Native["Win32 C Shim (native/*.c + blaunch.h — 7,666 lines / 41.2%)"]
        Bridge["os_bridge.c (3,044 lines)\nTray, hotkeys, WH_KEYBOARD_LL + SendInput,\nNamed Pipe IPC, icons, query/catalog bridge"]
        PluginsC["plugins.c (2,502 lines)\n1P Win32 hooks, 3P registry/orchestration,\nGitHub HTTPS download via PowerShell"]
        StoreC["store.c (1,293 lines)\nConfig load/save loops, FOLDERID_AppsFolder COM,\nautostart registry, RegisterHotKey"]
        HostC["host.c (325 lines)\nGlobals, theme cache, uxtheme dark menu,\nclipboard, ShellExecuteW, IFileOpenDialog"]
    end

    OS["Windows OS APIs\nShell, COM, DWM, Registry, Hooks, Pipes"]
    P3["3P Plugins (Out-of-Process)\nJSON-RPC over stdio (Job Object kill-on-close)"]

    UI -->|"BLaunchOs.*"| FFI
    FFI --> Bridge
    Bridge --> PluginsC
    Bridge --> StoreC
    Bridge --> HostC
    PluginsC -->|"@export calls"| FFI
    StoreC -->|"@export calls"| FFI
    Bridge -->|"@export calls"| FFI
    HostC -->|"@export calls"| FFI
    FFI --> Logic
    FFI --> IO
    Bridge --> OS
    PluginsC --> OS
    StoreC --> OS
    HostC --> OS
    IO -->|"spawn_io"| P3
```

## Where Blood vs C is used

### Blood (`src/*.blood`)

| Area | Modules | Lines | Responsibility |
| --- | --- | ---: | --- |
| **UI (`pkg/ui` + `ui.app`)** | `app.blood`, `palette_ui.blood`, `settings_ui.blood`, `manager_ui.blood`, `ui_theme.blood` | 5,507 | Multi-window coordinator, floating palette (highlights, `Ctrl+K` actions, `F1` preview, calc hero card), 6-section left-rail Settings (incl. Automation & CLI), Library/Manager, shared 4-theme design tokens & vector icons. |
| **Core logic & validation** | `main.blood`, `config.blood`, `themes.blood`, `hotkeys.blood`, `cli_cmd.blood`, `plugins/{plugins,plugins_1p,runtime}.blood`, `plugins/p1/*.blood` | 2,547 | Fuzzy/prefix/word-break ranking + match mask, template expansion (`{date}`, `{time}`, `{clipboard}`, `{cursor}`), app indexing filter, math evaluator, keyword/ID/URL validation, usage boost, settings/enum/color/expander parsers, theme registry & JSON parser, hotkey parse/validate/format, CLI/IPC parser, UUID v4, web engines, URL encode, text transforms. |
| **Codecs & safe IO** | `store_io.blood`, `history_usage.blood`, `plugins/{json_manifest,zip,stdio}.blood` | 1,113 | `std.json` `plugin.json` manifest & Flow Launcher JSON-RPC codec, `std.sys.Fs` atomic file writes & TSV escaping, MRU history/usage TSV persistence, `pkg/zip` extractor with zip-slip/size limits, `std.sys.spawn_io` 3P stdio runner with cancellation & Job Object kill-on-close. |
| **FFI & manifest** | `os_bridge.blood`, `package.blood` | 327 | `extern service BLaunchOs` declarations (69 calls), `ffi.symbols` (130), deps (`ui`, `ui.app`, `zip`), Windows icon/PE metadata & linker flags. |
| **Tests** | `*_tests.blood` (13 files) | 1,462 | Unit tests for search, config, themes, hotkeys, history/usage (`MemFs`), 1P helpers, JSON manifest/RPC, TSV escaping, runtime helpers, CLI quoting, zip extraction, stdio runner, plus headless `pkg/ui` tests for `SettingsUiState`. |

### Win32 C shim (`native/*.c` + `native/blaunch.h`)

| File | Lines | Irreducible Windows OS shims (must stay or await Blood std/pkg) | Remaining logic movable to Blood |
| --- | ---: | --- | --- |
| [os_bridge.c](../native/os_bridge.c) | 3,044 | `Shell_NotifyIconW` tray icon & menu, `RegisterHotKey`/`UnregisterHotKey`, Game Mode hotkey pause, `WH_KEYBOARD_LL` global text expander + `SendInput` Unicode insertion, `\\.\pipe\BLaunch.Cmd.<user>` Named Pipe IPC, `IShellItemImageFactory` async shell icon extraction, `GetLocalTime`. | Query hit ranking/assembly/formatting, result list buffering, catalog state, hotkey/setting string marshaling, plugin op job wrapper. |
| [plugins.c](../native/plugins.c) | 2,502 | `EnumWindows` window switcher, power APIs (`LockWorkStation`, `SetSuspendState`), `SHEmptyRecycleBinW`, GitHub archive HTTPS download (`Invoke-RestMethod` / `Invoke-WebRequest`). | 1P plugin query builders (`calc`, `web`, `sys`, `win`, `clip`, `self`), 3P plugin registry & `plugins.ini` overrides, directory copy/delete, async worker queue orchestration. |
| [store.c](../native/store.c) | 1,293 | COM `SHGetKnownFolderIDList(&FOLDERID_AppsFolder)` Start Menu scan, `HKCU\...\Run` autostart registry key, Windows key-name helpers. | `commands.tsv` / `snippets.tsv` / `settings.ini` / `shortcuts.ini` load/save loops, `Catalog` memory management, history/usage in-memory caches. |
| [host.c](../native/host.c) | 325 | `uxtheme` dark menu hook, Win32 clipboard read/write, `ShellExecuteW`, `IFileOpenDialog` file/folder/zip pickers (blocked on `ui.desktop` in Blood `0.0.25`), `MessageBoxW`. | Theme table caching (already backed by `src/themes.blood`). |
| [blaunch.h](../native/blaunch.h) | 502 | Shared C structs, limits, enums, and 61 Blood `@export` prototypes. | Shrinks automatically as C modules migrate into Blood. |

## Project layout

```text
BLaunch/
├── package.blood                 # Manifest, 130 FFI symbols, deps (ui, ui.app, zip), Windows PE config
├── README.md
├── AGENTS.md                     # Blood-first contributor and agent instructions
├── docs/
│   ├── architecture.md           # This document
│   ├── ux-and-themes.md          # UX customizations, settings.ini, themes, shortcuts
│   └── plugins.md                # 1P/3P plugin policy, OOB plugins, JSON-RPC schema & example
├── src/                          # Blood source (19 prod + 13 test files)
│   ├── main.blood                # Entry point, ranking, fuzzy mask, template expansion, app filter
│   ├── app.blood                 # Multi-window pkg/ui coordinator (Palette, Settings, Library)
│   ├── palette_ui.blood          # Floating palette UI
│   ├── settings_ui.blood         # 6-section left-rail Settings UI
│   ├── manager_ui.blood          # Library/Manager UI (Commands, Snippets, Apps)
│   ├── ui_theme.blood            # 4 UI themes, typography, vector icons
│   ├── os_bridge.blood           # extern service BLaunchOs (69 symbols)
│   ├── cli_cmd.blood             # Pure Blood CLI / Named Pipe IPC parser & formatter
│   ├── config.blood              # Settings/enum/int/bool/hex-color/theme-key/expander parsers
│   ├── themes.blood              # Built-in theme metadata & custom JSON theme parser
│   ├── hotkeys.blood             # Hotkey parse, validate, format
│   ├── history_usage.blood       # History & usage TSV persistence (std.sys.Fs atomic writes)
│   ├── store_io.blood            # Atomic file writes, ensure_dir, TSV escape/unescape
│   ├── plugins/                  # Plugin subsystem (keeps `namespace blaunch`)
│   │   ├── plugins.blood         # Math eval, keyword/ID/URL validation, usage boost
│   │   ├── plugins_1p.blood      # 1P pure helpers (URL encode, preview, word count, calc, transforms)
│   │   ├── runtime.blood         # UUID v4, web engines, initial/preview/clock helpers
│   │   ├── stdio.blood           # 3P stdio runner (std.sys.spawn_io / Job Object)
│   │   ├── zip.blood             # Safe ZIP extractor (pkg/zip + zip-slip checks)
│   │   ├── json_manifest.blood   # std.json manifest & JSON-RPC codec
│   │   ├── p1/                   # Pure-Blood built-in 1P plugins (+ *_tests.blood)
│   │   │   ├── p1_types.blood
│   │   │   ├── p1_dispatch.blood
│   │   │   ├── p1_bookmarks.blood
│   │   │   ├── p1_color.blood
│   │   │   ├── p1_dev.blood
│   │   │   ├── p1_emoji.blood
│   │   │   ├── p1_password.blood
│   │   │   └── p1_units.blood
│   │   └── *_tests.blood         # Plugin subsystem unit tests
│   └── *_tests.blood             # Core & headless UI test files
├── native/                       # Thin Win32 C shim (5 files)
│   ├── blaunch.h
│   ├── os_bridge.c
│   ├── plugins.c
│   ├── store.c
│   └── host.c
├── assets/                       # Multi-res .ico files and PNG/favicon source sets
├── scripts/
│   ├── build.ps1                 # Optional -Verify + blood build -o build/BLaunch.exe
│   ├── test-desktop.ps1          # Interactive Windows desktop smoke test
│   ├── generate_icons.py         # Regenerates .ico files and PNG assets
│   └── set_icon.py               # Legacy manual PE icon helper (superseded by package.blood)
└── build/                        # Gitignored build output (BLaunch.exe)
```

## Way forward: more Blood

Moving C into Blood happens in three clear tiers:

### Tier 1 — Movable to Blood next (biggest C reductions, no OS blockers)

1. **Move 1P plugin query builders & registry out of `native/plugins.c` (~2,500 lines):**
   - Generate `blaunch.calc`, `blaunch.web`, `blaunch.sys`, `blaunch.win` (filtering only; keep `EnumWindows` as a tiny C callback), `blaunch.clip`, and `blaunch.self` result rows directly in Blood.
   - Move `PluginInfo` registry, `plugins.ini` override load/save, and 3P directory copy/delete onto Blood `std.sys.Fs`.
   - Keep `plugins.c` down to `EnumWindows`, power/recycle-bin calls, and HTTPS zip download.
2. **Move TSV/INI persistence orchestration out of `native/store.c` (~1,293 lines):**
   - Replace the C `WBuf` / `read_commands` / `read_snippets` / `save_settings` / `save_hotkeys` loops with Blood modules backed by `std.sys.Fs.write_atomic` and the existing `config.blood` / `hotkeys.blood` / `store_io.blood` parsers.
   - Keep `store.c` focused solely on COM `FOLDERID_AppsFolder` scanning and `HKCU\...\Run` autostart.
3. **Move query hit assembly & catalog state out of `native/os_bridge.c` (~3,044 lines):**
   - Hold `Catalog` lists (apps, commands, snippets), hit ranking, recent/frequent sectioning, and toast/mode state in Blood so `app.blood` stops round-tripping strings over `blaunch_os_hit_field` / `blaunch_os_catalog_field`.
   - Keep `os_bridge.c` as a pure OS adapter (tray, hotkeys, `WH_KEYBOARD_LL` + `SendInput`, Named Pipe IPC, `IShellItemImageFactory` icons, `GetLocalTime`).

### Tier 2 — Waiting on Blood std / `ui.desktop` support on Windows

- **File, folder, and `.zip` pickers (`host.c`):** `ui.desktop` is currently
  blocked on Blood `0.0.25` Windows (the verifier rejects `win/desktop_win.c`
  for inline assembly `__asm__` on MSVC x86 targets). Once resolved upstream,
  remove `pick_file_modern` / `pick_folder_modern` and `blaunch_os_pick_*`.
- **Clipboard, local clock, and HTTPS client:** Can drop `copy_text_to_clipboard` /
  `read_text_from_clipboard`, `GetLocalTime`, and the PowerShell GitHub download
  helper once native Blood equivalents are available and audited on Windows.

### Tier 3 — Irreducible thin Win32 OS shim

These Windows-specific APIs are expected to stay as a small C shim (or move to
a dedicated Blood Windows interop package later):

- Tray icon & context menu (`Shell_NotifyIconW`, `uxtheme` dark menu)
- Global hotkeys (`RegisterHotKey` / `UnregisterHotKey`, Game Mode pause)
- Low-level global typing expander (`WH_KEYBOARD_LL`) and Unicode `SendInput`
- Single-instance mutex & Named Pipe IPC (`\\.\pipe\BLaunch.Cmd.<user>`)
- COM Start Menu/Store discovery (`FOLDERID_AppsFolder`) and shell icons
  (`IShellItemImageFactory`)
- Top-level window enumeration (`EnumWindows`)
- Power actions, recycle bin, `ShellExecuteW`, and `HKCU\...\Run` autostart

## Blood ↔ Win32 C FFI boundary

All **133** cross-language symbols are declared in
[package.blood](../package.blood) (`ffi.symbols`), mirrored in
[src/os_bridge.blood](../src/os_bridge.blood) (`extern service BLaunchOs`,
**69** symbols) and [native/blaunch.h](../native/blaunch.h) (`@export`,
**64** symbols).

### `extern service BLaunchOs` (Blood → C, 69 symbols in `native/os_bridge.c`)

| Group | Symbols |
| --- | --- |
| **Lifecycle & events** | `blaunch_os_init`, `blaunch_os_shutdown`, `blaunch_os_poll_event`, `blaunch_os_last_msg`, `blaunch_os_take_cmd_payload`, `blaunch_os_take_plugin_op_msg`, `blaunch_os_plugin_op_busy`, `blaunch_os_exe_path`, `blaunch_os_reload_all`, `blaunch_os_open_config_dir`, `blaunch_os_refresh_apps`, `blaunch_os_is_indexing` |
| **Query & hits** | `blaunch_os_query`, `blaunch_os_query_has_async`, `blaunch_os_take_async`, `blaunch_os_hit_count`, `blaunch_os_hit_is_recent_section`, `blaunch_os_hit_kind`, `blaunch_os_hit_flags`, `blaunch_os_hit_swatch_rgb`, `blaunch_os_hit_match_span`, `blaunch_os_hit_field`, `blaunch_os_hit_execute`, `blaunch_os_hit_copy`, `blaunch_os_hit_open_location`, `blaunch_os_hit_delete`, `blaunch_os_hit_context_count`, `blaunch_os_hit_context_field`, `blaunch_os_hit_context_exec` |
| **Settings, hotkeys & UI host** | `blaunch_os_setting_get`, `blaunch_os_setting_set`, `blaunch_os_settings_save`, `blaunch_os_settings_reset_defaults`, `blaunch_os_hotkey_display`, `blaunch_os_hotkey_set`, `blaunch_os_hotkey_ok`, `blaunch_os_clear_history`, `blaunch_os_clear_usage`, `blaunch_os_clock_text`, `blaunch_os_game_mode_get`, `blaunch_os_game_mode_set`, `blaunch_os_begin_window_drag`, `blaunch_os_palette_origin` |
| **Catalog CRUD & runners** | `blaunch_os_catalog_count`, `blaunch_os_catalog_field`, `blaunch_os_upsert_command`, `blaunch_os_delete_command`, `blaunch_os_upsert_snippet`, `blaunch_os_delete_snippet`, `blaunch_os_launch_command_by_idx`, `blaunch_os_launch_app_by_idx`, `blaunch_os_run_command_by_name`, `blaunch_os_expand_snippet_by_trigger` |
| **Plugins** | `blaunch_os_plugin_count`, `blaunch_os_plugin_enabled`, `blaunch_os_plugin_is_third_party`, `blaunch_os_plugin_field`, `blaunch_os_plugin_set_enabled`, `blaunch_os_plugin_set_keyword`, `blaunch_os_plugin_install_zip`, `blaunch_os_plugin_install_folder`, `blaunch_os_plugin_install_github`, `blaunch_os_plugin_update_all`, `blaunch_os_plugin_open_folder`, `blaunch_os_plugin_remove` |
| **OS pickers, clipboard & icons** | `blaunch_os_pick_file`, `blaunch_os_pick_folder`, `blaunch_os_pick_zip`, `blaunch_os_copy_text`, `blaunch_os_app_icon_rgba` |

### `@export` functions (C → Blood, 64 symbols in `native/blaunch.h`)

| Source module | Exported symbols | Purpose |
| --- | --- | --- |
| `src/main.blood` (7) | `blaunch_rank`, `blaunch_valid_trigger`, `blaunch_valid_command_name`, `blaunch_is_adhoc_input`, `blaunch_fuzzy_match_mask`, `blaunch_expand_template`, `blaunch_should_index_app` | Ranking (`50000` exact → `10000` fuzzy), fuzzy match mask, validation, ad-hoc URL/path/`>cmd` detection, snippet templates (`{date}`, `{time}`, `{clipboard}`, `{cursor}`), Start Menu filter. |
| `src/plugins/plugins.blood` (6) | `blaunch_eval_math`, `blaunch_match_keyword`, `blaunch_valid_plugin_id`, `blaunch_valid_github_url`, `blaunch_valid_action_keyword`, `blaunch_calc_usage_boost` | Arithmetic evaluator, keyword prefix matching, plugin ID/GitHub URL/keyword checks, usage boost calculation. |
| `src/config.blood` (14) | `blaunch_clamp_int`, `blaunch_parse_bool`, `blaunch_parse_int`, `blaunch_parse_backdrop_mode`, `blaunch_parse_corner_mode`, `blaunch_parse_position_mode`, `blaunch_parse_search_engine`, `blaunch_parse_plugin_lang`, `blaunch_parse_hex_color`, `blaunch_sanitize_theme_key`, `blaunch_looks_like_math`, `blaunch_parse_expander_trigger_mode`, `blaunch_match_expander_buffer`, `blaunch_expander_app_excluded` | Safe integer/bool/enum/color/theme-key/math-token parsing and global text expander trigger/buffer/exclusion rules. |
| `src/themes.blood` (3) | `blaunch_builtin_theme_count`, `blaunch_builtin_theme_info`, `blaunch_parse_theme_json` | Built-in theme metadata (5) and `std.json` custom theme parsing with luminance polarity detection. |
| `src/hotkeys.blood` (3) | `blaunch_validate_hotkey`, `blaunch_parse_hotkey`, `blaunch_format_hotkey` | Global hotkey validation, parsing, and formatting. |
| `src/history_usage.blood` (5) | `blaunch_history_add_file`, `blaunch_history_clear_file`, `blaunch_usage_record_file`, `blaunch_usage_clear_file`, `blaunch_parse_usage_line` | MRU query history and usage count/recency tracking persisted atomically via `std.sys.Fs.write_atomic`. |
| `src/plugins/plugins_1p.blood` (5) | `blaunch_url_encode_utf8`, `blaunch_format_preview`, `blaunch_count_words`, `blaunch_format_calc_number`, `blaunch_transform_text` | Pure 1P helpers: RFC 3986 encoding, preview collapse, word counting, calc number formatting, clipboard text transforms. |
| `src/plugins/json_manifest.blood` (5) | `blaunch_json_manifest_field`, `blaunch_encode_rpc_request`, `blaunch_rpc_result_count`, `blaunch_rpc_result_field`, `blaunch_parse_host_rpc_params` | `std.json` `plugin.json` manifest reader and Flow Launcher JSON-RPC request/response codec. |
| `src/store_io.blood` (4) | `blaunch_write_file_atomic`, `blaunch_ensure_dir`, `blaunch_escape_tsv`, `blaunch_unescape_tsv` | Atomic file writes, recursive directory creation, and TSV escaping/unescaping. |
| `src/plugins/runtime.blood` (7) | `blaunch_generate_uuid_v4`, `blaunch_web_engine_count`, `blaunch_web_engine_field`, `blaunch_resolve_web_engine`, `blaunch_extract_initial`, `blaunch_first_line_preview`, `blaunch_format_clock_hm` | UUID v4 (`std.sys.Random`), web search engine definitions/resolution, row initials, first-line preview, `HH:MM` clock formatting. |
| `src/plugins/zip.blood` (1) | `blaunch_extract_zip_safe` | In-process `pkg/zip` extractor enforcing zip-slip, rooted path, drive letter, entry count (`4096`), single-file (`32 MiB`), archive (`64 MiB`), and inflated (`128 MiB`) caps. |
| `src/plugins/stdio.blood` (1) | `blaunch_run_plugin_stdio` | Out-of-process 3P JSON-RPC runner via `std.sys.spawn_io` / `IoChild` (Windows Job Object kill-on-close when `detached: false`), polling cancellation every 25 ms. |
| `src/plugins/p1/p1_dispatch.blood` (3) | `blaunch_p1_count`, `blaunch_p1_meta`, `blaunch_p1_query_pack` | Unified metadata and packed UTF-16LE query dispatch for the 6 pure-Blood 1P plugins (`blaunch.color`, `blaunch.units`, `blaunch.dev`, `blaunch.password`, `blaunch.bookmarks`, `blaunch.emoji`). |

### Windows packaging & link config

Defined natively in [package.blood](../package.blood):

- `windows: Windows { icon: "assets/blaunch.ico", product: "BLaunch", description: "..." }` embeds the application icon and PE `VERSIONINFO` without `rc.exe` or post-build icon scripts.
- `ffi.windows.ld_flags: ["-Wl,/SUBSYSTEM:WINDOWS"]` produces a Windows GUI executable without `editbin.exe`.
- `ffi.windows.libs`: `user32`, `gdi32`, `shell32`, `shlwapi`, `ole32`, `uuid`, `comctl32`, `advapi32`, `comdlg32`.

## Threading, IPC & isolation model

- **Blood `pkg/ui` main thread (`app.blood`)**: Runs `ui.app.Runner` rendering Palette, Settings, and Library/Manager via Direct3D 12 + DirectWrite. Polls `BLaunchOs.poll_event` for `EV_*` events (`EV_OPEN_PALETTE`, `EV_OPEN_SNIPPETS`, `EV_OPEN_SETTINGS`, `EV_OPEN_MANAGER`, `EV_OPEN_PLUGINS`, `EV_RELOAD`, `EV_QUIT`, `EV_INDEX_READY`, `EV_PLUGIN_RESULTS`, `EV_CLI_COMMAND`, `EV_PLUGIN_OP_DONE`, `EV_ICON_READY`).
- **Tray / hotkey / hook thread (`os_bridge.c`)**: Dedicated Win32 message-pump thread owning `s_tray_hwnd`, the notification icon, `RegisterHotKey` registrations (paused while Game Mode is active), and the optional `WH_KEYBOARD_LL` global text expander hook + `SendInput` Unicode insertion.
- **Single-instance mutex & Named Pipe IPC**: Startup acquires a single-instance mutex and hosts `\\.\pipe\BLaunch.Cmd.<user>`. A second invocation forwards CLI flags over the pipe, posted as `EV_CLI_COMMAND` and parsed in Blood by `src/cli_cmd.blood`.
- **Start Menu scan thread (`store.c`)**: Background COM call to `SHGetKnownFolderIDList(&FOLDERID_AppsFolder)` builds a temporary `Catalog`, swaps it in safely, and emits `EV_INDEX_READY`.
- **App icon thread (`os_bridge.c`)**: Lazily extracts 48×48 RGBA app icons via `IShellItemImageFactory` on a background thread and emits `EV_ICON_READY`.
- **3P plugin async worker (`plugins.c` + `src/plugins/stdio.blood`)**: Dispatches out-of-process JSON-RPC queries with monotonic `query_gen` cancellation, `1500` ms query timeout (`5000` ms action/context timeout, `512` KB stdout cap), and Windows Job Object kill-on-close via `std.sys.spawn_io` (`detached: false`). Emits `EV_PLUGIN_RESULTS` only for active queries; stale generations are dropped.
- **Async plugin install/update worker (`os_bridge.c` + `plugins.c`)**: Runs zip, folder, GitHub, and update-all operations on a background thread and emits `EV_PLUGIN_OP_DONE` so Settings stays responsive.
- **Process isolation boundary**: 1P logic runs compiled inside BLaunch. 3P plugins always execute out-of-process over stdio JSON-RPC (never loaded as DLLs).

## Configuration directory layout

Default location: `%LOCALAPPDATA%\BLaunch\`. Override by setting
`BLAUNCH_CONFIG_DIR` to an absolute path before launch.

```text
%LOCALAPPDATA%\BLaunch\
├── commands.tsv          # Custom commands: name<TAB>target[<TAB>args] (UTF-8, atomic writes)
├── snippets.tsv          # Text expander snippets: ;trigger<TAB>text (UTF-8, atomic writes)
├── shortcuts.ini         # Global hotkeys: launcher= / snippets=
├── settings.ini          # 35 appearance, window, search, UX & expander preferences
├── plugins.ini           # Plugin overrides: <plugin_id><TAB><enabled 0|1><TAB><action_keyword>
├── history.tsv           # Recent executed launcher queries (up to 50)
├── usage.tsv             # Launch count and recency timestamps for usage boost
├── plugins/              # Installed third-party plugins (<plugin-id>\plugin.json)
├── plugin-data/          # Per-plugin persistent data directory
└── themes/               # User/imported custom JSON theme files (*.json)
```

All config saves write atomically (`blaunch_write_file_atomic` /
`std.sys.Fs.write_atomic`: write temp, flush, replace) so crashes or invalid
edits never corrupt existing files.

### Built-in limits (`native/blaunch.h`)

| Constant | Value | Meaning |
| --- | --- | --- |
| `MAX_QUERY` | `256` | Max query length (wide chars). |
| `MAX_COMMANDS` / `MAX_SNIPPETS` | `1024` | Max custom commands / snippets. |
| `MAX_EXPANSION` | `8192` | Max snippet expansion length. |
| `MAX_THEMES` | `32` | Max total themes (5 built-in + 27 custom). |
| `MAX_PLUGINS` | `128` | Max registered plugins. |
| `MAX_PLUGIN_RESULTS` | `32` | Max plugin results per query. |
| `MAX_PLUGIN_CTX` | `16` | Max context menu actions per plugin result. |
| `MAX_HISTORY` | `50` | Max retained query history entries. |
| `MAX_TOTAL_HITS` | `50` | Max total ranked hits retained per query. |

## Testing & verification

1. **Static verification (`blood check` & `blood lint`)**: Type-checks and
   lints all 33 Blood modules and FFI declarations against `package.blood`.
2. **Unit & headless UI tests (`blood test`)**: Runs all 13 `*_tests.blood`
   modules — ranking, validation, math, plugin rules, config/expander parsers,
   themes (`std.json`), hotkeys, history/usage (`MemFs`), 1P helpers, JSON
   manifest/RPC codec, TSV escaping, runtime helpers, CLI quoting, zip-slip
   protection, and headless `pkg/ui` tests for `SettingsUiState`.
3. **Full build + verify (`scripts\build.ps1 -Verify`)**:
   ```powershell
   .\scripts\build.ps1 -Verify
   ```
   Runs `blood check`, `blood lint`, `blood test`, and
   `blood build -o build\BLaunch.exe`.
4. **Interactive desktop smoke test (`scripts\test-desktop.ps1`)**: Runs against
   an isolated temp `BLAUNCH_CONFIG_DIR` on an interactive Windows desktop to
   verify tray startup, global hotkeys, Start Menu ranking/launch, Unicode
   snippet insertion, reload, and clean exit (`-CaptureDirectory <dir>` saves
   screenshots).
