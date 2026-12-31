// Win32 shim: Thin OS service bridge for Blood's pkg/ui app (ui.app.Runner).
// Handles ONLY Windows APIs that pkg/ui does not provide:
//   - System tray icon & context menu (Shell_NotifyIconW)
//   - Global hotkeys (RegisterHotKey / UnregisterHotKey)
//   - Single-instance mutex (Local\BLaunch.Palette)
//   - Bridging store.c / plugins.c / editor.c helpers to UTF-8 Blood buffers
#include "blaunch.h"
#include <winhttp.h>
#include <bcrypt.h>

#ifndef BCRYPT_SUCCESS
#define BCRYPT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

#define TRAY_CLASS L"BLaunch.TrayHost"
#define WM_TRAY_SYNC           (WM_APP + 40)
#define WM_TRAY_STOP           (WM_APP + 41)
#define WM_TRAY_PROBE_HOTKEY   (WM_APP + 42)
#define WM_TRAY_EXPAND_SNIPPET (WM_APP + 43)
#define WM_TRAY_INSERT_SNIPPET (WM_APP + 44)
#define TRAY_INSERT_TIMER      10
#define TRAY_CLIP_RESTORE_TIMER 11
#define EXP_BUF_CAP            96

#define EV_NONE           0
#define EV_OPEN_PALETTE   1
#define EV_OPEN_SNIPPETS  2
#define EV_OPEN_SETTINGS  3
#define EV_OPEN_MANAGER   4
#define EV_RELOAD         5
#define EV_QUIT           6
#define EV_INDEX_READY    7
#define EV_PLUGIN_RESULTS 8
#define EV_OPEN_PLUGINS   9
#define EV_CLI_COMMAND    10
#define EV_PLUGIN_OP_DONE 11
#define EV_ICON_READY     12
#define EV_UPDATE_DONE    13

#define UPD_OP_CHECK            1
#define UPD_OP_DOWNLOAD         2
#define UPD_STATUS_ERR          0
#define UPD_STATUS_OK           1
#define UPD_STATUS_NOT_MODIFIED 2

#define UPD_MAX_BODY_BYTES (512u * 1024u)
#define UPD_MAX_FILE_BYTES (64u * 1024u * 1024u)
#define UPD_MIN_EXE_BYTES  65536u
#define UPD_MIN_ZIP_BYTES  22u
#define UPD_MAX_REDIRECTS  5
#define UPD_USER_AGENT     L"BLaunch/0.1.2"
#define UPD_ETAG_CAP       256
#define UPD_URL_CAP        2048
#define UPD_PATH_CAP       1024
#define UPD_SHA_HEX_LEN    64

#define APP_ICON_PX        48
#define APP_ICON_BYTES     (APP_ICON_PX * APP_ICON_PX * 4)
#define APP_ICON_CACHE_CAP 256
#define APP_ICON_Q_CAP     256

#define HOTKEY_STATUS_FAILED           0
#define HOTKEY_STATUS_ACTIVE           1
#define HOTKEY_STATUS_PAUSED_GAME_MODE 2

#define HIT_KIND_APP     0
#define HIT_KIND_COMMAND 1
#define HIT_KIND_SNIPPET 2
#define HIT_KIND_ADHOC   3
#define HIT_KIND_PLUGIN  4

#define HIT_FLAG_NOOP          2
#define HIT_FLAG_CALC_HERO     4
#define HIT_FLAG_MONO          8
#define HIT_FLAG_HAS_SWATCH    16
#define HIT_FLAG_CAN_EDIT      64
#define HIT_FLAG_CAN_ADMIN     128
#define HIT_FLAG_PINNED        256

#define CAT_COMMANDS 0
#define CAT_SNIPPETS 1
#define CAT_APPS     2

#define SET_I_THEME          0
#define SET_I_START_WINDOWS  1
#define SET_I_START_HIDDEN   2
#define SET_I_SHOW_TRAY      3
#define SET_I_MAX_RESULTS    8
#define SET_I_WIDTH          9
#define SET_I_POSITION       13
#define SET_I_DELAY_MS       14
#define SET_I_WRAP_SEL       15
#define SET_I_SHOW_ICONS     16
#define SET_I_SHOW_SUBTITLES 17
#define SET_I_SHOW_BADGES    18
#define SET_I_SHOW_HINTS     19
#define SET_I_SHOW_NUMBERS   20
#define SET_I_CALC_GLOBAL    21
#define SET_I_USAGE_BOOST    22
#define SET_I_SINGLE_CLICK   23
#define SET_I_COMPACT_EMPTY  25
#define SET_I_SEARCH_ENGINE  26
#define SET_I_SNIPPET_GLOBAL 27
#define SET_I_SNIPPET_TRIGGER 28
#define SET_I_SNIPPET_PALETTE_INSERT 29
#define SET_I_GAME_MODE      31
#define SET_I_CLEAR_POS      32

#define SET_S_SNIPPET_EXCLUDED 0

#define PLG_FIELD_ID      0
#define PLG_FIELD_NAME    1
#define PLG_FIELD_DESC    2
#define PLG_FIELD_AUTHOR  3
#define PLG_FIELD_VERSION 4
#define PLG_FIELD_KEYWORD 5
#define PLG_FIELD_STATUS  6

#define MENU_GAME_MODE 151
#define EV_QUEUE_CAP 64
#define CMD_QUEUE_CAP 8
#define CMD_MAX_BYTES 4096

#define PLUGIN_OP_ZIP        0
#define PLUGIN_OP_FOLDER     1
#define PLUGIN_OP_GITHUB     2
#define PLUGIN_OP_UPDATE_ALL 3

typedef struct {
    int op;
    wchar_t arg[1024];
} PluginOpTask;

typedef struct {
    int32_t kind;
    int32_t arg;
} BridgeEvent;

typedef struct {
    int kind;
    int flags;
    int32_t score;
    int64_t last_ts;
    int match_start;
    int match_len;
    uint32_t swatch_rgb;
    wchar_t title[256];
    wchar_t subtitle[512];
    wchar_t badge[32];
    wchar_t initial[8];
    wchar_t autocomplete[256];
    wchar_t target[1024];
    wchar_t args[1024];
    wchar_t expansion[MAX_EXPANSION];
    wchar_t stable_id[192];
    PIDLIST_ABSOLUTE pidl; /* borrowed from g_apps */
    int plugin_result_idx;
    bool is_adhoc_shell;
} BridgeHit;

static HANDLE s_mutex = NULL;
static HANDLE s_tray_thread = NULL;
static HANDLE s_tray_ready = NULL;
static HWND s_tray_hwnd = NULL;
static HWND s_wake_hwnd = NULL;
static bool s_tray_added = false;
static bool s_tray_v4 = false;
static bool s_inited = false;
static volatile LONG s_settings_save_pending = 0;
static bool s_autostart_synced = false;
static bool s_autostart_last = false;
static bool s_hotkey_ok[2] = {false, true};
static DWORD s_hotkey_err[2] = {0, 0};
static DWORD s_probe_err = 0;
static UINT s_taskbar_created = 0;

// Win32 shim: global WH_KEYBOARD_LL text expander + SendInput insertion (no Blood std/pkg API).
typedef struct {
    wchar_t *trigger;
    wchar_t *expansion;
} ExpanderSnippet;

typedef struct {
    HWND target_wnd;
    HWND target_focus;
    DWORD target_thread;
    int backspaces;
    UINT trailing_vk;
    wchar_t *expansion;
    bool from_palette;
    ULONGLONG deadline;
} PendingExpReq;

static HHOOK s_exp_hook = NULL;
static CRITICAL_SECTION s_snip_lock;
static bool s_snip_lock_init = false;
static ExpanderSnippet *s_exp_snips = NULL;
static size_t s_exp_snip_count = 0;
static wchar_t s_exp_buf[EXP_BUF_CAP];
static size_t s_exp_buf_len = 0;
static HWND s_exp_fg = NULL;
static HWND s_exp_focus = NULL;
static HWND s_prev_hwnd = NULL;
static HWND s_prev_focus = NULL;
static DWORD s_prev_thread = 0;
static PendingExpReq s_pending_exp = {0};
static PendingExpReq s_pending_ins = {0};
static bool s_pending_ins_active = false;
static bool s_clip_restore_active = false;
static bool s_clip_restore_has_text = false;
static DWORD s_clip_restore_seq = 0;
static wchar_t *s_clip_restore_text = NULL;

static CRITICAL_SECTION s_ev_lock;
static bool s_ev_lock_init = false;
static BridgeEvent s_ev_q[EV_QUEUE_CAP];
static int s_ev_head = 0;
static int s_ev_tail = 0;

static char s_cmd_q[CMD_QUEUE_CAP][CMD_MAX_BYTES + 1];
static size_t s_cmd_len[CMD_QUEUE_CAP];
static int s_cmd_head = 0;
static int s_cmd_tail = 0;

static wchar_t s_last_msg[512];
static wchar_t s_plugin_op_msg[512];
static volatile LONG s_plugin_op_busy = 0;
static HANDLE s_plugin_op_thread = NULL;

// Win32 shim: Named Pipe IPC for single-instance CLI commands (no std API on Windows).
static wchar_t s_pipe_name[128];
static volatile LONG s_pipe_stop = 0;
static HANDLE s_pipe_thread = NULL;

// Win32 shim: lazy background IShellItemImageFactory app icon extraction (no Blood std/pkg API).
typedef struct {
    wchar_t name[256];
    uint8_t *rgba; /* APP_ICON_BYTES straight sRGB RGBA, top-down */
    bool ready;
    bool failed;
    uint64_t last_used;
} AppIconEntry;

typedef struct {
    wchar_t name[256];
    PIDLIST_ABSOLUTE pidl; /* cloned on UI thread, freed by worker */
} AppIconReq;

static const GUID BLAUNCH_OS_IID_IShellItemImageFactory = {
    0xbcc18b79, 0xba16, 0x442f, {0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b}
};

static CRITICAL_SECTION s_icon_lock;
static bool s_icon_lock_init = false;
static HANDLE s_icon_event = NULL;
static HANDLE s_icon_thread = NULL;
static volatile LONG s_icon_stop = 0;
static volatile LONG s_icon_ready_pending = 0;
static AppIconEntry s_icon_cache[APP_ICON_CACHE_CAP];
static AppIconReq s_icon_q[APP_ICON_Q_CAP];
static int s_icon_q_head = 0;
static int s_icon_q_tail = 0;
static int s_icon_q_count = 0;
static uint64_t s_icon_tick = 0;

static DWORD WINAPI os_icon_worker_main(LPVOID unused);
static void os_icon_shutdown(void);

// Win32 shim: WinHTTP Schannel HTTPS + CNG SHA-256 auto-update state.
typedef struct {
    int op;
    wchar_t url[UPD_URL_CAP];
    wchar_t etag[UPD_ETAG_CAP];
    wchar_t dest_path[UPD_PATH_CAP];
    wchar_t expected_sha256[80];
} UpdateTask;

static CRITICAL_SECTION s_upd_lock;
static bool s_upd_lock_init = false;
static volatile LONG s_upd_busy = 0;
static volatile LONG s_upd_stop = 0;
static HANDLE s_upd_thread = NULL;

static bool s_upd_res_ready = false;
static int32_t s_upd_res_op = 0;
static int32_t s_upd_res_ok = UPD_STATUS_ERR;
static int32_t s_upd_res_http = 0;
static uint8_t *s_upd_res_body = NULL;
static size_t s_upd_res_body_len = 0;
static char s_upd_res_etag[UPD_ETAG_CAP];
static size_t s_upd_res_etag_len = 0;

static BridgeHit s_hits[MAX_TOTAL_HITS];
static int s_hit_count = 0;
static bool s_is_recent_section = false;
static PluginResult s_plug_res[MAX_PLUGIN_RESULTS];
static int s_plug_res_count = 0;
static uint32_t s_last_query_gen = 0;
static bool s_has_async = false;
static wchar_t s_last_raw_query[MAX_QUERY + 1];
static wchar_t s_last_fold_query[MAX_QUERY + 1];
static int s_last_snippets_mode = 0;

/* Cached context menu actions for the active hit */
static int s_ctx_hit_idx = -1;
static uint32_t s_ctx_gen = 0;
static PluginContextAction s_ctx_actions[MAX_PLUGIN_CTX];
static int s_ctx_count = 0;

/* --- UTF-8 / UTF-16 conversion helpers --- */
static void u8_to_wide(const uint8_t *src, size_t len, wchar_t *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = L'\0';
    if (!src || len == 0) return;
    int need = MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, dst, (int)(cap - 1));
    if (need < 0) need = 0;
    dst[need] = L'\0';
}

static int32_t wide_to_u8(const wchar_t *src, uint8_t *dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    if (!src || !*src) return 0;
    int wlen = (int)wcslen(src);
    int n = WideCharToMultiByte(CP_UTF8, 0, src, wlen, (char *)dst, (int)cap, NULL, NULL);
    if (n <= 0) {
        /* Truncate safely by trimming source characters */
        size_t out = 0;
        for (int i = 0; i < wlen; ) {
            int step = 1;
            if (src[i] >= 0xD800 && src[i] <= 0xDBFF && i + 1 < wlen) step = 2;
            char tmp[8];
            int cb = WideCharToMultiByte(CP_UTF8, 0, src + i, step, tmp, (int)sizeof(tmp), NULL, NULL);
            if (cb <= 0 || out + (size_t)cb > cap) break;
            memcpy(dst + out, tmp, (size_t)cb);
            out += (size_t)cb;
            i += step;
        }
        return (int32_t)out;
    }
    return (int32_t)n;
}

static uint32_t colorref_to_rgb(COLORREF c) {
    return ((uint32_t)GetRValue(c) << 16) | ((uint32_t)GetGValue(c) << 8) | (uint32_t)GetBValue(c);
}

static void push_event(int32_t kind, int32_t arg) {
    if (!s_ev_lock_init) return;
    EnterCriticalSection(&s_ev_lock);
    int next = (s_ev_tail + 1) % EV_QUEUE_CAP;
    if (next != s_ev_head) {
        s_ev_q[s_ev_tail].kind = kind;
        s_ev_q[s_ev_tail].arg = arg;
        s_ev_tail = next;
    }
    LeaveCriticalSection(&s_ev_lock);
    HWND wh = (HWND)InterlockedCompareExchangePointer((PVOID volatile *)&s_wake_hwnd, NULL, NULL);
    if (wh && IsWindow(wh)) {
        PostMessageW(wh, WM_NULL, 0, 0);
    }
}

void blaunch_os_set_wake_hwnd(uint64_t hwnd) {
    HWND wh = (HWND)(uintptr_t)hwnd;
    InterlockedExchangePointer((PVOID volatile *)&s_wake_hwnd, (PVOID)wh);
}

static void set_last_msg_w(const wchar_t *s) {
    if (!s_ev_lock_init) {
        wcsncpy(s_last_msg, s ? s : L"", ARRAYSIZE(s_last_msg) - 1);
        s_last_msg[ARRAYSIZE(s_last_msg) - 1] = L'\0';
        return;
    }
    EnterCriticalSection(&s_ev_lock);
    wcsncpy(s_last_msg, s ? s : L"", ARRAYSIZE(s_last_msg) - 1);
    s_last_msg[ARRAYSIZE(s_last_msg) - 1] = L'\0';
    LeaveCriticalSection(&s_ev_lock);
}

static void set_plugin_op_msg_w(const wchar_t *s) {
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    wcsncpy(s_plugin_op_msg, s ? s : L"", ARRAYSIZE(s_plugin_op_msg) - 1);
    s_plugin_op_msg[ARRAYSIZE(s_plugin_op_msg) - 1] = L'\0';
    wcsncpy(s_last_msg, s ? s : L"", ARRAYSIZE(s_last_msg) - 1);
    s_last_msg[ARRAYSIZE(s_last_msg) - 1] = L'\0';
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
}

static void push_cmd_payload(const char *data, size_t len) {
    if (!data || len == 0 || !s_ev_lock_init) return;
    if (len > CMD_MAX_BYTES) len = CMD_MAX_BYTES;
    EnterCriticalSection(&s_ev_lock);
    int next = (s_cmd_tail + 1) % CMD_QUEUE_CAP;
    if (next != s_cmd_head) {
        memcpy(s_cmd_q[s_cmd_tail], data, len);
        s_cmd_q[s_cmd_tail][len] = '\0';
        s_cmd_len[s_cmd_tail] = len;
        s_cmd_tail = next;
    }
    LeaveCriticalSection(&s_ev_lock);
}

static void build_pipe_name(wchar_t *out, size_t cap) {
    wchar_t user[128] = {0};
    DWORD ulen = ARRAYSIZE(user);
    if (!GetUserNameW(user, &ulen) || !user[0]) {
        wcsncpy(user, L"default", ARRAYSIZE(user) - 1);
    }
    wchar_t clean[96];
    size_t o = 0;
    for (size_t i = 0; user[i] && o + 1 < ARRAYSIZE(clean); ++i) {
        wchar_t c = user[i];
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
            (c >= L'0' && c <= L'9') || c == L'_' || c == L'-') {
            clean[o++] = c;
        }
    }
    if (o == 0) {
        wcsncpy(clean, L"default", ARRAYSIZE(clean) - 1);
        clean[ARRAYSIZE(clean) - 1] = L'\0';
    } else {
        clean[o] = L'\0';
    }
    _snwprintf(out, cap - 1, L"\\\\.\\pipe\\BLaunch.Cmd.%ls", clean);
    out[cap - 1] = L'\0';
}

static void append_quoted_arg_w(wchar_t *out, size_t cap, size_t *pos, const wchar_t *arg) {
    if (!out || cap == 0 || !pos || !arg || *pos + 1 >= cap) return;
    if (*pos > 0) {
        out[(*pos)++] = L' ';
        out[*pos] = L'\0';
    }
    uint32_t wrote = blaunch_quote_windows_arg(arg, wcslen(arg), out + *pos, cap - *pos);
    *pos += (size_t)wrote;
    if (*pos >= cap) *pos = cap - 1;
    out[*pos] = L'\0';
}

static size_t collect_cli_args_u8(char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 0;
    wchar_t joined[2048];
    joined[0] = L'\0';
    size_t pos = 0;
    for (int i = 1; i < argc; ++i) {
        if (!argv[i] || !argv[i][0]) continue;
        if (_wcsicmp(argv[i], L"--headless-render") == 0) continue;
        if (_wcsicmp(argv[i], L"--cleanup-old") == 0) continue;
        if (_wcsnicmp(argv[i], L"--wait-pid=", 11) == 0) continue;
        if (_wcsicmp(argv[i], L"--wait-pid") == 0) {
            if (i + 1 < argc) ++i;
            continue;
        }
        append_quoted_arg_w(joined, ARRAYSIZE(joined), &pos, argv[i]);
    }
    LocalFree(argv);
    if (pos == 0) return 0;
    int32_t n = wide_to_u8(joined, (uint8_t *)out, cap - 1);
    if (n < 0) n = 0;
    out[n] = '\0';
    return (size_t)n;
}

static bool send_cli_via_pipe(const wchar_t *pipe_name, const char *payload, size_t len) {
    if (!pipe_name || !pipe_name[0] || !payload || len == 0) return false;
    if (len > CMD_MAX_BYTES) len = CMD_MAX_BYTES;
    for (int attempt = 0; attempt < 10; ++attempt) {
        HANDLE hp = CreateFileW(pipe_name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (hp != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            BOOL ok = WriteFile(hp, payload, (DWORD)len, &written, NULL);
            FlushFileBuffers(hp);
            CloseHandle(hp);
            return ok && written > 0;
        }
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipe_name, 50);
        } else {
            Sleep(50);
        }
    }
    return false;
}

static DWORD WINAPI pipe_listener_main(LPVOID unused) {
    (void)unused;
    while (InterlockedCompareExchange(&s_pipe_stop, 0, 0) == 0) {
        // Win32 shim: Named Pipe IPC for single-instance CLI commands (no std API on Windows).
        HANDLE hp = CreateNamedPipeW(s_pipe_name,
                                     PIPE_ACCESS_INBOUND,
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                     1,
                                     0,
                                     CMD_MAX_BYTES,
                                     0,
                                     NULL);
        if (hp == INVALID_HANDLE_VALUE) {
            Sleep(100);
            continue;
        }
        BOOL connected = ConnectNamedPipe(hp, NULL) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (InterlockedCompareExchange(&s_pipe_stop, 0, 0) != 0) {
            DisconnectNamedPipe(hp);
            CloseHandle(hp);
            break;
        }
        if (connected) {
            char buf[CMD_MAX_BYTES + 1];
            size_t total = 0;
            while (total < CMD_MAX_BYTES) {
                DWORD got = 0;
                BOOL ok = ReadFile(hp, buf + total, (DWORD)(CMD_MAX_BYTES - total), &got, NULL);
                if (!ok || got == 0) break;
                total += got;
            }
            buf[total] = '\0';
            if (total > 0) {
                push_cmd_payload(buf, total);
                push_event(EV_CLI_COMMAND, 0);
            }
        }
        DisconnectNamedPipe(hp);
        CloseHandle(hp);
    }
    return 0;
}

static void extract_initial(const wchar_t *name, wchar_t out[8]) {
    if (!name || !blaunch_extract_initial(name, wcslen(name), out, 8)) {
        out[0] = L'?';
        out[1] = L'\0';
    }
}

static void first_line_preview(const wchar_t *src, wchar_t *dst, size_t cap) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = L'\0'; return; }
    (void)blaunch_first_line_preview(src, wcslen(src), dst, cap);
}

static bool get_game_mode(void) {
    bool v;
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    v = g_settings.game_mode;
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    return v;
}

static void set_game_mode(bool enabled) {
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    g_settings.game_mode = enabled;
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
}

void request_tray_sync(void) {
    if (s_tray_hwnd) PostMessageW(s_tray_hwnd, WM_TRAY_SYNC, 0, 0);
}

static HWND focused_child_os(DWORD thread) {
    GUITHREADINFO info = { .cbSize = sizeof(info) };
    return thread && GetGUIThreadInfo(thread, &info) ? info.hwndFocus : NULL;
}

static void capture_prev_foreground(void) {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindow(fg)) return;
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return;
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    s_prev_hwnd = fg;
    s_prev_thread = tid;
    s_prev_focus = focused_child_os(tid);
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
}

static void expander_free_snapshot(void) {
    if (!s_snip_lock_init) return;
    EnterCriticalSection(&s_snip_lock);
    for (size_t i = 0; i < s_exp_snip_count; ++i) {
        free(s_exp_snips[i].trigger);
        free(s_exp_snips[i].expansion);
    }
    free(s_exp_snips);
    s_exp_snips = NULL;
    s_exp_snip_count = 0;
    LeaveCriticalSection(&s_snip_lock);
}

static void expander_sync_snippets(void) {
    if (!s_snip_lock_init) return;
    size_t n = g_snippets.count;
    ExpanderSnippet *next = n ? calloc(n, sizeof(*next)) : NULL;
    size_t out = 0;
    if (next) {
        for (size_t i = 0; i < n; ++i) {
            const Item *it = &g_snippets.items[i];
            if (!it->name || !it->name[0]) continue;
            next[out].trigger = _wcsdup(it->name);
            next[out].expansion = _wcsdup(it->expansion ? it->expansion : L"");
            if (next[out].trigger && next[out].expansion) {
                ++out;
            } else {
                free(next[out].trigger);
                free(next[out].expansion);
            }
        }
    }
    EnterCriticalSection(&s_snip_lock);
    for (size_t i = 0; i < s_exp_snip_count; ++i) {
        free(s_exp_snips[i].trigger);
        free(s_exp_snips[i].expansion);
    }
    free(s_exp_snips);
    s_exp_snips = next;
    s_exp_snip_count = out;
    LeaveCriticalSection(&s_snip_lock);
}

static void expander_clear_buf(void) {
    s_exp_buf[0] = L'\0';
    s_exp_buf_len = 0;
}

static void expander_push_char(wchar_t c) {
    if (s_exp_buf_len + 1 >= EXP_BUF_CAP) {
        memmove(s_exp_buf, s_exp_buf + 1, (EXP_BUF_CAP - 2) * sizeof(wchar_t));
        s_exp_buf_len = EXP_BUF_CAP - 2;
    }
    s_exp_buf[s_exp_buf_len++] = c;
    s_exp_buf[s_exp_buf_len] = L'\0';
}

static bool expander_is_fg_excluded(HWND fg) {
    if (!g_settings.snippet_excluded_apps[0]) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (!pid) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;
    wchar_t path[MAX_PATH] = {0};
    DWORD len = ARRAYSIZE(path);
    bool ok = QueryFullProcessImageNameW(proc, 0, path, &len) != FALSE;
    CloseHandle(proc);
    if (!ok || !path[0]) return false;
    const wchar_t *base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    return blaunch_expander_app_excluded(base, wcslen(base),
                                         g_settings.snippet_excluded_apps,
                                         wcslen(g_settings.snippet_excluded_apps)) != 0;
}

static bool expander_match_snapshot(const wchar_t *buf, size_t buf_len,
                                    wchar_t *out_exp, size_t exp_cap,
                                    size_t *out_trig_len) {
    bool found = false;
    size_t best_len = 0;
    if (!s_snip_lock_init || buf_len == 0) return false;
    EnterCriticalSection(&s_snip_lock);
    for (size_t i = 0; i < s_exp_snip_count; ++i) {
        const wchar_t *trig = s_exp_snips[i].trigger;
        if (!trig) continue;
        size_t tlen = wcslen(trig);
        if (tlen <= best_len) continue;
        if (blaunch_match_expander_buffer(buf, buf_len, trig, tlen, 1) != 0) {
            best_len = tlen;
            wcsncpy(out_exp, s_exp_snips[i].expansion, exp_cap - 1);
            out_exp[exp_cap - 1] = L'\0';
            found = true;
        }
    }
    LeaveCriticalSection(&s_snip_lock);
    if (found && out_trig_len) *out_trig_len = best_len;
    return found;
}

static void expand_snippet_with_cursor(const wchar_t *tmpl, wchar_t *out, size_t cap,
                                       int32_t *out_cursor_back) {
    if (out_cursor_back) *out_cursor_back = 0;
    wchar_t date_s[32] = {0}, time_s[32] = {0};
    (void)blaunch_now_local_date_time(date_s, ARRAYSIZE(date_s), time_s, ARRAYSIZE(time_s));
    wchar_t *clip = NULL;
    if (tmpl && wcsstr(tmpl, L"{clipboard}")) {
        clip = read_text_from_clipboard();
    }
    int32_t cursor_end = -1;
    int32_t n = blaunch_expand_template(tmpl ? tmpl : L"", tmpl ? wcslen(tmpl) : 0,
                                        date_s, wcslen(date_s),
                                        time_s, wcslen(time_s),
                                        clip ? clip : L"", clip ? wcslen(clip) : 0,
                                        out, cap > 0 ? cap - 1 : 0, &cursor_end, 1);
    free(clip);
    if (n < 0) n = 0;
    if (cap > 0) {
        if ((size_t)n >= cap) n = (int32_t)(cap - 1);
        out[n] = L'\0';
    }
    if (out_cursor_back && cursor_end > 0 && cursor_end <= n) {
        *out_cursor_back = cursor_end;
    }
}

// Win32 shim: detect Windows 11 Notepad / RichEditD2DPT controls that coalesce VK_PACKET batches.
static bool is_vk_packet_coalescing_target(HWND target_wnd, HWND target_focus) {
    wchar_t cls[128];
    if (target_focus && IsWindow(target_focus)) {
        cls[0] = L'\0';
        if (GetClassNameW(target_focus, cls, ARRAYSIZE(cls)) > 0 &&
            _wcsicmp(cls, L"RichEditD2DPT") == 0) {
            return true;
        }
    }
    if (target_wnd && IsWindow(target_wnd)) {
        cls[0] = L'\0';
        if (GetClassNameW(target_wnd, cls, ARRAYSIZE(cls)) > 0 &&
            _wcsicmp(cls, L"Notepad") == 0) {
            return true;
        }
    }
    return false;
}

static bool is_text_or_meta_clip_fmt(UINT fmt) {
    if (fmt == CF_UNICODETEXT || fmt == CF_TEXT || fmt == CF_OEMTEXT || fmt == CF_LOCALE) {
        return true;
    }
    wchar_t name[128] = {0};
    if (GetClipboardFormatNameW(fmt, name, ARRAYSIZE(name)) > 0) {
        if (_wcsicmp(name, L"ExcludeClipboardContentFromMonitorProcessing") == 0 ||
            _wcsicmp(name, L"CanIncludeInClipboardHistory") == 0 ||
            _wcsicmp(name, L"CanUploadToCloudClipboard") == 0 ||
            _wcsicmp(name, L"Clipboard Viewer Ignore") == 0) {
            return true;
        }
    }
    return false;
}

static void set_clipboard_dword_flag(const wchar_t *fmt_name, DWORD value) {
    UINT fmt = RegisterClipboardFormatW(fmt_name);
    if (!fmt) return;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!mem) return;
    void *dst = GlobalLock(mem);
    if (dst) {
        memcpy(dst, &value, sizeof(DWORD));
        GlobalUnlock(mem);
        if (SetClipboardData(fmt, mem)) {
            mem = NULL; /* owned by Windows */
        }
    }
    if (mem) GlobalFree(mem);
}

static wchar_t *normalize_crlf_dup(const wchar_t *src) {
    if (!src) return _wcsdup(L"");
    size_t len = wcslen(src);
    size_t extra = 0;
    for (size_t i = 0; i < len; ++i) {
        if (src[i] == L'\n' && (i == 0 || src[i - 1] != L'\r')) ++extra;
    }
    wchar_t *out = (wchar_t *)malloc((len + extra + 1) * sizeof(wchar_t));
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; ++i) {
        if (src[i] == L'\n' && (i == 0 || src[i - 1] != L'\r')) {
            out[o++] = L'\r';
        }
        out[o++] = src[i];
    }
    out[o] = L'\0';
    return out;
}

static bool stage_silent_paste_clipboard(const wchar_t *text) {
    HWND owner = s_tray_hwnd ? s_tray_hwnd : g_window;
    if (!OpenClipboard(owner)) return false;

    /* Only borrow clipboard when empty or plain text (+ history metadata) so images/files stay untouched. */
    UINT fmt = 0;
    bool safe = true;
    while ((fmt = EnumClipboardFormats(fmt)) != 0) {
        if (!is_text_or_meta_clip_fmt(fmt)) {
            safe = false;
            break;
        }
    }
    if (!safe) {
        CloseClipboard();
        return false;
    }

    if (!s_clip_restore_active) {
        free(s_clip_restore_text);
        s_clip_restore_text = NULL;
        s_clip_restore_has_text = false;
        if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            HANDLE h = GetClipboardData(CF_UNICODETEXT);
            if (h) {
                const wchar_t *src = (const wchar_t *)GlobalLock(h);
                if (src) {
                    s_clip_restore_text = _wcsdup(src);
                    GlobalUnlock(h);
                    if (!s_clip_restore_text) {
                        CloseClipboard();
                        return false;
                    }
                    s_clip_restore_has_text = true;
                }
            }
        }
    }

    wchar_t *crlf = normalize_crlf_dup(text ? text : L"");
    if (!crlf) {
        CloseClipboard();
        return false;
    }
    size_t bytes = (wcslen(crlf) + 1) * sizeof(wchar_t);
    bool ok = false;
    if (EmptyClipboard()) {
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (mem) {
            void *dst = GlobalLock(mem);
            if (dst) {
                memcpy(dst, crlf, bytes);
                GlobalUnlock(mem);
                if (SetClipboardData(CF_UNICODETEXT, mem)) {
                    ok = true;
                    mem = NULL; /* owned by Windows */
                }
            }
            if (mem) GlobalFree(mem);
        }
        if (ok) {
            set_clipboard_dword_flag(L"CanIncludeInClipboardHistory", 0);
            set_clipboard_dword_flag(L"CanUploadToCloudClipboard", 0);
            set_clipboard_dword_flag(L"ExcludeClipboardContentFromMonitorProcessing", 0);
        }
    }
    free(crlf);
    if (ok) {
        s_clip_restore_seq = GetClipboardSequenceNumber();
        s_clip_restore_active = true;
    }
    CloseClipboard();
    if (!ok && !s_clip_restore_active) {
        free(s_clip_restore_text);
        s_clip_restore_text = NULL;
        s_clip_restore_has_text = false;
    }
    return ok;
}

static void restore_staged_clipboard(void) {
    if (!s_clip_restore_active) return;
    DWORD seq = s_clip_restore_seq;
    bool had_text = s_clip_restore_has_text;
    wchar_t *saved = s_clip_restore_text;
    s_clip_restore_active = false;
    s_clip_restore_has_text = false;
    s_clip_restore_text = NULL;
    s_clip_restore_seq = 0;

    /* Leave the clipboard alone if the user copied something else meanwhile. */
    if (GetClipboardSequenceNumber() == seq) {
        HWND owner = s_tray_hwnd ? s_tray_hwnd : g_window;
        if (OpenClipboard(owner)) {
            if (EmptyClipboard() && had_text && saved) {
                size_t bytes = (wcslen(saved) + 1) * sizeof(wchar_t);
                HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
                if (mem) {
                    void *dst = GlobalLock(mem);
                    if (dst) {
                        memcpy(dst, saved, bytes);
                        GlobalUnlock(mem);
                        if (!SetClipboardData(CF_UNICODETEXT, mem)) {
                            GlobalFree(mem);
                        }
                    } else {
                        GlobalFree(mem);
                    }
                }
            }
            CloseClipboard();
        }
    }
    free(saved);
}

typedef struct {
    HWND target_wnd;
    HWND target_focus;
    DWORD target_thread;
    int backspaces;
    int32_t cursor_back;
    UINT trailing_vk;
    bool check_focus;
    bool use_paste;
    wchar_t *text;
} AsyncInsertTask;

static bool insert_focus_valid(const AsyncInsertTask *t) {
    if (!t->check_focus) return true;
    if (!IsWindow(t->target_wnd) || GetForegroundWindow() != t->target_wnd) return false;
    if (t->target_focus && (!IsWindow(t->target_focus) || focused_child_os(t->target_thread) != t->target_focus)) {
        return false;
    }
    return true;
}

static void send_single_vk_event(WORD vk, DWORD flags) {
    INPUT ev = { .type = INPUT_KEYBOARD, .ki = {vk, (WORD)MapVirtualKeyW(vk, 0), flags, 0, 0} };
    SendInput(1, &ev, sizeof(ev));
}

static void wait_timer_us(HANDLE timer, int64_t us) {
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(us * 10);
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
            WaitForSingleObject(timer, 50);
            return;
        }
    }
    Sleep((DWORD)((us + 999) / 1000));
}

static DWORD WINAPI async_insert_worker(LPVOID param) {
    AsyncInsertTask *t = (AsyncInsertTask *)param;
    if (!t) return 0;
    if (!insert_focus_valid(t)) {
        free(t->text);
        free(t);
        return 0;
    }
    if (t->use_paste) {
        for (int b = 0; b < t->backspaces; ++b) {
            if (!insert_focus_valid(t)) break;
            send_single_vk_event(VK_BACK, 0);
            send_single_vk_event(VK_BACK, KEYEVENTF_KEYUP);
        }
        Sleep(10);
        if (insert_focus_valid(t)) {
            /* Spaced key events with real scancodes prevent Win11 Notepad from dropping Ctrl. */
            send_single_vk_event(VK_CONTROL, 0);
            Sleep(10);
            send_single_vk_event('V', 0);
            Sleep(10);
            send_single_vk_event('V', KEYEVENTF_KEYUP);
            Sleep(10);
            send_single_vk_event(VK_CONTROL, KEYEVENTF_KEYUP);
            if (t->cursor_back > 0 || t->trailing_vk) {
                Sleep(15);
                for (int32_t c = 0; c < t->cursor_back && insert_focus_valid(t); ++c) {
                    send_single_vk_event(VK_LEFT, 0);
                    send_single_vk_event(VK_LEFT, KEYEVENTF_KEYUP);
                }
                if (t->trailing_vk && insert_focus_valid(t)) {
                    send_single_vk_event((WORD)t->trailing_vk, 0);
                    send_single_vk_event((WORD)t->trailing_vk, KEYEVENTF_KEYUP);
                }
            }
        }
    } else {
        /* Fallback when clipboard holds non-text data: pace individual KEYEVENTF_UNICODE events
           at 6ms (>=4ms required by RichEditD2DPT) off the WH_KEYBOARD_LL thread. */
        HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                              TIMER_MODIFY_STATE | SYNCHRONIZE);
        for (int b = 0; b < t->backspaces && insert_focus_valid(t); ++b) {
            send_single_vk_event(VK_BACK, 0);
            wait_timer_us(timer, 6000);
            send_single_vk_event(VK_BACK, KEYEVENTF_KEYUP);
            wait_timer_us(timer, 6000);
        }
        const wchar_t *text = t->text ? t->text : L"";
        size_t len = wcslen(text);
        for (size_t i = 0; i < len && insert_focus_valid(t); ++i) {
            if (text[i] == L'\n' && i > 0 && text[i - 1] == L'\r') continue;
            if (text[i] == L'\r' || text[i] == L'\n') {
                send_single_vk_event(VK_RETURN, 0);
                wait_timer_us(timer, 6000);
                send_single_vk_event(VK_RETURN, KEYEVENTF_KEYUP);
                wait_timer_us(timer, 6000);
            } else {
                INPUT ev = { .type = INPUT_KEYBOARD, .ki = {0, text[i], KEYEVENTF_UNICODE, 0, 0} };
                SendInput(1, &ev, sizeof(ev));
                wait_timer_us(timer, 6000);
                ev.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
                SendInput(1, &ev, sizeof(ev));
                wait_timer_us(timer, 6000);
            }
        }
        for (int32_t c = 0; c < t->cursor_back && insert_focus_valid(t); ++c) {
            send_single_vk_event(VK_LEFT, 0);
            wait_timer_us(timer, 6000);
            send_single_vk_event(VK_LEFT, KEYEVENTF_KEYUP);
            wait_timer_us(timer, 6000);
        }
        if (t->trailing_vk && insert_focus_valid(t)) {
            send_single_vk_event((WORD)t->trailing_vk, 0);
            wait_timer_us(timer, 6000);
            send_single_vk_event((WORD)t->trailing_vk, KEYEVENTF_KEYUP);
        }
        if (timer) CloseHandle(timer);
    }
    free(t->text);
    free(t);
    return 0;
}

static bool spawn_async_insert(HWND target_wnd, HWND target_focus, DWORD target_thread,
                               int backspaces, const wchar_t *text,
                               int32_t cursor_back, UINT trailing_vk,
                               bool check_focus, bool use_paste) {
    AsyncInsertTask *t = (AsyncInsertTask *)calloc(1, sizeof(*t));
    if (!t) return false;
    t->target_wnd = target_wnd;
    t->target_focus = target_focus;
    t->target_thread = target_thread;
    t->backspaces = backspaces > 0 ? backspaces : 0;
    t->cursor_back = cursor_back > 0 ? cursor_back : 0;
    t->trailing_vk = trailing_vk;
    t->check_focus = check_focus;
    t->use_paste = use_paste;
    if (!use_paste) {
        t->text = _wcsdup(text ? text : L"");
        if (!t->text) { free(t); return false; }
    }
    HANDLE th = CreateThread(NULL, 0, async_insert_worker, t, 0, NULL);
    if (!th) {
        free(t->text);
        free(t);
        return false;
    }
    CloseHandle(th);
    return true;
}

// Win32 shim: synthetic Unicode keystroke insertion via SendInput (no Blood std/pkg API).
static bool send_unicode_insertion(HWND target_wnd, HWND target_focus, DWORD target_thread,
                                   int backspaces, const wchar_t *text,
                                   int32_t cursor_back, UINT trailing_vk,
                                   bool check_focus) {
    if (check_focus) {
        if (!IsWindow(target_wnd) || GetForegroundWindow() != target_wnd) return false;
        if (target_focus && (!IsWindow(target_focus) || focused_child_os(target_thread) != target_focus)) {
            return false;
        }
    }
    size_t raw_len = text ? wcslen(text) : 0;
    if (raw_len > 0 && is_vk_packet_coalescing_target(target_wnd, target_focus)) {
        if (stage_silent_paste_clipboard(text)) {
            if (spawn_async_insert(target_wnd, target_focus, target_thread,
                                   backspaces, text, cursor_back, trailing_vk,
                                   check_focus, true)) {
                if (s_tray_hwnd) SetTimer(s_tray_hwnd, TRAY_CLIP_RESTORE_TIMER, 350, NULL);
                return true;
            }
            if (s_tray_hwnd) KillTimer(s_tray_hwnd, TRAY_CLIP_RESTORE_TIMER);
            restore_staged_clipboard();
        }
        return spawn_async_insert(target_wnd, target_focus, target_thread,
                                  backspaces, text, cursor_back, trailing_vk,
                                  check_focus, false);
    }
    size_t char_events = 0;
    for (size_t i = 0; i < raw_len; ++i) {
        if (text[i] == L'\n' && i > 0 && text[i - 1] == L'\r') continue;
        ++char_events;
    }
    size_t bs = backspaces > 0 ? (size_t)backspaces : 0;
    size_t cb = cursor_back > 0 ? (size_t)cursor_back : 0;
    size_t tr = trailing_vk ? 1u : 0u;
    size_t total_keys = bs + char_events + cb + tr;
    if (total_keys == 0) return true;
    INPUT *events = calloc(total_keys * 2, sizeof(*events));
    if (!events) return false;

    size_t idx = 0;
    for (size_t b = 0; b < bs; ++b) {
        events[idx] = (INPUT){ .type = INPUT_KEYBOARD, .ki = {VK_BACK, 0, 0, 0, 0} };
        events[idx + 1] = events[idx];
        events[idx + 1].ki.dwFlags |= KEYEVENTF_KEYUP;
        idx += 2;
    }
    for (size_t i = 0; i < raw_len; ++i) {
        if (text[i] == L'\n' && i > 0 && text[i - 1] == L'\r') continue;
        if (text[i] == L'\r' || text[i] == L'\n') {
            events[idx] = (INPUT){ .type = INPUT_KEYBOARD, .ki = {VK_RETURN, 0, 0, 0, 0} };
        } else {
            events[idx] = (INPUT){ .type = INPUT_KEYBOARD, .ki = {0, text[i], KEYEVENTF_UNICODE, 0, 0} };
        }
        events[idx + 1] = events[idx];
        events[idx + 1].ki.dwFlags |= KEYEVENTF_KEYUP;
        idx += 2;
    }
    for (size_t c = 0; c < cb; ++c) {
        events[idx] = (INPUT){ .type = INPUT_KEYBOARD, .ki = {VK_LEFT, 0, 0, 0, 0} };
        events[idx + 1] = events[idx];
        events[idx + 1].ki.dwFlags |= KEYEVENTF_KEYUP;
        idx += 2;
    }
    if (trailing_vk) {
        events[idx] = (INPUT){ .type = INPUT_KEYBOARD, .ki = {(WORD)trailing_vk, 0, 0, 0, 0} };
        events[idx + 1] = events[idx];
        events[idx + 1].ki.dwFlags |= KEYEVENTF_KEYUP;
        idx += 2;
    }
    UINT count = (UINT)idx;
    bool ok = SendInput(count, events, sizeof(*events)) == count;
    free(events);
    return ok;
}

static LRESULT CALLBACK expander_ll_hook(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION || !g_settings.snippet_global_expand || get_game_mode()) {
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    if (wp != WM_KEYDOWN && wp != WM_SYSKEYDOWN) {
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    const KBDLLHOOKSTRUCT *kb = (const KBDLLHOOKSTRUCT *)lp;
    if (!kb || (kb->flags & LLKHF_INJECTED)) {
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    UINT vk = kb->vkCode;
    // Ignore pure modifier presses without destroying the rolling buffer unless Ctrl/Alt/Win held.
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_CAPITAL) {
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    bool mod_held = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
                    ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) ||
                    ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
                    ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
    if (mod_held || vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
        vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN) {
        expander_clear_buf();
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    HWND fg = GetForegroundWindow();
    if (!fg) {
        expander_clear_buf();
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) {
        expander_clear_buf();
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    HWND focus = focused_child_os(tid);
    if (fg != s_exp_fg || focus != s_exp_focus) {
        s_exp_fg = fg;
        s_exp_focus = focus;
        expander_clear_buf();
    }
    if (vk == VK_BACK) {
        if (s_exp_buf_len > 0) s_exp_buf[--s_exp_buf_len] = L'\0';
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN ||
        vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
        vk == VK_ESCAPE || vk == VK_DELETE || vk == VK_INSERT) {
        expander_clear_buf();
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    SnippetTriggerMode mode = g_settings.snippet_trigger_mode;
    bool is_delim = false;
    UINT trailing_vk = 0;
    if (vk == VK_TAB && (mode == SNIP_TRIG_TAB || mode == SNIP_TRIG_SPACE_TAB)) {
        is_delim = true;
        trailing_vk = 0;
    } else if (vk == VK_SPACE && (mode == SNIP_TRIG_SPACE || mode == SNIP_TRIG_SPACE_TAB)) {
        is_delim = true;
        trailing_vk = VK_SPACE;
    } else if (vk == VK_RETURN && mode == SNIP_TRIG_ENTER) {
        is_delim = true;
        trailing_vk = VK_RETURN;
    }
    if (is_delim && s_exp_buf_len >= 2 && !expander_is_fg_excluded(fg)) {
        wchar_t exp_tmpl[MAX_EXPANSION];
        size_t trig_len = 0;
        if (expander_match_snapshot(s_exp_buf, s_exp_buf_len, exp_tmpl, ARRAYSIZE(exp_tmpl), &trig_len)) {
            if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
            free(s_pending_exp.expansion);
            s_pending_exp.target_wnd = fg;
            s_pending_exp.target_focus = focus;
            s_pending_exp.target_thread = tid;
            s_pending_exp.backspaces = (int)trig_len;
            s_pending_exp.trailing_vk = trailing_vk;
            s_pending_exp.expansion = _wcsdup(exp_tmpl);
            s_pending_exp.from_palette = false;
            if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
            expander_clear_buf();
            if (s_tray_hwnd) PostMessageW(s_tray_hwnd, WM_TRAY_EXPAND_SNIPPET, 0, 0);
            return 1;
        }
    }
    if (vk == VK_SPACE) {
        expander_push_char(L' ');
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    if (vk == VK_TAB) {
        expander_push_char(L'\t');
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    if (vk == VK_RETURN) {
        expander_push_char(L'\n');
        return CallNextHookEx(s_exp_hook, code, wp, lp);
    }
    BYTE kstate[256] = {0};
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) kstate[VK_SHIFT] = 0x80;
    if (GetKeyState(VK_CAPITAL) & 1) kstate[VK_CAPITAL] = 0x01;
    HKL hkl = GetKeyboardLayout(tid);
    wchar_t chs[4] = {0};
    // Flag 0x4 prevents ToUnicodeEx from mutating active dead-key state on Windows 10+.
    int rc = ToUnicodeEx(vk, kb->scanCode, kstate, chs, ARRAYSIZE(chs), 0x4, hkl);
    if (rc > 0) {
        for (int i = 0; i < rc; ++i) {
            if (chs[i] >= 32) expander_push_char(chs[i]);
        }
        if (mode == SNIP_TRIG_IMMEDIATE && s_exp_buf_len >= 2 && !expander_is_fg_excluded(fg)) {
            wchar_t exp_tmpl[MAX_EXPANSION];
            size_t trig_len = 0;
            if (expander_match_snapshot(s_exp_buf, s_exp_buf_len, exp_tmpl, ARRAYSIZE(exp_tmpl), &trig_len)) {
                if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
                free(s_pending_exp.expansion);
                s_pending_exp.target_wnd = fg;
                s_pending_exp.target_focus = focus;
                s_pending_exp.target_thread = tid;
                s_pending_exp.backspaces = trig_len > 0 ? (int)(trig_len - 1) : 0;
                s_pending_exp.trailing_vk = 0;
                s_pending_exp.expansion = _wcsdup(exp_tmpl);
                s_pending_exp.from_palette = false;
                if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
                expander_clear_buf();
                if (s_tray_hwnd) PostMessageW(s_tray_hwnd, WM_TRAY_EXPAND_SNIPPET, 0, 0);
                return 1;
            }
        }
    }
    return CallNextHookEx(s_exp_hook, code, wp, lp);
}

static void expander_update_hook(void) {
    bool want = g_settings.snippet_global_expand && !get_game_mode();
    if (want && !s_exp_hook) {
        // Win32 shim: WH_KEYBOARD_LL is required for global typing expansion (no Blood std/pkg API).
        s_exp_hook = SetWindowsHookExW(WH_KEYBOARD_LL, expander_ll_hook, GetModuleHandleW(NULL), 0);
    } else if (!want && s_exp_hook) {
        UnhookWindowsHookEx(s_exp_hook);
        s_exp_hook = NULL;
        expander_clear_buf();
    }
}

static void run_pending_global_expand(void) {
    PendingExpReq req = {0};
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    req = s_pending_exp;
    s_pending_exp = (PendingExpReq){0};
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    if (!req.expansion) return;
    wchar_t expanded[MAX_EXPANSION];
    int32_t cursor_back = 0;
    expand_snippet_with_cursor(req.expansion, expanded, ARRAYSIZE(expanded), &cursor_back);
    free(req.expansion);
    if (!send_unicode_insertion(req.target_wnd, req.target_focus, req.target_thread,
                                req.backspaces, expanded, cursor_back, req.trailing_vk, true)) {
        copy_text_to_clipboard(expanded);
    }
}

static void run_pending_palette_insert_tick(HWND hwnd) {
    if (!s_pending_ins_active) return;
    if (!s_pending_ins.expansion) {
        s_pending_ins_active = false;
        KillTimer(hwnd, TRAY_INSERT_TIMER);
        return;
    }
    bool focus_ok = IsWindow(s_pending_ins.target_wnd) &&
                    GetForegroundWindow() == s_pending_ins.target_wnd &&
                    (!s_pending_ins.target_focus ||
                     focused_child_os(s_pending_ins.target_thread) == s_pending_ins.target_focus);
    if (GetTickCount64() >= s_pending_ins.deadline) {
        wchar_t *txt = s_pending_ins.expansion;
        s_pending_ins.expansion = NULL;
        s_pending_ins_active = false;
        KillTimer(hwnd, TRAY_INSERT_TIMER);
        copy_text_to_clipboard(txt);
        free(txt);
        return;
    }
    if (!focus_ok) return;
    const int release[] = {VK_RETURN, VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN};
    for (size_t i = 0; i < ARRAYSIZE(release); ++i) {
        if (GetAsyncKeyState(release[i]) & 0x8000) return;
    }
    PendingExpReq req = s_pending_ins;
    s_pending_ins = (PendingExpReq){0};
    s_pending_ins_active = false;
    KillTimer(hwnd, TRAY_INSERT_TIMER);
    wchar_t expanded[MAX_EXPANSION];
    int32_t cursor_back = 0;
    expand_snippet_with_cursor(req.expansion, expanded, ARRAYSIZE(expanded), &cursor_back);
    free(req.expansion);
    if (!send_unicode_insertion(req.target_wnd, req.target_focus, req.target_thread,
                                0, expanded, cursor_back, 0, true)) {
        copy_text_to_clipboard(expanded);
    }
}

/* --- Background Tray Icon & Global Hotkey Thread --- */
static void get_hotkey_state(int slot, bool *out_ok, DWORD *out_err) {
    bool ok = false;
    DWORD err = 0;
    if (slot >= 0 && slot <= 1) {
        if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
        ok = s_hotkey_ok[slot];
        err = s_hotkey_err[slot];
        if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    }
    if (out_ok) *out_ok = ok;
    if (out_err) *out_err = err;
}

static void tray_build_tip(wchar_t *buf, size_t cap) {
    if (!buf || cap == 0) return;
    wchar_t hk[64] = {0};
    format_hotkey_display(g_keys[0], hk, ARRAYSIZE(hk));
    if (get_game_mode()) {
        if (hk[0]) _snwprintf(buf, cap - 1, L"BLaunch (%ls — paused by Game Mode)", hk);
        else wcsncpy(buf, L"BLaunch (paused by Game Mode)", cap - 1);
        buf[cap - 1] = L'\0';
        return;
    }
    bool ok0 = false;
    DWORD err0 = 0;
    get_hotkey_state(0, &ok0, &err0);
    if (ok0) {
        if (hk[0]) _snwprintf(buf, cap - 1, L"BLaunch (%ls — active)", hk);
        else wcsncpy(buf, L"BLaunch (active)", cap - 1);
    } else if (err0 == ERROR_HOTKEY_ALREADY_REGISTERED) {
        if (hk[0]) _snwprintf(buf, cap - 1, L"BLaunch (%ls — conflict, error %lu)", hk, (unsigned long)err0);
        else _snwprintf(buf, cap - 1, L"BLaunch (hotkey conflict, error %lu)", (unsigned long)err0);
    } else {
        if (hk[0]) _snwprintf(buf, cap - 1, L"BLaunch (%ls — failed, error %lu)", hk, (unsigned long)err0);
        else _snwprintf(buf, cap - 1, L"BLaunch (hotkey failed, error %lu)", (unsigned long)err0);
    }
    buf[cap - 1] = L'\0';
}

static void tray_update_tip(HWND hwnd) {
    if (!s_tray_added) return;
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    tray_build_tip(nid.szTip, ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void tray_add(HWND hwnd) {
    if (s_tray_added || !g_settings.show_tray_icon) return;
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = TRAY;
    nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_BLAUNCH),
                                  IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                  GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!nid.hIcon) nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    tray_build_tip(nid.szTip, ARRAYSIZE(nid.szTip));
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        s_tray_added = true;
        nid.uVersion = NOTIFYICON_VERSION_4;
        s_tray_v4 = Shell_NotifyIconW(NIM_SETVERSION, &nid) != FALSE;
    }
}

static void tray_remove(HWND hwnd) {
    if (!s_tray_added) return;
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    s_tray_added = false;
}

static void tray_register_hotkeys(HWND hwnd) {
    UnregisterHotKey(hwnd, HOT_LAUNCH);
    // Win32 shim: pause global hotkey via UnregisterHotKey while Game Mode is active.
    if (get_game_mode()) {
        if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
        s_hotkey_ok[0] = false;
        s_hotkey_ok[1] = true;
        s_hotkey_err[0] = 0;
        s_hotkey_err[1] = 0;
        if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
        g_hotkeys_ok = false;
        return;
    }
    SetLastError(0);
    bool ok0 = RegisterHotKey(hwnd, HOT_LAUNCH, g_keys[0].modifiers | MOD_NOREPEAT, g_keys[0].key) != FALSE;
    DWORD err0 = ok0 ? 0 : GetLastError();
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    s_hotkey_ok[0] = ok0;
    s_hotkey_ok[1] = true;
    s_hotkey_err[0] = err0;
    s_hotkey_err[1] = 0;
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    g_hotkeys_ok = ok0;
}

static void tray_show_menu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    apply_dark_menu_theme(g_theme ? g_theme->is_dark : true);
    wchar_t hk0[64] = {0};
    format_hotkey_display(g_keys[0], hk0, ARRAYSIZE(hk0));
    wchar_t lbl_open[128];
    if (hk0[0]) _snwprintf(lbl_open, ARRAYSIZE(lbl_open) - 1, L"Open BLaunch\t%ls", hk0);
    else wcsncpy(lbl_open, L"Open BLaunch", ARRAYSIZE(lbl_open) - 1);
    lbl_open[ARRAYSIZE(lbl_open) - 1] = L'\0';

    bool game_mode = get_game_mode();
    bool ok0 = false;
    DWORD err0 = 0;
    get_hotkey_state(0, &ok0, &err0);
    wchar_t lbl_status[160];
    if (game_mode) {
        wcsncpy(lbl_status, L"Shortcut: Paused by Game Mode", ARRAYSIZE(lbl_status) - 1);
    } else if (ok0) {
        if (hk0[0]) _snwprintf(lbl_status, ARRAYSIZE(lbl_status) - 1, L"Shortcut: %ls — Active", hk0);
        else wcsncpy(lbl_status, L"Shortcut: Active", ARRAYSIZE(lbl_status) - 1);
    } else if (err0 == ERROR_HOTKEY_ALREADY_REGISTERED) {
        if (hk0[0]) {
            _snwprintf(lbl_status, ARRAYSIZE(lbl_status) - 1,
                       L"Shortcut conflict: %ls in use (error %lu)", hk0, (unsigned long)err0);
        } else {
            _snwprintf(lbl_status, ARRAYSIZE(lbl_status) - 1,
                       L"Shortcut conflict (error %lu)", (unsigned long)err0);
        }
    } else {
        if (hk0[0]) {
            _snwprintf(lbl_status, ARRAYSIZE(lbl_status) - 1,
                       L"Shortcut failed: %ls (error %lu)", hk0, (unsigned long)err0);
        } else {
            _snwprintf(lbl_status, ARRAYSIZE(lbl_status) - 1,
                       L"Shortcut failed (error %lu)", (unsigned long)err0);
        }
    }
    lbl_status[ARRAYSIZE(lbl_status) - 1] = L'\0';

    AppendMenuW(menu, MF_STRING, MENU_OPEN, lbl_open);
    AppendMenuW(menu, MF_STRING | MF_GRAYED | MF_DISABLED, 0, lbl_status);
    AppendMenuW(menu, MF_STRING | (game_mode ? MF_CHECKED : 0), MENU_GAME_MODE,
                L"Game Mode (pause hotkeys)");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_MANAGE, L"Manage Commands & Snippets...");
    AppendMenuW(menu, MF_STRING, MENU_SETTINGS, L"Settings...");
    AppendMenuW(menu, MF_STRING, MENU_PLUGINS, L"Plugins...");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_RELOAD, L"Reload & Rescan");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_EXIT, L"Quit BLaunch");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case MENU_OPEN: push_event(EV_OPEN_PALETTE, 0); break;
        case MENU_GAME_MODE:
            set_game_mode(!game_mode);
            InterlockedExchange(&s_settings_save_pending, 1);
            tray_register_hotkeys(hwnd);
            expander_update_hook();
            tray_update_tip(hwnd);
            break;
        case MENU_MANAGE: push_event(EV_OPEN_MANAGER, 0); break;
        case MENU_SETTINGS: push_event(EV_OPEN_SETTINGS, 0); break;
        case MENU_PLUGINS: push_event(EV_OPEN_PLUGINS, 0); break;
        case MENU_RELOAD: push_event(EV_RELOAD, 0); break;
        case MENU_EXIT: push_event(EV_QUIT, 0); break;
        default: break;
    }
}

static LRESULT CALLBACK tray_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (s_taskbar_created && msg == s_taskbar_created) {
        s_tray_added = false;
        tray_add(hwnd);
        return 0;
    }
    switch (msg) {
        case WM_CREATE:
            tray_add(hwnd);
            tray_register_hotkeys(hwnd);
            expander_update_hook();
            tray_update_tip(hwnd);
            return 0;
        case WM_HOTKEY:
            capture_prev_foreground();
            if (wp == HOT_LAUNCH) push_event(EV_OPEN_PALETTE, 0);
            return 0;
        case WM_TRAY_PROBE_HOTKEY: {
            UINT mods = (UINT)wp;
            UINT vk = (UINT)lp;
            SetLastError(0);
            BOOL ok = RegisterHotKey(hwnd, HOT_PROBE, mods | MOD_NOREPEAT, vk);
            if (ok) {
                UnregisterHotKey(hwnd, HOT_PROBE);
                s_probe_err = 0;
                return 1;
            }
            s_probe_err = GetLastError();
            return 0;
        }
        case WM_TRAY_EXPAND_SNIPPET:
            run_pending_global_expand();
            return 0;
        case WM_TRAY_INSERT_SNIPPET:
            if (s_pending_ins.expansion) {
                s_pending_ins_active = true;
                if (IsWindow(s_pending_ins.target_wnd)) {
                    SetForegroundWindow(s_pending_ins.target_wnd);
                }
                SetTimer(hwnd, TRAY_INSERT_TIMER, 25, NULL);
            }
            return 0;
        case WM_TIMER:
            if (wp == TRAY_INSERT_TIMER) {
                run_pending_palette_insert_tick(hwnd);
            } else if (wp == TRAY_CLIP_RESTORE_TIMER) {
                KillTimer(hwnd, TRAY_CLIP_RESTORE_TIMER);
                restore_staged_clipboard();
            }
            return 0;
        case TRAY: {
            UINT ev = s_tray_v4 ? LOWORD(lp) : (UINT)lp;
            if (ev == WM_LBUTTONUP || ev == NIN_SELECT || ev == NIN_KEYSELECT) {
                capture_prev_foreground();
                push_event(EV_OPEN_PALETTE, 0);
            } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                tray_show_menu(hwnd);
            }
            return 0;
        }
        case OPEN_LAUNCHER:
            capture_prev_foreground();
            push_event(EV_OPEN_PALETTE, 0);
            return 0;
        case INDEX_READY:
            push_event(EV_INDEX_READY, 0);
            return 0;
        case PLUGIN_RESULTS_READY:
            push_event(EV_PLUGIN_RESULTS, (int32_t)wp);
            return 0;
        case WM_TRAY_SYNC:
            if (g_settings.show_tray_icon) tray_add(hwnd);
            else tray_remove(hwnd);
            tray_register_hotkeys(hwnd);
            expander_update_hook();
            tray_update_tip(hwnd);
            return 0;
        case WM_TRAY_STOP:
            KillTimer(hwnd, TRAY_INSERT_TIMER);
            KillTimer(hwnd, TRAY_CLIP_RESTORE_TIMER);
            restore_staged_clipboard();
            if (s_exp_hook) {
                UnhookWindowsHookEx(s_exp_hook);
                s_exp_hook = NULL;
            }
            UnregisterHotKey(hwnd, HOT_LAUNCH);
            tray_remove(hwnd);
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static DWORD WINAPI tray_thread_main(void *unused) {
    (void)unused;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    s_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = tray_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = TRAY_CLASS;
    RegisterClassW(&wc);

    s_tray_hwnd = CreateWindowExW(0, TRAY_CLASS, L"BLaunch Tray", WS_POPUP,
                                  0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
    if (!s_tray_hwnd) {
        s_tray_hwnd = CreateWindowExW(0, TRAY_CLASS, L"BLaunch Tray", WS_POPUP,
                                      0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    }
    g_window = s_tray_hwnd;
    if (s_tray_ready) SetEvent(s_tray_ready);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0;
}

/* --- Query & ranking helpers --- */
static void compute_match_span(const wchar_t *fold_q, const wchar_t *name,
                               int *out_start, int *out_len) {
    *out_start = -1;
    *out_len = 0;
    if (!fold_q || !*fold_q || !name || !*name) return;
    wchar_t *fold_n = fold_text(name);
    if (!fold_n) return;
    int32_t sl[2] = {-1, 0};
    if (blaunch_fuzzy_match_span(fold_q, wcslen(fold_q), fold_n, wcslen(fold_n), sl, 2) != 0) {
        *out_start = sl[0];
        *out_len = sl[1];
    }
    free(fold_n);
}

static uint64_t fnv1a_init(void) {
    return 14695981039346656037ULL;
}

static uint64_t fnv1a_update(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv1a_update_wstr(uint64_t h, const wchar_t *s) {
    static const uint8_t sep = 0x1F;
    if (s && *s) {
        h = fnv1a_update(h, s, wcslen(s) * sizeof(wchar_t));
    }
    return fnv1a_update(h, &sep, 1);
}

static void copy_safe_wprefix(const wchar_t *src, wchar_t *dst, size_t max_chars) {
    if (!dst || max_chars == 0) return;
    dst[0] = L'\0';
    if (!src || !*src) return;
    size_t len = wcslen(src);
    if (len > max_chars - 1) {
        len = max_chars - 1;
        if (len > 0 && src[len - 1] >= 0xD800 && src[len - 1] <= 0xDBFF) {
            --len;
        }
    }
    if (len > 0) wmemcpy(dst, src, len);
    dst[len] = L'\0';
}

/* Builds a deterministic stable identity key (never depends on array index):
 *   app:<pidl_hash16>:<title_trunc_64>
 *   cmd:<hash16(target,args,title)>:<title_trunc_64>
 *   snip:<hash16(title,expansion)>:<title_trunc_64>
 *   adhoc:<shell|open>:<hash16(target,title)>
 *   plugin:<plugin_id>:<hash16(plugin_id,action,arg,rpc_method,rpc_params,ctx,hwnd,title,subtitle)>
 */
static void build_stable_id(BridgeHit *h, const PluginResult *pr) {
    if (!h) return;
    wchar_t tshort[65];
    copy_safe_wprefix(h->title, tshort, ARRAYSIZE(tshort));
    if (h->kind == HIT_KIND_APP) {
        uint64_t hash = 0;
        if (h->pidl) {
            UINT cb = ILGetSize(h->pidl);
            if (cb > 0) hash = fnv1a_update(fnv1a_init(), h->pidl, cb);
        }
        _snwprintf(h->stable_id, ARRAYSIZE(h->stable_id) - 1, L"app:%016llx:%ls",
                   (unsigned long long)hash, tshort);
    } else if (h->kind == HIT_KIND_COMMAND) {
        uint64_t hash = fnv1a_init();
        hash = fnv1a_update_wstr(hash, h->target);
        hash = fnv1a_update_wstr(hash, h->args);
        hash = fnv1a_update_wstr(hash, h->title);
        _snwprintf(h->stable_id, ARRAYSIZE(h->stable_id) - 1, L"cmd:%016llx:%ls",
                   (unsigned long long)hash, tshort);
    } else if (h->kind == HIT_KIND_SNIPPET) {
        uint64_t hash = fnv1a_init();
        hash = fnv1a_update_wstr(hash, h->title);
        hash = fnv1a_update_wstr(hash, h->expansion);
        _snwprintf(h->stable_id, ARRAYSIZE(h->stable_id) - 1, L"snip:%016llx:%ls",
                   (unsigned long long)hash, tshort);
    } else if (h->kind == HIT_KIND_ADHOC) {
        uint64_t hash = fnv1a_init();
        hash = fnv1a_update_wstr(hash, h->target);
        hash = fnv1a_update_wstr(hash, h->title);
        _snwprintf(h->stable_id, ARRAYSIZE(h->stable_id) - 1, L"adhoc:%ls:%016llx",
                   h->is_adhoc_shell ? L"shell" : L"open", (unsigned long long)hash);
    } else if (h->kind == HIT_KIND_PLUGIN && pr) {
        const PluginInfo *pi = plugins_get(pr->plugin_idx);
        const wchar_t *pid = (pi && pi->id[0]) ? pi->id : L"unknown";
        uint64_t hash = fnv1a_init();
        uintptr_t hwnd_val = (uintptr_t)pr->target_hwnd;
        hash = fnv1a_update_wstr(hash, pid);
        hash = fnv1a_update_wstr(hash, pr->local_action);
        hash = fnv1a_update_wstr(hash, pr->local_arg);
        hash = fnv1a_update_wstr(hash, pr->rpc_method);
        hash = fnv1a_update_wstr(hash, pr->rpc_params);
        hash = fnv1a_update_wstr(hash, pr->context_data);
        hash = fnv1a_update(hash, &hwnd_val, sizeof(hwnd_val));
        hash = fnv1a_update_wstr(hash, pr->title);
        hash = fnv1a_update_wstr(hash, pr->subtitle);
        _snwprintf(h->stable_id, ARRAYSIZE(h->stable_id) - 1, L"plugin:%ls:%016llx",
                   pid, (unsigned long long)hash);
    } else {
        _snwprintf(h->stable_id, ARRAYSIZE(h->stable_id) - 1, L"kind:%d:%ls", h->kind, tshort);
    }
    h->stable_id[ARRAYSIZE(h->stable_id) - 1] = L'\0';
}

static int cmp_hit_keys(int32_t s_a, int64_t ts_a, const wchar_t *t_a,
                        int32_t s_b, int64_t ts_b, const wchar_t *t_b) {
    if (s_b != s_a) return (s_b > s_a) ? 1 : -1;
    if (ts_b != ts_a) return (ts_b > ts_a) ? 1 : -1;
    return _wcsicmp(t_a ? t_a : L"", t_b ? t_b : L"");
}

static int cmp_bridge_hits(const void *a, const void *b) {
    const BridgeHit *ha = (const BridgeHit *)a;
    const BridgeHit *hb = (const BridgeHit *)b;
    return cmp_hit_keys(ha->score, ha->last_ts, ha->title,
                        hb->score, hb->last_ts, hb->title);
}

static int find_worst_hit_idx(void) {
    int worst = 0;
    for (int i = 1; i < s_hit_count; ++i) {
        if (cmp_bridge_hits(&s_hits[i], &s_hits[worst]) > 0) {
            worst = i;
        }
    }
    return worst;
}

/* Bounded top-MAX_TOTAL_HITS admission using the exact cmp_bridge_hits order.
 * Avoids dropping high-scoring late candidates before sorting. */
static BridgeHit *admit_hit_slot(int32_t score, int64_t last_ts, const wchar_t *title) {
    if (s_hit_count < MAX_TOTAL_HITS) {
        return &s_hits[s_hit_count++];
    }
    int worst = find_worst_hit_idx();
    if (cmp_hit_keys(score, last_ts, title,
                     s_hits[worst].score, s_hits[worst].last_ts, s_hits[worst].title) < 0) {
        return &s_hits[worst];
    }
    return NULL;
}

static void populate_item_hit(BridgeHit *h, const Item *it, int32_t score, int64_t last_ts,
                              const wchar_t *fold_q) {
    memset(h, 0, sizeof(*h));
    h->kind = (int)it->kind;
    h->score = score;
    h->last_ts = last_ts;
    h->plugin_result_idx = -1;
    wcsncpy(h->title, it->name, ARRAYSIZE(h->title) - 1);
    extract_initial(it->name, h->initial);

    if (it->kind == ITEM_APP) {
        h->pidl = it->id;
        h->flags |= HIT_FLAG_CAN_ADMIN;
        /* Keep App subtitle calm & empty unless user wants source badges */
        h->subtitle[0] = L'\0';
        wcsncpy(h->badge, L"App", ARRAYSIZE(h->badge) - 1);
    } else if (it->kind == ITEM_COMMAND) {
        if (it->target) {
            wcsncpy(h->target, it->target, ARRAYSIZE(h->target) - 1);
            wcsncpy(h->subtitle, it->target, ARRAYSIZE(h->subtitle) - 1);
        }
        if (it->args) wcsncpy(h->args, it->args, ARRAYSIZE(h->args) - 1);
        wcsncpy(h->badge, L"Command", ARRAYSIZE(h->badge) - 1);
        h->flags |= HIT_FLAG_CAN_EDIT | HIT_FLAG_CAN_ADMIN;
    } else if (it->kind == ITEM_SNIPPET) {
        if (it->expansion) {
            wcsncpy(h->expansion, it->expansion, ARRAYSIZE(h->expansion) - 1);
            first_line_preview(it->expansion, h->subtitle, ARRAYSIZE(h->subtitle));
        }
        wcsncpy(h->badge, L"Snippet", ARRAYSIZE(h->badge) - 1);
        wcsncpy(h->initial, L";", ARRAYSIZE(h->initial) - 1);
        h->flags |= HIT_FLAG_CAN_EDIT;
    }
    compute_match_span(fold_q, h->title, &h->match_start, &h->match_len);
    build_stable_id(h, NULL);
}

/* --- Per-item Pin/Hide overrides (persisted atomically in Blood src/overrides.blood) --- */
enum { OVERRIDE_NONE = 0, OVERRIDE_PIN = 1, OVERRIDE_HIDE = 2 };

typedef struct {
    int32_t mode;
    wchar_t id[192];
    wchar_t label[256];
} OverrideItem;

static OverrideItem s_overrides[MAX_OVERRIDES];
static int s_override_count = 0;

static void ov_pack_u32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t ov_read_u32(const uint8_t *src) {
    return (uint32_t)src[0] |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static void overrides_load(void) {
    s_override_count = 0;
    if (!g_overrides_path[0]) return;
    uint8_t p_u8[2048] = {0};
    int32_t pn = wide_to_u8(g_overrides_path, p_u8, sizeof(p_u8));
    if (pn <= 0) return;
    enum { OV_PACK_CAP = 262144 };
    uint8_t *pack = (uint8_t *)malloc(OV_PACK_CAP);
    if (!pack) return;
    int32_t n = blaunch_load_overrides_file(p_u8, (size_t)pn, pack, OV_PACK_CAP);
    if (n > 0) {
        size_t off = 0;
        for (int i = 0; i < n && s_override_count < MAX_OVERRIDES; i++) {
            if (off + 8 > OV_PACK_CAP) break;
            uint32_t mode = ov_read_u32(pack + off); off += 4;
            uint32_t id_len = ov_read_u32(pack + off); off += 4;
            if (off + id_len + 4 > OV_PACK_CAP) break;
            wchar_t id_w[192] = {0};
            u8_to_wide(pack + off, id_len, id_w, ARRAYSIZE(id_w));
            off += id_len;
            uint32_t lbl_len = ov_read_u32(pack + off); off += 4;
            if (off + lbl_len > OV_PACK_CAP) break;
            wchar_t lbl_w[256] = {0};
            u8_to_wide(pack + off, lbl_len, lbl_w, ARRAYSIZE(lbl_w));
            off += lbl_len;
            if (id_w[0] && (mode == OVERRIDE_PIN || mode == OVERRIDE_HIDE)) {
                OverrideItem *ov = &s_overrides[s_override_count++];
                ov->mode = (int32_t)mode;
                wcsncpy(ov->id, id_w, ARRAYSIZE(ov->id) - 1);
                ov->id[ARRAYSIZE(ov->id) - 1] = L'\0';
                wcsncpy(ov->label, lbl_w[0] ? lbl_w : id_w, ARRAYSIZE(ov->label) - 1);
                ov->label[ARRAYSIZE(ov->label) - 1] = L'\0';
            }
        }
    }
    free(pack);
}

static bool overrides_save(void) {
    if (!g_overrides_path[0]) return false;
    uint8_t p_u8[2048] = {0};
    int32_t pn = wide_to_u8(g_overrides_path, p_u8, sizeof(p_u8));
    if (pn <= 0) return false;
    enum { OV_PACK_CAP = 262144 };
    uint8_t *pack = (uint8_t *)malloc(OV_PACK_CAP);
    if (!pack) return false;
    size_t off = 0;
    for (int i = 0; i < s_override_count; i++) {
        uint8_t id_u8[768] = {0}, lbl_u8[1024] = {0};
        int32_t il = wide_to_u8(s_overrides[i].id, id_u8, sizeof(id_u8));
        int32_t ll = wide_to_u8(s_overrides[i].label, lbl_u8, sizeof(lbl_u8));
        if (il <= 0) continue;
        if (ll < 0) ll = 0;
        if (off + 12 + (size_t)il + (size_t)ll > OV_PACK_CAP) break;
        ov_pack_u32(pack + off, (uint32_t)s_overrides[i].mode); off += 4;
        ov_pack_u32(pack + off, (uint32_t)il); off += 4;
        memcpy(pack + off, id_u8, (size_t)il); off += (size_t)il;
        ov_pack_u32(pack + off, (uint32_t)ll); off += 4;
        if (ll > 0) {
            memcpy(pack + off, lbl_u8, (size_t)ll); off += (size_t)ll;
        }
    }
    bool ok = blaunch_save_overrides_file(p_u8, (size_t)pn, pack, off) != 0;
    free(pack);
    return ok;
}

static int32_t override_mode_for_id(const wchar_t *id) {
    if (!id || !id[0] || s_override_count <= 0) return OVERRIDE_NONE;
    for (int i = 0; i < s_override_count; i++) {
        if (wcscmp(s_overrides[i].id, id) == 0) return s_overrides[i].mode;
    }
    return OVERRIDE_NONE;
}

static void push_item_hit(const Item *it, int32_t score, const wchar_t *fold_q, bool is_recent) {
    (void)is_recent;
    if (!it || !it->name) return;
    int32_t ov = OVERRIDE_NONE;
    if (s_override_count > 0) {
        BridgeHit tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.kind = (int)it->kind;
        tmp.pidl = it->id;
        wcsncpy(tmp.title, it->name, ARRAYSIZE(tmp.title) - 1);
        if (it->target) wcsncpy(tmp.target, it->target, ARRAYSIZE(tmp.target) - 1);
        if (it->args) wcsncpy(tmp.args, it->args, ARRAYSIZE(tmp.args) - 1);
        if (it->expansion) wcsncpy(tmp.expansion, it->expansion, ARRAYSIZE(tmp.expansion) - 1);
        build_stable_id(&tmp, NULL);
        ov = override_mode_for_id(tmp.stable_id);
        if (ov == OVERRIDE_HIDE) return;
        if (ov == OVERRIDE_PIN) score += 100000;
    }
    int64_t last_ts = usage_get_last_ts(it->name);
    BridgeHit *h = admit_hit_slot(score, last_ts, it->name);
    if (!h) return;
    populate_item_hit(h, it, score, last_ts, fold_q);
    if (ov == OVERRIDE_PIN) h->flags |= HIT_FLAG_PINNED;
}

static void push_plugin_hit(const PluginResult *pr, int idx, const wchar_t *fold_q) {
    if (!pr) return;
    int32_t score = pr->score > 0 ? pr->score : 15000;
    int32_t ov = OVERRIDE_NONE;
    if (s_override_count > 0) {
        BridgeHit tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.kind = HIT_KIND_PLUGIN;
        tmp.plugin_result_idx = idx;
        wcsncpy(tmp.title, pr->title, ARRAYSIZE(tmp.title) - 1);
        wcsncpy(tmp.subtitle, pr->subtitle, ARRAYSIZE(tmp.subtitle) - 1);
        build_stable_id(&tmp, pr);
        ov = override_mode_for_id(tmp.stable_id);
        if (ov == OVERRIDE_HIDE) return;
        if (ov == OVERRIDE_PIN) score += 100000;
    }
    BridgeHit *h = admit_hit_slot(score, 0, pr->title);
    if (!h) return;
    memset(h, 0, sizeof(*h));
    h->kind = HIT_KIND_PLUGIN;
    h->score = score;
    h->plugin_result_idx = idx;
    wcsncpy(h->title, pr->title, ARRAYSIZE(h->title) - 1);
    wcsncpy(h->subtitle, pr->subtitle, ARRAYSIZE(h->subtitle) - 1);
    wcsncpy(h->badge, pr->badge, ARRAYSIZE(h->badge) - 1);
    wcsncpy(h->autocomplete, pr->autocomplete, ARRAYSIZE(h->autocomplete) - 1);
    wcsncpy(h->target, pr->local_arg, ARRAYSIZE(h->target) - 1);
    if (pr->badge[0]) {
        h->initial[0] = towupper(pr->badge[0]);
        h->initial[1] = L'\0';
    } else {
        extract_initial(pr->title, h->initial);
    }
    if (wcscmp(pr->local_action, L"noop") == 0) h->flags |= HIT_FLAG_NOOP;
    if (pr->is_calc_hero) h->flags |= HIT_FLAG_CALC_HERO;
    if (pr->is_mono_preview) h->flags |= HIT_FLAG_MONO;
    if (pr->has_swatch) {
        h->flags |= HIT_FLAG_HAS_SWATCH;
        h->swatch_rgb = colorref_to_rgb(pr->swatch_color);
    }
    if (ov == OVERRIDE_PIN) h->flags |= HIT_FLAG_PINNED;
    compute_match_span(fold_q, h->title, &h->match_start, &h->match_len);
    build_stable_id(h, pr);
}

static void rebuild_bridge_hits(bool allow_async) {
    s_hit_count = 0;
    s_is_recent_section = false;
    const wchar_t *raw = s_last_raw_query;
    const wchar_t *fold = s_last_fold_query;
    size_t flen = wcslen(fold);

    if (s_last_snippets_mode) {
        plugins_cancel_async(s_last_query_gen);
        s_has_async = false;
        for (size_t i = 0; i < g_snippets.count; ++i) {
            const Item *it = &g_snippets.items[i];
            int32_t sc = flen == 0 ? 100 : blaunch_rank(fold, flen, it->fold, it->length);
            if (sc > 0) {
                sc += g_settings.usage_boost ? usage_get_boost(it->name) : 0;
                push_item_hit(it, sc, fold, false);
            }
        }
        qsort(s_hits, (size_t)s_hit_count, sizeof(BridgeHit), cmp_bridge_hits);
        return;
    }

    if (flen == 0) {
        plugins_cancel_async(s_last_query_gen);
        s_has_async = false;
        if (g_settings.compact_empty_query) return;
        /* Prefer Recent & Frequent items first so empty query feels intentional */
        int recent_found = 0;
        const Item *newest_item = NULL;
        int64_t newest_ts = -1;
        int32_t newest_score = 0;
        for (size_t i = 0; i < g_commands.count; ++i) {
            const Item *it = &g_commands.items[i];
            int32_t cnt = usage_get_count(it->name);
            if (cnt > 0) {
                int32_t sc = 10000 + usage_get_boost(it->name);
                int64_t ts = usage_get_last_ts(it->name);
                recent_found++;
                if (!newest_item || ts > newest_ts ||
                    (ts == newest_ts && cmp_hit_keys(sc, ts, it->name, newest_score, newest_ts, newest_item->name) < 0)) {
                    newest_item = it;
                    newest_ts = ts;
                    newest_score = sc;
                }
                push_item_hit(it, sc, L"", true);
            }
        }
        for (size_t i = 0; i < g_apps.count; ++i) {
            const Item *it = &g_apps.items[i];
            int32_t cnt = usage_get_count(it->name);
            if (cnt > 0) {
                int32_t sc = 10000 + usage_get_boost(it->name);
                int64_t ts = usage_get_last_ts(it->name);
                recent_found++;
                if (!newest_item || ts > newest_ts ||
                    (ts == newest_ts && cmp_hit_keys(sc, ts, it->name, newest_score, newest_ts, newest_item->name) < 0)) {
                    newest_item = it;
                    newest_ts = ts;
                    newest_score = sc;
                }
                push_item_hit(it, sc, L"", true);
            }
        }
        if (recent_found > 0) {
            s_is_recent_section = true;
            /* Ensure the most recently launched item was not evicted by the 50-hit cap. */
            int newest = -1;
            if (newest_item) {
                for (int i = 0; i < s_hit_count; ++i) {
                    if (s_hits[i].kind == (int)newest_item->kind &&
                        s_hits[i].pidl == newest_item->id &&
                        wcscmp(s_hits[i].title, newest_item->name) == 0) {
                        newest = i;
                        break;
                    }
                }
                if (newest < 0 && s_hit_count > 0) {
                    newest = find_worst_hit_idx();
                    populate_item_hit(&s_hits[newest], newest_item, newest_score, newest_ts, L"");
                }
            }
            /* Pin the most recently launched item at #1; rank #2 onwards by frecency. */
            if (newest > 0) {
                BridgeHit tmp = s_hits[0];
                s_hits[0] = s_hits[newest];
                s_hits[newest] = tmp;
            }
            if (s_hit_count > 2) {
                qsort(s_hits + 1, (size_t)(s_hit_count - 1), sizeof(BridgeHit), cmp_bridge_hits);
            }
            return;
        }
        /* No usage history yet: show up to 7 curated apps/commands cleanly */
        for (size_t i = 0; i < g_commands.count && s_hit_count < g_settings.max_results; ++i) {
            push_item_hit(&g_commands.items[i], 500 - (int32_t)i, L"", false);
        }
        for (size_t i = 0; i < g_apps.count && s_hit_count < g_settings.max_results; ++i) {
            push_item_hit(&g_apps.items[i], 400 - (int32_t)i, L"", false);
        }
        return;
    }

    /* Non-empty query: run 1P plugins synchronously */
    bool exclusive = false;
    s_plug_res_count = 0;
    plugins_query_sync(raw, fold, s_last_query_gen, s_plug_res, MAX_PLUGIN_RESULTS,
                       &s_plug_res_count, &exclusive);
    for (int i = 0; i < s_plug_res_count; ++i) {
        push_plugin_hit(&s_plug_res[i], i, fold);
    }

    if (!exclusive) {
        for (size_t i = 0; i < g_commands.count; ++i) {
            const Item *it = &g_commands.items[i];
            int32_t sc = blaunch_rank(fold, flen, it->fold, it->length);
            if (sc > 0) {
                sc += g_settings.usage_boost ? usage_get_boost(it->name) : 0;
                push_item_hit(it, sc + 50, fold, false);
            }
        }
        for (size_t i = 0; i < g_apps.count; ++i) {
            const Item *it = &g_apps.items[i];
            int32_t sc = blaunch_rank(fold, flen, it->fold, it->length);
            if (sc > 0) {
                sc += g_settings.usage_boost ? usage_get_boost(it->name) : 0;
                push_item_hit(it, sc, fold, false);
            }
        }
        if (raw[0] == L';') {
            for (size_t i = 0; i < g_snippets.count; ++i) {
                const Item *it = &g_snippets.items[i];
                int32_t sc = blaunch_rank(fold, flen, it->fold, it->length);
                if (sc > 0) {
                    sc += g_settings.usage_boost ? usage_get_boost(it->name) : 0;
                    push_item_hit(it, sc, fold, false);
                }
            }
        }
        if (blaunch_is_adhoc_input(raw, wcslen(raw))) {
            bool is_shell = (raw[0] == L'>');
            const wchar_t *tgt = is_shell ? raw + 1 : raw;
            while (is_shell && *tgt == L' ') tgt++;
            const wchar_t *adhoc_title = is_shell ? tgt : raw;
            BridgeHit *h = admit_hit_slot(18000, 0, adhoc_title);
            if (h) {
                memset(h, 0, sizeof(*h));
                h->kind = HIT_KIND_ADHOC;
                h->score = 18000;
                h->plugin_result_idx = -1;
                h->is_adhoc_shell = is_shell;
                wcsncpy(h->target, tgt, ARRAYSIZE(h->target) - 1);
                wcsncpy(h->title, adhoc_title, ARRAYSIZE(h->title) - 1);
                wcsncpy(h->subtitle, is_shell ? L"Run command in shell" : L"Open URL or path",
                        ARRAYSIZE(h->subtitle) - 1);
                wcsncpy(h->badge, is_shell ? L"Shell" : L"Open", ARRAYSIZE(h->badge) - 1);
                wcsncpy(h->initial, is_shell ? L">" : L"/", ARRAYSIZE(h->initial) - 1);
                h->flags |= HIT_FLAG_CAN_ADMIN;
                build_stable_id(h, NULL);
            }
        }
    }

    qsort(s_hits, (size_t)s_hit_count, sizeof(BridgeHit), cmp_bridge_hits);

    if (allow_async && raw[0]) {
        s_has_async = plugins_query_async(raw, s_last_query_gen);
    } else {
        plugins_cancel_async(s_last_query_gen);
        s_has_async = false;
    }
}

static void wait_for_parent_pid_arg(void) {
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    DWORD target_pid = 0;
    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) continue;
        const wchar_t *val = NULL;
        if (_wcsnicmp(argv[i], L"--wait-pid=", 11) == 0) {
            val = argv[i] + 11;
        } else if (_wcsicmp(argv[i], L"--wait-pid") == 0 && i + 1 < argc) {
            val = argv[++i];
        }
        if (val && val[0]) {
            wchar_t *end = NULL;
            unsigned long parsed = wcstoul(val, &end, 10);
            if (end && *end == L'\0' && parsed > 0 && parsed <= 0xFFFFFFFFul) {
                target_pid = (DWORD)parsed;
            }
        }
    }
    LocalFree(argv);
    if (target_pid != 0 && target_pid != GetCurrentProcessId()) {
        HANDLE hp = OpenProcess(SYNCHRONIZE, FALSE, target_pid);
        if (hp) {
            WaitForSingleObject(hp, 5000);
            CloseHandle(hp);
        }
    }
}

static void cleanup_old_exe_best_effort(void) {
    wchar_t exe_path[UPD_PATH_CAP] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe_path, ARRAYSIZE(exe_path) - 5);
    if (n == 0 || n >= ARRAYSIZE(exe_path) - 5) return;
    exe_path[n] = L'\0';
    wchar_t old_path[UPD_PATH_CAP];
    _snwprintf(old_path, ARRAYSIZE(old_path) - 1, L"%ls.old", exe_path);
    old_path[ARRAYSIZE(old_path) - 1] = L'\0';
    DWORD attrs = GetFileAttributesW(old_path);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
    for (int i = 0; i < 10; ++i) {
        if (DeleteFileW(old_path)) break;
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) break;
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) break;
        Sleep(100);
    }
}

/* --- Exported OS Bridge API (matching src/os_bridge.blood) --- */
int32_t blaunch_os_init(void) {
    if (s_inited) return 1;
    wait_for_parent_pid_arg();
    build_pipe_name(s_pipe_name, ARRAYSIZE(s_pipe_name));
    char cli_u8[CMD_MAX_BYTES + 1];
    size_t cli_len = collect_cli_args_u8(cli_u8, sizeof(cli_u8));

    // Win32 shim: single-instance mutex so second launch activates running instance.
    s_mutex = CreateMutexW(NULL, TRUE, L"Local\\BLaunch.Palette");
    if (s_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (cli_len == 0 || !send_cli_via_pipe(s_pipe_name, cli_u8, cli_len)) {
            HWND existing = FindWindowW(TRAY_CLASS, NULL);
            if (!existing) existing = FindWindowW(L"BLaunch.Palette", NULL);
            if (existing) PostMessageW(existing, OPEN_LAUNCHER, 0, 0);
        }
        CloseHandle(s_mutex);
        s_mutex = NULL;
        return 0;
    }
    cleanup_old_exe_best_effort();
    // Default Blood pkg/ui Windows text to grayscale R8 instead of ClearType 3x1 RGB.
    // ClearType allocates a 2048x2048 RGBA8 companion atlas (16 MiB CPU + 32 MiB GPU/upload = 48 MiB)
    // per open window. Respect an explicit BLOOD_UI_CLEARTYPE override from the environment.
    {
        wchar_t ct_env[8];
        if (GetEnvironmentVariableW(L"BLOOD_UI_CLEARTYPE", ct_env, ARRAYSIZE(ct_env)) == 0 &&
            GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
            SetEnvironmentVariableW(L"BLOOD_UI_CLEARTYPE", L"0");
        }
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    InitializeCriticalSection(&s_ev_lock);
    s_ev_lock_init = true;
    InitializeCriticalSection(&s_snip_lock);
    s_snip_lock_init = true;
    InitializeCriticalSection(&s_upd_lock);
    s_upd_lock_init = true;
    InterlockedExchange(&s_upd_stop, 0);

    setup_config();
    reload_themes();
    reload_config(true);
    expander_sync_snippets();
    history_load();
    usage_load();
    overrides_load();

    s_tray_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    s_tray_thread = CreateThread(NULL, 0, tray_thread_main, NULL, 0, NULL);
    if (s_tray_ready) {
        WaitForSingleObject(s_tray_ready, 2000);
        CloseHandle(s_tray_ready);
        s_tray_ready = NULL;
    }
    plugins_init(g_config_dir, s_tray_hwnd);
    refresh_apps();

    InitializeCriticalSection(&s_icon_lock);
    s_icon_lock_init = true;
    InterlockedExchange(&s_icon_stop, 0);
    InterlockedExchange(&s_icon_ready_pending, 0);
    s_icon_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (s_icon_event) {
        s_icon_thread = CreateThread(NULL, 0, os_icon_worker_main, NULL, 0, NULL);
    }

    InterlockedExchange(&s_pipe_stop, 0);
    s_pipe_thread = CreateThread(NULL, 0, pipe_listener_main, NULL, 0, NULL);

    if (cli_len > 0) {
        push_cmd_payload(cli_u8, cli_len);
        push_event(EV_CLI_COMMAND, 0);
    }
    if (!g_settings.start_hidden_in_tray) {
        push_event(EV_OPEN_PALETTE, 0);
    }
    s_inited = true;
    return 1;
}

void blaunch_os_shutdown(void) {
    if (!s_inited) return;
    s_inited = false;
    InterlockedExchangePointer((PVOID volatile *)&s_wake_hwnd, NULL);
    InterlockedExchange(&s_pipe_stop, 1);
    if (s_pipe_thread) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (s_pipe_name[0]) {
                HANDLE wake = CreateFileW(s_pipe_name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
                if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);
            }
            if (WaitForSingleObject(s_pipe_thread, 25) == WAIT_OBJECT_0) break;
        }
        CloseHandle(s_pipe_thread);
        s_pipe_thread = NULL;
    }
    if (s_plugin_op_thread) {
        WaitForSingleObject(s_plugin_op_thread, 2000);
        CloseHandle(s_plugin_op_thread);
        s_plugin_op_thread = NULL;
    }
    InterlockedExchange(&s_upd_stop, 1);
    bool upd_joined = true;
    if (s_upd_thread) {
        upd_joined = (WaitForSingleObject(s_upd_thread, 500) == WAIT_OBJECT_0);
        CloseHandle(s_upd_thread);
        s_upd_thread = NULL;
    }
    os_icon_shutdown();
    if (s_tray_hwnd) {
        PostMessageW(s_tray_hwnd, WM_TRAY_STOP, 0, 0);
    }
    if (s_tray_thread) {
        WaitForSingleObject(s_tray_thread, 2000);
        CloseHandle(s_tray_thread);
        s_tray_thread = NULL;
    }
    s_tray_hwnd = NULL;
    g_window = NULL;
    finish_scan(false);
    plugins_shutdown();
    free_catalog(&g_apps);
    free_catalog(&g_commands);
    free_catalog(&g_snippets);
    expander_free_snapshot();
    if (s_ev_lock_init) {
        free(s_pending_exp.expansion);
        s_pending_exp.expansion = NULL;
        free(s_pending_ins.expansion);
        s_pending_ins.expansion = NULL;
        DeleteCriticalSection(&s_ev_lock);
        s_ev_lock_init = false;
    }
    if (s_snip_lock_init) {
        DeleteCriticalSection(&s_snip_lock);
        s_snip_lock_init = false;
    }
    if (s_upd_lock_init && upd_joined) {
        free(s_upd_res_body);
        s_upd_res_body = NULL;
        s_upd_res_body_len = 0;
        s_upd_res_ready = false;
        DeleteCriticalSection(&s_upd_lock);
        s_upd_lock_init = false;
    }
    if (s_mutex) {
        CloseHandle(s_mutex);
        s_mutex = NULL;
    }
    CoUninitialize();
}

int32_t blaunch_os_last_msg(uint8_t *out, size_t out_len) {
    wchar_t buf[512] = {0};
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    wcsncpy(buf, s_last_msg, ARRAYSIZE(buf) - 1);
    buf[ARRAYSIZE(buf) - 1] = L'\0';
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    return wide_to_u8(buf, out, out_len);
}

int32_t blaunch_os_take_cmd_payload(uint8_t *out, size_t out_len) {
    if (!out || out_len == 0 || !s_ev_lock_init) return 0;
    int32_t copied = 0;
    EnterCriticalSection(&s_ev_lock);
    if (s_cmd_head != s_cmd_tail) {
        size_t n = s_cmd_len[s_cmd_head];
        if (n > out_len) n = out_len;
        memcpy(out, s_cmd_q[s_cmd_head], n);
        copied = (int32_t)n;
        s_cmd_head = (s_cmd_head + 1) % CMD_QUEUE_CAP;
    }
    LeaveCriticalSection(&s_ev_lock);
    return copied;
}

int32_t blaunch_os_take_plugin_op_msg(uint8_t *out, size_t out_len) {
    wchar_t buf[512] = {0};
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    wcsncpy(buf, s_plugin_op_msg, ARRAYSIZE(buf) - 1);
    buf[ARRAYSIZE(buf) - 1] = L'\0';
    s_plugin_op_msg[0] = L'\0';
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    return wide_to_u8(buf, out, out_len);
}

int32_t blaunch_os_plugin_op_busy(void) {
    return InterlockedCompareExchange(&s_plugin_op_busy, 0, 0) != 0 ? 1 : 0;
}

int32_t blaunch_os_exe_path(uint8_t *out, size_t out_len) {
    wchar_t path[MAX_PATH * 2] = {0};
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path) - 1);
    if (n == 0) return 0;
    path[n] = L'\0';
    return wide_to_u8(path, out, out_len);
}

int32_t blaunch_os_poll_event(int32_t *out_arg, size_t out_arg_len) {
    int32_t kind = EV_NONE;
    int32_t arg = 0;
    if (s_ev_lock_init) {
        EnterCriticalSection(&s_ev_lock);
        if (s_ev_head != s_ev_tail) {
            kind = s_ev_q[s_ev_head].kind;
            arg = s_ev_q[s_ev_head].arg;
            s_ev_head = (s_ev_head + 1) % EV_QUEUE_CAP;
        }
        LeaveCriticalSection(&s_ev_lock);
    }
    if (InterlockedExchange(&s_settings_save_pending, 0) != 0) {
        wchar_t err[256] = {0};
        if (!save_settings(&g_settings, err, ARRAYSIZE(err))) {
            set_last_msg_w(err);
        }
    }
    if (kind == EV_INDEX_READY) {
        finish_scan(true);
    } else if (kind == EV_ICON_READY) {
        InterlockedExchange(&s_icon_ready_pending, 0);
    } else if (kind == EV_UPDATE_DONE) {
        /* Result payload is consumed by the caller via blaunch_os_update_take_result. */
    }
    if (out_arg && out_arg_len > 0) out_arg[0] = arg;
    return kind;
}

void blaunch_os_reload_all(void) {
    reload_themes();
    reload_config(false);
    overrides_load();
    expander_sync_snippets();
    plugins_reload();
    refresh_apps();
    if (s_tray_hwnd) PostMessageW(s_tray_hwnd, WM_TRAY_SYNC, 0, 0);
}

void blaunch_os_open_config_dir(void) {
    if (g_config_dir[0]) {
        ShellExecuteW(NULL, L"open", g_config_dir, NULL, NULL, SW_SHOWNORMAL);
    }
}

void blaunch_os_refresh_apps(void) {
    refresh_apps();
}

int32_t blaunch_os_query(const uint8_t *raw_utf8, size_t raw_len,
                         int32_t snippets_mode, uint32_t query_gen) {
    u8_to_wide(raw_utf8, raw_len, s_last_raw_query, ARRAYSIZE(s_last_raw_query));
    wchar_t *f = fold_text(s_last_raw_query);
    if (f) {
        wcsncpy(s_last_fold_query, f, ARRAYSIZE(s_last_fold_query) - 1);
        s_last_fold_query[ARRAYSIZE(s_last_fold_query) - 1] = L'\0';
        free(f);
    } else {
        s_last_fold_query[0] = L'\0';
    }
    s_last_snippets_mode = snippets_mode ? 1 : 0;
    s_last_query_gen = query_gen;
    s_has_async = false;
    s_ctx_hit_idx = -1;
    s_ctx_count = 0;
    rebuild_bridge_hits(snippets_mode == 0);
    return (int32_t)s_hit_count;
}

int32_t blaunch_os_query_has_async(void) {
    return s_has_async ? 1 : 0;
}

int32_t blaunch_os_take_async(uint32_t query_gen) {
    if (query_gen != s_last_query_gen) return 0;
    PluginResult async_res[MAX_PLUGIN_RESULTS];
    int n = plugins_take_async_results(query_gen, async_res, MAX_PLUGIN_RESULTS);
    s_has_async = false;
    if (n <= 0) return 0;
    s_ctx_hit_idx = -1;
    s_ctx_count = 0;
    for (int i = 0; i < n && s_plug_res_count < MAX_PLUGIN_RESULTS; ++i) {
        int slot = s_plug_res_count++;
        s_plug_res[slot] = async_res[i];
        push_plugin_hit(&s_plug_res[slot], slot, s_last_fold_query);
    }
    qsort(s_hits, (size_t)s_hit_count, sizeof(BridgeHit), cmp_bridge_hits);
    return n;
}

static bool pack_hit_str(uint8_t *dst, size_t cap, size_t *off,
                         const wchar_t *src, size_t max_u8) {
    uint8_t tmp[1024];
    if (max_u8 > sizeof(tmp)) max_u8 = sizeof(tmp);
    int32_t n = wide_to_u8(src ? src : L"", tmp, max_u8);
    if (n < 0) n = 0;
    if (*off + 4 + (size_t)n > cap) return false;
    ov_pack_u32(dst + *off, (uint32_t)n);
    if (n > 0) memcpy(dst + *off + 4, tmp, (size_t)n);
    *off += 4 + (size_t)n;
    return true;
}

/* Packs up to max_rows hits into one little-endian buffer to avoid per-field FFI calls.
 * out_meta[0] = packed row count, out_meta[1] = is_recent_section (0/1).
 * Per row: [kind:i32][flags:i32][swatch_rgb:u32][match_start:i32][match_len:i32]
 *          followed by 7 lp-UTF-8 strings: title, subtitle, badge, initial,
 *          autocomplete, expansion, stable_id.
 * Returns total bytes written (>= 0), or -1 on invalid args. */
int32_t blaunch_os_hits_pack(int32_t max_rows,
                             uint8_t *out, size_t out_len,
                             int32_t *out_meta, size_t out_meta_len) {
    if (!out_meta || out_meta_len < 2) return -1;
    out_meta[0] = 0;
    out_meta[1] = s_is_recent_section ? 1 : 0;
    if (!out || out_len == 0 || max_rows <= 0 || s_hit_count <= 0) return 0;

    int32_t limit = s_hit_count < max_rows ? s_hit_count : max_rows;
    size_t off = 0;
    int32_t written = 0;
    for (int32_t i = 0; i < limit; i++) {
        const BridgeHit *h = &s_hits[i];
        size_t row_start = off;
        if (off + 20 > out_len) break;
        ov_pack_u32(out + off, (uint32_t)h->kind); off += 4;
        ov_pack_u32(out + off, (uint32_t)h->flags); off += 4;
        ov_pack_u32(out + off, h->swatch_rgb); off += 4;
        ov_pack_u32(out + off, (uint32_t)h->match_start); off += 4;
        ov_pack_u32(out + off, (uint32_t)h->match_len); off += 4;
        if (!pack_hit_str(out, out_len, &off, h->title, 512) ||
            !pack_hit_str(out, out_len, &off, h->subtitle, 1024) ||
            !pack_hit_str(out, out_len, &off, h->badge, 64) ||
            !pack_hit_str(out, out_len, &off, h->initial, 16) ||
            !pack_hit_str(out, out_len, &off, h->autocomplete, 512) ||
            !pack_hit_str(out, out_len, &off, h->expansion, 1024) ||
            !pack_hit_str(out, out_len, &off, h->stable_id, 512)) {
            off = row_start;
            break;
        }
        written++;
    }
    out_meta[0] = written;
    return (int32_t)off;
}

static void expand_snippet_text(const wchar_t *tmpl, wchar_t *out, size_t cap) {
    expand_snippet_with_cursor(tmpl, out, cap, NULL);
}

typedef struct {
    PIDLIST_ABSOLUTE pidl; /* cloned via ILClone, freed via CoTaskMemFree */
    wchar_t *target;       /* _wcsdup, freed via free */
    wchar_t *args;         /* _wcsdup, freed via free */
    bool as_admin;
    bool is_shell_prefix;
} AsyncLaunchTask;

static DWORD WINAPI async_launch_worker(LPVOID param) {
    AsyncLaunchTask *task = (AsyncLaunchTask *)param;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool need_uninit = SUCCEEDED(hr);

    if (task->pidl) {
        SHELLEXECUTEINFOW sei = {0};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_IDLIST;
        sei.lpIDList = task->pidl;
        sei.lpVerb = task->as_admin ? L"runas" : L"open";
        sei.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei) && GetLastError() != ERROR_CANCELLED) {
            notify(L"Could not launch that app.");
        }
    } else if (task->as_admin) {
        SHELLEXECUTEINFOW sei = {0};
        sei.cbSize = sizeof(sei);
        sei.lpVerb = L"runas";
        wchar_t cmd_args[MAX_CMD_TARGET + 16];
        if (task->is_shell_prefix) {
            _snwprintf(cmd_args, ARRAYSIZE(cmd_args) - 1, L"/k %ls", task->target ? task->target : L"");
            cmd_args[ARRAYSIZE(cmd_args) - 1] = L'\0';
            sei.lpFile = L"cmd.exe";
            sei.lpParameters = cmd_args;
        } else {
            sei.lpFile = task->target;
            sei.lpParameters = (task->args && task->args[0]) ? task->args : NULL;
        }
        sei.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei) && GetLastError() != ERROR_CANCELLED) {
            notify(L"Could not run as administrator.");
        }
    } else if (task->target && task->target[0]) {
        launch_command_target(task->target, (task->args && task->args[0]) ? task->args : NULL,
                              task->is_shell_prefix);
    }

    if (need_uninit) CoUninitialize();
    if (task->pidl) CoTaskMemFree(task->pidl);
    free(task->target);
    free(task->args);
    free(task);
    return 0;
}

static bool spawn_async_launch_task(AsyncLaunchTask *task) {
    if (!task) return false;
    HANDLE th = CreateThread(NULL, 0, async_launch_worker, task, 0, NULL);
    if (!th) {
        if (task->pidl) CoTaskMemFree(task->pidl);
        free(task->target);
        free(task->args);
        free(task);
        return false;
    }
    CloseHandle(th);
    return true;
}

static bool launch_pidl_async(PIDLIST_ABSOLUTE pidl, bool as_admin) {
    if (!pidl) return false;
    PIDLIST_ABSOLUTE cloned = ILClone(pidl);
    if (!cloned) return false;
    AsyncLaunchTask *task = calloc(1, sizeof(*task));
    if (!task) {
        CoTaskMemFree(cloned);
        return false;
    }
    task->pidl = cloned;
    task->as_admin = as_admin;
    return spawn_async_launch_task(task);
}

static bool launch_target_async(const wchar_t *target, const wchar_t *args,
                                bool as_admin, bool is_shell_prefix) {
    if (!target || !target[0]) return false;
    AsyncLaunchTask *task = calloc(1, sizeof(*task));
    if (!task) return false;
    task->target = _wcsdup(target);
    if (!task->target) {
        free(task);
        return false;
    }
    if (args && args[0]) {
        task->args = _wcsdup(args);
        if (!task->args) {
            free(task->target);
            free(task);
            return false;
        }
    }
    task->as_admin = as_admin;
    task->is_shell_prefix = is_shell_prefix;
    return spawn_async_launch_task(task);
}

int32_t blaunch_os_hit_execute(int32_t idx, int32_t as_admin, uint8_t *out_msg, size_t msg_len) {
    if (idx < 0 || idx >= s_hit_count) return 0;
    const BridgeHit *h = &s_hits[idx];
    if (h->flags & HIT_FLAG_NOOP) {
        set_last_msg_w(L"");
        return 2;
    }
    if (s_last_raw_query[0] && !s_last_snippets_mode) history_add(s_last_raw_query);

    if (h->kind == HIT_KIND_APP) {
        if (launch_pidl_async(h->pidl, as_admin != 0)) {
            usage_record(h->title);
            set_last_msg_w(L"");
            return 1;
        }
        const wchar_t *msg = L"Could not launch that app.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    if (h->kind == HIT_KIND_COMMAND) {
        if (!launch_target_async(h->target, h->args[0] ? h->args : NULL, as_admin != 0, false)) {
            const wchar_t *msg = as_admin ? L"Could not run as administrator." : L"Could not launch that command.";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 0;
        }
        usage_record(h->title);
        set_last_msg_w(L"");
        return 1;
    }
    if (h->kind == HIT_KIND_ADHOC) {
        if (!launch_target_async(h->target, NULL, as_admin != 0, h->is_adhoc_shell)) {
            const wchar_t *msg = as_admin ? L"Could not run as administrator." : L"Could not launch that command.";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 0;
        }
        set_last_msg_w(L"");
        return 1;
    }
    if (h->kind == HIT_KIND_SNIPPET) {
        usage_record(h->title);
        if (g_settings.snippet_palette_insert && s_tray_hwnd &&
            s_prev_hwnd && IsWindow(s_prev_hwnd)) {
            if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
            free(s_pending_ins.expansion);
            s_pending_ins.target_wnd = s_prev_hwnd;
            s_pending_ins.target_focus = s_prev_focus;
            s_pending_ins.target_thread = s_prev_thread;
            s_pending_ins.backspaces = 0;
            s_pending_ins.trailing_vk = 0;
            s_pending_ins.expansion = _wcsdup(h->expansion);
            s_pending_ins.from_palette = true;
            s_pending_ins.deadline = GetTickCount64() + 700;
            if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
            PostMessageW(s_tray_hwnd, WM_TRAY_INSERT_SNIPPET, 0, 0);
            set_last_msg_w(L"");
            return 1;
        }
        wchar_t expanded[MAX_EXPANSION];
        expand_snippet_text(h->expansion, expanded, ARRAYSIZE(expanded));
        if (copy_text_to_clipboard(expanded)) {
            const wchar_t *msg = L"Snippet copied to clipboard — press Ctrl+V to paste";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 2;
        }
        const wchar_t *msg = L"Could not copy snippet to clipboard.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    if (h->kind == HIT_KIND_PLUGIN && h->plugin_result_idx >= 0 &&
        h->plugin_result_idx < s_plug_res_count) {
        bool dont_hide = false;
        const PluginResult *pr = &s_plug_res[h->plugin_result_idx];
        if (wcscmp(pr->local_action, L"change_query") == 0) {
            set_last_msg_w(pr->local_arg);
            wide_to_u8(pr->local_arg, out_msg, msg_len);
            return 3;
        }
        bool ok = plugins_execute(pr, &dont_hide);
        if (!ok) {
            const wchar_t *msg = L"Action failed.";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 0;
        }
        if (pr->is_calc_hero || pr->is_mono_preview) {
            const wchar_t *msg = L"Copied to clipboard";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 2;
        }
        set_last_msg_w(L"");
        return dont_hide ? 2 : 1;
    }
    return 0;
}

int32_t blaunch_os_hit_copy(int32_t idx, int32_t target_only, uint8_t *out_msg, size_t msg_len) {
    if (idx < 0 || idx >= s_hit_count) return 0;
    const BridgeHit *h = &s_hits[idx];
    const wchar_t *src = h->title;
    if (h->kind == HIT_KIND_SNIPPET) {
        wchar_t expanded[MAX_EXPANSION];
        expand_snippet_text(h->expansion, expanded, ARRAYSIZE(expanded));
        if (copy_text_to_clipboard(expanded)) {
            const wchar_t *msg = L"Snippet copied to clipboard";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 1;
        }
        const wchar_t *msg = L"Could not copy snippet to clipboard.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    if (target_only && h->target[0]) src = h->target;
    else if (h->kind == HIT_KIND_COMMAND && h->target[0]) src = h->target;
    if (copy_text_to_clipboard(src)) {
        const wchar_t *msg = L"Copied to clipboard";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 1;
    }
    const wchar_t *msg = L"Could not copy to clipboard.";
    set_last_msg_w(msg);
    wide_to_u8(msg, out_msg, msg_len);
    return 0;
}

int32_t blaunch_os_hit_open_location(int32_t idx, uint8_t *out_msg, size_t msg_len) {
    if (idx < 0 || idx >= s_hit_count) return 0;
    const BridgeHit *h = &s_hits[idx];
    wchar_t path[MAX_PATH * 2] = {0};
    if (h->kind == HIT_KIND_APP && h->pidl) {
        SHGetPathFromIDListW(h->pidl, path);
    } else if (h->target[0]) {
        wcsncpy(path, h->target, ARRAYSIZE(path) - 1);
    }
    if (!path[0]) {
        const wchar_t *msg = L"No file location available for this item.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    wchar_t arg[MAX_PATH * 2 + 16];
    _snwprintf(arg, ARRAYSIZE(arg) - 1, L"/select,\"%ls\"", path);
    arg[ARRAYSIZE(arg) - 1] = L'\0';
    ShellExecuteW(NULL, L"open", L"explorer.exe", arg, NULL, SW_SHOWNORMAL);
    set_last_msg_w(L"");
    return 1;
}

int32_t blaunch_os_hit_delete(int32_t idx, uint8_t *out_msg, size_t msg_len) {
    if (idx < 0 || idx >= s_hit_count) return 0;
    const BridgeHit *h = &s_hits[idx];
    bool ok = false;
    if (h->kind == HIT_KIND_COMMAND) ok = delete_command_by_name(h->title);
    else if (h->kind == HIT_KIND_SNIPPET) ok = delete_snippet_by_trigger(h->title);
    if (ok) {
        const wchar_t *msg = L"Deleted";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 1;
    }
    const wchar_t *msg = L"Only custom commands and snippets can be deleted.";
    set_last_msg_w(msg);
    wide_to_u8(msg, out_msg, msg_len);
    return 0;
}

static int ensure_ctx_loaded(int32_t idx) {
    if (idx < 0 || idx >= s_hit_count) return 0;
    if (s_ctx_hit_idx == idx && s_ctx_gen == s_last_query_gen) {
        return s_ctx_count;
    }
    s_ctx_hit_idx = idx;
    s_ctx_gen = s_last_query_gen;
    s_ctx_count = 0;
    const BridgeHit *h = &s_hits[idx];
    if (h->kind == HIT_KIND_PLUGIN && h->plugin_result_idx >= 0 &&
        h->plugin_result_idx < s_plug_res_count) {
        s_ctx_count = plugins_context_menu(&s_plug_res[h->plugin_result_idx],
                                           s_ctx_actions, MAX_PLUGIN_CTX);
    }
    return s_ctx_count;
}

int32_t blaunch_os_hit_context_count(int32_t idx) {
    return (int32_t)ensure_ctx_loaded(idx);
}

int32_t blaunch_os_hit_context_field(int32_t idx, int32_t cidx, int32_t field,
                                     uint8_t *out, size_t out_len) {
    int n = ensure_ctx_loaded(idx);
    if (cidx < 0 || cidx >= n) return 0;
    const PluginContextAction *a = &s_ctx_actions[cidx];
    if (field == 0) return wide_to_u8(a->title, out, out_len);
    if (field == 1) return 0;
    return 0;
}

int32_t blaunch_os_hit_context_exec(int32_t idx, int32_t cidx, uint8_t *out_msg, size_t msg_len) {
    int n = ensure_ctx_loaded(idx);
    if (cidx < 0 || cidx >= n) return 0;
    const BridgeHit *h = &s_hits[idx];
    if (h->kind != HIT_KIND_PLUGIN || h->plugin_result_idx < 0 ||
        h->plugin_result_idx >= s_plug_res_count) {
        return 0;
    }
    bool dont_hide = false;
    bool ok = plugins_execute_context_action(&s_plug_res[h->plugin_result_idx],
                                             &s_ctx_actions[cidx], &dont_hide);
    if (!ok) {
        const wchar_t *msg = L"Context action failed.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    set_last_msg_w(L"");
    return dont_hide ? 2 : 1;
}

/* --- Settings bridge --- */
int32_t blaunch_os_setting_get(int32_t key) {
    switch (key) {
        case SET_I_THEME:          return (int32_t)g_settings.theme;
        case SET_I_START_WINDOWS:  return g_settings.start_with_windows ? 1 : 0;
        case SET_I_START_HIDDEN:   return g_settings.start_hidden_in_tray ? 1 : 0;
        case SET_I_SHOW_TRAY:      return g_settings.show_tray_icon ? 1 : 0;
        case SET_I_MAX_RESULTS:    return g_settings.max_results;
        case SET_I_WIDTH:          return g_settings.window_width;
        case SET_I_POSITION:       return (int32_t)g_settings.position_mode;
        case SET_I_DELAY_MS:       return g_settings.query_delay_ms;
        case SET_I_WRAP_SEL:       return g_settings.wrap_selection ? 1 : 0;
        case SET_I_SHOW_ICONS:     return g_settings.show_icons ? 1 : 0;
        case SET_I_SHOW_SUBTITLES: return g_settings.show_subtitles ? 1 : 0;
        case SET_I_SHOW_BADGES:    return g_settings.show_badges ? 1 : 0;
        case SET_I_SHOW_HINTS:     return g_settings.show_shortcut_hints ? 1 : 0;
        case SET_I_SHOW_NUMBERS:   return g_settings.show_result_numbers ? 1 : 0;
        case SET_I_CALC_GLOBAL:    return g_settings.calc_global ? 1 : 0;
        case SET_I_USAGE_BOOST:    return g_settings.usage_boost ? 1 : 0;
        case SET_I_SINGLE_CLICK:   return g_settings.single_click_launch ? 1 : 0;
        case SET_I_COMPACT_EMPTY:  return g_settings.compact_empty_query ? 1 : 0;
        case SET_I_SEARCH_ENGINE:  return (int32_t)g_settings.search_engine;
        case SET_I_SNIPPET_GLOBAL: return g_settings.snippet_global_expand ? 1 : 0;
        case SET_I_SNIPPET_TRIGGER: return (int32_t)g_settings.snippet_trigger_mode;
        case SET_I_SNIPPET_PALETTE_INSERT: return g_settings.snippet_palette_insert ? 1 : 0;
        case SET_I_GAME_MODE:      return get_game_mode() ? 1 : 0;
        case SET_I_CLEAR_POS:      return (g_settings.last_x != -1 || g_settings.last_y != -1) ? 1 : 0;
        default: return 0;
    }
}

void blaunch_os_setting_set(int32_t key, int32_t val) {
    switch (key) {
        case SET_I_THEME: {
            ThemeId tid = (ThemeId)blaunch_clamp_int(val, 0, THEME_BUILTIN_COUNT - 1);
            g_settings.theme = tid;
            wcsncpy(g_settings.theme_key, get_theme(tid)->key, ARRAYSIZE(g_settings.theme_key) - 1);
            g_theme = get_theme(tid);
            break;
        }
        case SET_I_START_WINDOWS:  g_settings.start_with_windows = (val != 0); break;
        case SET_I_START_HIDDEN:   g_settings.start_hidden_in_tray = (val != 0); break;
        case SET_I_SHOW_TRAY:      g_settings.show_tray_icon = (val != 0); break;
        case SET_I_MAX_RESULTS:    g_settings.max_results = blaunch_clamp_int(val, MAX_ROWS_MIN, MAX_ROWS_CAP); break;
        case SET_I_WIDTH:          g_settings.window_width = blaunch_clamp_int(val, WIDTH_MIN, WIDTH_MAX); break;
        case SET_I_POSITION:       g_settings.position_mode = (PositionMode)blaunch_clamp_int(val, 0, 8); break;
        case SET_I_DELAY_MS:       g_settings.query_delay_ms = blaunch_clamp_int(val, 0, QUERY_DELAY_MAX); break;
        case SET_I_WRAP_SEL:       g_settings.wrap_selection = (val != 0); break;
        case SET_I_SHOW_ICONS:     g_settings.show_icons = (val != 0); break;
        case SET_I_SHOW_SUBTITLES: g_settings.show_subtitles = (val != 0); break;
        case SET_I_SHOW_BADGES:    g_settings.show_badges = (val != 0); break;
        case SET_I_SHOW_HINTS:     g_settings.show_shortcut_hints = (val != 0); break;
        case SET_I_SHOW_NUMBERS:   g_settings.show_result_numbers = (val != 0); break;
        case SET_I_CALC_GLOBAL:    g_settings.calc_global = (val != 0); break;
        case SET_I_USAGE_BOOST:    g_settings.usage_boost = (val != 0); break;
        case SET_I_SINGLE_CLICK:   g_settings.single_click_launch = (val != 0); break;
        case SET_I_COMPACT_EMPTY:  g_settings.compact_empty_query = (val != 0); break;
        case SET_I_SEARCH_ENGINE:  g_settings.search_engine = (SearchEngine)blaunch_clamp_int(val, 0, 3); break;
        case SET_I_SNIPPET_GLOBAL: g_settings.snippet_global_expand = (val != 0); break;
        case SET_I_SNIPPET_TRIGGER: g_settings.snippet_trigger_mode = (SnippetTriggerMode)blaunch_clamp_int(val, 0, 4); break;
        case SET_I_SNIPPET_PALETTE_INSERT: g_settings.snippet_palette_insert = (val != 0); break;
        case SET_I_GAME_MODE:      set_game_mode(val != 0); break;
        case SET_I_CLEAR_POS:
            if (val != 0) {
                g_settings.last_x = -1;
                g_settings.last_y = -1;
            }
            break;
        default: break;
    }
}

int32_t blaunch_os_setting_str_get(int32_t key, uint8_t *out, size_t out_len) {
    if (!out || out_len == 0) return 0;
    switch (key) {
        case SET_S_SNIPPET_EXCLUDED:
            return wide_to_u8(g_settings.snippet_excluded_apps, out, out_len);
        default:
            return 0;
    }
}

void blaunch_os_setting_str_set(int32_t key, const uint8_t *val, size_t val_len) {
    switch (key) {
        case SET_S_SNIPPET_EXCLUDED:
            if (val && val_len > 0) {
                u8_to_wide(val, val_len, g_settings.snippet_excluded_apps,
                           ARRAYSIZE(g_settings.snippet_excluded_apps));
            } else {
                g_settings.snippet_excluded_apps[0] = L'\0';
            }
            break;
        default:
            break;
    }
}

int32_t blaunch_os_settings_save(uint8_t *out_err, size_t err_len) {
    wchar_t err[256] = {0};
    if (!save_settings(&g_settings, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    if (!s_autostart_synced || s_autostart_last != g_settings.start_with_windows) {
        if (platform_set_autostart(g_settings.start_with_windows, err, ARRAYSIZE(err))) {
            s_autostart_synced = true;
            s_autostart_last = g_settings.start_with_windows;
        }
    }
    request_tray_sync();
    set_last_msg_w(L"Settings saved.");
    return 1;
}

void blaunch_os_settings_reset_defaults(void) {
    g_settings = default_settings();
}

int32_t blaunch_os_hotkey_display(int32_t slot, uint8_t *out, size_t out_len) {
    if (slot < 0 || slot > 1 || g_keys[slot].key == 0) return 0;
    wchar_t buf[64] = {0};
    format_hotkey_display(g_keys[slot], buf, ARRAYSIZE(buf));
    return wide_to_u8(buf, out, out_len);
}

int32_t blaunch_os_hotkey_ok(int32_t slot) {
    if (slot < 0 || slot > 1) return 0;
    if (slot == 1 && g_keys[1].key == 0) return 1;
    if (get_game_mode()) return 0;
    bool ok = false;
    get_hotkey_state(slot, &ok, NULL);
    return ok ? 1 : 0;
}

int32_t blaunch_os_hotkey_status(int32_t slot, int32_t *out_err, size_t out_err_len) {
    if (out_err && out_err_len > 0) out_err[0] = 0;
    if (slot < 0 || slot > 1) return HOTKEY_STATUS_FAILED;
    if (slot == 1 && g_keys[1].key == 0) return HOTKEY_STATUS_ACTIVE;
    if (get_game_mode()) return HOTKEY_STATUS_PAUSED_GAME_MODE;
    bool ok = false;
    DWORD err = 0;
    get_hotkey_state(slot, &ok, &err);
    if (!ok && out_err && out_err_len > 0) out_err[0] = (int32_t)err;
    return ok ? HOTKEY_STATUS_ACTIVE : HOTKEY_STATUS_FAILED;
}

int32_t blaunch_os_hotkey_set(int32_t slot, const uint8_t *text_u8, size_t text_len,
                              uint8_t *out_err, size_t err_len) {
    if (slot < 0 || slot > 1) {
        const wchar_t *msg = L"Invalid shortcut slot.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_err, err_len);
        return 0;
    }
    wchar_t buf[128];
    u8_to_wide(text_u8, text_len, buf, ARRAYSIZE(buf));
    if (slot == 1) {
        g_keys[1].modifiers = 0;
        g_keys[1].key = 0;
        set_last_msg_w(L"Text Expander runs seamlessly without a separate hotkey.");
        return 1;
    }
    Hotkey hk = {0};
    if (!parse_hotkey_str(buf, &hk)) {
        const wchar_t *msg = L"Could not parse shortcut (try e.g. Alt+Space or Ctrl+Shift+V).";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_err, err_len);
        return 0;
    }
    wchar_t err[256] = {0};
    if (!validate_hotkey(hk, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    bool game_mode = get_game_mode();
    bool unchanged = (hk.modifiers == g_keys[slot].modifiers && hk.key == g_keys[slot].key);
    // Win32 shim: RegisterHotKey must run on the thread that owns s_tray_hwnd.
    if (!game_mode && !unchanged && s_tray_hwnd) {
        LRESULT ok = SendMessageW(s_tray_hwnd, WM_TRAY_PROBE_HOTKEY, (WPARAM)hk.modifiers, (LPARAM)hk.key);
        if (!ok) {
            wchar_t msg[256];
            if (s_probe_err == ERROR_HOTKEY_ALREADY_REGISTERED) {
                wcsncpy(msg, L"That shortcut is already in use by another app or Windows.", ARRAYSIZE(msg) - 1);
            } else {
                _snwprintf(msg, ARRAYSIZE(msg) - 1,
                           L"Windows refused that shortcut (error %lu).", (unsigned long)s_probe_err);
            }
            msg[ARRAYSIZE(msg) - 1] = L'\0';
            set_last_msg_w(msg);
            wide_to_u8(msg, out_err, err_len);
            return 0;
        }
    }
    Hotkey next[2] = { g_keys[0], g_keys[1] };
    next[slot] = hk;
    if (!save_hotkeys(next, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    g_keys[slot] = hk;
    if (s_tray_hwnd) SendMessageW(s_tray_hwnd, WM_TRAY_SYNC, 0, 0);
    if (game_mode) {
        set_last_msg_w(L"Shortcut saved (will activate when Game Mode is turned off).");
        return 1;
    }
    bool reg_ok = true;
    DWORD reg_err = 0;
    if (s_ev_lock_init) EnterCriticalSection(&s_ev_lock);
    reg_ok = s_hotkey_ok[slot];
    reg_err = s_hotkey_err[slot];
    if (s_ev_lock_init) LeaveCriticalSection(&s_ev_lock);
    if (!reg_ok) {
        wchar_t msg[256];
        if (reg_err == ERROR_HOTKEY_ALREADY_REGISTERED) {
            wcsncpy(msg, L"Saved, but that shortcut is already in use by another app or Windows.", ARRAYSIZE(msg) - 1);
        } else {
            _snwprintf(msg, ARRAYSIZE(msg) - 1,
                       L"Saved, but Windows could not register that shortcut (error %lu).",
                       (unsigned long)reg_err);
        }
        msg[ARRAYSIZE(msg) - 1] = L'\0';
        set_last_msg_w(msg);
        wide_to_u8(msg, out_err, err_len);
        return 0;
    }
    set_last_msg_w(L"Shortcut active.");
    return 1;
}

/* --- Catalog CRUD --- */
int32_t blaunch_os_catalog_count(int32_t cat) {
    if (cat == CAT_COMMANDS) return (int32_t)g_commands.count;
    if (cat == CAT_SNIPPETS) return (int32_t)g_snippets.count;
    if (cat == CAT_APPS) return (int32_t)g_apps.count;
    return 0;
}

int32_t blaunch_os_catalog_field(int32_t cat, int32_t idx, int32_t field,
                                 uint8_t *out, size_t out_len) {
    const Catalog *c = (cat == CAT_COMMANDS) ? &g_commands :
                       (cat == CAT_SNIPPETS) ? &g_snippets :
                       (cat == CAT_APPS) ? &g_apps : NULL;
    if (!c || idx < 0 || (size_t)idx >= c->count) return 0;
    const Item *it = &c->items[idx];
    const wchar_t *s = L"";
    if (field == 0) s = it->name ? it->name : L"";
    else if (field == 1) s = (cat == CAT_SNIPPETS) ? (it->expansion ? it->expansion : L"")
                                                   : (it->target ? it->target : L"");
    else if (field == 2) s = it->args ? it->args : L"";
    return wide_to_u8(s, out, out_len);
}

int32_t blaunch_os_upsert_command(const uint8_t *old_u8, size_t old_len,
                                  const uint8_t *name_u8, size_t name_len,
                                  const uint8_t *tgt_u8, size_t tgt_len,
                                  const uint8_t *args_u8, size_t args_len,
                                  uint8_t *out_err, size_t err_len) {
    wchar_t old_w[MAX_CMD_NAME + 1], name_w[MAX_CMD_NAME + 1];
    wchar_t tgt_w[MAX_CMD_TARGET + 1], args_w[MAX_CMD_ARGS + 1], err[256] = {0};
    u8_to_wide(old_u8, old_len, old_w, ARRAYSIZE(old_w));
    u8_to_wide(name_u8, name_len, name_w, ARRAYSIZE(name_w));
    u8_to_wide(tgt_u8, tgt_len, tgt_w, ARRAYSIZE(tgt_w));
    u8_to_wide(args_u8, args_len, args_w, ARRAYSIZE(args_w));
    if (!upsert_command(old_w[0] ? old_w : NULL, name_w, tgt_w, args_w, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    set_last_msg_w(L"Command saved.");
    return 1;
}

int32_t blaunch_os_delete_command(const uint8_t *name_u8, size_t name_len) {
    wchar_t name_w[MAX_CMD_NAME + 1];
    u8_to_wide(name_u8, name_len, name_w, ARRAYSIZE(name_w));
    return delete_command_by_name(name_w) ? 1 : 0;
}

int32_t blaunch_os_upsert_snippet(const uint8_t *old_u8, size_t old_len,
                                  const uint8_t *trig_u8, size_t trig_len,
                                  const uint8_t *exp_u8, size_t exp_len,
                                  uint8_t *out_err, size_t err_len) {
    wchar_t old_w[128], trig_w[128], exp_w[MAX_EXPANSION], err[256] = {0};
    u8_to_wide(old_u8, old_len, old_w, ARRAYSIZE(old_w));
    u8_to_wide(trig_u8, trig_len, trig_w, ARRAYSIZE(trig_w));
    u8_to_wide(exp_u8, exp_len, exp_w, ARRAYSIZE(exp_w));
    if (!upsert_snippet(old_w[0] ? old_w : NULL, trig_w, exp_w, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    expander_sync_snippets();
    set_last_msg_w(L"Snippet saved.");
    return 1;
}

int32_t blaunch_os_delete_snippet(const uint8_t *trig_u8, size_t trig_len) {
    wchar_t trig_w[128];
    u8_to_wide(trig_u8, trig_len, trig_w, ARRAYSIZE(trig_w));
    bool ok = delete_snippet_by_trigger(trig_w);
    if (ok) expander_sync_snippets();
    return ok ? 1 : 0;
}

int32_t blaunch_os_launch_command_by_idx(int32_t idx) {
    if (idx < 0 || (size_t)idx >= g_commands.count) return 0;
    const Item *it = &g_commands.items[idx];
    if (!launch_target_async(it->target, it->args, false, false)) return 0;
    usage_record(it->name);
    return 1;
}

int32_t blaunch_os_launch_app_by_idx(int32_t idx) {
    if (idx < 0 || (size_t)idx >= g_apps.count) return 0;
    const Item *it = &g_apps.items[idx];
    if (launch_pidl_async(it->id, false)) {
        usage_record(it->name);
        return 1;
    }
    return 0;
}

/* --- Plugins bridge --- */
int32_t blaunch_os_plugin_count(void) {
    return (int32_t)plugins_count();
}

int32_t blaunch_os_plugin_enabled(int32_t idx) {
    const PluginInfo *p = plugins_get(idx);
    return (p && p->enabled) ? 1 : 0;
}

int32_t blaunch_os_plugin_is_third_party(int32_t idx) {
    const PluginInfo *p = plugins_get(idx);
    return (p && p->kind == PLUGIN_KIND_THIRD_PARTY) ? 1 : 0;
}

int32_t blaunch_os_plugin_field(int32_t idx, int32_t field, uint8_t *out, size_t out_len) {
    const PluginInfo *p = plugins_get(idx);
    if (!p) return 0;
    const wchar_t *s = L"";
    switch (field) {
        case PLG_FIELD_ID:      s = p->id; break;
        case PLG_FIELD_NAME:    s = p->name; break;
        case PLG_FIELD_DESC:    s = p->description; break;
        case PLG_FIELD_AUTHOR:  s = p->author; break;
        case PLG_FIELD_VERSION: s = p->version; break;
        case PLG_FIELD_KEYWORD: s = p->action_keyword; break;
        case PLG_FIELD_STATUS:  s = p->status_note; break;
        default: break;
    }
    return wide_to_u8(s, out, out_len);
}

int32_t blaunch_os_plugin_set_enabled(int32_t idx, int32_t enabled,
                                      uint8_t *out_err, size_t err_len) {
    const PluginInfo *p = plugins_get(idx);
    if (!p) return 0;
    wchar_t err[256] = {0};
    if (!plugins_set_enabled(p->id, enabled != 0, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    set_last_msg_w(enabled ? L"Plugin enabled." : L"Plugin disabled.");
    return 1;
}

int32_t blaunch_os_plugin_set_keyword(int32_t idx, const uint8_t *kw_u8, size_t kw_len,
                                      uint8_t *out_err, size_t err_len) {
    const PluginInfo *p = plugins_get(idx);
    if (!p) return 0;
    wchar_t kw_w[64], err[256] = {0};
    u8_to_wide(kw_u8, kw_len, kw_w, ARRAYSIZE(kw_w));
    if (!plugins_set_keyword(p->id, kw_w, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    set_last_msg_w(L"Plugin keyword updated.");
    return 1;
}

int32_t blaunch_os_plugin_remove(int32_t idx, uint8_t *out_err, size_t err_len) {
    const PluginInfo *p = plugins_get(idx);
    if (!p) return 0;
    wchar_t err[256] = {0};
    if (!plugins_remove_third_party(p->id, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    set_last_msg_w(L"Plugin removed.");
    return 1;
}

static DWORD WINAPI plugin_op_worker(LPVOID lp) {
    PluginOpTask *task = (PluginOpTask *)lp;
    bool ok = false;
    wchar_t msg[512] = {0};
    wchar_t err[256] = {0};
    wchar_t id_buf[64] = {0};

    if (task->op == PLUGIN_OP_ZIP) {
        ok = plugins_install_local_zip(task->arg, id_buf, ARRAYSIZE(id_buf), err, ARRAYSIZE(err));
        if (ok) _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Installed plugin \"%ls\".", id_buf[0] ? id_buf : L"plugin");
        else _snwprintf(msg, ARRAYSIZE(msg) - 1, L"%ls", err[0] ? err : L"Failed to install plugin zip.");
    } else if (task->op == PLUGIN_OP_FOLDER) {
        ok = plugins_install_local_folder(task->arg, id_buf, ARRAYSIZE(id_buf), err, ARRAYSIZE(err));
        if (ok) _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Installed plugin \"%ls\".", id_buf[0] ? id_buf : L"plugin");
        else _snwprintf(msg, ARRAYSIZE(msg) - 1, L"%ls", err[0] ? err : L"Failed to install plugin folder.");
    } else if (task->op == PLUGIN_OP_GITHUB) {
        ok = plugins_install_from_github(task->arg, id_buf, ARRAYSIZE(id_buf), err, ARRAYSIZE(err));
        if (ok) _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Installed plugin \"%ls\" from GitHub.", id_buf[0] ? id_buf : L"plugin");
        else _snwprintf(msg, ARRAYSIZE(msg) - 1, L"%ls", err[0] ? err : L"Failed to install plugin from GitHub.");
    } else if (task->op == PLUGIN_OP_UPDATE_ALL) {
        wchar_t ids[MAX_PLUGINS][64];
        int total_ids = 0;
        int n = plugins_count();
        for (int i = 0; i < n && total_ids < MAX_PLUGINS; ++i) {
            const PluginInfo *p = plugins_get(i);
            if (p && p->kind == PLUGIN_KIND_THIRD_PARTY && p->source_url[0]) {
                wcsncpy(ids[total_ids], p->id, 63);
                ids[total_ids][63] = L'\0';
                total_ids++;
            }
        }
        if (total_ids == 0) {
            ok = true;
            wcsncpy(msg, L"No GitHub-linked plugins to update.", ARRAYSIZE(msg) - 1);
        } else {
            int updated = 0;
            int failed = 0;
            wchar_t last_err[256] = {0};
            for (int i = 0; i < total_ids; ++i) {
                err[0] = L'\0';
                if (plugins_update_third_party(ids[i], err, ARRAYSIZE(err))) {
                    updated++;
                } else {
                    failed++;
                    if (err[0]) wcsncpy(last_err, err, ARRAYSIZE(last_err) - 1);
                }
            }
            ok = (failed == 0);
            if (failed == 0) {
                _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Updated %d plugin%ls.", updated, updated == 1 ? L"" : L"s");
            } else {
                _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Updated %d, %d failed%ls%ls",
                           updated, failed, last_err[0] ? L": " : L".", last_err);
            }
        }
    }
    msg[ARRAYSIZE(msg) - 1] = L'\0';
    free(task);
    set_plugin_op_msg_w(msg);
    InterlockedExchange(&s_plugin_op_busy, 0);
    push_event(EV_PLUGIN_OP_DONE, ok ? 1 : 0);
    return 0;
}

static int32_t start_plugin_op(int op, const wchar_t *arg, uint8_t *out_msg, size_t msg_len) {
    if (InterlockedCompareExchange(&s_plugin_op_busy, 1, 0) != 0) {
        const wchar_t *msg = L"Another plugin operation is already in progress.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    PluginOpTask *task = (PluginOpTask *)calloc(1, sizeof(*task));
    if (!task) {
        InterlockedExchange(&s_plugin_op_busy, 0);
        const wchar_t *msg = L"Out of memory starting plugin task.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    task->op = op;
    if (arg) {
        wcsncpy(task->arg, arg, ARRAYSIZE(task->arg) - 1);
        task->arg[ARRAYSIZE(task->arg) - 1] = L'\0';
    }
    if (s_plugin_op_thread) {
        CloseHandle(s_plugin_op_thread);
        s_plugin_op_thread = NULL;
    }
    s_plugin_op_thread = CreateThread(NULL, 0, plugin_op_worker, task, 0, NULL);
    if (!s_plugin_op_thread) {
        free(task);
        InterlockedExchange(&s_plugin_op_busy, 0);
        const wchar_t *msg = L"Failed to start plugin worker thread.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    const wchar_t *msg = (op == PLUGIN_OP_UPDATE_ALL) ? L"Updating plugins..." : L"Installing plugin...";
    set_last_msg_w(msg);
    wide_to_u8(msg, out_msg, msg_len);
    return 1;
}

int32_t blaunch_os_plugin_install_zip(const uint8_t *path_u8, size_t path_len,
                                      uint8_t *out_msg, size_t msg_len) {
    wchar_t path_w[1024];
    u8_to_wide(path_u8, path_len, path_w, ARRAYSIZE(path_w));
    if (!path_w[0]) {
        const wchar_t *msg = L"Select a plugin .zip archive first.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    return start_plugin_op(PLUGIN_OP_ZIP, path_w, out_msg, msg_len);
}

int32_t blaunch_os_plugin_install_folder(const uint8_t *path_u8, size_t path_len,
                                         uint8_t *out_msg, size_t msg_len) {
    wchar_t path_w[1024];
    u8_to_wide(path_u8, path_len, path_w, ARRAYSIZE(path_w));
    if (!path_w[0]) {
        const wchar_t *msg = L"Select a plugin folder first.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    return start_plugin_op(PLUGIN_OP_FOLDER, path_w, out_msg, msg_len);
}

int32_t blaunch_os_plugin_install_github(const uint8_t *url_u8, size_t url_len,
                                         uint8_t *out_msg, size_t msg_len) {
    wchar_t url_w[1024];
    u8_to_wide(url_u8, url_len, url_w, ARRAYSIZE(url_w));
    if (!url_w[0]) {
        const wchar_t *msg = L"Enter a GitHub repository (owner/repo or URL).";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    return start_plugin_op(PLUGIN_OP_GITHUB, url_w, out_msg, msg_len);
}

int32_t blaunch_os_plugin_update_all(uint8_t *out_msg, size_t msg_len) {
    return start_plugin_op(PLUGIN_OP_UPDATE_ALL, NULL, out_msg, msg_len);
}

int32_t blaunch_os_plugin_open_folder(int32_t idx) {
    return plugins_open_folder(idx) ? 1 : 0;
}

/* --- History / Usage / Automation runners --- */
void blaunch_os_clear_history(void) {
    history_clear();
    set_last_msg_w(L"Query history cleared.");
}

void blaunch_os_clear_usage(void) {
    usage_clear();
    set_last_msg_w(L"Usage stats cleared.");
}

int32_t blaunch_os_run_command_by_name(const uint8_t *name_u8, size_t name_len,
                                       uint8_t *out_msg, size_t msg_len) {
    wchar_t name_w[MAX_CMD_NAME + 1];
    u8_to_wide(name_u8, name_len, name_w, ARRAYSIZE(name_w));
    if (!name_w[0]) {
        const wchar_t *msg = L"Command name is empty.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    for (size_t i = 0; i < g_commands.count; ++i) {
        const Item *it = &g_commands.items[i];
        if (it->name && _wcsicmp(it->name, name_w) == 0) {
            if (!launch_target_async(it->target, it->args && it->args[0] ? it->args : NULL, false, false)) {
                const wchar_t *msg = L"Could not launch that command.";
                set_last_msg_w(msg);
                wide_to_u8(msg, out_msg, msg_len);
                return 0;
            }
            usage_record(it->name);
            wchar_t msg[256];
            _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Launched \"%ls\".", it->name);
            msg[ARRAYSIZE(msg) - 1] = L'\0';
            set_last_msg_w(msg);
            wide_to_u8(msg, out_msg, msg_len);
            return 1;
        }
    }
    wchar_t msg[256];
    _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Command \"%ls\" not found.", name_w);
    msg[ARRAYSIZE(msg) - 1] = L'\0';
    set_last_msg_w(msg);
    wide_to_u8(msg, out_msg, msg_len);
    return 0;
}

int32_t blaunch_os_expand_snippet_by_trigger(const uint8_t *trig_u8, size_t trig_len,
                                             uint8_t *out_msg, size_t msg_len) {
    wchar_t trig_w[128];
    u8_to_wide(trig_u8, trig_len, trig_w, ARRAYSIZE(trig_w));
    if (!trig_w[0]) {
        const wchar_t *msg = L"Snippet trigger is empty.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    const Item *found = NULL;
    for (size_t i = 0; i < g_snippets.count; ++i) {
        const Item *it = &g_snippets.items[i];
        if (it->name && _wcsicmp(it->name, trig_w) == 0) {
            found = it;
            break;
        }
    }
    if (!found && trig_w[0] != L';') {
        wchar_t prefixed[132];
        _snwprintf(prefixed, ARRAYSIZE(prefixed) - 1, L";%ls", trig_w);
        prefixed[ARRAYSIZE(prefixed) - 1] = L'\0';
        for (size_t i = 0; i < g_snippets.count; ++i) {
            const Item *it = &g_snippets.items[i];
            if (it->name && _wcsicmp(it->name, prefixed) == 0) {
                found = it;
                break;
            }
        }
    }
    if (!found) {
        wchar_t msg[256];
        _snwprintf(msg, ARRAYSIZE(msg) - 1, L"Snippet \"%ls\" not found.", trig_w);
        msg[ARRAYSIZE(msg) - 1] = L'\0';
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 0;
    }
    wchar_t expanded[MAX_EXPANSION];
    expand_snippet_text(found->expansion ? found->expansion : L"", expanded, ARRAYSIZE(expanded));
    if (copy_text_to_clipboard(expanded)) {
        usage_record(found->name);
        const wchar_t *msg = L"Snippet copied to clipboard.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_msg, msg_len);
        return 1;
    }
    const wchar_t *msg = L"Could not copy snippet to clipboard.";
    set_last_msg_w(msg);
    wide_to_u8(msg, out_msg, msg_len);
    return 0;
}

/* --- Pickers & clipboard (ui.desktop still blocked on Blood 0.0.27 Windows) --- */
int32_t blaunch_os_pick_zip(uint8_t *out, size_t out_len) {
    wchar_t path[MAX_PATH * 2] = {0};
    OPENFILENAMEW ofn = {
        .lStructSize = sizeof(ofn),
        .hwndOwner = NULL,
        .lpstrFilter = L"Plugin Archives (*.zip)\0*.zip\0All Files (*.*)\0*.*\0",
        .lpstrFile = path,
        .nMaxFile = ARRAYSIZE(path),
        .lpstrTitle = L"Install Third-Party Plugin Zip",
        .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR
    };
    if (!GetOpenFileNameW(&ofn)) return 0;
    return wide_to_u8(path, out, out_len);
}
int32_t blaunch_os_pick_file(uint8_t *out, size_t out_len) {
    wchar_t path[MAX_PATH * 2] = {0};
    if (!pick_file_modern(NULL, L"Select executable or file", path, ARRAYSIZE(path))) return 0;
    return wide_to_u8(path, out, out_len);
}

int32_t blaunch_os_pick_folder(uint8_t *out, size_t out_len) {
    wchar_t path[MAX_PATH * 2] = {0};
    if (!pick_folder_modern(NULL, L"Select folder", path, ARRAYSIZE(path))) return 0;
    return wide_to_u8(path, out, out_len);
}

int32_t blaunch_os_copy_text(const uint8_t *text, size_t len) {
    wchar_t buf[MAX_EXPANSION];
    u8_to_wide(text, len, buf, ARRAYSIZE(buf));
    return copy_text_to_clipboard(buf) ? 1 : 0;
}

int32_t blaunch_os_open_url(const uint8_t *url, size_t len) {
    if (!url || len == 0) return 0;
    wchar_t buf[2048];
    u8_to_wide(url, len, buf, ARRAYSIZE(buf));
    if (_wcsnicmp(buf, L"https://", 8) != 0 && _wcsnicmp(buf, L"http://", 7) != 0) {
        return 0;
    }
    HINSTANCE res = ShellExecuteW(NULL, L"open", buf, NULL, NULL, SW_SHOWNORMAL);
    return ((INT_PTR)res > 32) ? 1 : 0;
}

/* --- Game Mode --- */
// Win32 shim: tray Game Mode toggle pauses RegisterHotKey/UnregisterHotKey.
int32_t blaunch_os_game_mode_get(void) {
    return get_game_mode() ? 1 : 0;
}

void blaunch_os_game_mode_set(int32_t enabled) {
    set_game_mode(enabled != 0);
    wchar_t err[256] = {0};
    if (!save_settings(&g_settings, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
    }
    request_tray_sync();
}

// Win32 shim: native drag loop for borderless FloatingPanel palette window.
typedef struct {
    DWORD pid;
    HWND found;
} FindPaletteCtx;

static BOOL CALLBACK enum_palette_cb(HWND hwnd, LPARAM lp) {
    FindPaletteCtx *ctx = (FindPaletteCtx *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t title[64] = {0};
    GetWindowTextW(hwnd, title, ARRAYSIZE(title));
    if (wcscmp(title, L"BLaunch") == 0) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

// Match the UI host's logical screen coordinates to the monitor's DPI.
static float palette_monitor_scale(HMONITOR monitor) {
    UINT x = 96, y = 96;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        typedef HRESULT (WINAPI *GetMonitorDpi)(HMONITOR, int, UINT *, UINT *);
        GetMonitorDpi get_dpi = (GetMonitorDpi)(void *)GetProcAddress(shcore, "GetDpiForMonitor");
        if (get_dpi && FAILED(get_dpi(monitor, 0, &x, &y))) x = 96;
        FreeLibrary(shcore);
    }
    return x >= 48 ? (float)x / 96.0f : 1.0f;
}

int32_t blaunch_os_palette_origin(float width, float height, float *out, size_t cap) {
    if (!out || cap < 2 || width <= 0 || height <= 0) return 0;
    HWND foreground = GetForegroundWindow();
    DWORD pid = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &pid);
    if (pid == GetCurrentProcessId()) foreground = s_prev_hwnd;
    POINT origin = {0, 0};
    HMONITOR mon = foreground
        ? MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST)
        : MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    bool remember = !(g_settings.last_x == -1 && g_settings.last_y == -1);
    if (remember) {
        POINT saved = {g_settings.last_x, g_settings.last_y};
        HMONITOR saved_mon = MonitorFromPoint(saved, MONITOR_DEFAULTTONULL);
        if (saved_mon) mon = saved_mon;
        else remember = false;
    }
    MONITORINFO info = {sizeof(info)};
    if (!mon || !GetMonitorInfoW(mon, &info)) return 0;
    float scale = palette_monitor_scale(mon);
    float left = info.rcMonitor.left + (info.rcWork.left - info.rcMonitor.left) / scale;
    float top = info.rcMonitor.top + (info.rcWork.top - info.rcMonitor.top) / scale;
    float w = (info.rcWork.right - info.rcWork.left) / scale;
    float h = (info.rcWork.bottom - info.rcWork.top) / scale;
    float max_x = left + (w > width ? w - width : 0);
    float max_y = top + (h > height ? h - height : 0);
    float pad = 24.0f;
    float x = left + (w - width) * 0.5f;
    float y = top + (h - height) * 0.25f;
    if (remember) {
        x = (float)g_settings.last_x;
        y = (float)g_settings.last_y;
    } else {
        switch (g_settings.position_mode) {
            case POS_CENTER:
                x = left + (w - width) * 0.5f;
                y = top + (h - height) * 0.5f;
                break;
            case POS_TOP_LEFT:
                x = left + pad;
                y = top + pad;
                break;
            case POS_TOP_RIGHT:
                x = max_x - pad;
                y = top + pad;
                break;
            case POS_LEFT:
                x = left + pad;
                y = top + (h - height) * 0.5f;
                break;
            case POS_RIGHT:
                x = max_x - pad;
                y = top + (h - height) * 0.5f;
                break;
            case POS_BOTTOM_LEFT:
                x = left + pad;
                y = max_y - pad;
                break;
            case POS_BOTTOM_CENTER:
                x = left + (w - width) * 0.5f;
                y = max_y - pad;
                break;
            case POS_BOTTOM_RIGHT:
                x = max_x - pad;
                y = max_y - pad;
                break;
            case POS_UPPER:
            default:
                x = left + (w - width) * 0.5f;
                y = top + (h - height) * 0.25f;
                break;
        }
    }
    out[0] = x < left ? left : x > max_x ? max_x : x;
    out[1] = y < top ? top : y > max_y ? max_y : y;
    return 1;
}

void blaunch_os_begin_window_drag(void) {
    FindPaletteCtx ctx = { GetCurrentProcessId(), NULL };
    EnumWindows(enum_palette_cb, (LPARAM)&ctx);
    if (!ctx.found) return;
    RECT before = {0}, after = {0};
    POINT cursor = {0};
    if (!GetWindowRect(ctx.found, &before) || !GetCursorPos(&cursor)) return;
    ReleaseCapture();
    SendMessageW(ctx.found, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(cursor.x, cursor.y));
    if (!GetWindowRect(ctx.found, &after) ||
        (before.left == after.left && before.top == after.top)) return;
    HMONITOR mon = MonitorFromRect(&after, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = {sizeof(info)};
    if (!GetMonitorInfoW(mon, &info)) return;
    float scale = palette_monitor_scale(mon);
    g_settings.last_x = (int)(info.rcMonitor.left + (after.left - info.rcMonitor.left) / scale);
    g_settings.last_y = (int)(info.rcMonitor.top + (after.top - info.rcMonitor.top) / scale);
    wchar_t err[256] = {0};
    if (!save_settings(&g_settings, err, ARRAYSIZE(err))) set_last_msg_w(err);
}

/* --- Lazy async Windows app icon extraction (straight top-down sRGB RGBA) --- */
static uint8_t unpremul_chan(uint32_t c, uint32_t a) {
    if (a == 0u) return 0u;
    if (a >= 255u) return (uint8_t)c;
    uint32_t v = (c * 255u + a / 2u) / a;
    return (uint8_t)(v > 255u ? 255u : v);
}

static bool hbitmap_to_icon_rgba(HBITMAP hbm, uint8_t *out_rgba) {
    if (!hbm || !out_rgba) return false;
    BITMAP bm = {0};
    if (!GetObjectW(hbm, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) return false;
    int sw = bm.bmWidth;
    int sh = bm.bmHeight < 0 ? -bm.bmHeight : bm.bmHeight;
    if (sw > 1024 || sh > 1024) return false;

    size_t src_bytes = (size_t)sw * (size_t)sh * 4u;
    uint8_t *src = (uint8_t *)malloc(src_bytes);
    if (!src) return false;

    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = sw;
    bmi.bmiHeader.biHeight = -sh; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC hdc = GetDC(NULL);
    int rows = hdc ? GetDIBits(hdc, hbm, 0, (UINT)sh, src, &bmi, DIB_RGB_COLORS) : 0;
    if (hdc) ReleaseDC(NULL, hdc);
    if (rows != sh) {
        free(src);
        return false;
    }

    bool any_alpha = false;
    bool any_rgb = false;
    size_t npx = (size_t)sw * (size_t)sh;
    for (size_t i = 0; i < npx; ++i) {
        uint8_t b = src[i * 4 + 0];
        uint8_t g = src[i * 4 + 1];
        uint8_t r = src[i * 4 + 2];
        uint8_t a = src[i * 4 + 3];
        if (a != 0u) any_alpha = true;
        if (r != 0u || g != 0u || b != 0u) any_rgb = true;
    }
    if (!any_rgb && !any_alpha) {
        free(src);
        return false;
    }

    /* Convert premultiplied BGRA -> straight RGBA in source buffer space or resampled 48x48 */
    if (sw == APP_ICON_PX && sh == APP_ICON_PX) {
        for (size_t i = 0; i < npx; ++i) {
            uint32_t b = src[i * 4 + 0];
            uint32_t g = src[i * 4 + 1];
            uint32_t r = src[i * 4 + 2];
            uint32_t a = src[i * 4 + 3];
            if (!any_alpha) {
                out_rgba[i * 4 + 0] = (uint8_t)r;
                out_rgba[i * 4 + 1] = (uint8_t)g;
                out_rgba[i * 4 + 2] = (uint8_t)b;
                out_rgba[i * 4 + 3] = 255u;
            } else {
                out_rgba[i * 4 + 0] = unpremul_chan(r, a);
                out_rgba[i * 4 + 1] = unpremul_chan(g, a);
                out_rgba[i * 4 + 2] = unpremul_chan(b, a);
                out_rgba[i * 4 + 3] = (uint8_t)a;
            }
        }
    } else {
        /* Bilinear resample in premultiplied space, then un-premultiply into sRGB RGBA */
        for (int dy = 0; dy < APP_ICON_PX; ++dy) {
            float fy = ((float)dy + 0.5f) * (float)sh / (float)APP_ICON_PX - 0.5f;
            if (fy < 0.0f) fy = 0.0f;
            int y0 = (int)fy;
            int y1 = y0 + 1 < sh ? y0 + 1 : sh - 1;
            float wy = fy - (float)y0;
            for (int dx = 0; dx < APP_ICON_PX; ++dx) {
                float fx = ((float)dx + 0.5f) * (float)sw / (float)APP_ICON_PX - 0.5f;
                if (fx < 0.0f) fx = 0.0f;
                int x0 = (int)fx;
                int x1 = x0 + 1 < sw ? x0 + 1 : sw - 1;
                float wx = fx - (float)x0;

                const uint8_t *p00 = src + ((size_t)y0 * (size_t)sw + (size_t)x0) * 4u;
                const uint8_t *p10 = src + ((size_t)y0 * (size_t)sw + (size_t)x1) * 4u;
                const uint8_t *p01 = src + ((size_t)y1 * (size_t)sw + (size_t)x0) * 4u;
                const uint8_t *p11 = src + ((size_t)y1 * (size_t)sw + (size_t)x1) * 4u;

                float w00 = (1.0f - wx) * (1.0f - wy);
                float w10 = wx * (1.0f - wy);
                float w01 = (1.0f - wx) * wy;
                float w11 = wx * wy;

                float fb = p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11;
                float fg = p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11;
                float fr = p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11;
                float fa = any_alpha ? (p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11) : 255.0f;

                uint32_t a = (uint32_t)(fa + 0.5f);
                if (a > 255u) a = 255u;
                uint32_t r = (uint32_t)(fr + 0.5f); if (r > 255u) r = 255u;
                uint32_t g = (uint32_t)(fg + 0.5f); if (g > 255u) g = 255u;
                uint32_t b = (uint32_t)(fb + 0.5f); if (b > 255u) b = 255u;

                size_t oi = ((size_t)dy * (size_t)APP_ICON_PX + (size_t)dx) * 4u;
                if (!any_alpha) {
                    out_rgba[oi + 0] = (uint8_t)r;
                    out_rgba[oi + 1] = (uint8_t)g;
                    out_rgba[oi + 2] = (uint8_t)b;
                    out_rgba[oi + 3] = 255u;
                } else {
                    out_rgba[oi + 0] = unpremul_chan(r, a);
                    out_rgba[oi + 1] = unpremul_chan(g, a);
                    out_rgba[oi + 2] = unpremul_chan(b, a);
                    out_rgba[oi + 3] = (uint8_t)a;
                }
            }
        }
    }
    free(src);
    return true;
}

static uint8_t *extract_pidl_rgba(PIDLIST_ABSOLUTE pidl) {
    if (!pidl) return NULL;
    IShellItemImageFactory *factory = NULL;
    HRESULT hr = SHCreateItemFromIDList(pidl, &BLAUNCH_OS_IID_IShellItemImageFactory, (void **)&factory);
    if (FAILED(hr) || !factory) return NULL;
    SIZE sz = {APP_ICON_PX, APP_ICON_PX};
    HBITMAP hbm = NULL;
    hr = factory->lpVtbl->GetImage(factory, sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
    if (FAILED(hr) || !hbm) {
        hr = factory->lpVtbl->GetImage(factory, sz, SIIGBF_RESIZETOFIT, &hbm);
    }
    factory->lpVtbl->Release(factory);
    if (FAILED(hr) || !hbm) return NULL;

    uint8_t *rgba = (uint8_t *)malloc(APP_ICON_BYTES);
    bool ok = rgba && hbitmap_to_icon_rgba(hbm, rgba);
    DeleteObject(hbm);
    if (!ok) {
        free(rgba);
        return NULL;
    }
    return rgba;
}

static DWORD WINAPI os_icon_worker_main(LPVOID unused) {
    (void)unused;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    for (;;) {
        WaitForSingleObject(s_icon_event, INFINITE);
        if (InterlockedCompareExchange(&s_icon_stop, 0, 0) != 0) break;
        for (;;) {
            if (InterlockedCompareExchange(&s_icon_stop, 0, 0) != 0) break;
            AppIconReq req = {0};
            EnterCriticalSection(&s_icon_lock);
            if (s_icon_q_count > 0) {
                req = s_icon_q[s_icon_q_head];
                s_icon_q[s_icon_q_head] = (AppIconReq){0};
                s_icon_q_head = (s_icon_q_head + 1) % APP_ICON_Q_CAP;
                --s_icon_q_count;
            }
            LeaveCriticalSection(&s_icon_lock);
            if (!req.pidl) break;

            uint8_t *rgba = extract_pidl_rgba(req.pidl);
            CoTaskMemFree(req.pidl);

            bool updated = false;
            EnterCriticalSection(&s_icon_lock);
            int slot = -1;
            for (int i = 0; i < APP_ICON_CACHE_CAP; ++i) {
                if (s_icon_cache[i].name[0] && wcscmp(s_icon_cache[i].name, req.name) == 0) {
                    slot = i;
                    break;
                }
            }
            if (slot >= 0) {
                free(s_icon_cache[slot].rgba);
                s_icon_cache[slot].rgba = rgba;
                s_icon_cache[slot].ready = (rgba != NULL);
                s_icon_cache[slot].failed = (rgba == NULL);
                rgba = NULL;
                updated = true;
            }
            LeaveCriticalSection(&s_icon_lock);
            free(rgba);

            if (updated && InterlockedExchange(&s_icon_ready_pending, 1) == 0) {
                push_event(EV_ICON_READY, 0);
            }
        }
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0;
}

static void os_icon_shutdown(void) {
    if (!s_icon_lock_init) return;
    InterlockedExchange(&s_icon_stop, 1);
    if (s_icon_event) SetEvent(s_icon_event);
    if (s_icon_thread) {
        WaitForSingleObject(s_icon_thread, 2000);
        CloseHandle(s_icon_thread);
        s_icon_thread = NULL;
    }
    EnterCriticalSection(&s_icon_lock);
    while (s_icon_q_count > 0) {
        if (s_icon_q[s_icon_q_head].pidl) {
            CoTaskMemFree(s_icon_q[s_icon_q_head].pidl);
            s_icon_q[s_icon_q_head].pidl = NULL;
        }
        s_icon_q_head = (s_icon_q_head + 1) % APP_ICON_Q_CAP;
        --s_icon_q_count;
    }
    for (int i = 0; i < APP_ICON_CACHE_CAP; ++i) {
        free(s_icon_cache[i].rgba);
        s_icon_cache[i] = (AppIconEntry){0};
    }
    LeaveCriticalSection(&s_icon_lock);
    if (s_icon_event) {
        CloseHandle(s_icon_event);
        s_icon_event = NULL;
    }
    DeleteCriticalSection(&s_icon_lock);
    s_icon_lock_init = false;
}

int32_t blaunch_os_app_icon_rgba(const uint8_t *app_name, size_t name_len,
                                 uint8_t *out_rgba, size_t out_cap) {
    if (!s_icon_lock_init || !app_name || name_len == 0 || !out_rgba || out_cap < APP_ICON_BYTES) {
        return -1;
    }
    wchar_t wname[256];
    u8_to_wide(app_name, name_len, wname, ARRAYSIZE(wname));
    if (!wname[0]) return -1;

    EnterCriticalSection(&s_icon_lock);
    int slot = -1;
    int empty_slot = -1;
    int lru_slot = 0;
    uint64_t lru_tick = UINT64_MAX;
    for (int i = 0; i < APP_ICON_CACHE_CAP; ++i) {
        if (!s_icon_cache[i].name[0]) {
            if (empty_slot < 0) empty_slot = i;
        } else if (wcscmp(s_icon_cache[i].name, wname) == 0) {
            slot = i;
            break;
        } else if (s_icon_cache[i].last_used < lru_tick) {
            lru_tick = s_icon_cache[i].last_used;
            lru_slot = i;
        }
    }
    if (slot >= 0) {
        s_icon_cache[slot].last_used = ++s_icon_tick;
        if (s_icon_cache[slot].ready && s_icon_cache[slot].rgba) {
            memcpy(out_rgba, s_icon_cache[slot].rgba, APP_ICON_BYTES);
            LeaveCriticalSection(&s_icon_lock);
            return 1;
        }
        bool failed = s_icon_cache[slot].failed;
        LeaveCriticalSection(&s_icon_lock);
        return failed ? -1 : 0;
    }
    LeaveCriticalSection(&s_icon_lock);

    /* Not cached yet: find app PIDL on UI thread and clone it for the worker */
    PIDLIST_ABSOLUTE found_pidl = NULL;
    for (size_t i = 0; i < g_apps.count; ++i) {
        if (g_apps.items[i].name && wcscmp(g_apps.items[i].name, wname) == 0) {
            found_pidl = g_apps.items[i].id;
            break;
        }
    }
    if (!found_pidl) return -1;
    PIDLIST_ABSOLUTE cloned = ILClone(found_pidl);
    if (!cloned) return -1;

    EnterCriticalSection(&s_icon_lock);
    if (s_icon_q_count >= APP_ICON_Q_CAP) {
        LeaveCriticalSection(&s_icon_lock);
        CoTaskMemFree(cloned);
        return 0;
    }
    slot = empty_slot >= 0 ? empty_slot : lru_slot;
    free(s_icon_cache[slot].rgba);
    s_icon_cache[slot] = (AppIconEntry){0};
    wcsncpy(s_icon_cache[slot].name, wname, ARRAYSIZE(s_icon_cache[slot].name) - 1);
    s_icon_cache[slot].last_used = ++s_icon_tick;

    AppIconReq *req = &s_icon_q[s_icon_q_tail];
    wcsncpy(req->name, wname, ARRAYSIZE(req->name) - 1);
    req->name[ARRAYSIZE(req->name) - 1] = L'\0';
    req->pidl = cloned;
    s_icon_q_tail = (s_icon_q_tail + 1) % APP_ICON_Q_CAP;
    ++s_icon_q_count;
    if (s_icon_event) SetEvent(s_icon_event);
    LeaveCriticalSection(&s_icon_lock);
    return 0;
}

/* --- Host callbacks used by store.c, plugins.c, and host.c --- */
void notify(const wchar_t *message) {
    if (!message || !message[0]) return;
    set_last_msg_w(message);
    // Win32 shim: Shell_NotifyIconW balloon notification (no Blood std/pkg API).
    if (s_tray_hwnd && s_tray_added) {
        NOTIFYICONDATAW nid = {0};
        nid.cbSize = sizeof(nid);
        nid.hWnd = s_tray_hwnd;
        nid.uID = 1;
        nid.uFlags = NIF_INFO;
        nid.dwInfoFlags = NIIF_INFO;
        wcsncpy(nid.szInfoTitle, L"BLaunch", ARRAYSIZE(nid.szInfoTitle) - 1);
        wcsncpy(nid.szInfo, message, ARRAYSIZE(nid.szInfo) - 1);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

void show_toast(const wchar_t *message, bool is_error) {
    (void)is_error;
    if (!message || !message[0]) return;
    set_last_msg_w(message);
}

void rebuild_hits(void) {
    /* Active Blood pkg/ui app re-queries via blaunch_os_query on state/event changes. */
}

void set_palette_query(const wchar_t *query, bool select_all) {
    (void)select_all;
    wchar_t cmd_w[CMD_MAX_BYTES / 2] = {0};
    _snwprintf(cmd_w, ARRAYSIZE(cmd_w) - 1, L"--query=\"%ls\"", query ? query : L"");
    cmd_w[ARRAYSIZE(cmd_w) - 1] = L'\0';
    char cmd_u8[CMD_MAX_BYTES + 1] = {0};
    int32_t n = wide_to_u8(cmd_w, (uint8_t *)cmd_u8, CMD_MAX_BYTES);
    if (n > 0) {
        push_cmd_payload(cmd_u8, (size_t)n);
        push_event(EV_CLI_COMMAND, 0);
    }
}

void open_palette_settings(int tab) {
    push_event(EV_OPEN_SETTINGS, (int32_t)tab);
}

void open_palette_manager(int tab) {
    push_event(EV_OPEN_MANAGER, (int32_t)tab);
}

void apply_tray_visibility(bool visible) {
    (void)visible;
    if (s_tray_hwnd) PostMessageW(s_tray_hwnd, WM_TRAY_SYNC, 0, 0);
}

int32_t blaunch_os_override_set(const uint8_t *id_u8, size_t id_len,
                                int32_t mode,
                                const uint8_t *label_u8, size_t label_len) {
    wchar_t id_w[192] = {0}, lbl_w[256] = {0};
    u8_to_wide(id_u8, id_len, id_w, ARRAYSIZE(id_w));
    u8_to_wide(label_u8, label_len, lbl_w, ARRAYSIZE(lbl_w));
    if (!id_w[0]) return 0;

    int found = -1;
    for (int i = 0; i < s_override_count; i++) {
        if (wcscmp(s_overrides[i].id, id_w) == 0) {
            found = i;
            break;
        }
    }
    if (mode != OVERRIDE_PIN && mode != OVERRIDE_HIDE) {
        if (found >= 0) {
            for (int i = found; i + 1 < s_override_count; i++) {
                s_overrides[i] = s_overrides[i + 1];
            }
            s_override_count--;
            return overrides_save() ? 1 : 0;
        }
        return 1;
    }
    if (found >= 0) {
        s_overrides[found].mode = mode;
        wcsncpy(s_overrides[found].label, lbl_w[0] ? lbl_w : id_w, ARRAYSIZE(s_overrides[found].label) - 1);
        s_overrides[found].label[ARRAYSIZE(s_overrides[found].label) - 1] = L'\0';
    } else if (s_override_count < MAX_OVERRIDES) {
        OverrideItem *ov = &s_overrides[s_override_count++];
        ov->mode = mode;
        wcsncpy(ov->id, id_w, ARRAYSIZE(ov->id) - 1);
        ov->id[ARRAYSIZE(ov->id) - 1] = L'\0';
        wcsncpy(ov->label, lbl_w[0] ? lbl_w : id_w, ARRAYSIZE(ov->label) - 1);
        ov->label[ARRAYSIZE(ov->label) - 1] = L'\0';
    } else {
        return 0;
    }
    return overrides_save() ? 1 : 0;
}

int32_t blaunch_os_override_count(void) {
    return (int32_t)s_override_count;
}

/* field: 0=id, 1=mode ("pin"|"hide"), 2=label */
int32_t blaunch_os_override_field(int32_t idx, int32_t field, uint8_t *out, size_t out_len) {
    if (idx < 0 || idx >= s_override_count || !out || out_len == 0) return 0;
    const OverrideItem *ov = &s_overrides[idx];
    if (field == 0) return wide_to_u8(ov->id, out, out_len);
    if (field == 1) return wide_to_u8(ov->mode == OVERRIDE_PIN ? L"pin" : L"hide", out, out_len);
    if (field == 2) return wide_to_u8(ov->label, out, out_len);
    return 0;
}

void blaunch_os_override_clear(void) {
    s_override_count = 0;
    (void)overrides_save();
}

/* --- Auto-update OS shims (WinHTTP Schannel HTTPS + CNG SHA-256 + exe swap) --- */
static bool has_ctl_chars_w(const wchar_t *s) {
    if (!s) return false;
    for (size_t i = 0; s[i]; ++i) {
        if (s[i] < 0x20 || s[i] == 0x7F) return true;
    }
    return false;
}

static bool is_allowed_update_host_w(const wchar_t *host) {
    if (!host || !host[0]) return false;
    return _wcsicmp(host, L"api.github.com") == 0 ||
           _wcsicmp(host, L"github.com") == 0 ||
           _wcsicmp(host, L"objects.githubusercontent.com") == 0 ||
           _wcsicmp(host, L"release-assets.githubusercontent.com") == 0;
}

static bool is_valid_sha256_hex_w(const wchar_t *s) {
    if (!s) return false;
    size_t n = 0;
    for (; s[n]; ++n) {
        wchar_t c = s[n];
        bool ok = (c >= L'0' && c <= L'9') ||
                  (c >= L'a' && c <= L'f') ||
                  (c >= L'A' && c <= L'F');
        if (!ok) return false;
    }
    return n == UPD_SHA_HEX_LEN;
}

static bool sha256_hex_equal_w(const wchar_t *a, const wchar_t *b) {
    if (!is_valid_sha256_hex_w(a) || !is_valid_sha256_hex_w(b)) return false;
    unsigned int diff = 0;
    for (size_t i = 0; i < UPD_SHA_HEX_LEN; ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'A' && ca <= L'F') ca = (wchar_t)(ca + (L'a' - L'A'));
        if (cb >= L'A' && cb <= L'F') cb = (wchar_t)(cb + (L'a' - L'A'));
        diff |= (unsigned int)(ca ^ cb);
    }
    return diff == 0;
}

static bool parse_and_validate_update_url_w(const wchar_t *url,
                                            wchar_t *out_host, size_t host_cap,
                                            wchar_t *out_path, size_t path_cap,
                                            wchar_t *out_err, size_t err_cap) {
    if (out_host && host_cap > 0) out_host[0] = L'\0';
    if (out_path && path_cap > 0) out_path[0] = L'\0';
    if (out_err && err_cap > 0) out_err[0] = L'\0';
    if (!url || !url[0] || !out_host || host_cap < 2 || !out_path || path_cap < 2) {
        if (out_err && err_cap > 0) {
            wcsncpy(out_err, L"Update URL is empty.", err_cap - 1);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    if (has_ctl_chars_w(url)) {
        if (out_err && err_cap > 0) {
            wcsncpy(out_err, L"Update URL contains invalid control characters.", err_cap - 1);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUserNameLength = (DWORD)-1;
    uc.dwPasswordLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url, (DWORD)wcslen(url), 0, &uc)) {
        if (out_err && err_cap > 0) {
            wcsncpy(out_err, L"Update URL could not be parsed.", err_cap - 1);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS || uc.nPort != INTERNET_DEFAULT_HTTPS_PORT) {
        if (out_err && err_cap > 0) {
            wcsncpy(out_err, L"Update URL must use HTTPS on port 443.", err_cap - 1);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    if (uc.dwUserNameLength != 0 || uc.dwPasswordLength != 0) {
        if (out_err && err_cap > 0) {
            wcsncpy(out_err, L"Update URL must not contain credentials.", err_cap - 1);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    if (uc.dwHostNameLength == 0 || uc.dwHostNameLength >= host_cap) {
        if (out_err && err_cap > 0) {
            wcsncpy(out_err, L"Update URL host is invalid.", err_cap - 1);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    wmemcpy(out_host, uc.lpszHostName, uc.dwHostNameLength);
    out_host[uc.dwHostNameLength] = L'\0';
    if (!is_allowed_update_host_w(out_host)) {
        if (out_err && err_cap > 0) {
            _snwprintf(out_err, err_cap - 1, L"Blocked update host: %ls", out_host);
            out_err[err_cap - 1] = L'\0';
        }
        return false;
    }
    if (uc.dwUrlPathLength == 0 && uc.dwExtraInfoLength == 0) {
        out_path[0] = L'/';
        out_path[1] = L'\0';
    } else {
        size_t total = (size_t)uc.dwUrlPathLength + (size_t)uc.dwExtraInfoLength;
        if (total >= path_cap) {
            if (out_err && err_cap > 0) {
                wcsncpy(out_err, L"Update URL path is too long.", err_cap - 1);
                out_err[err_cap - 1] = L'\0';
            }
            return false;
        }
        size_t off = 0;
        if (uc.dwUrlPathLength > 0) {
            wmemcpy(out_path, uc.lpszUrlPath, uc.dwUrlPathLength);
            off += uc.dwUrlPathLength;
        } else {
            out_path[off++] = L'/';
        }
        if (uc.dwExtraInfoLength > 0) {
            if (off + uc.dwExtraInfoLength >= path_cap) {
                if (out_err && err_cap > 0) {
                    wcsncpy(out_err, L"Update URL path is too long.", err_cap - 1);
                    out_err[err_cap - 1] = L'\0';
                }
                return false;
            }
            wmemcpy(out_path + off, uc.lpszExtraInfo, uc.dwExtraInfoLength);
            off += uc.dwExtraInfoLength;
        }
        out_path[off] = L'\0';
    }
    return true;
}

static bool sha256_file_hex_w(const wchar_t *path, wchar_t out_hex[UPD_SHA_HEX_LEN + 1],
                              bool check_stop, wchar_t *err, size_t err_cap) {
    static const wchar_t kHex[] = L"0123456789abcdef";
    out_hex[0] = L'\0';
    if (err && err_cap > 0) err[0] = L'\0';

    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        if (err && err_cap > 0) {
            _snwprintf(err, err_cap - 1, L"Could not open file for SHA-256 check (error %lu).",
                       (unsigned long)GetLastError());
            err[err_cap - 1] = L'\0';
        }
        return false;
    }

    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    uint8_t *hash_obj = NULL;
    uint8_t *buf = NULL;
    bool ok = false;

    NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (!BCRYPT_SUCCESS(st)) goto done;

    DWORD obj_len = 0, cb_data = 0, hash_len = 0;
    st = BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &cb_data, 0);
    if (!BCRYPT_SUCCESS(st) || obj_len == 0) goto done;

    st = BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_len, sizeof(hash_len), &cb_data, 0);
    if (!BCRYPT_SUCCESS(st) || hash_len != 32) goto done;

    hash_obj = (uint8_t *)malloc(obj_len);
    buf = (uint8_t *)malloc(65536u);
    if (!hash_obj || !buf) goto done;

    st = BCryptCreateHash(alg, &hash, hash_obj, obj_len, NULL, 0, 0);
    if (!BCRYPT_SUCCESS(st)) goto done;

    for (;;) {
        if (check_stop && InterlockedCompareExchange(&s_upd_stop, 0, 0) != 0) goto done;
        DWORD got = 0;
        if (!ReadFile(hf, buf, 65536u, &got, NULL)) goto done;
        if (got == 0) break;
        st = BCryptHashData(hash, buf, got, 0);
        if (!BCRYPT_SUCCESS(st)) goto done;
    }

    uint8_t digest[32];
    st = BCryptFinishHash(hash, digest, sizeof(digest), 0);
    if (!BCRYPT_SUCCESS(st)) goto done;

    for (size_t i = 0; i < 32; ++i) {
        out_hex[i * 2] = kHex[(digest[i] >> 4) & 0xFu];
        out_hex[i * 2 + 1] = kHex[digest[i] & 0xFu];
    }
    out_hex[UPD_SHA_HEX_LEN] = L'\0';
    ok = true;

done:
    if (!ok && err && err_cap > 0 && !err[0]) {
        wcsncpy(err, L"Failed to compute SHA-256 digest.", err_cap - 1);
        err[err_cap - 1] = L'\0';
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    free(hash_obj);
    free(buf);
    CloseHandle(hf);
    return ok;
}

static bool ends_with_zip_w(const wchar_t *path) {
    if (!path) return false;
    size_t n = wcslen(path);
    return n >= 4 && _wcsicmp(path + n - 4, L".zip") == 0;
}

static bool verify_file_header_and_size_w(const wchar_t *path, bool is_zip,
                                          wchar_t *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = L'\0';
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        if (err && err_cap > 0) {
            _snwprintf(err, err_cap - 1, L"Could not open update file (error %lu).",
                       (unsigned long)GetLastError());
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    LARGE_INTEGER sz = {0};
    bool ok = false;
    if (!GetFileSizeEx(hf, &sz) || sz.QuadPart < 0) {
        if (err && err_cap > 0) {
            wcsncpy(err, L"Could not determine update file size.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        goto done;
    }
    uint64_t size = (uint64_t)sz.QuadPart;
    if (is_zip) {
        if (size < UPD_MIN_ZIP_BYTES || size > UPD_MAX_FILE_BYTES) {
            if (err && err_cap > 0) {
                wcsncpy(err, L"Downloaded zip size is out of bounds.", err_cap - 1);
                err[err_cap - 1] = L'\0';
            }
            goto done;
        }
        uint8_t hdr[4] = {0};
        DWORD got = 0;
        if (!ReadFile(hf, hdr, 4, &got, NULL) || got != 4 ||
            !(hdr[0] == 'P' && hdr[1] == 'K' &&
              ((hdr[2] == 0x03 && hdr[3] == 0x04) || (hdr[2] == 0x05 && hdr[3] == 0x06)))) {
            if (err && err_cap > 0) {
                wcsncpy(err, L"Downloaded file is not a valid zip archive.", err_cap - 1);
                err[err_cap - 1] = L'\0';
            }
            goto done;
        }
    } else {
        if (size < UPD_MIN_EXE_BYTES || size > UPD_MAX_FILE_BYTES) {
            if (err && err_cap > 0) {
                wcsncpy(err, L"Update executable size is out of bounds.", err_cap - 1);
                err[err_cap - 1] = L'\0';
            }
            goto done;
        }
        uint8_t hdr[2] = {0};
        DWORD got = 0;
        if (!ReadFile(hf, hdr, 2, &got, NULL) || got != 2 || hdr[0] != 'M' || hdr[1] != 'Z') {
            if (err && err_cap > 0) {
                wcsncpy(err, L"Update file is not a valid Windows executable.", err_cap - 1);
                err[err_cap - 1] = L'\0';
            }
            goto done;
        }
    }
    ok = true;
done:
    CloseHandle(hf);
    return ok;
}

static bool ensure_parent_dirs_w(const wchar_t *file_path) {
    if (!file_path || !file_path[0]) return false;
    wchar_t dir[UPD_PATH_CAP];
    wcsncpy(dir, file_path, ARRAYSIZE(dir) - 1);
    dir[ARRAYSIZE(dir) - 1] = L'\0';
    wchar_t *slash = wcsrchr(dir, L'\\');
    wchar_t *fslash = wcsrchr(dir, L'/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (!slash) return true;
    *slash = L'\0';
    if (!dir[0]) return true;
    int rc = SHCreateDirectoryExW(NULL, dir, NULL);
    return rc == ERROR_SUCCESS || rc == ERROR_ALREADY_EXISTS || rc == ERROR_FILE_EXISTS;
}

static void store_update_result(int32_t op, int32_t ok, int32_t http_status,
                                uint8_t *owned_body, size_t body_len,
                                const char *etag_u8, size_t etag_len) {
    if (InterlockedCompareExchange(&s_upd_stop, 0, 0) != 0) {
        free(owned_body);
        InterlockedExchange(&s_upd_busy, 0);
        return;
    }
    if (s_upd_lock_init) {
        EnterCriticalSection(&s_upd_lock);
        free(s_upd_res_body);
        s_upd_res_body = owned_body;
        s_upd_res_body_len = owned_body ? body_len : 0;
        s_upd_res_op = op;
        s_upd_res_ok = ok;
        s_upd_res_http = http_status;
        if (etag_u8 && etag_len > 0) {
            size_t copy_n = etag_len < ARRAYSIZE(s_upd_res_etag) - 1 ? etag_len : ARRAYSIZE(s_upd_res_etag) - 1;
            memcpy(s_upd_res_etag, etag_u8, copy_n);
            s_upd_res_etag[copy_n] = '\0';
            s_upd_res_etag_len = copy_n;
        } else {
            s_upd_res_etag[0] = '\0';
            s_upd_res_etag_len = 0;
        }
        s_upd_res_ready = true;
        LeaveCriticalSection(&s_upd_lock);
    } else {
        free(owned_body);
    }
    InterlockedExchange(&s_upd_busy, 0);
    push_event(EV_UPDATE_DONE, op);
}

static void store_update_err_w(int32_t op, int32_t http_status, const wchar_t *msg_w) {
    size_t cap = 512;
    uint8_t *buf = (uint8_t *)malloc(cap);
    size_t len = 0;
    if (buf) {
        int32_t n = wide_to_u8(msg_w ? msg_w : L"Update failed.", buf, cap);
        len = n > 0 ? (size_t)n : 0;
    }
    store_update_result(op, UPD_STATUS_ERR, http_status, buf, len, NULL, 0);
}

static bool resolve_redirect_url_w(const wchar_t *current_host, const wchar_t *location,
                                   wchar_t *out_url, size_t out_cap) {
    if (!location || !location[0] || has_ctl_chars_w(location)) return false;
    if (_wcsnicmp(location, L"https://", 8) == 0 || _wcsnicmp(location, L"http://", 7) == 0) {
        if (wcslen(location) >= out_cap) return false;
        wcscpy(out_url, location);
        return true;
    }
    if (location[0] == L'/' && location[1] == L'/') {
        int n = _snwprintf(out_url, out_cap - 1, L"https:%ls", location);
        out_url[out_cap - 1] = L'\0';
        return n > 0 && (size_t)n < out_cap;
    }
    if (location[0] == L'/' && current_host && current_host[0]) {
        int n = _snwprintf(out_url, out_cap - 1, L"https://%ls%ls", current_host, location);
        out_url[out_cap - 1] = L'\0';
        return n > 0 && (size_t)n < out_cap;
    }
    return false;
}

static bool query_etag_u8(HINTERNET hReq, char out_etag[UPD_ETAG_CAP], size_t *out_len) {
    out_etag[0] = '\0';
    *out_len = 0;
    wchar_t wbuf[UPD_ETAG_CAP];
    DWORD cb = sizeof(wbuf);
    if (!WinHttpQueryHeaders(hReq, WINHTTP_QUERY_ETAG, WINHTTP_HEADER_NAME_BY_INDEX,
                             wbuf, &cb, WINHTTP_NO_HEADER_INDEX)) {
        return false;
    }
    wbuf[ARRAYSIZE(wbuf) - 1] = L'\0';
    size_t wl = wcslen(wbuf);
    while (wl > 0 && (wbuf[wl - 1] == L'\r' || wbuf[wl - 1] == L'\n' ||
                      wbuf[wl - 1] == L' ' || wbuf[wl - 1] == L'\t')) {
        wbuf[--wl] = L'\0';
    }
    if (wl == 0) return false;
    int32_t n = wide_to_u8(wbuf, (uint8_t *)out_etag, UPD_ETAG_CAP - 1);
    if (n <= 0) return false;
    out_etag[n] = '\0';
    *out_len = (size_t)n;
    return true;
}

static HINTERNET open_validated_request(HINTERNET hSession, const wchar_t *initial_url,
                                        bool is_check, const wchar_t *etag,
                                        HINTERNET *out_conn, int32_t *out_http_status,
                                        wchar_t *err, size_t err_cap) {
    *out_conn = NULL;
    *out_http_status = 0;
    wchar_t cur_url[UPD_URL_CAP];
    wcsncpy(cur_url, initial_url, ARRAYSIZE(cur_url) - 1);
    cur_url[ARRAYSIZE(cur_url) - 1] = L'\0';

    for (int hop = 0; hop <= UPD_MAX_REDIRECTS; ++hop) {
        if (InterlockedCompareExchange(&s_upd_stop, 0, 0) != 0) {
            wcsncpy(err, L"Update canceled.", err_cap - 1);
            err[err_cap - 1] = L'\0';
            return NULL;
        }
        wchar_t host[256], path[UPD_URL_CAP];
        if (!parse_and_validate_update_url_w(cur_url, host, ARRAYSIZE(host),
                                             path, ARRAYSIZE(path), err, err_cap)) {
            return NULL;
        }
        HINTERNET hConn = WinHttpConnect(hSession, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!hConn) {
            _snwprintf(err, err_cap - 1, L"Connection failed (WinHTTP error %lu).",
                       (unsigned long)GetLastError());
            err[err_cap - 1] = L'\0';
            return NULL;
        }
        HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path, NULL,
                                            WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
        if (!hReq) {
            _snwprintf(err, err_cap - 1, L"Request setup failed (WinHTTP error %lu).",
                       (unsigned long)GetLastError());
            err[err_cap - 1] = L'\0';
            WinHttpCloseHandle(hConn);
            return NULL;
        }
        // Disable automatic redirects so every hop is re-validated against HTTPS + host allowlist.
        // Never set SECURITY_FLAG_IGNORE_*; full Schannel certificate verification is required.
        DWORD disable_flags = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(hReq, WINHTTP_OPTION_DISABLE_FEATURE, &disable_flags, sizeof(disable_flags));

        if (is_check && _wcsicmp(host, L"api.github.com") == 0) {
            WinHttpAddRequestHeaders(hReq,
                                     L"Accept: application/vnd.github+json\r\n"
                                     L"X-GitHub-Api-Version: 2022-11-28\r\n",
                                     (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
            if (etag && etag[0] && !has_ctl_chars_w(etag)) {
                wchar_t inm[UPD_ETAG_CAP + 32];
                _snwprintf(inm, ARRAYSIZE(inm) - 1, L"If-None-Match: %ls\r\n", etag);
                inm[ARRAYSIZE(inm) - 1] = L'\0';
                WinHttpAddRequestHeaders(hReq, inm, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
            }
        }

        if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(hReq, NULL)) {
            _snwprintf(err, err_cap - 1, L"Update request failed (WinHTTP error %lu).",
                       (unsigned long)GetLastError());
            err[err_cap - 1] = L'\0';
            WinHttpCloseHandle(hReq);
            WinHttpCloseHandle(hConn);
            return NULL;
        }

        DWORD status = 0, status_sz = sizeof(status);
        if (!WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz,
                                 WINHTTP_NO_HEADER_INDEX)) {
            _snwprintf(err, err_cap - 1, L"Could not read HTTP status (WinHTTP error %lu).",
                       (unsigned long)GetLastError());
            err[err_cap - 1] = L'\0';
            WinHttpCloseHandle(hReq);
            WinHttpCloseHandle(hConn);
            return NULL;
        }
        *out_http_status = (int32_t)status;

        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            if (hop >= UPD_MAX_REDIRECTS) {
                WinHttpCloseHandle(hReq);
                WinHttpCloseHandle(hConn);
                wcsncpy(err, L"Too many redirects during update request.", err_cap - 1);
                err[err_cap - 1] = L'\0';
                return NULL;
            }
            wchar_t loc[UPD_URL_CAP];
            DWORD loc_cb = sizeof(loc);
            bool got_loc = WinHttpQueryHeaders(hReq, WINHTTP_QUERY_LOCATION,
                                               WINHTTP_HEADER_NAME_BY_INDEX,
                                               loc, &loc_cb, WINHTTP_NO_HEADER_INDEX) != FALSE;
            WinHttpCloseHandle(hReq);
            WinHttpCloseHandle(hConn);
            if (!got_loc) {
                wcsncpy(err, L"Redirect response missing Location header.", err_cap - 1);
                err[err_cap - 1] = L'\0';
                return NULL;
            }
            loc[ARRAYSIZE(loc) - 1] = L'\0';
            wchar_t next_url[UPD_URL_CAP];
            if (!resolve_redirect_url_w(host, loc, next_url, ARRAYSIZE(next_url))) {
                wcsncpy(err, L"Invalid redirect URL during update request.", err_cap - 1);
                err[err_cap - 1] = L'\0';
                return NULL;
            }
            wcscpy(cur_url, next_url);
            continue;
        }

        *out_conn = hConn;
        return hReq;
    }

    wcsncpy(err, L"Too many redirects during update request.", err_cap - 1);
    err[err_cap - 1] = L'\0';
    return NULL;
}

static void run_update_check_task(const UpdateTask *task) {
    wchar_t err[256] = {0};
    HINTERNET hSession = WinHttpOpen(UPD_USER_AGENT,
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        _snwprintf(err, ARRAYSIZE(err) - 1, L"WinHTTP init failed (error %lu).",
                   (unsigned long)GetLastError());
        err[ARRAYSIZE(err) - 1] = L'\0';
        store_update_err_w(UPD_OP_CHECK, 0, err);
        return;
    }
    WinHttpSetTimeouts(hSession, 5000, 5000, 10000, 15000);

    HINTERNET hConn = NULL;
    int32_t status = 0;
    HINTERNET hReq = open_validated_request(hSession, task->url, true, task->etag,
                                            &hConn, &status, err, ARRAYSIZE(err));
    if (!hReq) {
        WinHttpCloseHandle(hSession);
        store_update_err_w(UPD_OP_CHECK, status, err);
        return;
    }

    char etag_u8[UPD_ETAG_CAP];
    size_t etag_len = 0;
    (void)query_etag_u8(hReq, etag_u8, &etag_len);

    if (status == 304) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        store_update_result(UPD_OP_CHECK, UPD_STATUS_NOT_MODIFIED, 304, NULL, 0, etag_u8, etag_len);
        return;
    }
    if (status != 200) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        _snwprintf(err, ARRAYSIZE(err) - 1, L"GitHub update check returned HTTP %d.", (int)status);
        err[ARRAYSIZE(err) - 1] = L'\0';
        store_update_err_w(UPD_OP_CHECK, status, err);
        return;
    }

    size_t cap = 16384u;
    size_t len = 0;
    uint8_t *body = (uint8_t *)malloc(cap);
    if (!body) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        store_update_err_w(UPD_OP_CHECK, status, L"Out of memory reading update metadata.");
        return;
    }

    bool ok = true;
    for (;;) {
        if (InterlockedCompareExchange(&s_upd_stop, 0, 0) != 0) {
            ok = false;
            wcsncpy(err, L"Update check canceled.", ARRAYSIZE(err) - 1);
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            ok = false;
            _snwprintf(err, ARRAYSIZE(err) - 1, L"Failed reading update metadata (error %lu).",
                       (unsigned long)GetLastError());
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        if (avail == 0) break;
        if (avail > 65536u) avail = 65536u;
        if (len + (size_t)avail > UPD_MAX_BODY_BYTES) {
            ok = false;
            wcsncpy(err, L"Update metadata exceeded 512 KiB limit.", ARRAYSIZE(err) - 1);
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        if (len + (size_t)avail > cap) {
            size_t next_cap = cap * 2u;
            if (next_cap > UPD_MAX_BODY_BYTES) next_cap = UPD_MAX_BODY_BYTES;
            if (next_cap < len + (size_t)avail) next_cap = len + (size_t)avail;
            uint8_t *grown = (uint8_t *)realloc(body, next_cap);
            if (!grown) {
                ok = false;
                wcsncpy(err, L"Out of memory reading update metadata.", ARRAYSIZE(err) - 1);
                err[ARRAYSIZE(err) - 1] = L'\0';
                break;
            }
            body = grown;
            cap = next_cap;
        }
        DWORD got = 0;
        if (!WinHttpReadData(hReq, body + len, avail, &got)) {
            ok = false;
            _snwprintf(err, ARRAYSIZE(err) - 1, L"Failed reading update metadata (error %lu).",
                       (unsigned long)GetLastError());
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        if (got == 0) break;
        len += (size_t)got;
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);

    if (!ok) {
        free(body);
        store_update_err_w(UPD_OP_CHECK, status, err);
        return;
    }
    store_update_result(UPD_OP_CHECK, UPD_STATUS_OK, 200, body, len, etag_u8, etag_len);
}

static void run_update_download_task(const UpdateTask *task) {
    wchar_t err[256] = {0};
    if (!is_valid_sha256_hex_w(task->expected_sha256)) {
        store_update_err_w(UPD_OP_DOWNLOAD, 0, L"Refusing unverified download: invalid SHA-256.");
        return;
    }
    if (wcslen(task->dest_path) + 5 >= UPD_PATH_CAP) {
        store_update_err_w(UPD_OP_DOWNLOAD, 0, L"Update destination path is too long.");
        return;
    }
    if (!ensure_parent_dirs_w(task->dest_path)) {
        store_update_err_w(UPD_OP_DOWNLOAD, 0, L"Could not create update download directory.");
        return;
    }

    wchar_t part_path[UPD_PATH_CAP];
    _snwprintf(part_path, ARRAYSIZE(part_path) - 1, L"%ls.part", task->dest_path);
    part_path[ARRAYSIZE(part_path) - 1] = L'\0';

    HINTERNET hSession = WinHttpOpen(UPD_USER_AGENT,
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        _snwprintf(err, ARRAYSIZE(err) - 1, L"WinHTTP init failed (error %lu).",
                   (unsigned long)GetLastError());
        err[ARRAYSIZE(err) - 1] = L'\0';
        store_update_err_w(UPD_OP_DOWNLOAD, 0, err);
        return;
    }
    WinHttpSetTimeouts(hSession, 5000, 10000, 15000, 60000);

    HINTERNET hConn = NULL;
    int32_t status = 0;
    HINTERNET hReq = open_validated_request(hSession, task->url, false, NULL,
                                            &hConn, &status, err, ARRAYSIZE(err));
    if (!hReq) {
        WinHttpCloseHandle(hSession);
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }
    if (status != 200) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        _snwprintf(err, ARRAYSIZE(err) - 1, L"Update download returned HTTP %d.", (int)status);
        err[ARRAYSIZE(err) - 1] = L'\0';
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }

    wchar_t cl_buf[64];
    DWORD cl_cb = sizeof(cl_buf);
    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                            cl_buf, &cl_cb, WINHTTP_NO_HEADER_INDEX)) {
        wchar_t *end = NULL;
        unsigned long long content_len = wcstoull(cl_buf, &end, 10);
        if (end && *end == L'\0' && content_len > UPD_MAX_FILE_BYTES) {
            WinHttpCloseHandle(hReq);
            WinHttpCloseHandle(hConn);
            WinHttpCloseHandle(hSession);
            store_update_err_w(UPD_OP_DOWNLOAD, status, L"Update file exceeds 64 MiB limit.");
            return;
        }
    }

    uint8_t *chunk = (uint8_t *)malloc(65536u);
    if (!chunk) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        store_update_err_w(UPD_OP_DOWNLOAD, status, L"Out of memory downloading update.");
        return;
    }

    HANDLE hf = CreateFileW(part_path, GENERIC_WRITE, 0, NULL,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        free(chunk);
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        _snwprintf(err, ARRAYSIZE(err) - 1, L"Could not create temp update file (error %lu).",
                   (unsigned long)GetLastError());
        err[ARRAYSIZE(err) - 1] = L'\0';
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }

    uint64_t total = 0;
    bool ok = true;
    for (;;) {
        if (InterlockedCompareExchange(&s_upd_stop, 0, 0) != 0) {
            ok = false;
            wcsncpy(err, L"Update download canceled.", ARRAYSIZE(err) - 1);
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            ok = false;
            _snwprintf(err, ARRAYSIZE(err) - 1, L"Download failed (WinHTTP error %lu).",
                       (unsigned long)GetLastError());
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        if (avail == 0) break;
        if (avail > 65536u) avail = 65536u;
        DWORD got = 0;
        if (!WinHttpReadData(hReq, chunk, avail, &got)) {
            ok = false;
            _snwprintf(err, ARRAYSIZE(err) - 1, L"Download read failed (WinHTTP error %lu).",
                       (unsigned long)GetLastError());
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        if (got == 0) break;
        if (total + (uint64_t)got > UPD_MAX_FILE_BYTES) {
            ok = false;
            wcsncpy(err, L"Update file exceeds 64 MiB limit.", ARRAYSIZE(err) - 1);
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        DWORD written = 0;
        if (!WriteFile(hf, chunk, got, &written, NULL) || written != got) {
            ok = false;
            _snwprintf(err, ARRAYSIZE(err) - 1, L"Failed writing update file (error %lu).",
                       (unsigned long)GetLastError());
            err[ARRAYSIZE(err) - 1] = L'\0';
            break;
        }
        total += (uint64_t)got;
    }

    if (ok) FlushFileBuffers(hf);
    CloseHandle(hf);
    free(chunk);
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);

    if (!ok) {
        DeleteFileW(part_path);
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }

    wchar_t actual_sha[UPD_SHA_HEX_LEN + 1];
    if (!sha256_file_hex_w(part_path, actual_sha, true, err, ARRAYSIZE(err))) {
        DeleteFileW(part_path);
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }
    if (!sha256_hex_equal_w(actual_sha, task->expected_sha256)) {
        DeleteFileW(part_path);
        store_update_err_w(UPD_OP_DOWNLOAD, status, L"SHA-256 verification failed for downloaded update.");
        return;
    }
    if (!verify_file_header_and_size_w(part_path, ends_with_zip_w(task->dest_path), err, ARRAYSIZE(err))) {
        DeleteFileW(part_path);
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }
    if (!MoveFileExW(part_path, task->dest_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(part_path);
        _snwprintf(err, ARRAYSIZE(err) - 1, L"Could not finalize update file (error %lu).",
                   (unsigned long)GetLastError());
        err[ARRAYSIZE(err) - 1] = L'\0';
        store_update_err_w(UPD_OP_DOWNLOAD, status, err);
        return;
    }
    store_update_result(UPD_OP_DOWNLOAD, UPD_STATUS_OK, 200, NULL, 0, NULL, 0);
}

static DWORD WINAPI update_worker_main(LPVOID lp) {
    UpdateTask *task = (UpdateTask *)lp;
    if (task->op == UPD_OP_CHECK) {
        run_update_check_task(task);
    } else if (task->op == UPD_OP_DOWNLOAD) {
        run_update_download_task(task);
    } else {
        store_update_err_w(task->op, 0, L"Unknown update operation.");
    }
    free(task);
    return 0;
}

static int32_t start_update_task(UpdateTask *task) {
    if (!task) {
        InterlockedExchange(&s_upd_busy, 0);
        return 0;
    }
    if (s_upd_thread) {
        CloseHandle(s_upd_thread);
        s_upd_thread = NULL;
    }
    s_upd_thread = CreateThread(NULL, 0, update_worker_main, task, 0, NULL);
    if (!s_upd_thread) {
        free(task);
        InterlockedExchange(&s_upd_busy, 0);
        set_last_msg_w(L"Failed to start update worker thread.");
        return 0;
    }
    return 1;
}

int32_t blaunch_os_update_check_start(const uint8_t *url_u8, size_t url_len,
                                      const uint8_t *etag_u8, size_t etag_len) {
    if (!s_upd_lock_init || !url_u8 || url_len == 0) return 0;
    if (InterlockedCompareExchange(&s_upd_busy, 1, 0) != 0) return 0;

    UpdateTask *task = (UpdateTask *)calloc(1, sizeof(*task));
    if (!task) {
        InterlockedExchange(&s_upd_busy, 0);
        return 0;
    }
    task->op = UPD_OP_CHECK;
    u8_to_wide(url_u8, url_len, task->url, ARRAYSIZE(task->url));
    if (etag_u8 && etag_len > 0) {
        u8_to_wide(etag_u8, etag_len, task->etag, ARRAYSIZE(task->etag));
        if (has_ctl_chars_w(task->etag)) task->etag[0] = L'\0';
    }
    wchar_t host[256], path[UPD_URL_CAP], err[256];
    if (!parse_and_validate_update_url_w(task->url, host, ARRAYSIZE(host),
                                         path, ARRAYSIZE(path), err, ARRAYSIZE(err))) {
        free(task);
        InterlockedExchange(&s_upd_busy, 0);
        set_last_msg_w(err);
        return 0;
    }
    return start_update_task(task);
}

int32_t blaunch_os_update_download_start(const uint8_t *url_u8, size_t url_len,
                                         const uint8_t *dest_u8, size_t dest_len,
                                         const uint8_t *sha_u8, size_t sha_len) {
    if (!s_upd_lock_init || !url_u8 || url_len == 0 ||
        !dest_u8 || dest_len == 0 || !sha_u8 || sha_len == 0) {
        return 0;
    }
    if (InterlockedCompareExchange(&s_upd_busy, 1, 0) != 0) return 0;

    UpdateTask *task = (UpdateTask *)calloc(1, sizeof(*task));
    if (!task) {
        InterlockedExchange(&s_upd_busy, 0);
        return 0;
    }
    task->op = UPD_OP_DOWNLOAD;
    u8_to_wide(url_u8, url_len, task->url, ARRAYSIZE(task->url));
    u8_to_wide(dest_u8, dest_len, task->dest_path, ARRAYSIZE(task->dest_path));
    u8_to_wide(sha_u8, sha_len, task->expected_sha256, ARRAYSIZE(task->expected_sha256));

    wchar_t host[256], path[UPD_URL_CAP], err[256];
    if (!is_valid_sha256_hex_w(task->expected_sha256)) {
        free(task);
        InterlockedExchange(&s_upd_busy, 0);
        set_last_msg_w(L"Refusing unverified download: invalid SHA-256.");
        return 0;
    }
    if (!task->dest_path[0] || wcslen(task->dest_path) + 5 >= UPD_PATH_CAP) {
        free(task);
        InterlockedExchange(&s_upd_busy, 0);
        set_last_msg_w(L"Update destination path is invalid.");
        return 0;
    }
    if (!parse_and_validate_update_url_w(task->url, host, ARRAYSIZE(host),
                                         path, ARRAYSIZE(path), err, ARRAYSIZE(err))) {
        free(task);
        InterlockedExchange(&s_upd_busy, 0);
        set_last_msg_w(err);
        return 0;
    }
    return start_update_task(task);
}

int32_t blaunch_os_update_take_result(int32_t *out_meta, size_t meta_len,
                                      uint8_t *out_body, size_t body_len,
                                      uint8_t *out_etag, size_t etag_len) {
    if (!s_upd_lock_init) return 0;
    EnterCriticalSection(&s_upd_lock);
    if (!s_upd_res_ready) {
        LeaveCriticalSection(&s_upd_lock);
        return 0;
    }
    size_t body_copied = 0;
    if (out_body && body_len > 0 && s_upd_res_body && s_upd_res_body_len > 0) {
        body_copied = s_upd_res_body_len < body_len ? s_upd_res_body_len : body_len;
        memcpy(out_body, s_upd_res_body, body_copied);
    }
    size_t etag_copied = 0;
    if (out_etag && etag_len > 0 && s_upd_res_etag_len > 0) {
        etag_copied = s_upd_res_etag_len < etag_len ? s_upd_res_etag_len : etag_len;
        memcpy(out_etag, s_upd_res_etag, etag_copied);
    }
    if (out_meta && meta_len >= 5) {
        out_meta[0] = s_upd_res_op;
        out_meta[1] = s_upd_res_ok;
        out_meta[2] = s_upd_res_http;
        out_meta[3] = (int32_t)body_copied;
        out_meta[4] = (int32_t)etag_copied;
    }
    free(s_upd_res_body);
    s_upd_res_body = NULL;
    s_upd_res_body_len = 0;
    s_upd_res_etag[0] = '\0';
    s_upd_res_etag_len = 0;
    s_upd_res_ready = false;
    LeaveCriticalSection(&s_upd_lock);
    return 1;
}

int32_t blaunch_os_update_apply_exe(const uint8_t *staged_u8, size_t staged_len,
                                    const uint8_t *sha_u8, size_t sha_len,
                                    uint8_t *out_err, size_t err_len) {
    wchar_t staged_w[UPD_PATH_CAP];
    wchar_t expected_sha[80] = {0};
    wchar_t err[256] = {0};
    u8_to_wide(staged_u8, staged_len, staged_w, ARRAYSIZE(staged_w));
    if (!staged_w[0]) {
        const wchar_t *msg = L"Staged update executable path is empty.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_err, err_len);
        return 0;
    }
    if (sha_u8 && sha_len > 0) {
        u8_to_wide(sha_u8, sha_len, expected_sha, ARRAYSIZE(expected_sha));
        if (!is_valid_sha256_hex_w(expected_sha)) {
            const wchar_t *msg = L"Invalid expected SHA-256 digest.";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_err, err_len);
            return 0;
        }
        wchar_t actual_sha[UPD_SHA_HEX_LEN + 1];
        if (!sha256_file_hex_w(staged_w, actual_sha, false, err, ARRAYSIZE(err))) {
            set_last_msg_w(err);
            wide_to_u8(err, out_err, err_len);
            return 0;
        }
        if (!sha256_hex_equal_w(actual_sha, expected_sha)) {
            const wchar_t *msg = L"Staged update failed SHA-256 verification.";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_err, err_len);
            return 0;
        }
    }
    if (!verify_file_header_and_size_w(staged_w, false, err, ARRAYSIZE(err))) {
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }

    wchar_t exe_path[UPD_PATH_CAP] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe_path, ARRAYSIZE(exe_path) - 5);
    if (n == 0 || n >= ARRAYSIZE(exe_path) - 5) {
        const wchar_t *msg = L"Could not resolve current executable path.";
        set_last_msg_w(msg);
        wide_to_u8(msg, out_err, err_len);
        return 0;
    }
    exe_path[n] = L'\0';

    wchar_t new_path[UPD_PATH_CAP];
    wchar_t old_path[UPD_PATH_CAP];
    _snwprintf(new_path, ARRAYSIZE(new_path) - 1, L"%ls.new", exe_path);
    new_path[ARRAYSIZE(new_path) - 1] = L'\0';
    _snwprintf(old_path, ARRAYSIZE(old_path) - 1, L"%ls.old", exe_path);
    old_path[ARRAYSIZE(old_path) - 1] = L'\0';

    if (!CopyFileW(staged_w, new_path, FALSE)) {
        _snwprintf(err, ARRAYSIZE(err) - 1, L"Could not stage new executable (error %lu).",
                   (unsigned long)GetLastError());
        err[ARRAYSIZE(err) - 1] = L'\0';
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    HANDLE hnew = CreateFileW(new_path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hnew != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(hnew);
        CloseHandle(hnew);
    }
    if (expected_sha[0]) {
        wchar_t new_sha[UPD_SHA_HEX_LEN + 1];
        if (!sha256_file_hex_w(new_path, new_sha, false, err, ARRAYSIZE(err)) ||
            !sha256_hex_equal_w(new_sha, expected_sha)) {
            DeleteFileW(new_path);
            const wchar_t *msg = err[0] ? err : L"Staged copy failed SHA-256 verification.";
            set_last_msg_w(msg);
            wide_to_u8(msg, out_err, err_len);
            return 0;
        }
    }

    DeleteFileW(old_path);
    if (!MoveFileExW(exe_path, old_path, MOVEFILE_REPLACE_EXISTING)) {
        DWORD move_err = GetLastError();
        DeleteFileW(new_path);
        _snwprintf(err, ARRAYSIZE(err) - 1, L"Could not replace current executable (error %lu).",
                   (unsigned long)move_err);
        err[ARRAYSIZE(err) - 1] = L'\0';
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    if (!MoveFileExW(new_path, exe_path, MOVEFILE_REPLACE_EXISTING)) {
        DWORD move_err = GetLastError();
        (void)MoveFileExW(old_path, exe_path, MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(new_path);
        _snwprintf(err, ARRAYSIZE(err) - 1, L"Could not activate new executable; rolled back (error %lu).",
                   (unsigned long)move_err);
        err[ARRAYSIZE(err) - 1] = L'\0';
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }

    if (s_mutex) {
        ReleaseMutex(s_mutex);
        CloseHandle(s_mutex);
        s_mutex = NULL;
    }

    wchar_t cmd[UPD_PATH_CAP + 96];
    _snwprintf(cmd, ARRAYSIZE(cmd) - 1, L"\"%ls\" --wait-pid=%lu --cleanup-old",
               exe_path, (unsigned long)GetCurrentProcessId());
    cmd[ARRAYSIZE(cmd) - 1] = L'\0';

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(exe_path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        _snwprintf(err, ARRAYSIZE(err) - 1,
                   L"Update installed, but failed to restart BLaunch (error %lu). Please restart BLaunch manually.",
                   (unsigned long)GetLastError());
        err[ARRAYSIZE(err) - 1] = L'\0';
        set_last_msg_w(err);
        wide_to_u8(err, out_err, err_len);
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

int32_t blaunch_os_config_dir(uint8_t *out, size_t out_len) {
    return wide_to_u8(g_config_dir, out, out_len);
}

int32_t blaunch_os_can_write_exe_dir(void) {
    wchar_t path[UPD_PATH_CAP] = {0};
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path) - 1);
    if (n == 0 || n >= ARRAYSIZE(path) - 1) return 0;
    path[n] = L'\0';
    wchar_t *slash = wcsrchr(path, L'\\');
    wchar_t *fslash = wcsrchr(path, L'/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (!slash) return 0;
    *slash = L'\0';
    wchar_t probe[UPD_PATH_CAP];
    int pn = _snwprintf(probe, ARRAYSIZE(probe) - 1, L"%ls\\BLaunch.wtest.%lu",
                        path, (unsigned long)GetCurrentProcessId());
    if (pn <= 0 || (size_t)pn >= ARRAYSIZE(probe)) return 0;
    probe[ARRAYSIZE(probe) - 1] = L'\0';
    HANDLE hf = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(hf);
    return 1;
}
