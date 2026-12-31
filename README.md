# BLaunch

**BLaunch** (`0.1.2`) is a fast, keyboard-first **Windows tray launcher and
text expander** built on [Blood](docs/architecture.md) (`0.0.27`).

Press a hotkey from anywhere to launch installed apps and Microsoft Store apps,
run custom commands, open URLs or local paths, convert units and colors, generate
passwords, search browser bookmarks, switch windows, expand text snippets, and
run optional third-party plugins — all from a lightweight, GPU-rendered floating
palette.

> Looking for Blood vs C breakdowns, the FFI boundary, project layout, or the
> migration roadmap? See **[docs/architecture.md](docs/architecture.md)**.

![BLaunch floating launcher palette in the Paper Light theme showing filtered app results with real shell icons and highlighted match characters](docs/images/blaunch-windows-launcher.png)

## What BLaunch can do

### Launch apps, commands, URLs & paths

- **Start Menu & Microsoft Store apps** — Discovered in the background without
  slowing down startup, with real shell icons loaded lazily.
- **Custom commands & shortcuts** — Save frequently used executables, scripts,
  URLs, or shell commands in `commands.tsv` and edit them in the **Library**.
- **Ad-hoc execution** — Type a URL (`https://...`, `mailto:...`,
  `ms-settings:...`), a local or network path (`C:\...`, `\\server\share`), or
  an explicit shell command (`>ipconfig`) and press `Enter` to run it.
- **Smart keyboard-first search** — Fuzzy, prefix, word-break, `.exe` alias,
  and bounded typo-tolerant matching with highlighted match characters, usage
  boost for frequent items, query history (`Alt+Up` / `Alt+Down`),
  `Alt+1`–`Alt+9` quick launch, `Tab` / `Shift+Tab` result navigation,
  `Ctrl+K` / `Ctrl+O` inline action panel (including **Run as Administrator**,
  context-accurate copy labels, and **Toggle Preview**), mode-specific empty states,
  distinct calculator error styling, and `F1` Help & FAQ.

### 12 built-in plugins (ready out of the box)

No external runtimes are required. Every built-in plugin can be toggled or given
a custom trigger keyword in **Settings → Plugins**.

| Plugin | Default trigger | What it does | Example |
| --- | --- | --- | --- |
| **Calculator** (`blaunch.calc`) | `=` *(also inline)* | Evaluates arithmetic expressions in a hero card; `Enter` copies the result. | `= (12 + 8) * 3.5`, `42 * 1.08` |
| **Web Search** (`blaunch.web`) | `w` | Searches Google, DuckDuckGo, Bing, GitHub, or sub-engines (`g`, `ddg`, `b`, `gh`, `yt`, `wiki`). | `w blood lang`, `w gh blood` |
| **System** (`blaunch.sys`) | `sys` | Lock, Sleep, Restart, Shutdown, Sign Out, Empty Recycle Bin, toggle dark/light theme, reload, open config/plugins folders. | `sys lock`, `sys theme` |
| **Windows** (`blaunch.win`) | `win` | Lists open top-level windows and switches focus to the selected window. | `win terminal`, `win code` |
| **Clipboard & Time** (`blaunch.clip`) | `clip` | Generates UUID v4 and ISO-8601/Unix timestamps; transforms clipboard text (case, trim, URL encode, word count). | `clip`, `clip uuid` |
| **BLaunch Self** (`blaunch.self`) | `bl` | Jumps to Settings tabs, opens Library, reloads config & apps, and switches themes live. | `bl plugins`, `bl reload` |
| **Color Converter** (`blaunch.color`) | `color` *(also inline)* | Converts HEX, RGB, HSL, and normalized floats with live swatches and WCAG contrast ratios. | `#3b82f6`, `color coral` |
| **Unit & Base Converter** (`blaunch.units`) | `conv` *(also inline)* | Converts length, weight, temperature, data, time, speed, volume, percentages, and dec/hex/bin/oct. Displays ≤ 4 decimals (trailing zeros stripped); copies full precision. | `100 km to mi`, `72 f to c`, `255 to hex`, `15% of 240` |
| **Developer Toolkit** (`blaunch.dev`) | `dev` | Base64 encode/decode, JWT decode (unverified), JSON format/minify, URL encode/decode, UUID v4, epoch ↔ ISO-8601, hex, FNV-1a checksums. | `dev uuid`, `dev b64 hello`, `dev epoch 1735689600` |
| **Password Generator** (`blaunch.password`) | `pw` | Generates passwords, alphanumeric strings, passphrases, hex tokens, and PINs with entropy estimates. | `pw`, `pw 24`, `pw words 5`, `pw pin 6` |
| **Chromium Bookmarks** (`blaunch.bookmarks`) | `bm` | Searches local Chrome, Edge, and Brave bookmarks (`http`/`https` only) via a 4 MiB bounded read with leading-`{` JSON pre-filtering. | `bm github`, `bm docs` |
| **Emoji & Symbols** (`blaunch.emoji`) | `emoji` *(also `:name`)* | Searches curated emojis and Unicode symbols; `Enter` copies the glyph. | `:fire`, `:arrow`, `emoji check` |

### Expand text snippets anywhere

- **Palette mode** (`Ctrl+Shift+Space` inside the palette or `--snippets`) —
  Search saved abbreviations such as `;thanks` and press `Enter` to restore
  focus to the previous app and insert multiline Unicode text.
- **Global typing expansion** (optional, on by default) — Expand typed triggers
  directly in other apps using `immediate`, `tab`, `space`, `enter`, or
  `space_tab` trigger modes, with per-app exclusions (`snippet_excluded_apps`).
- **Dynamic placeholders** — Use `{date}`, `{time}`, `{clipboard}`, and
  `{cursor}` inside snippet templates.

> Windows may block synthetic text insertion into elevated (Administrator)
> windows.

### Customize look, feel & behavior

- **8-section Settings (`Ctrl+,`)** — **General**, **Appearance**, **Results**,
  **Shortcuts**, **Plugins**, **Automation & CLI**, **Help**, and **About**.
- **Library / Manager** — Add, edit, and delete **Commands**, **Snippets**, and
  browse discovered **Apps**.
- **Themes & placement** — Choose from 10 built-in UI themes (6 dark + 4 light:
  **Obsidian Crimson**, **Graphite Slate**, **Midnight OLED**, **Nord**,
  **Catppuccin Mocha**, **Tokyo Night**, **Paper Light**, **Catppuccin Latte**,
  **Solarized Light**, and **Rosé Pine Dawn**) or load custom JSON themes from
  `themes\*.json`, plus a 3×3 monitor placement picker and drag-to-remember
  positioning.
- **Game Mode** — Temporarily pause global hotkeys from the tray menu or
  **Settings → General** without quitting BLaunch.

![BLaunch Library and Settings window with the unified left rail and General settings tab](docs/images/blaunch-windows-settings.png)

### Automate with CLI & community plugins

- **CLI / Named Pipe IPC** — Drive modes, queries, saved commands, snippets,
  and Settings/Library tabs from Stream Deck, AutoHotkey, or scripts.
- **Community plugins (optional)** — Extend BLaunch with Flow
  Launcher-compatible JSON-RPC plugins over stdio (Python, Node.js, PowerShell,
  or native executables). Install from a `.zip`, local folder, or GitHub URL in
  **Settings → Plugins**. Community plugins run out-of-process with timeouts
  and zip-slip protection; they execute external code with your user
  permissions and are strictly user-managed / unsupported. See
  [docs/plugins.md](docs/plugins.md).

## Getting started

### 1. Build or obtain `BLaunch.exe`

Follow [Building from source](#building-from-source) below to produce
`build\BLaunch.exe`.

### 2. Launch BLaunch

Start `build\BLaunch.exe`. By default it runs silently in the system tray
without popping open a window (`start_hidden_in_tray=true`). If you do not see
the **B** icon, check the tray overflow area (`^`).

To start with the palette open immediately:

```powershell
.\build\BLaunch.exe --open
```

### 3. First things to try

- Press **`Shift+Esc`** to open the launcher and type an app name, `100 km to mi`,
  `#3b82f6`, `pw 24`, `:fire`, or `= (12 + 8) * 3.5`.
- Press **`Ctrl+Shift+Space`** inside the palette (or run `--snippets`) to
  switch between Launcher and Text Expander modes.
- Press **`Ctrl+,`** (or click the gear icon / tray menu) to open **Settings**
  and customize themes, hotkeys, plugins, and text expansion.
- Press **`Ctrl+K`** (or right-click any row) to see extra actions such as
  **Run as Administrator**, copy value/path/expansion, open file location, or
  **Toggle Preview** (`Ctrl+P`).
- Press **`F1`** to open **Help & FAQ** with focus on the help search bar.

### Keyboard shortcuts

| Shortcut | Context | Action |
| --- | --- | --- |
| `Shift+Esc` | Global | Open App Launcher *(configurable in Settings → Shortcuts)* |
| `Ctrl+Shift+Space` | Palette | Toggle between App Launcher and Text Expander modes |
| `Up` / `Down` | Palette | Move through results *(wraps when enabled)* |
| `Tab` / `Shift+Tab` | Palette | Move to next / previous result *(wraps when enabled)* |
| `PageUp` / `PageDown` / `Home` / `End` | Palette | Jump through the visible result list |
| `Enter` | Palette | Open app, run command/ad-hoc/plugin result, or insert snippet |
| `Alt+Enter` / `Ctrl+Shift+Enter` | Palette | Run selected command or app as Administrator |
| `Alt+1`–`Alt+9` | Palette | Quick-launch the 1st–9th visible result immediately *(number badges off by default; enable in Settings → Appearance)* |
| `Ctrl+K` / `Ctrl+O` | Palette | Toggle inline action panel *(context actions and community plugin actions)* |
| `Ctrl+P` | Palette | Toggle preview pane *(side-by-side when width ≥ 720 pt, stacked below on narrower palettes)* |
| `F1` | Palette / Hub | Open **Help & FAQ** with search bar focused |
| `Ctrl+Shift+C` | Palette | Copy selected item's path/target *(or expansion for snippets)* |
| `Ctrl+,` | Palette | Open Settings |
| `Esc` | Palette | Close open overlays *(Actions / Preview)*, or clear query and hide the palette |

### CLI & automation

Running `BLaunch.exe` with flags sends commands to the running instance:

```powershell
BLaunch.exe --open                           # Show the launcher palette
BLaunch.exe --toggle                         # Toggle palette visibility
BLaunch.exe --snippets                       # Open in Text Expander mode
BLaunch.exe --query "w blood lang"           # Open with a pre-filled query
BLaunch.exe --settings appearance            # Open a Settings tab (general|appearance|search|shortcuts|plugins|automation; 'search' opens Results)
BLaunch.exe --plugins                        # Open Settings -> Plugins
BLaunch.exe --automation                     # Open Settings -> Automation & CLI
BLaunch.exe --manager snippets               # Open Library (commands|snippets|apps)
BLaunch.exe --run "My Command"               # Run a saved custom command by name
BLaunch.exe --expand ";thanks"               # Expand a saved snippet by trigger
BLaunch.exe --reload                         # Reload config, themes, plugins & apps
BLaunch.exe --quit                           # Exit BLaunch cleanly
BLaunch.exe --help                           # Print CLI help summary
```

### Configuration files

Settings and data are stored in one folder resolved in this order:

1. **`BLAUNCH_CONFIG_DIR`** — If set to an absolute path before launch.
2. **Portable mode (`<exe_dir>\data\`)** — If an existing, writable `data\`
   folder sits next to `BLaunch.exe` (create an empty `data\` folder to opt in;
   useful for portable drives or keeping a dev build separate from prod).
3. **`%LOCALAPPDATA%\BLaunch`** — Default fallback.

Edits are written atomically as UTF-8, and blank lines or `#` comments are ignored.

- `commands.tsv` — Saved custom commands (`name<Tab>target` or `name<Tab>target<Tab>args`)
- `snippets.tsv` — Text expander snippets (`;trigger<Tab>text`)
- `shortcuts.ini` — Global launcher hotkey (`launcher=`)
- `settings.ini` — All 25 UX, theme, results, window, and expander settings (see [docs/ux-and-themes.md](docs/ux-and-themes.md))
- `plugins.ini` — Enabled state and action keyword overrides for built-in and community plugins
- `history.tsv` — Recent launcher queries (up to 50)
- `usage.tsv` — Launch counts and recency timestamps for `usage_boost`
- `plugins/` — Installed third-party plugins (`<plugin-id>\plugin.json`)
- `plugin-data/` — Per-plugin persistent data directory
- `themes/` — Custom and imported JSON themes (`*.json`)

## Building from source

### Prerequisites

- **Windows 10 or 11** (64-bit) — BLaunch targets Windows only.
- **Blood (`0.0.25`)** — `blood.exe` installed and accessible (verify with
  `blood --version`).
- **Clang** with **`lld-link.exe`** — For example, LLVM-MinGW UCRT `x86_64`
  (both `clang.exe` and `lld-link.exe` are required to compile and link the
  native Windows shims).
- **Visual Studio C++ Build Tools** with a **Windows SDK** — Provides Windows
  headers and import libraries (`user32`, `gdi32`, `shell32`, `shlwapi`,
  `ole32`, `uuid`, `comctl32`, `advapi32`, `comdlg32`).
- **Optional:** **Python 3** (only needed if regenerating icons with
  `scripts\generate_icons.py` or running Python third-party plugins).

### Option 1: Build with `scripts\build.ps1` (recommended)

From the repository root in PowerShell:

```powershell
.\scripts\build.ps1 -Verify
```

`-Verify` runs `blood check`, `blood lint`, and `blood test`, then builds
`build\BLaunch.exe` (with the Windows GUI subsystem, application icon, and PE
`VERSIONINFO` embedded natively from `package.blood`).

If `blood.exe` or your `clang.exe` / `lld-link.exe` directory is not first on
`PATH`, pass explicit paths:

```powershell
.\scripts\build.ps1 `
    -Blood 'C:\dev\prg\blood\bin\blood.exe' `
    -LlvmBin 'C:\dev\tools\llvm-mingw-20261215-ucrt-x86_64\bin' `
    -Verify
```

### Option 2: Build manually with `blood`

```powershell
# 1. Point Blood at Clang + lld-link (skip if already first on PATH)
$llvmBin = 'C:\dev\tools\llvm-mingw-20261215-ucrt-x86_64\bin'
$env:PATH = "$llvmBin;$env:PATH"
$env:BLOOD_CC = Join-Path $llvmBin 'clang.exe'

# 2. Verify toolchain
blood --version
clang.exe --version
lld-link.exe --version

# 3. Check, lint, and run unit + headless UI tests
blood check
blood lint
blood test

# 4. Build the Windows GUI executable
New-Item -ItemType Directory -Path build -Force | Out-Null
blood build -o build\BLaunch.exe
```

### Troubleshooting builds

- **Locked `build\BLaunch.exe` (`errno 13`):** An existing instance is still
  running. Exit it from the tray icon or run `.\build\BLaunch.exe --quit` before
  rebuilding.
- **Missing `lld-link.exe`:** Make sure your Clang/LLVM `bin` directory
  contains `lld-link.exe` and is either first on `PATH` or passed via
  `-LlvmBin`.

### Testing

1. **Fast inner loop:** `blood test`
2. **Full verification gate:** `blood check`, `blood lint`, `blood test`, and
   `.\scripts\build.ps1 -Verify`
3. **Interactive desktop smoke test:** Close any running BLaunch instance and
   run:
   ```powershell
   .\scripts\test-desktop.ps1 -ExePath build\BLaunch.exe -Cycles 5 -CaptureDirectory .\captures
   ```
   Verifies PID-owned `BloodUiWindowClass` + `BLaunch.TrayHost` startup,
   open/dismiss latency, `--settings` window isolation, and clean `--quit`
   exit. All parameters (`-ExePath`, `-Cycles`, `-CaptureDirectory`,
   `-TimeoutMs`) are optional; `-CaptureDirectory` saves `palette.png` and
   `settings.png`. Leave the keyboard alone while it runs.

## Documentation

- **[Architecture](docs/architecture.md)** — Blood vs C breakdown, codebase
  metrics, file-by-file map, FFI boundary, threading/IPC model, and migration
  roadmap.
- **[UX Customizations & Themes](docs/ux-and-themes.md)** — Settings guide,
  complete `settings.ini` reference (all 25 keys), custom JSON theme format,
  Game Mode, text expander options, and shortcuts.
- **[Plugin Ecosystem](docs/plugins.md)** — Built-in plugins, community
  (out-of-process) plugin installation, `plugin.json` schema, JSON-RPC stdio
  protocol, security boundary, and a minimal Python example.
- **[Comparisons](docs/flow-comparison.md)** — How BLaunch compares with
  [Flow Launcher](docs/flow-comparison.md) and
  [Flux Launcher](docs/flux-comparison.md).
- **[Contributor & Agent Guidelines](AGENTS.md)** — Architecture conventions,
  security boundaries, and verification checklist.

## License

BLaunch is licensed under the [MIT License](LICENSE).
