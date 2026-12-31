# BLaunch Plugin Ecosystem

BLaunch supports two distinct classes of plugins: **Built-in plugins**
(compiled directly into BLaunch in Blood) and **Community plugins** (external
extensions running out-of-process using a Flow Launcher-compatible JSON-RPC
protocol over stdio).

## Blood vs C inside the plugin subsystem

Today, the safety-critical and pure parts of plugins live in **Blood**:

| Component | Module | Details |
| --- | --- | --- |
| **Math, keyword, ID, URL & boost rules** | `src/plugins/plugins.blood` | `eval_math`, `blaunch_match_keyword`, `blaunch_valid_plugin_id`, `blaunch_normalize_github_repo`, `blaunch_valid_action_keyword`, `blaunch_calc_usage_boost`. |
| **Built-in pure helpers** | `src/plugins/plugins_1p.blood` | RFC 3986 URL encode, preview collapse, word count, calc number format, clipboard text transforms. |
| **Runtime helpers** | `src/plugins/runtime.blood` | UUID v4 (`std.sys.Random`), initials, first-line preview, `std.time` timestamps & local date/time. |
| **`plugin.json` & JSON-RPC codec** | `src/plugins/json_manifest.blood` | `std.json` manifest reader, RPC request encoder, result parser, host action parameter parser. |
| **Safe `.zip` extraction** | `src/plugins/zip.blood` | In-process `pkg/zip` extractor enforcing zip-slip, rooted path, drive-letter, and size limits. |
| **Community stdio process runner** | `src/plugins/stdio.blood` | Out-of-process execution via `std.sys.spawn_io` / `IoChild` (`detached: false`, so Windows assigns a Job Object for child process-tree cleanup on close — **not** a security sandbox) with 25 ms cancellation polling. |
| **Win32 hooks & orchestration (C shim)** | `native/plugins.c` | Remaining built-in hit orchestration, `EnumWindows`, power APIs, `SHEmptyRecycleBinW`, trailing-debounce async query worker, and GitHub archive download (migration target for Tier 1 in [architecture.md](architecture.md#way-forward-more-blood)). |

## Should extensions be written in Blood?

- **Built-in plugins — Yes.**
  Core logic lives in Blood and is unit-tested with `blood test`. Built-in
  plugins require zero external runtimes, ship in-binary, and are officially
  supported.
- **Community plugins — No requirement.**
  Community plugins run **out-of-process** via Flow Launcher-compatible JSON-RPC
  over stdin/stdout with a `plugin.json` manifest. Authors can use Python,
  Node.js/JS/TS, PowerShell, or any compiled executable (including Blood).

> **Support & Security Boundary**
>
> **Only built-in plugins are supported by BLaunch.**
>
> All community plugins — whether installed from a local `.zip`, a local folder,
> or a GitHub repository — execute external scripts or binaries with your user
> account's permissions. Windows Job Object kill-on-close is used only to clean
> up child process trees on timeout, cancellation, or exit; it is **not** a
> security sandbox. Community plugins are strictly **user-managed and
> unsupported ("at your own risk")**. Inspect external code before installing
> or enabling it.

## Built-in plugins

All 12 built-in plugins are enabled out of the box, require no external runtime,
and can be toggled or given custom action keywords in **Settings → Plugins**
(persisted in `plugins.ini`).

| Plugin ID | Default keyword | Capabilities | Examples |
| --- | --- | --- | --- |
| `blaunch.calc` | `=` (also global when `calc_global=true`) | Arithmetic expression evaluation in Blood (`eval_math`). Displays as a hero card; copies result on `Enter`. | `= (12 + 8) * 3.5`, `42 * 1.08` |
| `blaunch.web` | `w` | Opens web searches in `search_engine` (`google`, `duckduckgo`/`ddg`, `bing`, `github`) or sub-engines (`g`, `ddg`, `b`, `gh`, `yt`, `wiki`). | `w blood lang`, `w gh blood` |
| `blaunch.sys` | `sys` | System commands: Lock, Sleep, Restart, Shutdown, Sign Out, Empty Recycle Bin, Toggle Dark/Light Theme, Reload, Open Config Folder, Open Plugins Folder. | `sys lock`, `sys theme`, `sys reload` |
| `blaunch.win` | `win` | Window switcher enumerating visible top-level windows (`EnumWindows`) and activating the chosen `HWND`. | `win terminal`, `win code` |
| `blaunch.clip` | `clip` | UUID v4, ISO-8601 & Unix timestamps, plus clipboard text transforms (upper, lower, title, trim, URL encode, char/word count). | `clip`, `clip uuid` |
| `blaunch.self` | `bl` | BLaunch actions: jump to Settings tabs, Manager, Reload Config & Apps, and switch themes live. | `bl plugins`, `bl blood`, `bl reload` |
| `blaunch.color` | `color` (also global `#hex`/`rgb()`/`hsl()`) | Color converter with live swatches (HEX, RGB, HSL, normalized float, complementary swatch) and WCAG contrast ratio vs white/black. | `#3b82f6`, `color coral` |
| `blaunch.units` | `conv` (also global unit/%/`0x`/`0b`) | Length, weight, temp, data, time, speed, volume, percentage math, and decimal/hex/bin/oct conversions with hero card output. Displays rounded to ≤ 4 fractional digits (trailing zeros stripped; full precision for `< 0.01` or `>= 1e15`), while subtitles and clipboard copy keep full precision. | `100 km to mi`, `72 f to c`, `255 to hex`, `15% of 240` |
| `blaunch.dev` | `dev` | Base64 encode/decode, unverified JWT decode, JSON pretty/minify, URL encode/decode, UUID v4, epoch ↔ ISO-8601 UTC, hex, and FNV-1a checksums. | `dev uuid`, `dev b64 hello`, `dev epoch 1735689600` |
| `blaunch.password` | `pw` | Strong passwords, alphanumeric, passphrases (200-word list), hex tokens, and PINs via `std.sys.Random` with entropy estimate. | `pw`, `pw 24`, `pw words 5`, `pw pin 6` |
| `blaunch.bookmarks` | `bm` | Searches local Chrome, Edge, and Brave `Bookmarks` JSON files via `std.json` + native mtime/size-keyed cache (`http`/`https` only): 4 MiB per-file read cap, leading-`{` JSON pre-filter, parsed entries cached in C until file mtime or size changes. | `bm github`, `bm docs` |
| `blaunch.files` | `file` | Scoped local file search via Windows Search (`SystemIndex` OLE DB provider). Strictly keyword-scoped so app search stays fast; rejects UNC/network paths, drops deleted/stale entries, and opens Indexing Options if `WSearch` is stopped. | `file report`, `file readme` |
| `blaunch.emoji` | `emoji` (also global `:name`) | Curated 192-entry emoji & Unicode symbol picker; `Enter` copies the bare glyph. | `:fire`, `:arrow`, `emoji check` |

## Installing and managing community plugins

Open **Settings → Plugins** (`Ctrl+,` → **Plugins** or `BLaunch.exe --plugins`).
The tab is split into **Installed** (plain `Built-in` / `Community` labels,
example hints, keyword collision warnings, and a `Try` button that prefills
the palette query) and **Add a plugin** (a searchable curated community
directory plus manual `.zip`, local folder, and GitHub installers).
All install and update operations run on a background worker thread and emit
`EV_PLUGIN_OP_DONE` so the UI stays responsive.

### Installation sources

- **Upload `.zip`**: Select a local archive containing `plugin.json` (at root or
  inside a top-level folder). Extracted in Blood (`src/plugins/zip.blood` using
  `pkg/zip`), which blocks **zip-slip** traversal (`..`, rooted paths, drive
  prefixes) and enforces:
  - Max archive size: **64 MiB**
  - Max entry count: **4,096**
  - Max single entry: **32 MiB**
  - Max total inflated bytes: **128 MiB**
- **Install local folder**: Select an unpacked folder containing a valid
  `plugin.json`. BLaunch validates the manifest and copies the plugin into
  `<config-dir>\plugins\<plugin-id>\` (`%LOCALAPPDATA%\BLaunch\plugins\<plugin-id>\`
  by default, or `<exe_dir>\data\plugins\<plugin-id>\` in portable mode).
- **Link / Install from GitHub**: Enter `owner/repo` or an HTTPS GitHub URL
  (`https://github.com/owner/repo`). Validated in Blood via
  `blaunch_normalize_github_repo`, downloaded with a `20` s metadata timeout and
  `60` s archive timeout (`120` s overall deadline), and extracted safely.

### Lifecycle management

- **Enable / Disable**: Toggle a plugin without deleting its files.
- **Keyword override**: Reassign any plugin's action keyword (validated by
  `blaunch_valid_action_keyword`, max `16` chars). Saved in `plugins.ini` as
  `<plugin_id><Tab><enabled 0|1><Tab><action_keyword>` so updates preserve it.
- **Update all**: Pulls the latest archive for GitHub-linked community plugins
  while preserving `plugins.ini` overrides.
- **Open folder / Remove**: Open the plugin folder in Explorer or delete a
  community plugin directory. (Built-in plugins can only be disabled, not
  removed.)

## `plugin.json` manifest schema

Parsed in Blood via `std.json` (`src/plugins/json_manifest.blood`).

| Field | Type | Required | Description |
| --- | --- | --- | --- |
| `ID` | string | No | Unique plugin identifier (falls back to folder name; validated by `blaunch_valid_plugin_id`). |
| `Name` | string | Yes | Display name shown in **Settings → Plugins**. |
| `Description` | string | No | Short summary. |
| `Author` | string | No | Plugin author name. |
| `Version` | string | No | Version string (e.g. `"1.0.0"`). |
| `ActionKeyword` | string | Yes | Trigger prefix (e.g. `"gh"`, `"tr"`, or `"*"` for global queries; falls back to `ActionKeywords[0]`). Max `16` chars. |
| `Language` | string | Yes | Runtime identifier (see below). |
| `Website` | string | No | Homepage or repository URL. |
| `IcoPath` | string | No | Relative path to plugin icon. |
| `ExecuteFileName` | string | Yes | Relative entry script or executable inside the plugin folder. |

### Supported runtimes

| `Language` value(s) | Host enum | Execution |
| --- | --- | --- |
| `executable` (`exe`) | `PLUGIN_LANG_EXECUTABLE` | Launches `ExecuteFileName` directly. |
| `python` (`python_v2`) | `PLUGIN_LANG_PYTHON` | Launches via `python` on `PATH` with `ExecuteFileName`. |
| `javascript`, `typescript`, `node` | `PLUGIN_LANG_NODE` | Launches via `node` on `PATH` with `ExecuteFileName`. |
| `powershell` (`ps1`) | `PLUGIN_LANG_POWERSHELL` | Launches via `powershell.exe` with `ExecuteFileName`. |
| Any other value | `PLUGIN_LANG_UNSUPPORTED` | Flagged as unsupported in **Settings → Plugins** and skipped. |

## JSON-RPC protocol over stdio

Community plugins are invoked out-of-process by `src/plugins/stdio.blood`
(`std.sys.spawn_io` / `IoChild`, `detached: false` so Windows assigns a
kill-on-close **Job Object** for child process-tree cleanup on timeout,
cancellation, or host exit — not a security sandbox). A single JSON-RPC request
is written to **stdin** and one JSON object is read from stdout.

### `query` request & response

```json
{
  "method": "query",
  "parameters": ["hello world"]
}
```

```json
{
  "result": [
    {
      "Title": "Result title",
      "SubTitle": "Secondary description",
      "IcoPath": "icon.png",
      "Score": 100,
      "AutoCompleteText": "kw hello world",
      "ContextData": "opaque-string-or-json",
      "JsonRPCAction": {
        "method": "copy",
        "parameters": ["hello world"],
        "dontHideAfterAction": false
      }
    }
  ]
}
```

- Up to `MAX_PLUGIN_RESULTS = 32` results per query.
- `ContextData` is forwarded to `context_menu` when opening the inline action
  panel (`Ctrl+K` / `Ctrl+O` or right-click), returning up to
  `MAX_PLUGIN_CTX = 16` actions.

### Built-in host actions

| Method | Aliases | Parameters | Behavior |
| --- | --- | --- | --- |
| `openUrl` | `Flow.Launcher.OpenUrl`, `BLaunch.OpenUrl` | `["https://..."]` | Opens the URL via `ShellExecuteW`. |
| `copy` | `Flow.Launcher.CopyToClipboard` | `["text"]` | Copies UTF-8 text to the Windows clipboard. |
| `shellRun` | `Flow.Launcher.ShellRun` | `["command or path"]` | Executes a shell target or command. |
| `changeQuery` | `Flow.Launcher.ChangeQuery` | `["new query", true]` | Replaces palette query text (optional second bool selects all / requeries). |
| `reQuery` | `Flow.Launcher.ReQuery` | `[]` | Re-runs the current query without closing. |
| `showMsg` | `Flow.Launcher.ShowMsg` | `["title", "message"]` | Displays a notification/message. |
| `OpenSettingDialog` | `Flow.Launcher.OpenSettingDialog` | `[]` | Opens BLaunch Settings. |

Set `"dontHideAfterAction": true` to keep the palette open after executing an
action. Any other `JsonRPCAction.method` is dispatched back to the plugin as
`{ "method": "<name>", "parameters": [...] }`.

### Debounce, timeouts & stale query cancellation

- **Trailing debounce (`query_delay_ms`, `0`–`300` ms):** Applies **only** to
  async community plugin queries (built-in plugins always run immediately).
  Pending debounced queries are cancelled on clear/empty/whitespace input, `?`,
  Snippets mode, explicit built-in-only keyword queries, or whenever a newer
  query arrives.
- **Query timeout:** `1500` ms (`PLUGIN_QUERY_TIMEOUT_MS`)
- **Action / `context_menu` timeout:** `5000` ms (`PLUGIN_ACTION_TIMEOUT_MS`)
- **Stdout cap:** `512` KB (`PLUGIN_MAX_STDOUT_BYTES`)
- **Cancellation:** Every keystroke increments a monotonic `query_gen`. Blood's
  `src/plugins/stdio.blood` polls cancellation every `25` ms and terminates
  stale or timed-out child process trees via Job Object cleanup. When results
  arrive (`EV_PLUGIN_RESULTS`), stale generations are discarded.

## Minimal Python example plugin

Create a folder with `plugin.json` and `main.py`, then install it via
**Settings → Plugins → Install local folder** (or zip it and use
**Upload `.zip`**).

### `plugin.json`

```json
{
  "ID": "example.echo",
  "ActionKeyword": "echo",
  "Name": "Echo",
  "Description": "Minimal BLaunch / Flow Launcher compatible Python plugin.",
  "Author": "You",
  "Version": "0.1.0",
  "Language": "python",
  "Website": "https://example.com",
  "IcoPath": "icon.png",
  "ExecuteFileName": "main.py"
}
```

### `main.py`

```python
import json
import sys


def handle_query(arg: str) -> dict:
    text = arg.strip() or "hello world"
    return {
        "result": [
            {
                "Title": f"Echo: {text}",
                "SubTitle": "Enter to copy, Ctrl+K for more actions",
                "AutoCompleteText": f"echo {text}",
                "ContextData": text,
                "Score": 100,
                "JsonRPCAction": {
                    "method": "copy",
                    "parameters": [text],
                    "dontHideAfterAction": False,
                },
            }
        ]
    }


def handle_context_menu(data: str) -> dict:
    return {
        "result": [
            {
                "Title": "Copy UPPERCASE",
                "JsonRPCAction": {
                    "method": "copy",
                    "parameters": [data.upper()],
                },
            },
            {
                "Title": "Re-query as lowercase",
                "JsonRPCAction": {
                    "method": "changeQuery",
                    "parameters": [f"echo {data.lower()}"],
                    "dontHideAfterAction": True,
                },
            },
        ]
    }


def main() -> None:
    raw = sys.stdin.read()
    req = json.loads(raw) if raw.strip() else {}
    method = req.get("method", "query")
    params = req.get("parameters", [""])
    first = str(params[0]) if params else ""

    if method == "query":
        resp = handle_query(first)
    elif method == "context_menu":
        resp = handle_context_menu(first)
    else:
        resp = {"result": []}

    sys.stdout.write(json.dumps(resp))
    sys.stdout.flush()


if __name__ == "__main__":
    main()
```

Third-party plugins are strictly **user-managed and unsupported**. Always review
external code before installing.
