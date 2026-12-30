# BLaunch Settings Memory & Idle Wakeup Profile

Measured on December 30, 2026 on Windows 10/11 x64 (`build\BLaunch.exe`,
Blood `0.0.27`, isolated temporary `BLAUNCH_CONFIG_DIR`).

## Tools & scope

- **Available:** `wpr.exe` (Windows Performance Recorder `10.0.26100`),
  `typeperf.exe`, `Win32_PerfRawData_PerfProc_Thread` context-switch counters,
  and .NET `Process` memory/handle/thread/CPU counters.
- **Not installed / non-elevated:** `vmmap.exe` and `xperf.exe` are not
  installed, and ETW/WPR kernel traces were not captured in this non-elevated
  session. The numbers below measure main-process counters directly across
  cold start, open, close (`WM_CLOSE` confirmed via `EnumWindows`), 30 s
  settle, 5 repeated open/close cycles, and 10 s idle windows.

## Historical audit vs current baseline

| Measurement | Working Set (MiB) | Private Bytes (MiB) | Notes |
| --- | ---: | ---: | --- |
| Prior baseline — hidden | 90.8 | 166.1 | Pre-`BLOOD_UI_CLEARTYPE=0` |
| Prior baseline — Settings open | 171.3 | 252.8 | +86.7 MiB private |
| Prior baseline — 3 s after close | 148.3 | 226.5 | +60.4 MiB retained |
| Current build — hidden start (1.5 s) | 116.9 | 106.4 | `BLOOD_UI_CLEARTYPE=0` default |
| Current build — Settings open (1.5 s) | 121.4 | 111.3 | **+4.9 MiB private** |
| Current build — 3 s after `WM_CLOSE` | 122.9 | 110.2 | Window confirmed closed |
| Current build — 30 s after `WM_CLOSE` | 118.9 | 106.6 | **+0.2 MiB vs cold start** |
| Current build — final after 5 cycles + 10 s idle | 104.9 | 106.6 | **+0.2 MiB vs cold start** |

The primary cause of the earlier 252.8 MiB Settings spike was the per-window
ClearType companion atlas (`2048×2048` RGBA8 CPU + GPU/upload), already
mitigated by defaulting `BLOOD_UI_CLEARTYPE=0` in `native/os_bridge.c`.

## 5-cycle plateau test (no leak)

Each cycle sent `--settings`, waited 1 s, verified `BLaunch — Library & Settings`
was visible, sent `WM_CLOSE`, waited 1 s, and verified zero visible windows.

| Phase | WS (MiB) | Private (MiB) | Handles | Threads | Visible Windows |
| --- | ---: | ---: | ---: | ---: | --- |
| `hidden_start_1.5s` | 116.9 | 106.4 | 565 | 14 | none |
| `settings_open_1.5s` | 121.4 | 111.3 | 583 | 15 | Hub |
| `after_wmclose_3s` | 122.9 | 110.2 | 584 | 15 | none |
| `after_wmclose_30s` | 118.9 | 106.6 | 581 | 16 | none |
| `cycle_1_open` / `closed` | 121.9 / 123.9 | 112.2 / 112.2 | 578 / 578 | 14 / 14 | Hub / none |
| `cycle_2_open` / `closed` | 124.1 / 127.3 | 114.3 / 114.2 | 578 / 578 | 14 / 14 | Hub / none |
| `cycle_3_open` / `closed` | 126.5 / 129.9 | 114.6 / 114.6 | 578 / 578 | 14 / 14 | Hub / none |
| `cycle_4_open` / `closed` | 129.0 / 132.3 | 117.3 / 117.3 | 578 / 578 | 14 / 14 | Hub / none |
| `cycle_5_open` / `closed` | 128.8 / 131.8 | 116.2 / 116.0 | 578 / 578 | 14 / 14 | Hub / none |
| `hidden_final` (after 10 s idle) | 104.9 | 106.6 | 576 | 15 | none |

- Handles stayed completely flat (`578` across all 5 cycles).
- Private bytes plateaued during rapid toggling (`112.2 → 117.3 → 116.0 MiB`)
  and dropped straight back to **`106.6 MiB`** once idle (D3D12/DXGI transient
  pool reclamation), ruling out a sustained memory or handle leak.

## Adaptive idle wakeups (before vs after)

Before this change, `src/app.blood` polled at a fixed `32 ms` (`~31 Hz`) even
while both windows were hidden in the tray. It now switches to `250 ms`
(`4 Hz`) when hidden with no active toast, save badge, or pending async query,
and registers the live UI `HWND` with `blaunch_os_set_wake_hwnd` so
`push_event()` wakes the UI loop immediately via `PostMessageW(wh, WM_NULL, 0, 0)`.

| 10 s hidden tray-only idle | CPU delta (ms) | % of 1 core | Context switches |
| --- | ---: | ---: | ---: |
| Before (fixed `32 ms` poll) | 156.3 | 1.56% | not sampled |
| After (adaptive `250 ms` + `WM_NULL` wake) | **31.3** | **0.31%** | **153** (~15.3/s total) |
| Initial tray-only idle (before any window) | **31.3** | **0.31%** | **222** (~22.2/s total) |

That is a **5.0× reduction in idle CPU time** in the tray-only state while
preserving immediate hotkey/tray/IPC wakeup.

## Follow-up if deeper attribution is needed

For per-allocation stack or GPU-memory attribution (not needed to rule out a
leak here), capture an elevated WPR trace (`wpr -start GeneralProfile -start VirtualAllocation`)
or open the process in Sysinternals VMMap during an open → query → Settings → close loop.
