# UX Customizations & Themes

BLaunch (`0.1.2`) renders its **Floating Palette**, **Settings**, and
**Library (Manager)** using Blood's GPU-accelerated `pkg/ui` toolkit (Direct3D 12
+ DirectWrite) in `src/palette_ui.blood`, `src/settings_ui.blood`,
`src/manager_ui.blood`, and `src/ui_theme.blood`.

Open **Settings** with `Ctrl+,`, the palette gear button, the tray menu, or
`BLaunch.exe --settings`. Settings uses an **8-section left-rail layout**:

1. **General** — Startup, tray icon visibility, **Game Mode** (pause global
   hotkeys), query history clearing, launcher position, and default web search
   engine. The palette always stays on top while visible, hides when losing
   focus, and clears the query on `Esc`, `Enter`, or reopen.
2. **Appearance** — Color theme selector, window width, and result display
   toggles with a live mini-palette preview.
3. **Results** — Visible result count, community plugin query delay, wraparound
   selection, single-click launch, compact empty query, global calculator, usage
   boost, and usage stats clearing.
4. **Shortcuts** — Presets and editing for the global Launcher hotkey
   (`shortcuts.ini`) and Text Expander behavior.
5. **Plugins** — Built-in plugin toggles/keywords and async community plugin
   install (`.zip`, local folder, GitHub), update-all, open folder, and removal
   (`plugins.ini`).
6. **Automation & CLI** — Copyable CLI / Named Pipe IPC command examples for
   Stream Deck, AutoHotkey, Windows shortcuts, and scripts.
7. **Help** — Searchable prefixes, shortcuts, snippet tokens, and FAQ (`F1`).
8. **About** — Version, creator, MIT license, and third-party notices.

## Key UX features

### Window size and positioning

- **Window sizing**: Palette width from `520` to `920` logical pixels (default
  `660`) and `max_results` from `5` to `12` (default `7`).
- **Positioning & drag-to-remember**:
  - Pick from a visual 3×3 monitor layout: `upper` (default, upper quarter),
    `center`, `top-left`, `top-right`, `left`, `right`, `bottom-left`,
    `bottom-center`, or `bottom-right`.
  - Dragging the palette always saves and restores its last screen coordinates
    (`last_x`, `last_y`). Clicking any preset spot resets the custom dragged
    position. Legacy `position_mode=remember` maps to `upper` while keeping
    valid saved coordinates.
- **Monitor targeting**: Always opens on the active foreground window's monitor
  (falling back to the primary display if there is no foreground window).

### Results, ranking, and rich palette UI

- **Fuzzy-match highlighting, `.exe` alias & typo fallback**: Blood computes
  matched character positions (`blaunch_fuzzy_match_span`) so matched glyphs
  highlight directly in each row, supports `.exe` alias matching (e.g.
  `notepad.exe`), and includes a bounded Damerau-Levenshtein typo fallback
  scored below exact/prefix/word/substring matches.
- **Real app icons**: Start Menu / Store apps load 48×48 RGBA shell icons lazily
  on a background thread (`IShellItemImageFactory`).
- **Calculator hero card & error styling**: `blaunch.calc` results render as a
  prominent hero card (`=` or inline when `calc_global=true`). Non-actionable
  error rows use distinct danger tinting/bordering and an `Error` pill.
- **Unit & bookmark behavior**: Unit conversions display rounded to ≤ 4
  fractional digits (trailing zeros stripped; full precision for `< 0.01` or
  `>= 1e15`), while subtitles and clipboard copies keep full precision.
  Chromium bookmarks use a 4 MiB bounded regular-file read with a leading-`{`
  JSON pre-filter.
- **Query debounce**: `query_delay_ms` (`0`–`300` ms) applies a trailing
  debounce to async community plugin queries only; pending requests are
  cancelled on clear/empty/whitespace queries, `?`, Snippets mode, explicit
  built-in-only queries, or newer keystrokes.
- **Mode-specific empty states**: Empty states tailor copy to Apps vs Snippets
  mode (Snippets mode includes an **Open Library** button).
- **Usage boost**: When `usage_boost=true`, launched items are recorded in
  `usage.tsv` and receive a Blood-computed recency/frequency bonus
  (`blaunch_calc_usage_boost`) on top of `blaunch_rank`.
- **Query history**: Executed launcher queries are saved to `history.tsv` (up to
  `50` entries).
- **Wraparound & paging**: `Up`/`Down` wraps when `wrap_selection=true`, and
  `PageUp`/`PageDown`/`Home`/`End` jump quickly through results.
- **Inline Action Panel (`Ctrl+K` / `Ctrl+O`)**: Context actions render cleanly
  inside the palette theme (including `Run as Administrator`, context-accurate
  copy labels — `Copy expansion`, `Copy target`, `Copy error`, `Copy text`,
  `Copy name`, `Copy result` / `Copy value`, and `Copy path` — **Toggle
  Preview**, and community plugin `context_menu` items).
- **Preview pane (`Ctrl+P` or `Ctrl+K` → Toggle Preview)**: Inspect multiline
  snippets, commands, or plugin details without leaving the palette (also shown
  automatically in Snippets mode). Adapts to palette width: rendered
  side-by-side when `window_width >= 720`, and stacked below results on narrower
  palettes.
- **Help & FAQ (`F1`)**: Jump straight to searchable prefixes, shortcuts, and
  FAQ in **Settings → Help**.
- **Single-click launch & compact empty query**: Configurable via
  `single_click_launch` and `compact_empty_query`.
- **Minimal defaults**: `show_badges` and `show_result_numbers` default to
  `false` for a cleaner row layout; both can be toggled in **Settings →
  Appearance**.

### Global & palette text expansion

- **Palette mode**: Toggle with `Ctrl+Shift+Space` inside the palette (or run
  `BLaunch.exe --snippets`), search a trigger, and press `Enter` to restore
  focus and insert Unicode text.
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

Stored at `<config-dir>\settings.ini` — by default
`%LOCALAPPDATA%\BLaunch\settings.ini`, or `<exe_dir>\data\settings.ini` in
opt-in portable mode (when a writable `data\` folder exists next to
`BLaunch.exe`), or `%BLAUNCH_CONFIG_DIR%\settings.ini` when overridden. UTF-8,
`key=value` format, written
atomically via Blood (`std.sys.Fs.write_atomic`). Blank lines and `#`, `;`, `[`
lines are ignored; unknown keys are preserved/ignored safely.

All **25** keys saved by BLaunch:

| Key | Type | Allowed values | Default | Description |
| --- | --- | --- | --- | --- |
| `theme` | string | Built-in (`blood`, `charcoal`, `black`, `nord`, `catppuccin-mocha`, `tokyo-night`, `light`, `catppuccin-latte`, `solarized-light`, `rose-pine-dawn`; legacy `white` aliases to `light`) or custom key from `themes\*.json` | `blood` | Active color theme key (case-insensitive). |
| `start_with_windows` | bool | `true` / `false` (`1`/`0`, `yes`/`no`) | `false` | Adds/removes `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\BLaunch`. |
| `start_hidden_in_tray` | bool | bool | `true` | Starts silently in the notification area without showing the palette. |
| `show_tray_icon` | bool | bool | `true` | Shows or hides the BLaunch notification area icon. |
| `max_results` | int | `5`–`12` | `7` | Maximum visible rows in the palette. |
| `window_width` | int | `520`–`920` | `660` | Palette width in logical pixels. |
| `position_mode` | enum | `upper`, `center`, `top-left`, `top-right`, `left`, `right`, `bottom-left`, `bottom-center`, `bottom-right` (legacy `remember` aliases to `upper`) | `upper` | Preset placement spot when no custom dragged position is saved. |
| `last_x` | int | screen X coordinate | `-1` | Last dragged palette left edge (`-1` unset; always restored when valid). |
| `last_y` | int | screen Y coordinate | `-1` | Last dragged palette top edge (`-1` unset; always restored when valid). |
| `query_delay_ms` | int | `0`–`300` | `0` | Trailing debounce (ms) for async community plugin queries only; cancelled on clear/empty/snippets/newer query. |
| `wrap_selection` | bool | bool | `true` | Wraps `Up`/`Down` selection between first and last result. |
| `show_icons` | bool | bool | `true` | Displays row icon tiles / shell app icons. |
| `show_subtitles` | bool | bool | `true` | Displays secondary target/description/preview text on each row. |
| `show_badges` | bool | bool | `false` | Displays source badges (`Start Menu`, `Custom`, `Ad-hoc`, `Snippet`, plugin badge). |
| `show_shortcut_hints` | bool | bool | `true` | Deprecated (retained for config/ABI compatibility; palette footer was removed). |
| `show_result_numbers` | bool | bool | `false` | Displays `Alt+1`–`Alt+9` quick-launch index markers on actionable rows. |
| `calc_global` | bool | bool | `true` | Evaluates math expressions inline without requiring `=`. |
| `usage_boost` | bool | bool | `true` | Boosts frequently/recently used items using `usage.tsv`. |
| `single_click_launch` | bool | bool | `true` | Launches/activates a result on single click. |
| `compact_empty_query` | bool | bool | `false` | Keeps the palette compact when the query is empty. |
| `search_engine` | enum | `google`, `duckduckgo` (`ddg`), `bing`, `github` | `google` | Default engine used by `blaunch.web`. |
| `snippet_global_expand` | bool | bool | `true` | Enables global `WH_KEYBOARD_LL` snippet trigger expansion. |
| `snippet_trigger_mode` | enum | `immediate`, `tab`, `space`, `enter`, `space_tab` | `tab` | Confirmation key required to expand a typed snippet trigger globally. |
| `snippet_palette_insert` | bool | bool | `true` | Inserts snippet directly into the previously focused input from the palette. |
| `snippet_excluded_apps` | string | comma/semicolon exe list | `""` | Apps excluded from global snippet expansion (e.g. password managers or games). |

## Themes

### Built-in themes (`src/ui_theme.blood` & `src/themes.blood`)

BLaunch ships with **10 curated built-in themes** (**6 dark + 4 light**), shared
1:1 between the `pkg/ui` renderer (`src/ui_theme.blood`), the core registry
(`src/themes.blood`), and `ThemeId` (`native/blaunch.h`). Settings groups them
into balanced 2-column grids of mini-preview cards under **Dark · 6** and
**Light · 4**.

| Index | Key | Name | Polarity | Accent | Source / License |
| --- | --- | --- | --- | --- | --- |
| `0` | `blood` | **Obsidian Crimson** | Dark | `#DC2626` | BLaunch default |
| `1` | `charcoal` | **Graphite Slate** | Dark | `#5E9BFF` | BLaunch |
| `2` | `black` | **Midnight OLED** | Dark | `#DC2626` | BLaunch |
| `3` | `nord` | **Nord** | Dark | `#88C0D0` | `nordtheme/nord` (MIT) |
| `4` | `catppuccin-mocha` | **Catppuccin Mocha** | Dark | `#CBA6F7` | `catppuccin/palette` (MIT) |
| `5` | `tokyo-night` | **Tokyo Night** | Dark | `#7AA2F7` | `folke/tokyonight.nvim` (MIT) |
| `6` | `light` | **Paper Light** | Light | `#DC2626` | BLaunch (legacy `white` aliases here) |
| `7` | `catppuccin-latte` | **Catppuccin Latte** | Light | `#8839EF` | `catppuccin/palette` (MIT) |
| `8` | `solarized-light` | **Solarized Light** | Light | `#268BD2` | `altercation/solarized` (MIT) |
| `9` | `rose-pine-dawn` | **Rosé Pine Dawn** | Light | `#B4637A` | `rose-pine/rose-pine-theme` (MIT) |

Community color palettes are adapted under their **MIT Licenses** (for Dracula,
only the community edition is MIT — the paid Dracula Pro palette is separate).

### Custom JSON themes (`src/themes.blood`)

The theme registry supports the `10` built-in themes plus up to `22` custom
`.json` theme files dropped into `<config-dir>\themes\` (default
`%LOCALAPPDATA%\BLaunch\themes\`, or `<exe_dir>\data\themes\` in portable mode)
(`MAX_THEMES = 32`). Custom theme JSON files are parsed in Blood via
`std.json.Cursor` (`blaunch_parse_theme_json`).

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
| `Ctrl+Shift+Space` | Palette | Toggle between App Launcher and Text Expander modes. |
| `Up` / `Down` | Palette | Move selection through results (wraps when `wrap_selection=true`). |
| `Tab` / `Shift+Tab` | Palette | Move selection to next / previous result (wraps when `wrap_selection=true`). |
| `PageUp` / `PageDown` / `Home` / `End` | Palette | Jump through the visible result list. |
| `Enter` | Palette | Execute selected app, command, ad-hoc input, snippet, or plugin result. |
| `Alt+Enter` / `Ctrl+Shift+Enter` | Palette | Run selected command or app as Administrator. |
| `Alt+1`–`Alt+9` | Palette | Quick-launch the 1st through 9th visible result immediately. |
| `Ctrl+K` / `Ctrl+O` | Palette | Toggle inline action panel (context actions and community plugin `context_menu`). |
| `Ctrl+P` | Palette | Toggle adaptive preview pane (side-by-side at width ≥ 720, stacked below when narrower). |
| `F1` | Palette / Hub | Open **Help & FAQ** with search bar focused. |
| `Ctrl+Shift+C` | Palette | Copy selected item's path/target (or expansion for snippets). |
| `Ctrl+,` | Palette | Open Settings (8 left-rail sections). |
| `Esc` | Palette | Close any open overlay, or clear the query and hide the palette immediately. |
