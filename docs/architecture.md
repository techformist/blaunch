# BLaunch Architecture

BLaunch (`0.1.2`) is a **Blood-first** Windows tray launcher and text expander.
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

| Category | Files | Total lines | Share (total) |
| --- | ---: | ---: | ---: |
| **Blood (`.blood`)** — all | 54 | 20,038 | **72.3%** |
| — Production (`src/*.blood` + `package.blood`) | 31 | 16,604 | — |
| — Tests (`src/*_tests.blood`) | 23 | 3,434 | — |
| **C / H (`.c` + `.h`)** | 5 | 7,690 | **27.7%** |
| — [native/os_bridge.c](../native/os_bridge.c) | 1 | 3,451 | 12.4% |
| — [native/plugins.c](../native/plugins.c) | 1 | 2,279 | 8.2% |
| — [native/store.c](../native/store.c) | 1 | 1,113 | 4.0% |
| — [native/blaunch.h](../native/blaunch.h) | 1 | 512 | 1.8% |
| — [native/host.c](../native/host.c) | 1 | 335 | 1.2% |
| **Total (Blood + C/H)** | 59 | **27,728** | **100.0%** |

### High-level architecture

```mermaid
flowchart TB
    subgraph Blood["Blood (src/*.blood + package.blood — 20,038 lines / 72.3%)"]
        UI["pkg/ui Windows (D3D12 + DirectWrite)\napp, palette_ui, settings_ui, manager_ui, ui_theme"]
        Logic["Pure Logic & Codecs\nmain, config, config_store, plugins, plugins_1p, runtime,\nthemes, hotkeys, cli_cmd, json_manifest, p1/*"]
        IO["Blood Std / Package IO\nstore_io (std.sys.Fs atomic writes),\nhistory_usage, fs_ops, plugin_zip (pkg/zip),\nplugin_stdio (std.sys.spawn_io + Job Object)"]
    end

    FFI["FFI Boundary (package.blood ffi.symbols — 146 total)\n77 extern service BLaunchOs (Blood -> C)\n69 @export functions (C -> Blood)"]

    subgraph Native["Win32 C Shim (native/*.c + blaunch.h — 7,690 lines / 27.7%)"]
        Bridge["os_bridge.c (3,451 lines)\nTray, hotkeys, WH_KEYBOARD_LL + SendInput,\nNamed Pipe IPC, icons, query/catalog bridge"]
        PluginsC["plugins.c (2,279 lines)\n1P Win32 hooks, 3P registry/orchestration,\nGitHub HTTPS download via PowerShell"]
        StoreC["store.c (1,113 lines)\nFOLDERID_AppsFolder COM (SHGDN_FORPARSING dedup),\nautostart registry, RegisterHotKey helpers"]
        HostC["host.c (335 lines)\nGlobals, theme cache, uxtheme dark menu,\nclipboard, ShellExecuteW, IFileOpenDialog"]
    end

    OS["Windows OS APIs\nShell, COM, DWM, Registry, Hooks, Pipes"]
    P3["3P Plugins (Out-of-Process)\nJSON-RPC over stdio (Job Object tree cleanup)"]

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

| Area | Modules | Responsibility |
| --- | --- | ---: | --- |
| **UI (`pkg/ui` + `ui.app`)** | `app.blood`, `palette_ui.blood`, `settings_ui.blood`, `manager_ui.blood`, `ui_theme.blood` | Multi-window coordinator (packed `blaunch_os_hits_pack` loading with `stable_id` selection preservation), floating palette (highlights, `Ctrl+K` actions, adaptive `Ctrl+P` preview, calc hero card & error styling), 8-section left-rail Settings (incl. Results, Automation & CLI, Help, About), Library/Manager, shared 10-theme design tokens & vector icons. |
| **Core logic & validation** | `main.blood`, `config.blood`, `themes.blood`, `hotkeys.blood`, `cli_cmd.blood`, `plugins/{plugins,plugins_1p,runtime}.blood`, `plugins/p1/*.blood` | Fuzzy/prefix/word-break ranking + `.exe` alias matching + bounded Damerau-Levenshtein typo fallback + match mask, template expansion (`{date}`, `{time}`, `{clipboard}`, `{cursor}`), app indexing filter, math evaluator, keyword/ID/URL validation, usage boost, settings/enum/color/expander parsers, 10 built-in themes + JSON theme parser, hotkey parse/validate/format, CLI/IPC parser, UUID v4, web engines, URL encode, text transforms, bounded bookmarks, unit display precision. |
| **Codecs & safe IO** | `store_io.blood`, `config_store.blood`, `history_usage.blood`, `plugins/{json_manifest,zip,stdio,fs_ops}.blood` | `std.json` `plugin.json` manifest & Flow Launcher JSON-RPC codec, `std.sys.Fs` atomic config/INI/TSV writes & directory ops, MRU history/usage TSV persistence, `pkg/zip` extractor with zip-slip/size limits, `std.sys.spawn_io` 3P stdio runner with cancellation & Job Object child-tree cleanup. |
| **FFI & manifest** | `os_bridge.blood`, `package.blood` | `extern service BLaunchOs` declarations (77 calls), `ffi.symbols` (146), deps (`ui`, `ui.app`, `ui.tokens`, `zip`), Windows icon/PE metadata & linker flags. |
| **Tests** | `*_tests.blood` (23 files) | Unit tests for search (incl. `.exe` alias & typo fallback), config, themes, hotkeys, history/usage (`MemFs`), 1P helpers (incl. bounded bookmarks & unit rounding), JSON manifest/RPC, TSV escaping, runtime helpers, CLI quoting, zip extraction, stdio runner, plus headless `pkg/ui` tests for `PaletteState` and `SettingsUiState`. |

### Win32 C shim (`native/*.c` + `native/blaunch.h`)

| File | Lines | Irreducible Windows OS shims (must stay or await Blood std/pkg) | Remaining logic movable to Blood |
| --- | ---: | --- | --- |
| [os_bridge.c](../native/os_bridge.c) | 3,451 | `Shell_NotifyIconW` tray icon & menu (with live hotkey status), `RegisterHotKey`/`UnregisterHotKey`, Game Mode hotkey pause, `WH_KEYBOARD_LL` global text expander + `SendInput` Unicode insertion, `\\.\pipe\BLaunch.Cmd.<user>` Named Pipe IPC, `IShellItemImageFactory` async shell icon extraction, `GetLocalTime`. | Query hit ranking/assembly/formatting (currently top-`MAX_TOTAL_HITS` admission via `admit_hit_slot` + FNV-1a `stable_id`), result list buffering, catalog state, hotkey/setting string marshaling, plugin op job wrapper. |
| [plugins.c](../native/plugins.c) | 2,279 | `EnumWindows` window switcher, power APIs (`LockWorkStation`, `SetSuspendState`), `SHEmptyRecycleBinW`, GitHub archive HTTPS download (`Invoke-RestMethod` / `Invoke-WebRequest`). | Remaining 1P hit orchestration (`win`, `clip`, `self`), 3P plugin registry, trailing-debounce async worker queue orchestration. |
| [store.c](../native/store.c) | 1,113 | COM `SHGetKnownFolderIDList(&FOLDERID_AppsFolder)` Start Menu scan with normalized `SHGDN_FORPARSING` identity deduplication, `HKCU\...\Run` autostart registry key, Windows key-name helpers. | `Catalog` memory management, history/usage in-memory caches (config file IO already backed by `src/config_store.blood`). |
| [host.c](../native/host.c) | 335 | `uxtheme` dark menu hook, Win32 clipboard read/write, `ShellExecuteW`, `IFileOpenDialog` file/folder/zip pickers (blocked on `ui.desktop` in Blood `0.0.25`), `MessageBoxW`. | Theme table caching (already backed by `src/themes.blood`). |
| [blaunch.h](../native/blaunch.h) | 512 | Shared C structs, limits, enums, 63 Blood `@export` prototypes, and 4 `blaunch_os_*` C helper declarations. | Shrinks automatically as C modules migrate into Blood. |

## Project layout

```text
BLaunch/
├── package.blood                 # Manifest, 146 FFI symbols, deps (ui, ui.app, zip), Windows PE config
├── README.md
├── AGENTS.md                     # Blood-first contributor and agent instructions
├── docs/
│   ├── architecture.md           # This document
│   ├── ux-and-themes.md          # UX customizations, settings.ini, themes, shortcuts
│   └── plugins.md                # 1P/3P plugin policy, OOB plugins, JSON-RPC schema & example
├── src/                          # Blood source (30 prod + 23 test files)
│   ├── main.blood                # Entry point, ranking (.exe alias + typo fallback), fuzzy mask, template expansion, app filter
│   ├── app.blood                 # Multi-window pkg/ui coordinator (Palette, Settings, Library; packed hit loading)
│   ├── palette_ui.blood          # Floating palette UI
│   ├── settings_ui.blood         # 8-section left-rail Settings UI
│   ├── manager_ui.blood          # Library/Manager UI (Commands, Snippets, Apps)
│   ├── ui_theme.blood            # 10 UI themes, typography, vector icons
│   ├── os_bridge.blood           # extern service BLaunchOs (77 symbols)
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
   - Hold `Catalog` lists (apps, commands, snippets), hit ranking, recent/frequent sectioning, and toast/mode state in Blood so `app.blood` stops round-tripping strings over `blaunch_os_catalog_field` (palette hits are already packed into one `blaunch_os_hits_pack` call).
   - Keep `os_bridge.c` as a pure OS adapter (tray, hotkeys, `WH_KEYBOARD_LL` + `SendInput`, Named Pipe IPC, `IShellItemImageFactory` icons, `GetLocalTime`).

### Tier 2 — Waiting on Blood std / `ui.desktop` support on Windows

- **File, folder, and `.zip` pickers (`host.c`):** `ui.desktop` is currently
  blocked on Blood `0.0.27` Windows (the verifier rejects `win/desktop_win.c`
  for inline assembly `__asm__` on MSVC x86 targets). Once resolved upstream,
  remove `pick_file_modern` / `pick_folder_modern` and `blaunch_os_pick_*`.
- **Clipboard & HTTPS client:** Can drop `copy_text_to_clipboard` /
  `read_text_from_clipboard` and the PowerShell GitHub download helper once
  native Blood equivalents are available and audited on Windows (`GetLocalTime`
  and `GetSystemTime*` already migrated to Blood `std.time` on `0.0.27`).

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

All **146** cross-language symbols are declared in
[package.blood](../package.blood) (`ffi.symbols`), mirrored in
[src/os_bridge.blood](../src/os_bridge.blood) (`extern service BLaunchOs`,
**77** symbols) and [native/blaunch.h](../native/blaunch.h) (`@export`,
**69** symbols, plus internal `blaunch_os_*` C helper prototypes).

Key recent FFI & matching contracts:

- **`blaunch_os_hotkey_status(slot, out_err)`** returns
  `HOTKEY_STATUS_ACTIVE` (`1`), `HOTKEY_STATUS_PAUSED_GAME_MODE` (`2`), or
  `HOTKEY_STATUS_FAILED` (`0`), writing the Win32 error code (such as `1409`
  for `ERROR_HOTKEY_ALREADY_REGISTERED`) to `out_err[0]` on failure. Both the
  Settings Shortcuts tab and the tray menu/tooltip surface this state.
- **`blaunch_os_hits_pack(max_rows, out, out_meta)`** packs up to `max_rows`
  results (metadata, match span, 6 display/expansion strings, and the
  deterministic FNV-1a `stable_id` key `app:`, `cmd:`, `snip:`, `adhoc:`,
  `plugin:`) in a single little-endian FFI call, replacing 7 per-field/per-row
  round-trips. `src/app.blood` uses the unpacked `stable_id` to preserve row
  selection accurately when async plugin results or refreshes reorder the list.
- **Bounded top-`MAX_TOTAL_HITS` admission** (`admit_hit_slot` in
  `native/os_bridge.c`) retains the best `50` candidates using the exact
  `cmp_bridge_hits` ordering (`score`, `last_ts`, case-insensitive `title`)
  before sorting, preventing high-scoring late items from being dropped.
- **Ranking (`src/main.blood`)**: Adds case-insensitive `.exe` alias matching
  (exact `.exe` alias scores `49000`, non-exact penalized by `200`) and a
  bounded Optimal String Alignment / Damerau-Levenshtein typo fallback (stack
  buffers capped at `64` UTF-16 code units; `DL=1` scores `1100..1996`, `DL=2`
  scores `100..994`), strictly below exact/prefix/word/substring matches.
- **App deduplication (`native/store.c`)**: Normalizes `SHGDN_FORPARSING`
  identities (trimmed, `/` → `\`, trailing slash stripped except drive roots,
  folded) so distinct apps sharing a display name are preserved; display-name
  deduplication is used only when neither item exposes a parsing identity.

### `extern service BLaunchOs` (Blood → C, 77 symbols in `native/os_bridge.c`)

| Group | Symbols |
| --- | --- |
| **Lifecycle & events** | `blaunch_os_init`, `blaunch_os_shutdown`, `blaunch_os_poll_event`, `blaunch_os_last_msg`, `blaunch_os_take_cmd_payload`, `blaunch_os_take_plugin_op_msg`, `blaunch_os_plugin_op_busy`, `blaunch_os_exe_path`, `blaunch_os_config_dir`, `blaunch_os_can_write_exe_dir`, `blaunch_os_reload_all`, `blaunch_os_open_config_dir`, `blaunch_os_refresh_apps`, `blaunch_os_set_wake_hwnd` |
| **Auto-update (WinHTTP + CNG)** | `blaunch_os_update_check_start`, `blaunch_os_update_download_start`, `blaunch_os_update_take_result`, `blaunch_os_update_apply_exe` |
| **Query & hits** | `blaunch_os_query`, `blaunch_os_query_has_async`, `blaunch_os_take_async`, `blaunch_os_hits_pack`, `blaunch_os_hit_execute`, `blaunch_os_hit_copy`, `blaunch_os_hit_open_location`, `blaunch_os_hit_delete`, `blaunch_os_hit_context_count`, `blaunch_os_hit_context_field`, `blaunch_os_hit_context_exec` |
| **Overrides** | `blaunch_os_override_set`, `blaunch_os_override_count`, `blaunch_os_override_field`, `blaunch_os_override_clear` |
| **Settings, hotkeys & UI host** | `blaunch_os_setting_get`, `blaunch_os_setting_set`, `blaunch_os_setting_str_get`, `blaunch_os_setting_str_set`, `blaunch_os_settings_save`, `blaunch_os_settings_reset_defaults`, `blaunch_os_hotkey_display`, `blaunch_os_hotkey_set`, `blaunch_os_hotkey_ok`, `blaunch_os_hotkey_status`, `blaunch_os_clear_history`, `blaunch_os_clear_usage`, `blaunch_os_game_mode_get`, `blaunch_os_game_mode_set`, `blaunch_os_begin_window_drag`, `blaunch_os_palette_origin` |
| **Catalog CRUD & runners** | `blaunch_os_catalog_count`, `blaunch_os_catalog_field`, `blaunch_os_upsert_command`, `blaunch_os_delete_command`, `blaunch_os_upsert_snippet`, `blaunch_os_delete_snippet`, `blaunch_os_launch_command_by_idx`, `blaunch_os_launch_app_by_idx`, `blaunch_os_run_command_by_name`, `blaunch_os_expand_snippet_by_trigger` |
| **Plugins** | `blaunch_os_plugin_count`, `blaunch_os_plugin_enabled`, `blaunch_os_plugin_is_third_party`, `blaunch_os_plugin_field`, `blaunch_os_plugin_set_enabled`, `blaunch_os_plugin_set_keyword`, `blaunch_os_plugin_install_zip`, `blaunch_os_plugin_install_folder`, `blaunch_os_plugin_install_github`, `blaunch_os_plugin_update_all`, `blaunch_os_plugin_open_folder`, `blaunch_os_plugin_remove` |
| **OS pickers, clipboard & icons** | `blaunch_os_pick_file`, `blaunch_os_pick_folder`, `blaunch_os_pick_zip`, `blaunch_os_copy_text`, `blaunch_os_open_url`, `blaunch_os_app_icon_rgba` |

### `@export` functions (C → Blood, 69 symbols in `native/blaunch.h`)

| Source module | Exported symbols | Purpose |
| --- | --- | --- |
| `src/main.blood` (7) | `blaunch_rank`, `blaunch_valid_trigger`, `blaunch_valid_command_name`, `blaunch_is_adhoc_input`, `blaunch_fuzzy_match_span`, `blaunch_expand_template`, `blaunch_should_index_app` | Ranking (`50000` exact → `10000` fuzzy), contiguous fuzzy match highlight span (`fuzzy_match_mask` is Blood-only), validation, ad-hoc URL/path/`>cmd` detection, snippet templates (`{date}`, `{time}`, `{clipboard}`, `{cursor}`), Start Menu filter. |
| `src/plugins/plugins.blood` (5) | `blaunch_match_keyword`, `blaunch_valid_plugin_id`, `blaunch_normalize_github_repo`, `blaunch_valid_action_keyword`, `blaunch_calc_usage_boost` | Keyword prefix matching, plugin ID/action-keyword checks, GitHub `owner/repo` + URL validation & normalization (`valid_github_url_impl` and `eval_math` are Blood-only), usage boost calculation. |
| `src/config.blood` (5) | `blaunch_clamp_int`, `blaunch_parse_hex_color`, `blaunch_sanitize_theme_key`, `blaunch_match_expander_buffer`, `blaunch_expander_app_excluded` | Safe clamping, color/theme-key parsing, and global text expander buffer/exclusion rules (`parse_plugin_lang`, `parse_bool`, `parse_int`, `parse_position_mode`, `parse_search_engine`, `parse_expander_trigger_mode`, and `looks_like_math` are Blood-only). |
| `src/config_store.blood` (9) | `blaunch_seed_config_dir`, `blaunch_load_settings_file`, `blaunch_save_settings_file`, `blaunch_load_hotkeys_file`, `blaunch_save_hotkeys_file`, `blaunch_load_commands_file`, `blaunch_save_commands_file`, `blaunch_load_snippets_file`, `blaunch_save_snippets_file` | Config dir seeding, `settings.ini` / `shortcuts.ini` / `commands.tsv` / `snippets.tsv` parsing, validation, sorting, binary packing, and atomic UTF-8 writes via `std.sys.Fs`. |
| `src/themes.blood` (1) | `blaunch_load_themes_all` | Loads all 10 built-in themes plus custom `themes/*.json` files via `std.sys.Fs` + `std.json` with luminance polarity detection, packed in one FFI call. |
| `src/hotkeys.blood` (3) | `blaunch_validate_hotkey`, `blaunch_parse_hotkey`, `blaunch_format_hotkey` | Global hotkey validation, parsing, and formatting. |
| `src/history_usage.blood` (5) | `blaunch_history_add_file`, `blaunch_history_clear_file`, `blaunch_usage_record_file`, `blaunch_usage_clear_file`, `blaunch_load_usage_file` | MRU query history and usage count/recency tracking persisted atomically and loaded via `std.sys.Fs` (`parse_usage_tsv` is Blood-only). |
| `src/plugins/plugins_1p.blood` (3) | `blaunch_format_preview`, `blaunch_count_words`, `blaunch_transform_text` | Pure 1P helpers: preview collapse, word counting, clipboard text transforms (`std.url.encode_component` and `format_calc_number_str` are now Blood-only). |
| `src/plugins/json_manifest.blood` (5) | `blaunch_json_manifest_field`, `blaunch_encode_rpc_request`, `blaunch_rpc_result_count`, `blaunch_rpc_result_field`, `blaunch_parse_host_rpc_params` | `std.json` `plugin.json` manifest reader and Flow Launcher JSON-RPC request/response codec. |
| `src/store_io.blood` (2) | `blaunch_write_file_atomic`, `blaunch_ensure_dir` | Atomic file writes and recursive directory creation (`escape_tsv_utf8` / `unescape_tsv_utf8` are now Blood-only). |
| `src/plugins/runtime.blood` (6) | `blaunch_generate_uuid_v4`, `blaunch_extract_initial`, `blaunch_first_line_preview`, `blaunch_now_unix_sec`, `blaunch_now_iso_utc`, `blaunch_now_local_date_time` | UUID v4 (`std.sys.Random`), row initials, first-line preview, and `std.time` timestamps/local date+time (web engines are now Blood-only via `p1_core.blood`). |
| `src/plugins/fs_ops.blood` (7) | `blaunch_copy_dir_recursive`, `blaunch_delete_dir_recursive`, `blaunch_load_plugins_ini`, `blaunch_save_plugins_ini`, `blaunch_find_plugin_manifest_root`, `blaunch_scan_third_party_plugins`, `blaunch_quote_windows_arg` | Safe bounded `std.sys.Fs` directory tree copy/delete (`remove_tree`), atomic `plugins.ini` persistence, manifest-root detection, 3P plugin directory scanning + manifest parsing, and Windows `CreateProcessW` argument quoting. |
| `src/plugins/zip.blood` (1) | `blaunch_extract_zip_safe` | In-process `pkg/zip` extractor enforcing zip-slip, rooted path, drive letter, entry count (`4096`), single-file (`32 MiB`), archive (`64 MiB`), and inflated (`128 MiB`) caps. |
| `src/plugins/stdio.blood` (1) | `blaunch_run_plugin_stdio` | Out-of-process 3P JSON-RPC runner via `std.sys.spawn_io` / `IoChild` (`detached: false` for Windows Job Object child-tree cleanup on close), polling cancellation every 25 ms. |
| `src/plugins/p1/p1_dispatch.blood` (3) | `blaunch_p1_count`, `blaunch_p1_meta`, `blaunch_p1_query_pack` | Unified metadata and packed UTF-16LE query dispatch for all 10 pure-Blood 1P plugin builders (`blaunch.calc`, `blaunch.web`, `blaunch.sys`, `blaunch.self` fixed rows, `blaunch.color`, `blaunch.units` [≤ 4-decimal display, full-precision subtitle/copy], `blaunch.dev`, `blaunch.password`, `blaunch.bookmarks` [4 MiB `read_regular_bounded` + leading-`{` pre-filter], `blaunch.emoji`). |
| `src/plugins/p1/p1_bookmarks.blood` (2) | `blaunch_bm_parse_pack`, `blaunch_bm_rank_packed` | Parses Chromium Bookmarks JSON once per mtime/size change for the native cache and ranks cached entries. |
| `src/plugins/p1/p1_files.blood` (2) | `blaunch_files_build_sql`, `blaunch_files_is_local_path` | Sanitizes queries, builds scoped `SystemIndex` SQL (excluding UNC `file://` URLs), and validates local drive paths for `blaunch.files`. |
| `src/overrides.blood` (2) | `blaunch_load_overrides_file`, `blaunch_save_overrides_file` | Atomic UTF-8 TSV persistence for per-item Pin/Hide overrides (`overrides.tsv`) keyed by stable identity. |

### Windows packaging & link config

Defined natively in [package.blood](../package.blood):

- `windows: Windows { icon: "assets/blaunch.ico", product: "BLaunch", description: "..." }` embeds the application icon and PE `VERSIONINFO` without `rc.exe` or post-build icon scripts.
- `ffi.windows.ld_flags: ["-Wl,/SUBSYSTEM:WINDOWS"]` produces a Windows GUI executable without `editbin.exe`.
- `ffi.windows.libs`: `user32`, `gdi32`, `shell32`, `shlwapi`, `ole32`, `uuid`, `comctl32`, `advapi32`, `comdlg32`, `winhttp`, `bcrypt`.

## Threading, IPC & isolation model

- **Blood `pkg/ui` main thread (`app.blood`)**: Runs `ui.app.Runner` rendering Palette, Settings, and Library/Manager via Direct3D 12 + DirectWrite. Polls `BLaunchOs.poll_event` for `EV_*` events (`EV_OPEN_PALETTE`, `EV_OPEN_SNIPPETS`, `EV_OPEN_SETTINGS`, `EV_OPEN_MANAGER`, `EV_OPEN_PLUGINS`, `EV_RELOAD`, `EV_QUIT`, `EV_INDEX_READY`, `EV_PLUGIN_RESULTS`, `EV_CLI_COMMAND`, `EV_PLUGIN_OP_DONE`, `EV_ICON_READY`).
- **Tray / hotkey / hook thread (`os_bridge.c`)**: Dedicated Win32 message-pump thread owning `s_tray_hwnd`, the notification icon, `RegisterHotKey` registrations (paused while Game Mode is active), and the optional `WH_KEYBOARD_LL` global text expander hook + `SendInput` Unicode insertion.
- **Single-instance mutex & Named Pipe IPC**: Startup acquires a single-instance mutex and hosts `\\.\pipe\BLaunch.Cmd.<user>`. A second invocation forwards CLI flags over the pipe, posted as `EV_CLI_COMMAND` and parsed in Blood by `src/cli_cmd.blood`.
- **Start Menu scan thread (`store.c`)**: Background COM call to `SHGetKnownFolderIDList(&FOLDERID_AppsFolder)` builds a temporary `Catalog`, swaps it in safely, and emits `EV_INDEX_READY`.
- **App icon thread (`os_bridge.c`)**: Lazily extracts 48×48 RGBA app icons via `IShellItemImageFactory` on a background thread and emits `EV_ICON_READY`.
- **3P plugin async worker (`plugins.c` + `src/plugins/stdio.blood`)**: Dispatches out-of-process JSON-RPC queries with a `query_delay_ms` (`0`–`300` ms) trailing debounce for async 3P plugins only, monotonic `query_gen` cancellation (cleared/cancelled on empty or whitespace queries, `?`, Snippets mode, explicit 1P-only queries, or newer `query_gen`), `1500` ms query timeout (`5000` ms action/context timeout, `512` KB stdout cap), and Windows Job Object kill-on-close via `std.sys.spawn_io` (`detached: false`) for child process-tree cleanup on timeout/cancel/exit (not a security sandbox). Emits `EV_PLUGIN_RESULTS` only for active queries; stale generations are dropped.
- **Async plugin install/update worker (`os_bridge.c` + `plugins.c`)**: Runs zip, folder, GitHub, and update-all operations on a background thread and emits `EV_PLUGIN_OP_DONE` so Settings stays responsive.
- **Process isolation boundary**: 1P logic runs compiled inside BLaunch. 3P plugins always execute out-of-process over stdio JSON-RPC (never loaded as DLLs).

## Configuration directory layout

Resolved in priority order by `setup_config()` in `native/store.c`:

1. `BLAUNCH_CONFIG_DIR` environment variable (absolute path).
2. `<exe_dir>\data\` **if** the folder already exists and is writable (opt-in
   portable mode — e.g. create an empty `data\` folder next to `BLaunch.exe`).
3. `%LOCALAPPDATA%\BLaunch\` (default fallback).

```text
<config-dir>\   (default: %LOCALAPPDATA%\BLaunch\)
├── commands.tsv          # Custom commands: name<TAB>target[<TAB>args] (UTF-8, atomic writes)
├── snippets.tsv          # Text expander snippets: ;trigger<TAB>text (UTF-8, atomic writes)
├── shortcuts.ini         # Global hotkeys: launcher= / snippets=
├── settings.ini          # 25 appearance, window, results, UX & expander preferences
├── plugins.ini           # Plugin overrides: <plugin_id><TAB><enabled 0|1><TAB><action_keyword>
├── history.tsv           # Recent executed launcher queries (up to 50)
├── usage.tsv             # Launch count and recency timestamps for usage boost
├── overrides.tsv         # Per-item Pin/Hide overrides keyed by stable identity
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
| `MAX_THEMES` | `32` | Max total themes (10 built-in + 22 custom). |
| `MAX_PLUGINS` | `128` | Max registered plugins. |
| `MAX_PLUGIN_RESULTS` | `32` | Max plugin results per query. |
| `MAX_PLUGIN_CTX` | `16` | Max context menu actions per plugin result. |
| `MAX_HISTORY` | `50` | Max retained query history entries. |
| `MAX_TOTAL_HITS` | `50` | Max total ranked hits retained per query. |

## Testing & verification

1. **Static verification (`blood check` & `blood lint`)**: Type-checks and
   lints all 33 Blood modules and FFI declarations against `package.blood`.
2. **Unit & headless UI tests (`blood test`)**: Runs all 23 `*_tests.blood`
   modules — ranking (incl. `.exe` alias & typo fallback), validation, math,
   plugin rules, config/expander parsers, themes (`std.json`), hotkeys,
   history/usage (`MemFs`), 1P helpers (incl. bounded bookmarks & unit
   precision), JSON manifest/RPC codec, TSV escaping, runtime helpers, CLI
   quoting, zip-slip protection, and headless `pkg/ui` tests for `PaletteState`
   and `SettingsUiState`.
3. **Full build + verify (`scripts\build.ps1 -Verify`)**:
   ```powershell
   .\scripts\build.ps1 -Verify
   ```
   Runs `blood check`, `blood lint`, `blood test`, and
   `blood build -o build\BLaunch.exe`.
4. **Interactive desktop smoke & latency test (`scripts\test-desktop.ps1`)**:
   Runs against an isolated temp `BLAUNCH_CONFIG_DIR` on an interactive Windows
   desktop to verify PID-owned `BLaunch.TrayHost` + `BloodUiWindowClass`
   startup, repeated single-instance CLI `--open` / `Esc` cycles with latency
   reporting, distinct `--settings` window isolation (closing Settings keeps the
   tray alive), post-Settings palette reopen, and clean `--quit` exit:
   ```powershell
   .\scripts\test-desktop.ps1 -ExePath build\BLaunch.exe -Cycles 5 -CaptureDirectory .\captures
   ```
   Supports `-ExePath`, `-Cycles`, `-CaptureDirectory` (`palette.png` and
   `settings.png`), and `-TimeoutMs`. Legacy classic Win32 child-HWND checks
   are explicitly skipped because `pkg/ui` renders via Direct3D 12 /
   DirectWrite.
