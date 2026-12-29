# UX Customizations & Themes

BLaunch (`0.1.0`) renders its **Floating Palette**, **Settings**, and
**Library (Manager)** using Blood's GPU-accelerated `pkg/ui` toolkit (Direct3D 12
+ DirectWrite) in `src/palette_ui.blood`, `src/settings_ui.blood`,
`src/manager_ui.blood`, and `src/ui_theme.blood`.

Open **Settings** with `Ctrl+,`, the palette gear button, the tray menu, or
`BLaunch.exe --settings`. Settings uses a **6-section left-rail layout**:

1. **General** — Startup, tray icon visibility, **Game Mode** (pause global
   hotkeys), topmost behavior, blur dismissal, `Esc` clears before hiding,
   cursor-monitor placement, remember last query, launcher position, default web
   search engine, and config folder access.
2. **Appearance** — Color theme selector, window width, opacity, Windows 11 DWM
   backdrop/corners, and row chrome toggles with a live mini-palette preview.
3. **Search** — Visible result count, query debounce, wraparound selection,
   single-click launch, compact empty query, global calculator, usage boost, and
   history/usage clearing.
4. **Shortcuts** — Presets and editing for Launcher and Text Expander global
   hotkeys (`shortcuts.ini`).
5. **Plugins** — First-party OOB plugin toggles/keywords and async third-party
   plugin install (`.zip`, local folder, GitHub), update-all, open folder, and
   removal (`plugins.ini`).
6. **Automation & CLI** — Copyable CLI / Named Pipe IPC command examples for
   Stream Deck, AutoHotkey, Windows shortcuts, and scripts.

## Key UX features

### Window geometry, backdrop, and positioning

- **Window sizing**: Palette width from `520` to `920` logical pixels (default
  `660`).
- **Opacity**: Palette surface opacity from `60%` to `100%` (default `100%`).
- **Backdrop effects (Windows 11 DWM)**: `none`, `mica`, `acrylic`, or `tabbed`
  (clean solid-theme fallback when unsupported).
- **Corner style**: `round`, `small`, or `square`.
- **Positioning & drag-to-remember**:
  - `upper` (default): Centered horizontally at roughly the upper quarter of the
    active monitor's work area.
  - `center`: Vertically and horizontally centered.
  - `remember`: Restores the last dragged screen coordinates (`last_x`,
    `last_y`).
- **Monitor targeting**: Toggle `open_on_cursor_monitor` to open on the display
  under the cursor instead of the foreground window's monitor.

### Search, ranking, and rich palette UI

- **Fuzzy-match highlighting**: Blood computes matched character positions
  (`blaunch_fuzzy_match_mask`) so matched glyphs highlight directly in each row.
- **Real app icons**: Start Menu / Store apps load 48×48 RGBA shell icons lazily
  on a background thread (`IShellItemImageFactory`).
- **Calculator hero card**: `blaunch.calc` results render as a prominent hero
  card (`=` or inline when `calc_global=true`).
- **Query debounce**: `query_delay_ms` (`0`–`300` ms) delays async 3P plugin
  queries while typing pauses.
- **Usage boost**: When `usage_boost=true`, launched items are recorded in
  `usage.tsv` and receive a Blood-computed recency/frequency bonus
  (`blaunch_calc_usage_boost`) on top of `blaunch_rank`.
- **Query history**: Executed launcher queries are saved to `history.tsv` (up to
  `50` entries).
- **Wraparound & paging**: `Up`/`Down` wraps when `wrap_selection=true`, and
  `PageUp`/`PageDown`/`Home`/`End` jump quickly through results.
- **Inline Action Panel (`Ctrl+K` / `Ctrl+O`)**: Context actions render cleanly
  inside the palette theme (including `Run as Administrator` and 3P
  `context_menu` items).
- **Preview pane (`F1`)**: Inspect multiline snippets, commands, or plugin
  details without leaving the palette.
- **Single-click launch & compact empty query**: Configurable via
  `single_click_launch` and `compact_empty_query`.

### Global & palette text expansion

- **Palette mode**: Open with `Ctrl+Alt+E` (or toggle via `Ctrl+Shift+Space`),
  search a trigger, and press `Enter` to restore focus and insert Unicode text.
- **Global typing expansion** (`snippet_global_expand`): Matches typed snippet
  triggers system-wide via `WH_KEYBOARD_LL` using your chosen
  `snippet_trigger_mode`: `immediate`, `tab`, `space`, `enter`, or `space_tab`.
- **Per-app exclusions** (`snippet_excluded_apps`): Comma- or semicolon-separated
  executable names excluded from global expansion (matched in Blood by
  `blaunch_expander_app_excluded`).
- **Template placeholders**: `{date}`, `{time}`, `{clipboard}`, and `{cursor}`
  (expanded in Blood by `blaunch_expand_template`).

### Game Mode

Pause global launcher and text expander hotkeys temporarily from the tray menu
or **Settings → General → Game Mode** without exiting BLaunch.

## `settings.ini` reference

Stored at `%LOCALAPPDATA%\BLaunch\settings.ini` (or
`%BLAUNCH_CONFIG_DIR%\settings.ini`). UTF-8, `key=value` format, written
atomically via Blood (`std.sys.Fs.write_atomic`). Blank lines and `#`, `;`, `[`
lines are ignored; unknown keys are preserved/ignored safely.

All **33** keys saved by BLaunch:

| Key | Type | Allowed values | Default | Description |
| --- | --- | --- | --- | --- |
| `theme` | string | Built-in (`blood`, `charcoal`, `black`, `white`, `light`) or custom key from `themes\*.json` | `blood` | Active color theme key (case-insensitive). |
| `start_with_windows` | bool | `true` / `false` (`1`/`0`, `yes`/`no`) | `false` | Adds/removes `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\BLaunch`. |
| `start_hidden_in_tray` | bool | bool | `true` | Starts silently in the notification area without showing the palette. |
| `show_tray_icon` | bool | bool | `true` | Shows or hides the BLaunch notification area icon. |
| `always_on_top` | bool | bool | `true` | Keeps the palette above normal windows. |
| `hide_on_blur` | bool | bool | `true` | Dismisses the palette automatically when it loses focus. |
| `open_on_cursor_monitor` | bool | bool | `false` | Opens on the monitor containing the mouse cursor. |
| `remember_last_query` | bool | bool | `false` | Retains and selects the previous query when reopening. |
| `max_results` | int | `5`–`12` | `7` | Maximum visible rows in the palette. |
| `window_width` | int | `520`–`920` | `660` | Palette width in logical pixels. |
| `opacity` | int | `60`–`100` | `100` | Palette opacity percentage. |
| `backdrop` | enum | `none`, `mica`, `acrylic`, `tabbed` | `none` | Windows 11 DWM backdrop material. |
| `corners` | enum | `round`, `small`, `square` | `round` | Window corner preference. |
| `position_mode` | enum | `upper`, `center`, `remember` | `upper` | Placement mode when opening the palette. |
| `last_x` | int | screen X coordinate | `-1` | Saved palette left edge for `position_mode=remember` (`-1` unset). |
| `last_y` | int | screen Y coordinate | `-1` | Saved palette top edge for `position_mode=remember` (`-1` unset). |
| `query_delay_ms` | int | `0`–`300` | `0` | Debounce delay in milliseconds before async 3P plugin queries. |
| `wrap_selection` | bool | bool | `true` | Wraps `Up`/`Down` selection between first and last result. |
| `show_icons` | bool | bool | `true` | Displays row icon tiles / shell app icons. |
| `show_subtitles` | bool | bool | `true` | Displays secondary target/description/preview text on each row. |
| `show_badges` | bool | bool | `true` | Displays source badges (`Start Menu`, `Custom`, `Ad-hoc`, `Snippet`, plugin badge). |
| `show_shortcut_hints` | bool | bool | `true` | Displays key-hint chips in the palette footer. |
| `show_result_numbers` | bool | bool | `true` | Displays `1`–`9` index markers for `Alt+1`–`Alt+9` quick launch. |
| `calc_global` | bool | bool | `true` | Evaluates math expressions inline without requiring `=`. |
| `usage_boost` | bool | bool | `true` | Boosts frequently/recently used items using `usage.tsv`. |
| `single_click_launch` | bool | bool | `true` | Launches/activates a result on single click. |
| `esc_clears_first` | bool | bool | `true` | First `Esc` clears non-empty query; second `Esc` hides the palette. |
| `compact_empty_query` | bool | bool | `false` | Keeps the palette compact when the query is empty. |
| `search_engine` | enum | `google`, `duckduckgo` (`ddg`), `bing`, `github` | `google` | Default engine used by `blaunch.web`. |
| `snippet_global_expand` | bool | bool | `true` | Enables global `WH_KEYBOARD_LL` snippet trigger expansion. |
| `snippet_trigger_mode` | enum | `immediate`, `tab`, `space`, `enter`, `space_tab` | `immediate` | Confirmation key required to expand a typed snippet trigger globally. |
| `snippet_palette_insert` | bool | bool | `true` | Inserts snippet directly into the previously focused input from the palette. |
| `snippet_excluded_apps` | string | comma/semicolon exe list | `""` | Apps excluded from global snippet expansion (e.g. password managers or games). |

## Themes

### Blood `pkg/ui` palette themes (`src/ui_theme.blood`)

The `pkg/ui` windows (Palette, Settings, Library) ship with 4 cohesive design
token themes:

| Index | Name | Polarity | Accent |
| --- | --- | --- | --- |
| `0` | **Obsidian Crimson** | Dark | `#DC2626` |
| `1` | **Graphite Slate** | Dark | `#5E9BFF` |
| `2` | **Midnight OLED** | Dark | `#09090B` |
| `3` | **Paper Light** | Light | `#FAFAFA` |

### Core & custom JSON theme registry (`src/themes.blood`)

The theme registry supports `5` built-in keys (`blood`, `charcoal`, `black`,
`white`, `light`) plus up to `27` custom `.json` theme files dropped into
`%LOCALAPPDATA%\BLaunch\themes\` (`MAX_THEMES = 32`). Custom theme JSON files
are parsed in Blood via `std.json.Cursor` (`blaunch_parse_theme_json`).

All color fields accept `#RRGGBB` or `#RGB` hex strings (optional `#`). Omitted
fields inherit from the base polarity (`blood` for dark, `light` for light):

| Field | Type | Notes |
| --- | --- | --- |
| `key` | string | Filename stem if omitted. Used as `theme=<key>` in `settings.ini`. |
| `label` (or `name`) | string | Human-readable label. |
| `is_dark` (or `dark`) | bool | If omitted, inferred from `bg` luminance. |
| `bg`, `panel`, `row_selected`, `border`, `accent`, `accent_soft`, `on_accent`, `custom`, `adhoc`, `text`, `muted`, `danger`, `tile_app`, `tile_custom`, `tile_adhoc`, `btn_bg`, `btn_hover`, `btn_border` | `#RRGGBB` | Optional theme color tokens. |

Example `%LOCALAPPDATA%\BLaunch\themes\nord-slate.json`:

```json
{
  "key": "nord-slate",
  "label": "Nord Slate",
  "is_dark": true,
  "bg": "#1F2430",
  "panel": "#2A303E",
  "row_selected": "#354056",
  "border": "#3E4759",
  "accent": "#88C0D0",
  "accent_soft": "#2B3F4A",
  "on_accent": "#161B22",
  "custom": "#EBCB8B",
  "adhoc": "#81A1C1",
  "text": "#ECEFF4",
  "muted": "#A3B1C6",
  "danger": "#BF616A"
}
```

## Keyboard shortcuts reference

| Shortcut | Context | Action |
| --- | --- | --- |
| `Shift+Esc` | Global | Open App Launcher (configurable in **Settings → Shortcuts**). |
| `Ctrl+Alt+E` | Global | Open Text Expander (configurable in **Settings → Shortcuts**). |
| `Ctrl+Shift+Space` | Palette | Toggle between App Launcher and Text Expander modes. |
| `Up` / `Down` | Palette | Move selection through results (wraps when `wrap_selection=true`). |
| `PageUp` / `PageDown` / `Home` / `End` | Palette | Jump through the visible result list. |
| `Enter` | Palette | Execute selected app, command, ad-hoc input, snippet, or plugin result. |
| `Alt+Enter` / `Ctrl+Shift+Enter` | Palette | Run selected command or app as Administrator. |
| `Alt+1`–`Alt+9` | Palette | Quick-launch the 1st through 9th visible result immediately. |
| `Tab` | Palette | Autocomplete query from the selected result's keyword or title. |
| `Ctrl+K` / `Ctrl+O` | Palette | Toggle inline action panel (context actions & 3P `context_menu`). |
| `F1` | Palette | Toggle preview pane. |
| `Ctrl+Shift+C` | Palette | Copy selected item's target/path. |
| `Ctrl+,` | Palette | Open Settings (6 left-rail sections). |
| `Esc` | Palette | Clear query first when `esc_clears_first=true`, otherwise dismiss palette. |
