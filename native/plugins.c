#include "blaunch.h"
#include <objbase.h>
#include <oledb.h>
#include <winsvc.h>
#include <math.h>
#include <stdarg.h>
#include <wctype.h>

#define PLUGIN_QUERY_TIMEOUT_MS   1500u
#define PLUGIN_ACTION_TIMEOUT_MS  5000u
#define PLUGIN_MAX_STDOUT_BYTES   (512u * 1024u)
#define PLUGIN_ENV_TIMEOUT_MS     120000u

/* -------------------------------------------------------------------------- */
/* Module state                                                               */
/* -------------------------------------------------------------------------- */

static INIT_ONCE s_lock_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION s_lock;

static HWND s_notify_wnd = NULL;
static wchar_t s_config_dir[1024];
static wchar_t s_plugins_dir[1024];
static wchar_t s_plugin_data_dir[1024];
static wchar_t s_plugin_cfg_path[1024];
static wchar_t s_themes_dir[1024];

static PluginInfo s_plugins[MAX_PLUGINS];
static int s_plugin_count = 0;

// 3P plugin child Job Object cleanup is handled by Blood std.sys.IoChild (detached: false).

/* Async query state */
static volatile LONG s_latest_gen = 0;
static volatile LONG s_shutdown = 0;
static bool s_worker_running = false;
static HANDLE s_worker_thread = NULL;
static bool s_has_pending = false;
static uint32_t s_pending_gen = 0;
static ULONGLONG s_pending_time_ms = 0;
static wchar_t s_pending_query[MAX_QUERY + 4];

static uint32_t s_async_gen = 0;
static PluginResult s_async_results[MAX_PLUGIN_RESULTS];
static int s_async_count = 0;

static BOOL CALLBACK init_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&s_lock);
    return TRUE;
}

static void ensure_lock(void) {
    InitOnceExecuteOnce(&s_lock_once, init_lock_cb, NULL, NULL);
}

static void bm_cache_clear(void);

/* -------------------------------------------------------------------------- */
/* String & path helpers                                                      */
/* -------------------------------------------------------------------------- */

static void append_w(wchar_t *dst, size_t cap, size_t *pos, const wchar_t *src) {
    if (!dst || !pos || !src || *pos + 1 >= cap) return;
    while (*src && *pos + 1 < cap) {
        dst[(*pos)++] = *src++;
    }
    dst[*pos] = L'\0';
}

static void copy_w(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = L'\0';
        return;
    }
    wcsncpy(dst, src, cap - 1);
    dst[cap - 1] = L'\0';
}

static void fmt_w(wchar_t *dst, size_t cap, const wchar_t *fmt, ...) {
    if (!dst || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vswprintf(dst, cap, fmt, ap);
    va_end(ap);
    if (n < 0) dst[0] = L'\0';
    dst[cap - 1] = L'\0';
}

static void fmt_err(wchar_t *err, size_t err_cap, const wchar_t *fmt, ...) {
    if (!err || err_cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vswprintf(err, err_cap, fmt, ap);
    va_end(ap);
    if (n < 0) err[0] = L'\0';
    err[err_cap - 1] = L'\0';
}

static wchar_t *trim_w(wchar_t *s) {
    if (!s) return s;
    while (*s && iswspace(*s)) s++;
    size_t len = wcslen(s);
    while (len > 0 && iswspace(s[len - 1])) {
        s[--len] = L'\0';
    }
    return s;
}

static void join_path(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) {
    if (!out || cap == 0) return;
    if (!a || !a[0]) {
        copy_w(out, cap, b);
        return;
    }
    size_t la = wcslen(a);
    bool sep = (la > 0 && (a[la - 1] == L'\\' || a[la - 1] == L'/'));
    fmt_w(out, cap, sep ? L"%ls%ls" : L"%ls\\%ls", a, b ? b : L"");
}

static void ensure_dir(const wchar_t *dir) {
    if (!dir || !dir[0]) return;
    DWORD attr = GetFileAttributesW(dir);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) return;
    SHCreateDirectoryExW(NULL, dir, NULL);
}

static bool dir_exists(const wchar_t *path) {
    if (!path || !path[0]) return false;
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

static bool file_exists(const wchar_t *path) {
    if (!path || !path[0]) return false;
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static bool has_ctrl_chars(const wchar_t *s) {
    if (!s) return false;
    for (; *s; s++) {
        if (*s < 0x20 || *s == 0x7F) return true;
    }
    return false;
}

static char *wide_to_utf8(const wchar_t *src, int *out_len) {
    if (!src) return NULL;
    int need = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);
    if (need <= 0) return NULL;
    char *buf = (char *)malloc((size_t)need);
    if (!buf) return NULL;
    int wrote = WideCharToMultiByte(CP_UTF8, 0, src, -1, buf, need, NULL, NULL);
    if (wrote <= 0) {
        free(buf);
        return NULL;
    }
    if (out_len) *out_len = wrote - 1;
    return buf;
}

static wchar_t *utf8_to_wide(const char *src, int len) {
    if (!src || len <= 0) {
        wchar_t *empty = (wchar_t *)calloc(1, sizeof(wchar_t));
        return empty;
    }
    int need = MultiByteToWideChar(CP_UTF8, 0, src, len, NULL, 0);
    if (need <= 0) {
        need = MultiByteToWideChar(CP_ACP, 0, src, len, NULL, 0);
        if (need <= 0) return NULL;
        wchar_t *wbuf = (wchar_t *)malloc(((size_t)need + 1) * sizeof(wchar_t));
        if (!wbuf) return NULL;
        MultiByteToWideChar(CP_ACP, 0, src, len, wbuf, need);
        wbuf[need] = L'\0';
        return wbuf;
    }
    wchar_t *wbuf = (wchar_t *)malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (!wbuf) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, src, len, wbuf, need);
    wbuf[need] = L'\0';
    return wbuf;
}

static bool path_is_strictly_under(const wchar_t *child, const wchar_t *parent) {
    if (!child || !parent || !child[0] || !parent[0]) return false;
    wchar_t full_child[MAX_PATH * 2];
    wchar_t full_parent[MAX_PATH * 2];
    DWORD nc = GetFullPathNameW(child, (DWORD)(sizeof(full_child) / sizeof(full_child[0])), full_child, NULL);
    DWORD np = GetFullPathNameW(parent, (DWORD)(sizeof(full_parent) / sizeof(full_parent[0])), full_parent, NULL);
    if (nc == 0 || np == 0 || nc >= MAX_PATH * 2 || np >= MAX_PATH * 2) return false;
    while (np > 0 && (full_parent[np - 1] == L'\\' || full_parent[np - 1] == L'/')) {
        full_parent[--np] = L'\0';
    }
    if (nc <= np) return false;
    if (_wcsnicmp(full_child, full_parent, np) != 0) return false;
    return full_child[np] == L'\\' || full_child[np] == L'/';
}

/* Directory tree copy/delete delegated to Blood std.sys.Fs (src/plugins/fs_ops.blood). */
static bool copy_dir_recursive(const wchar_t *src, const wchar_t *dst) {
    if (!src || !src[0] || !dst || !dst[0]) return false;
    int sl = 0, dl = 0;
    char *s_u8 = wide_to_utf8(src, &sl);
    char *d_u8 = wide_to_utf8(dst, &dl);
    bool ok = (s_u8 && d_u8 &&
               blaunch_copy_dir_recursive((const uint8_t *)s_u8, (size_t)sl,
                                          (const uint8_t *)d_u8, (size_t)dl) != 0);
    free(s_u8);
    free(d_u8);
    return ok;
}

static bool delete_dir_recursive(const wchar_t *dir) {
    if (!dir || !dir[0]) return false;
    int dl = 0;
    char *d_u8 = wide_to_utf8(dir, &dl);
    bool ok = (d_u8 && blaunch_delete_dir_recursive((const uint8_t *)d_u8, (size_t)dl) != 0);
    free(d_u8);
    return ok;
}

/* Append a command-line argument using Windows CreateProcessW quoting rules (in Blood). */
static void cmd_append_arg(wchar_t *out, size_t cap, size_t *pos, const wchar_t *arg) {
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

/* Single-quote a literal string for PowerShell (doubles internal single quotes). */
static bool ps_append_single_quoted(wchar_t *out, size_t cap, size_t *pos, const wchar_t *val) {
    if (!out || cap == 0 || !pos || !val || has_ctrl_chars(val)) return false;
    if (*pos + 1 >= cap) return false;
    out[(*pos)++] = L'\'';
    for (const wchar_t *p = val; *p; p++) {
        if (*p == L'\'') {
            if (*pos + 2 >= cap) return false;
            out[(*pos)++] = L'\'';
            out[(*pos)++] = L'\'';
        } else {
            if (*pos + 1 >= cap) return false;
            out[(*pos)++] = *p;
        }
    }
    if (*pos + 1 >= cap) return false;
    out[(*pos)++] = L'\'';
    out[*pos] = L'\0';
    return true;
}

static bool exe_on_path(const wchar_t *exe_name, wchar_t *out_path, size_t cap) {
    DWORD n = SearchPathW(NULL, exe_name, NULL, (DWORD)cap, out_path, NULL);
    return n > 0 && n < cap;
}

/* -------------------------------------------------------------------------- */
/* Keyword matching helper (delegates to Blood engine)                        */
/* -------------------------------------------------------------------------- */

static bool match_keyword_arg(const wchar_t *raw_query, const wchar_t *kw, const wchar_t **out_arg) {
    if (out_arg) *out_arg = L"";
    if (!raw_query || !kw || !kw[0]) return false;
    /* Trim leading spaces for matching */
    while (*raw_query == L' ' || *raw_query == L'\t') raw_query++;
    size_t qlen = wcslen(raw_query);
    size_t klen = wcslen(kw);
    int32_t offset = blaunch_match_keyword(raw_query, qlen, kw, klen);
    if (offset < 0 || (size_t)offset > qlen) return false;
    if (out_arg) *out_arg = raw_query + (size_t)offset;
    return true;
}

/* -------------------------------------------------------------------------- */
/* Plugin registry & persistence (plugins.ini TSV)                            */
/* -------------------------------------------------------------------------- */

static void add_first_party(const wchar_t *id, const wchar_t *name,
                            const wchar_t *keyword, const wchar_t *desc) {
    if (s_plugin_count >= MAX_PLUGINS) return;
    PluginInfo *p = &s_plugins[s_plugin_count++];
    memset(p, 0, sizeof(*p));
    copy_w(p->id, 64, id);
    copy_w(p->name, 96, name);
    copy_w(p->description, 256, desc);
    copy_w(p->author, 64, L"BLaunch");
    copy_w(p->version, 32, L"1.0.0");
    copy_w(p->default_keyword, 32, keyword);
    copy_w(p->action_keyword, 32, keyword);
    p->kind = PLUGIN_KIND_FIRST_PARTY;
    p->lang = PLUGIN_LANG_BUILTIN;
    p->enabled = true;
    p->supported_runtime = true;
    copy_w(p->status_note, 160, L"Built-in first-party plugin");
}

static void copy_w_slice(wchar_t *dst, size_t cap, const wchar_t *src, size_t len);

/* 3P plugin directory scan & manifest parsing delegated to Blood (src/plugins/fs_ops.blood). */
static void scan_third_party_plugins(void) {
    if (!s_plugins_dir[0] || s_plugin_count >= MAX_PLUGINS) return;
    int dl = 0;
    char *dir_u8 = wide_to_utf8(s_plugins_dir, &dl);
    if (!dir_u8 || dl <= 0) { free(dir_u8); return; }

    int remain = MAX_PLUGINS - s_plugin_count;
    enum { SCAN_TEXT_CAP = 65536 };
    wchar_t *text = (wchar_t *)malloc(SCAN_TEXT_CAP * sizeof(wchar_t));
    int32_t meta[MAX_PLUGINS * 2] = {0};
    if (!text) { free(dir_u8); return; }
    text[0] = L'\0';

    int32_t n = blaunch_scan_third_party_plugins((const uint8_t *)dir_u8, (size_t)dl,
                                                 remain, text, SCAN_TEXT_CAP,
                                                 meta, ARRAYSIZE(meta));
    free(dir_u8);
    const wchar_t *p = text;
    for (int i = 0; i < n && s_plugin_count < MAX_PLUGINS; i++) {
        const wchar_t *rec_end = wcschr(p, L'\x1E');
        if (!rec_end) break;

        PluginInfo cand;
        memset(&cand, 0, sizeof(cand));
        const wchar_t *fp = p;
        for (int f = 0; f < 12; f++) {
            const wchar_t *sep = (f < 11) ? wcschr(fp, L'\x1F') : rec_end;
            if (!sep || sep > rec_end) sep = rec_end;
            size_t flen = (size_t)(sep - fp);
            if (f == 0) copy_w_slice(cand.id, ARRAYSIZE(cand.id), fp, flen);
            else if (f == 1) copy_w_slice(cand.name, ARRAYSIZE(cand.name), fp, flen);
            else if (f == 2) copy_w_slice(cand.description, ARRAYSIZE(cand.description), fp, flen);
            else if (f == 3) copy_w_slice(cand.author, ARRAYSIZE(cand.author), fp, flen);
            else if (f == 4) copy_w_slice(cand.version, ARRAYSIZE(cand.version), fp, flen);
            else if (f == 5) copy_w_slice(cand.website, ARRAYSIZE(cand.website), fp, flen);
            else if (f == 6) copy_w_slice(cand.icon_path, ARRAYSIZE(cand.icon_path), fp, flen);
            else if (f == 7) copy_w_slice(cand.execute_file, ARRAYSIZE(cand.execute_file), fp, flen);
            else if (f == 8) copy_w_slice(cand.dir, ARRAYSIZE(cand.dir), fp, flen);
            else if (f == 9) {
                copy_w_slice(cand.default_keyword, ARRAYSIZE(cand.default_keyword), fp, flen);
                copy_w_slice(cand.action_keyword, ARRAYSIZE(cand.action_keyword), fp, flen);
            }
            else if (f == 10) copy_w_slice(cand.source_url, ARRAYSIZE(cand.source_url), fp, flen);
            else if (f == 11) copy_w_slice(cand.status_note, ARRAYSIZE(cand.status_note), fp, flen);
            fp = (sep < rec_end) ? (sep + 1) : rec_end;
        }
        p = rec_end + 1;

        /* Never override an existing 1P plugin ID. */
        bool dup = false;
        for (int j = 0; j < s_plugin_count; j++) {
            if (_wcsicmp(s_plugins[j].id, cand.id) == 0) {
                dup = true;
                break;
            }
        }
        if (dup || !cand.id[0]) continue;
        cand.lang = (PluginLang)meta[i * 2];
        cand.supported_runtime = meta[i * 2 + 1] != 0;
        cand.kind = PLUGIN_KIND_THIRD_PARTY;
        cand.enabled = cand.supported_runtime;
        s_plugins[s_plugin_count++] = cand;
    }
    free(text);
}

/* plugins.ini load/save delegated to Blood std.sys.Fs (src/plugins/fs_ops.blood). */
static void load_plugin_overrides(void) {
    if (!s_plugin_cfg_path[0]) return;
    int pl = 0;
    char *p_u8 = wide_to_utf8(s_plugin_cfg_path, &pl);
    if (!p_u8) return;
    enum { INI_BUF_CAP = 65536 };
    char *buf_u8 = (char *)malloc(INI_BUF_CAP);
    if (!buf_u8) {
        free(p_u8);
        return;
    }
    int32_t n = blaunch_load_plugins_ini((const uint8_t *)p_u8, (size_t)pl,
                                         (uint8_t *)buf_u8, INI_BUF_CAP);
    free(p_u8);
    if (n <= 0) {
        free(buf_u8);
        return;
    }
    wchar_t *text = utf8_to_wide(buf_u8, (int)n);
    free(buf_u8);
    if (!text) return;

    wchar_t *line = text;
    while (line && *line) {
        wchar_t *nl = wcschr(line, L'\n');
        if (nl) *nl++ = L'\0';
        wchar_t *tab1 = wcschr(line, L'\t');
        if (tab1) {
            *tab1++ = L'\0';
            wchar_t *tab2 = wcschr(tab1, L'\t');
            wchar_t *kw = L"";
            if (tab2) {
                *tab2++ = L'\0';
                kw = tab2;
            }
            for (int i = 0; i < s_plugin_count; i++) {
                if (_wcsicmp(s_plugins[i].id, line) == 0) {
                    s_plugins[i].enabled = (tab1[0] != L'0');
                    if (kw[0]) copy_w(s_plugins[i].action_keyword, 32, kw);
                    break;
                }
            }
        }
        line = nl;
    }
    free(text);
}

static bool save_plugin_overrides_locked(wchar_t *err, size_t err_cap) {
    if (!s_plugin_cfg_path[0]) {
        fmt_err(err, err_cap, L"Plugin config path is not initialized.");
        return false;
    }
    size_t cap = 1024u + (size_t)s_plugin_count * 160u;
    wchar_t *buf = (wchar_t *)calloc(cap, sizeof(wchar_t));
    if (!buf) {
        fmt_err(err, err_cap, L"Out of memory saving plugins.ini.");
        return false;
    }
    size_t pos = 0;
    for (int i = 0; i < s_plugin_count; i++) {
        wchar_t row[256];
        fmt_w(row, 256, L"%ls\t%d\t%ls\n",
              s_plugins[i].id,
              s_plugins[i].enabled ? 1 : 0,
              s_plugins[i].action_keyword);
        size_t rl = wcslen(row);
        if (pos + rl + 1 < cap) {
            memcpy(buf + pos, row, rl * sizeof(wchar_t));
            pos += rl;
        }
    }
    buf[pos] = L'\0';
    int pl = 0, cl = 0;
    char *p_u8 = wide_to_utf8(s_plugin_cfg_path, &pl);
    char *c_u8 = wide_to_utf8(buf, &cl);
    free(buf);
    bool ok = (p_u8 && c_u8 &&
               blaunch_save_plugins_ini((const uint8_t *)p_u8, (size_t)pl,
                                        (const uint8_t *)c_u8, (size_t)cl) != 0);
    free(p_u8);
    free(c_u8);
    if (!ok) {
        fmt_err(err, err_cap, L"Failed to write plugins.ini.");
    }
    return ok;
}

static void reload_plugins_locked(void) {
    s_plugin_count = 0;
    add_first_party(L"blaunch.calc", L"Calculator", L"=",
                    L"Evaluate arithmetic expressions via Blood engine (Enter copies result)");
    add_first_party(L"blaunch.web", L"Web Search", L"w",
                    L"Search Google, DuckDuckGo, Bing, GitHub, YouTube, or Wikipedia");
    add_first_party(L"blaunch.sys", L"System Commands", L"sys",
                    L"Lock, Sleep, Restart, Shutdown, Sign Out, Recycle Bin, Theme, Reload");
    add_first_party(L"blaunch.win", L"Window Switcher", L"win",
                    L"Search and focus open desktop windows");
    add_first_party(L"blaunch.clip", L"Text & Clipboard", L"clip",
                    L"UUID v4, timestamps, and on-demand clipboard transforms (no background sniffing)");
    add_first_party(L"blaunch.self", L"BLaunch Actions", L"bl",
                    L"Jump to Settings tabs, Manager, or switch themes live");
    add_first_party(L"blaunch.files", L"File Search", L"file",
                    L"Search indexed local files via Windows Search (scoped to file keyword)");
    int p1n = blaunch_p1_count();
    for (int i = 0; i < p1n; i++) {
        wchar_t id[64] = {0}, name[96] = {0}, kw[32] = {0}, desc[256] = {0};
        blaunch_p1_meta(i, 0, id, ARRAYSIZE(id));
        blaunch_p1_meta(i, 1, name, ARRAYSIZE(name));
        blaunch_p1_meta(i, 2, kw, ARRAYSIZE(kw));
        blaunch_p1_meta(i, 3, desc, ARRAYSIZE(desc));
        if (id[0] && name[0]) {
            add_first_party(id, name, kw, desc);
        }
    }
    scan_third_party_plugins();
    load_plugin_overrides();
}

void plugins_init(const wchar_t *config_dir, HWND notify_wnd) {
    ensure_lock();
    EnterCriticalSection(&s_lock);
    s_notify_wnd = notify_wnd;
    InterlockedExchange(&s_shutdown, 0);

    if (config_dir && config_dir[0]) {
        copy_w(s_config_dir, 1024, config_dir);
    } else if (g_config_dir[0]) {
        copy_w(s_config_dir, 1024, g_config_dir);
    }
    if (s_config_dir[0]) {
        join_path(s_plugins_dir, 1024, s_config_dir, L"plugins");
        join_path(s_plugin_data_dir, 1024, s_config_dir, L"plugin-data");
        join_path(s_plugin_cfg_path, 1024, s_config_dir, L"plugins.ini");
        join_path(s_themes_dir, 1024, s_config_dir, L"themes");
        ensure_dir(s_plugins_dir);
        ensure_dir(s_plugin_data_dir);
        ensure_dir(s_themes_dir);
    }
    // 3P plugin child Job Object cleanup is handled by Blood std.sys.IoChild (detached: false).
    reload_plugins_locked();
    LeaveCriticalSection(&s_lock);
}

void plugins_reload(void) {
    ensure_lock();
    EnterCriticalSection(&s_lock);
    reload_plugins_locked();
    LeaveCriticalSection(&s_lock);
}

void plugins_shutdown(void) {
    ensure_lock();
    InterlockedExchange(&s_shutdown, 1);
    InterlockedIncrement(&s_latest_gen);
    HANDLE th = NULL;
    EnterCriticalSection(&s_lock);
    th = s_worker_thread;
    s_has_pending = false;
    LeaveCriticalSection(&s_lock);
    if (th) {
        WaitForSingleObject(th, 2500);
        EnterCriticalSection(&s_lock);
        if (s_worker_thread == th) {
            CloseHandle(s_worker_thread);
            s_worker_thread = NULL;
            s_worker_running = false;
        }
        LeaveCriticalSection(&s_lock);
    }
    bm_cache_clear();
}

bool plugins_open_folder(int index) {
    ensure_lock();
    wchar_t dir[1024] = L"";
    EnterCriticalSection(&s_lock);
    if (index >= 0 && index < s_plugin_count &&
        s_plugins[index].kind == PLUGIN_KIND_THIRD_PARTY &&
        s_plugins[index].dir[0]) {
        copy_w(dir, 1024, s_plugins[index].dir);
    } else if (s_plugins_dir[0]) {
        copy_w(dir, 1024, s_plugins_dir);
    } else if (g_plugins_dir[0]) {
        copy_w(dir, 1024, g_plugins_dir);
    }
    LeaveCriticalSection(&s_lock);
    if (!dir[0]) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

int plugins_count(void) {
    ensure_lock();
    EnterCriticalSection(&s_lock);
    int n = s_plugin_count;
    LeaveCriticalSection(&s_lock);
    return n;
}

const PluginInfo *plugins_get(int index) {
    ensure_lock();
    if (index < 0 || index >= s_plugin_count) return NULL;
    return &s_plugins[index];
}

bool plugins_set_enabled(const wchar_t *id, bool enabled, wchar_t *err, size_t err_cap) {
    if (!id || !id[0]) {
        fmt_err(err, err_cap, L"Invalid plugin ID.");
        return false;
    }
    ensure_lock();
    EnterCriticalSection(&s_lock);
    int idx = -1;
    for (int i = 0; i < s_plugin_count; i++) {
        if (_wcsicmp(s_plugins[i].id, id) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        LeaveCriticalSection(&s_lock);
        fmt_err(err, err_cap, L"Plugin '%ls' not found.", id);
        return false;
    }
    if (enabled && s_plugins[idx].kind == PLUGIN_KIND_THIRD_PARTY && !s_plugins[idx].supported_runtime) {
        LeaveCriticalSection(&s_lock);
        fmt_err(err, err_cap, L"Cannot enable plugin with unsupported runtime.");
        return false;
    }
    bool old = s_plugins[idx].enabled;
    s_plugins[idx].enabled = enabled;
    bool ok = save_plugin_overrides_locked(err, err_cap);
    if (!ok) s_plugins[idx].enabled = old;
    LeaveCriticalSection(&s_lock);
    return ok;
}

bool plugins_set_keyword(const wchar_t *id, const wchar_t *keyword, wchar_t *err, size_t err_cap) {
    if (!id || !id[0] || !keyword) {
        fmt_err(err, err_cap, L"Invalid plugin ID or keyword.");
        return false;
    }
    wchar_t kw[32];
    copy_w(kw, 32, keyword);
    wchar_t *tk = trim_w(kw);
    if (blaunch_valid_action_keyword(tk, wcslen(tk)) == 0) {
        fmt_err(err, err_cap, L"Invalid action keyword '%ls'.", tk);
        return false;
    }
    ensure_lock();
    EnterCriticalSection(&s_lock);
    int idx = -1;
    for (int i = 0; i < s_plugin_count; i++) {
        if (_wcsicmp(s_plugins[i].id, id) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        LeaveCriticalSection(&s_lock);
        fmt_err(err, err_cap, L"Plugin '%ls' not found.", id);
        return false;
    }
    wchar_t old_kw[32];
    copy_w(old_kw, 32, s_plugins[idx].action_keyword);
    copy_w(s_plugins[idx].action_keyword, 32, tk);
    bool ok = save_plugin_overrides_locked(err, err_cap);
    if (!ok) copy_w(s_plugins[idx].action_keyword, 32, old_kw);
    LeaveCriticalSection(&s_lock);
    return ok;
}

/* -------------------------------------------------------------------------- */
/* First-party (1P) query builders                                            */
/* -------------------------------------------------------------------------- */

static bool push_result(PluginResult *out, int max_out, int *count, const PluginResult *r) {
    if (*count >= max_out) return false;
    out[(*count)++] = *r;
    return true;
}

typedef HRESULT (WINAPI *DwmGetAttrFn)(HWND, DWORD, PVOID, DWORD);

typedef struct {
    int plugin_idx;
    const wchar_t *qfold;
    size_t qlen;
    PluginResult *out;
    int max_out;
    int count;
    DwmGetAttrFn dwm_get_attr;
} WinEnumCtx;

static bool is_cloaked_window(DwmGetAttrFn fn, HWND hwnd) {
    if (!fn) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(fn(hwnd, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

static BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM lp) {
    WinEnumCtx *ctx = (WinEnumCtx *)lp;
    if (ctx->count >= ctx->max_out) return FALSE;
    if (hwnd == g_window || hwnd == s_notify_wnd) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;

    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != NULL && !(ex & WS_EX_APPWINDOW)) return TRUE;
    if (is_cloaked_window(ctx->dwm_get_attr, hwnd)) return TRUE;

    int tlen = GetWindowTextLengthW(hwnd);
    if (tlen <= 0) return TRUE;

    wchar_t title[256];
    GetWindowTextW(hwnd, title, 256);
    if (!title[0]) return TRUE;

    wchar_t cls[96];
    GetClassNameW(hwnd, cls, 96);
    if (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Progman") == 0) return TRUE;

    // Win32 shim: GetWindowThreadProcessId/QueryFullProcessImageNameW have no Blood std/pkg API.
    wchar_t proc_name[128] = L"";
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid) {
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hp) {
            wchar_t full[512];
            DWORD sz = 512;
            if (QueryFullProcessImageNameW(hp, 0, full, &sz)) {
                const wchar_t *base = wcsrchr(full, L'\\');
                copy_w(proc_name, 128, base ? base + 1 : full);
            }
            CloseHandle(hp);
        }
    }

    int32_t score = 50000 - ctx->count;
    if (ctx->qfold && ctx->qlen > 0) {
        wchar_t combined[400];
        fmt_w(combined, 400, L"%ls %ls", title, proc_name);
        wchar_t *cfold = fold_text(combined);
        score = cfold ? blaunch_rank(ctx->qfold, ctx->qlen, cfold, wcslen(cfold)) : 0;
        free(cfold);
        if (score <= 0) return TRUE;
    }

    PluginResult r;
    memset(&r, 0, sizeof(r));
    copy_w(r.title, 256, title);
    if (proc_name[0]) {
        fmt_w(r.subtitle, 512, L"%ls \x00B7 %ls", proc_name,
              IsIconic(hwnd) ? L"Minimized" : L"Open window");
    } else {
        copy_w(r.subtitle, 512, IsIconic(hwnd) ? L"Minimized window" : L"Open window");
    }
    copy_w(r.local_action, 64, L"win_focus");
    copy_w(r.badge, 32, L"Win");
    r.target_hwnd = hwnd;
    r.score = score;
    r.plugin_idx = ctx->plugin_idx;
    ctx->out[ctx->count++] = r;
    return TRUE;
}

static void query_win(int plugin_idx, const wchar_t *arg,
                      PluginResult *out, int max_out, int *count) {
    WinEnumCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.plugin_idx = plugin_idx;
    ctx.out = out + *count;
    ctx.max_out = max_out - *count;
    if (ctx.max_out <= 0) return;

    wchar_t *qfold = (arg && arg[0]) ? fold_text(arg) : NULL;
    ctx.qfold = qfold;
    ctx.qlen = qfold ? wcslen(qfold) : 0;

    HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    if (dwm) {
        ctx.dwm_get_attr = (DwmGetAttrFn)GetProcAddress(dwm, "DwmGetWindowAttribute");
    }
    EnumWindows(enum_windows_cb, (LPARAM)&ctx);
    *count += ctx.count;
    free(qfold);
}

static void format_preview(const wchar_t *src, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!src) { out[0] = L'\0'; return; }
    (void)blaunch_format_preview(src, wcslen(src), out, cap);
}

static wchar_t *transform_clipboard_text(const wchar_t *src, const wchar_t *mode) {
    if (!src || !mode) return NULL;
    size_t len = wcslen(src);
    size_t cap = (wcscmp(mode, L"urlencode") == 0) ? (len * 9 + 16) : (len + 128);
    if (cap > 65536) cap = 65536;
    wchar_t *dst = (wchar_t *)calloc(cap, sizeof(wchar_t));
    if (!dst) return NULL;
    (void)blaunch_transform_text(src, len, mode, wcslen(mode), dst, cap);
    return dst;
}

static void query_clip(int plugin_idx, const wchar_t *arg,
                       PluginResult *out, int max_out, int *count) {
    wchar_t *qfold = (arg && arg[0]) ? fold_text(arg) : NULL;
    size_t qlen = qfold ? wcslen(qfold) : 0;

    /* 1. UUID v4 via Blood std.sys.Random (src/plugins/runtime.blood) */
    wchar_t uuid_str[64] = L"";
    (void)blaunch_generate_uuid_v4(uuid_str, ARRAYSIZE(uuid_str));

    /* 2. ISO-8601 UTC timestamp via Blood std.time (src/plugins/runtime.blood) */
    wchar_t iso_str[64] = L"";
    (void)blaunch_now_iso_utc(iso_str, ARRAYSIZE(iso_str));

    /* 3. Unix timestamp via Blood std.time (src/plugins/runtime.blood) */
    int64_t unix_sec = blaunch_now_unix_sec();
    wchar_t unix_str[64];
    fmt_w(unix_str, 64, L"%lld", (long long)unix_sec);

    struct {
        const wchar_t *title;
        const wchar_t *subtitle;
        const wchar_t *action;
        const wchar_t *arg;
    } gens[3] = {
        { L"Copy New UUID v4",         uuid_str, L"clip_copy", uuid_str },
        { L"Copy ISO-8601 Timestamp",  iso_str,  L"clip_copy", iso_str  },
        { L"Copy Unix Timestamp",      unix_str, L"clip_copy", unix_str },
    };

    for (int i = 0; i < 3; i++) {
        int32_t score = 58000 - i * 20;
        if (qfold && qlen > 0) {
            wchar_t *tfold = fold_text(gens[i].title);
            score = tfold ? blaunch_rank(qfold, qlen, tfold, wcslen(tfold)) : 0;
            free(tfold);
            if (score <= 0) continue;
        }
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, 256, gens[i].title);
        copy_w(r.subtitle, 512, gens[i].subtitle);
        copy_w(r.local_action, 64, gens[i].action);
        copy_w(r.local_arg, 1024, gens[i].arg);
        copy_w(r.badge, 32, L"Clip");
        r.is_mono_preview = true;
        r.score = score;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
    }

    /* On-demand clipboard transforms (read clipboard ONCE for this explicit keyword query) */
    wchar_t *clip = read_text_from_clipboard();
    if (clip && clip[0]) {
        wchar_t preview[160];
        format_preview(clip, preview, 160);
        size_t clen = wcslen(clip);
        uint32_t words = blaunch_count_words(clip, clen);
        wchar_t count_sub[128];
        fmt_w(count_sub, 128, L"%zu chars, %u words — Enter copies summary", clen, (unsigned)words);

        struct {
            const wchar_t *title;
            const wchar_t *mode;
            const wchar_t *sub;
        } xforms[] = {
            { L"Clipboard: Uppercase",            L"upper",     preview },
            { L"Clipboard: Lowercase",            L"lower",     preview },
            { L"Clipboard: Title Case",           L"title",     preview },
            { L"Clipboard: Trim Whitespace",      L"trim",      preview },
            { L"Clipboard: URL Encode",           L"urlencode", preview },
            { L"Clipboard: Character/Word Count", L"count",     count_sub },
        };
        const int nx = (int)(sizeof(xforms) / sizeof(xforms[0]));
        for (int i = 0; i < nx; i++) {
            int32_t score = 56000 - i * 20;
            if (qfold && qlen > 0) {
                wchar_t *tfold = fold_text(xforms[i].title);
                score = tfold ? blaunch_rank(qfold, qlen, tfold, wcslen(tfold)) : 0;
                free(tfold);
                if (score <= 0) continue;
            }
            PluginResult r;
            memset(&r, 0, sizeof(r));
            copy_w(r.title, 256, xforms[i].title);
            copy_w(r.subtitle, 512, xforms[i].sub);
            copy_w(r.local_action, 64, L"clip_xform");
            copy_w(r.local_arg, 1024, xforms[i].mode);
            copy_w(r.badge, 32, L"Clip");
            r.is_mono_preview = (wcscmp(xforms[i].mode, L"count") != 0);
            r.score = score;
            r.plugin_idx = plugin_idx;
            push_result(out, max_out, count, &r);
        }
    }
    free(clip);
    free(qfold);
}

static void query_blood_p1_with_seed(int plugin_idx, const wchar_t *id, const wchar_t *arg,
                                     bool is_global, uint64_t seed,
                                     PluginResult *out, int max_out, int *count);

static void query_self(int plugin_idx, const wchar_t *arg,
                       PluginResult *out, int max_out, int *count) {
    /* Fixed BLaunch shortcut rows live in Blood (src/plugins/p1/p1_core.blood). */
    query_blood_p1_with_seed(plugin_idx, L"blaunch.self", arg, false, 0, out, max_out, count);

    wchar_t *qfold = (arg && arg[0]) ? fold_text(arg) : NULL;
    size_t qlen = qfold ? wcslen(qfold) : 0;

    int tc = theme_count();
    for (int i = 0; i < tc; i++) {
        const Theme *th = get_theme_by_index(i);
        if (!th) continue;
        wchar_t title[128];
        fmt_w(title, 128, L"Theme: %ls", th->label);
        int32_t score = 54000 - i * 10;
        if (qfold && qlen > 0) {
            wchar_t *tfold = fold_text(title);
            score = tfold ? blaunch_rank(qfold, qlen, tfold, wcslen(tfold)) : 0;
            free(tfold);
            if (score <= 0) continue;
        }
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, 256, title);
        fmt_w(r.subtitle, 512, L"Apply %ls theme (%ls)%ls",
              th->is_dark ? L"dark" : L"light",
              th->is_custom ? L"custom JSON" : L"built-in",
              (_wcsicmp(g_settings.theme_key, th->key) == 0) ? L" — Active" : L"");
        copy_w(r.local_action, 64, L"self_theme");
        copy_w(r.local_arg, 1024, th->key);
        copy_w(r.badge, 32, L"Theme");
        r.has_swatch = true;
        r.swatch_color = th->accent;
        r.score = score;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
    }

    free(qfold);
}

static bool is_blood_p1_id(const wchar_t *id, bool *out_supports_global) {
    if (out_supports_global) *out_supports_global = false;
    if (!id || !id[0]) return false;
    int p1n = blaunch_p1_count();
    for (int i = 0; i < p1n; i++) {
        wchar_t bid[64] = {0};
        blaunch_p1_meta(i, 0, bid, ARRAYSIZE(bid));
        if (wcscmp(bid, id) == 0) {
            if (out_supports_global) {
                wchar_t gf[8] = {0};
                blaunch_p1_meta(i, 4, gf, ARRAYSIZE(gf));
                *out_supports_global = (gf[0] == L'1');
            }
            return true;
        }
    }
    return false;
}

static void copy_w_slice(wchar_t *dst, size_t cap, const wchar_t *src, size_t len) {
    if (!dst || cap == 0) return;
    size_t n = (len < cap - 1) ? len : (cap - 1);
    if (n > 0) wmemcpy(dst, src, n);
    dst[n] = L'\0';
}

static void query_blood_p1_with_seed(int plugin_idx, const wchar_t *id, const wchar_t *arg,
                                     bool is_global, uint64_t seed,
                                     PluginResult *out, int max_out, int *count) {
    if (!id || !out || !count || *count >= max_out) return;
    const wchar_t *safe_arg = arg ? arg : L"";
    enum { P1_TEXT_CAP = 32768, P1_META_CAP = MAX_PLUGIN_RESULTS * 3 };
    wchar_t *text_buf = (wchar_t *)malloc(P1_TEXT_CAP * sizeof(wchar_t));
    int32_t meta[P1_META_CAP] = {0};
    if (!text_buf) return;
    text_buf[0] = L'\0';

    int32_t nrows = blaunch_p1_query_pack(
        id, wcslen(id),
        safe_arg, wcslen(safe_arg),
        is_global ? 1 : 0,
        seed, /* 0 = Blood draws fresh seed from std.sys.Random (except blaunch.web engine_id) */
        text_buf, P1_TEXT_CAP,
        meta, P1_META_CAP);

    const wchar_t *p = text_buf;
    for (int i = 0; i < nrows && *count < max_out; i++) {
        const wchar_t *rec_end = wcschr(p, L'\x1E');
        if (!rec_end) break;

        PluginResult r;
        memset(&r, 0, sizeof(r));
        const wchar_t *fp = p;
        for (int f = 0; f < 7; f++) {
            const wchar_t *sep = (f < 6) ? wcschr(fp, L'\x1F') : rec_end;
            if (!sep || sep > rec_end) sep = rec_end;
            size_t flen = (size_t)(sep - fp);
            if (f == 0) copy_w_slice(r.title, ARRAYSIZE(r.title), fp, flen);
            else if (f == 1) copy_w_slice(r.subtitle, ARRAYSIZE(r.subtitle), fp, flen);
            else if (f == 2) copy_w_slice(r.autocomplete, ARRAYSIZE(r.autocomplete), fp, flen);
            else if (f == 3) copy_w_slice(r.local_action, ARRAYSIZE(r.local_action), fp, flen);
            else if (f == 4) copy_w_slice(r.local_arg, ARRAYSIZE(r.local_arg), fp, flen);
            else if (f == 5) copy_w_slice(r.badge, ARRAYSIZE(r.badge), fp, flen);
            else if (f == 6) copy_w_slice(r.context_data, ARRAYSIZE(r.context_data), fp, flen);
            fp = (sep < rec_end) ? (sep + 1) : rec_end;
        }
        int mi = i * 3;
        int32_t flags = meta[mi + 1];
        uint32_t rgb = (uint32_t)meta[mi + 2];
        r.score = meta[mi];
        r.has_swatch = (flags & 1) != 0;
        r.is_calc_hero = (flags & 2) != 0;
        r.is_mono_preview = (flags & 4) != 0;
        r.dont_hide = (flags & 8) != 0;
        if (r.has_swatch) {
            r.swatch_color = RGB((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
        }
        r.plugin_idx = plugin_idx;
        if (r.title[0]) {
            push_result(out, max_out, count, &r);
        }
        p = rec_end + 1;
    }
    free(text_buf);
}

static void query_blood_p1(int plugin_idx, const wchar_t *id, const wchar_t *arg,
                           bool is_global, PluginResult *out, int max_out, int *count) {
    query_blood_p1_with_seed(plugin_idx, id, arg, is_global, 0, out, max_out, count);
}

/* -------------------------------------------------------------------------- */
/* Native mtime+size-keyed Chromium Bookmarks cache (blaunch.bookmarks)       */
/* -------------------------------------------------------------------------- */

enum { BM_CACHE_PROFILES = 3, BM_MAX_FILE_BYTES = 4u * 1024u * 1024u, BM_PACK_CAP = 131072 };

typedef struct {
    wchar_t path[1024];
    bool initialized;
    bool exists;
    uint64_t mtime_100ns;
    uint64_t size;
    wchar_t *packed;
    size_t packed_len;
} BookmarkProfileCache;

static BookmarkProfileCache s_bm_cache[BM_CACHE_PROFILES];

static void bm_cache_clear(void) {
    ensure_lock();
    EnterCriticalSection(&s_lock);
    for (int i = 0; i < BM_CACHE_PROFILES; i++) {
        free(s_bm_cache[i].packed);
        memset(&s_bm_cache[i], 0, sizeof(s_bm_cache[i]));
    }
    LeaveCriticalSection(&s_lock);
}

static uint8_t *bm_read_file_bounded_u8(const wchar_t *path, size_t *out_len) {
    if (out_len) *out_len = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz = {0};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 ||
        (uint64_t)sz.QuadPart > (uint64_t)BM_MAX_FILE_BYTES) {
        CloseHandle(h);
        return NULL;
    }
    DWORD want = (DWORD)sz.QuadPart;
    uint8_t *buf = (uint8_t *)malloc(want);
    if (!buf) { CloseHandle(h); return NULL; }
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, want, &got, NULL);
    CloseHandle(h);
    if (!ok || got != want) {
        free(buf);
        return NULL;
    }
    if (out_len) *out_len = (size_t)got;
    return buf;
}

static void unpack_p1_rows(const wchar_t *text_buf, int32_t nrows, const int32_t *meta,
                           int plugin_idx, PluginResult *out, int max_out, int *count) {
    const wchar_t *p = text_buf;
    for (int i = 0; i < nrows && *count < max_out; i++) {
        const wchar_t *rec_end = wcschr(p, L'\x1E');
        if (!rec_end) break;

        PluginResult r;
        memset(&r, 0, sizeof(r));
        const wchar_t *fp = p;
        for (int f = 0; f < 7; f++) {
            const wchar_t *sep = (f < 6) ? wcschr(fp, L'\x1F') : rec_end;
            if (!sep || sep > rec_end) sep = rec_end;
            size_t flen = (size_t)(sep - fp);
            if (f == 0) copy_w_slice(r.title, ARRAYSIZE(r.title), fp, flen);
            else if (f == 1) copy_w_slice(r.subtitle, ARRAYSIZE(r.subtitle), fp, flen);
            else if (f == 2) copy_w_slice(r.autocomplete, ARRAYSIZE(r.autocomplete), fp, flen);
            else if (f == 3) copy_w_slice(r.local_action, ARRAYSIZE(r.local_action), fp, flen);
            else if (f == 4) copy_w_slice(r.local_arg, ARRAYSIZE(r.local_arg), fp, flen);
            else if (f == 5) copy_w_slice(r.badge, ARRAYSIZE(r.badge), fp, flen);
            else if (f == 6) copy_w_slice(r.context_data, ARRAYSIZE(r.context_data), fp, flen);
            fp = (sep < rec_end) ? (sep + 1) : rec_end;
        }
        int mi = i * 3;
        int32_t flags = meta[mi + 1];
        uint32_t rgb = (uint32_t)meta[mi + 2];
        r.score = meta[mi];
        r.has_swatch = (flags & 1) != 0;
        r.is_calc_hero = (flags & 2) != 0;
        r.is_mono_preview = (flags & 4) != 0;
        r.dont_hide = (flags & 8) != 0;
        if (r.has_swatch) {
            r.swatch_color = RGB((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
        }
        r.plugin_idx = plugin_idx;
        if (r.title[0]) {
            push_result(out, max_out, count, &r);
        }
        p = rec_end + 1;
    }
}

static void query_bookmarks_cached(int plugin_idx, const wchar_t *arg,
                                   PluginResult *out, int max_out, int *count) {
    static const wchar_t *const rels[BM_CACHE_PROFILES] = {
        L"Google\\Chrome\\User Data\\Default\\Bookmarks",
        L"Microsoft\\Edge\\User Data\\Default\\Bookmarks",
        L"BraveSoftware\\Brave-Browser\\User Data\\Default\\Bookmarks"
    };
    static const wchar_t *const labels[BM_CACHE_PROFILES] = {
        L"Chrome", L"Edge", L"Brave"
    };
    wchar_t local_appdata[768] = {0};
    DWORD nenv = GetEnvironmentVariableW(L"LOCALAPPDATA", local_appdata, ARRAYSIZE(local_appdata));
    if (nenv == 0 || nenv >= ARRAYSIZE(local_appdata)) {
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, ARRAYSIZE(r.title), L"No Chromium bookmarks found");
        copy_w(r.subtitle, ARRAYSIZE(r.subtitle), L"LOCALAPPDATA not set; checked Chrome, Edge, and Brave Default profiles");
        copy_w(r.local_action, ARRAYSIZE(r.local_action), L"noop");
        copy_w(r.badge, ARRAYSIZE(r.badge), L"Bookmarks");
        r.score = 1000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        return;
    }

    size_t total_len = 0;
    int any_exists = 0;
    ensure_lock();
    EnterCriticalSection(&s_lock);
    for (int i = 0; i < BM_CACHE_PROFILES; i++) {
        wchar_t path[1024];
        join_path(path, ARRAYSIZE(path), local_appdata, rels[i]);

        WIN32_FILE_ATTRIBUTE_DATA fad;
        bool exists = GetFileAttributesExW(path, GetFileExInfoStandard, &fad) != FALSE &&
                      (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
        uint64_t mtime = 0, fsize = 0;
        if (exists) {
            any_exists++;
            mtime = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) |
                    (uint64_t)fad.ftLastWriteTime.dwLowDateTime;
            fsize = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
        }

        BookmarkProfileCache *c = &s_bm_cache[i];
        bool hit = c->initialized && wcscmp(c->path, path) == 0 &&
                   c->exists == exists && c->mtime_100ns == mtime && c->size == fsize;
        if (!hit) {
            free(c->packed);
            c->packed = NULL;
            c->packed_len = 0;
            copy_w(c->path, ARRAYSIZE(c->path), path);
            c->exists = exists;
            c->mtime_100ns = mtime;
            c->size = fsize;
            c->initialized = true;

            if (exists && fsize > 0 && fsize <= BM_MAX_FILE_BYTES) {
                size_t raw_len = 0;
                uint8_t *raw = bm_read_file_bounded_u8(path, &raw_len);
                if (raw && raw_len > 0) {
                    wchar_t *pack_buf = (wchar_t *)malloc(BM_PACK_CAP * sizeof(wchar_t));
                    if (pack_buf) {
                        pack_buf[0] = L'\0';
                        uint32_t wrote = blaunch_bm_parse_pack(
                            raw, raw_len,
                            labels[i], wcslen(labels[i]),
                            pack_buf, BM_PACK_CAP);
                        if (wrote > 0) {
                            c->packed = (wchar_t *)malloc(((size_t)wrote + 1) * sizeof(wchar_t));
                            if (c->packed) {
                                wmemcpy(c->packed, pack_buf, (size_t)wrote);
                                c->packed[wrote] = L'\0';
                                c->packed_len = (size_t)wrote;
                            }
                        }
                        free(pack_buf);
                    }
                    free(raw);
                }
            }
        }
        total_len += c->packed_len;
    }

    if (!any_exists) {
        LeaveCriticalSection(&s_lock);
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, ARRAYSIZE(r.title), L"No Chromium bookmarks found");
        copy_w(r.subtitle, ARRAYSIZE(r.subtitle), L"Checked Chrome, Edge, and Brave Default profiles in LOCALAPPDATA");
        copy_w(r.local_action, ARRAYSIZE(r.local_action), L"noop");
        copy_w(r.badge, ARRAYSIZE(r.badge), L"Bookmarks");
        r.score = 1000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        return;
    }

    if (total_len == 0) {
        LeaveCriticalSection(&s_lock);
        return;
    }

    wchar_t *combined = (wchar_t *)malloc((total_len + 1) * sizeof(wchar_t));
    if (!combined) {
        LeaveCriticalSection(&s_lock);
        return;
    }
    size_t off = 0;
    for (int i = 0; i < BM_CACHE_PROFILES; i++) {
        if (s_bm_cache[i].packed && s_bm_cache[i].packed_len > 0) {
            wmemcpy(combined + off, s_bm_cache[i].packed, s_bm_cache[i].packed_len);
            off += s_bm_cache[i].packed_len;
        }
    }
    combined[off] = L'\0';
    LeaveCriticalSection(&s_lock);

    enum { BM_TEXT_CAP = 32768, BM_META_CAP = MAX_PLUGIN_RESULTS * 3 };
    wchar_t *text_buf = (wchar_t *)malloc(BM_TEXT_CAP * sizeof(wchar_t));
    int32_t meta[BM_META_CAP] = {0};
    if (text_buf) {
        text_buf[0] = L'\0';
        const wchar_t *safe_arg = arg ? arg : L"";
        int32_t nrows = blaunch_bm_rank_packed(
            combined, off,
            safe_arg, wcslen(safe_arg),
            text_buf, BM_TEXT_CAP,
            meta, BM_META_CAP);
        unpack_p1_rows(text_buf, nrows, meta, plugin_idx, out, max_out, count);
        free(text_buf);
    }
    free(combined);
}

/* -------------------------------------------------------------------------- */
/* Scoped Windows Search file search (blaunch.files)                          */
/* -------------------------------------------------------------------------- */

static const GUID BL_IID_IDBInitialize =
    {0x0c733a8b, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const GUID BL_IID_IDBCreateSession =
    {0x0c733a5d, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const GUID BL_IID_IDBCreateCommand =
    {0x0c733a1d, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const GUID BL_IID_ICommandText =
    {0x0c733a27, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const GUID BL_IID_IRowset =
    {0x0c733a7c, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const GUID BL_IID_IAccessor =
    {0x0c733a8c, 0x2a1c, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
static const GUID BL_DBGUID_DEFAULT =
    {0xc8b521fb, 0x5cf3, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};

typedef struct {
    wchar_t name[256];
    DBSTATUS name_status;
    wchar_t path[512];
    DBSTATUS path_status;
    wchar_t folder[512];
    DBSTATUS folder_status;
    uint64_t size;
    DBSTATUS size_status;
    wchar_t type_text[128];
    DBSTATUS type_status;
} FileSearchRow;

static bool wsearch_service_running(void) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, L"WSearch", SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    SERVICE_STATUS st;
    memset(&st, 0, sizeof(st));
    bool running = QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING;
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return running;
}

static void format_file_size_w(uint64_t bytes, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = L'\0';
    if (bytes == 0) return;
    if (bytes < 1024u) {
        fmt_w(out, cap, L"%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024u * 1024u) {
        fmt_w(out, cap, L"%llu KB", (unsigned long long)(bytes / 1024u));
    } else if (bytes < 1024u * 1024u * 1024u) {
        uint64_t mb10 = (bytes * 10u) / (1024u * 1024u);
        if (mb10 % 10u == 0) fmt_w(out, cap, L"%llu MB", (unsigned long long)(mb10 / 10u));
        else fmt_w(out, cap, L"%llu.%llu MB", (unsigned long long)(mb10 / 10u), (unsigned long long)(mb10 % 10u));
    } else {
        uint64_t gb10 = (bytes * 10u) / (1024u * 1024u * 1024u);
        if (gb10 % 10u == 0) fmt_w(out, cap, L"%llu GB", (unsigned long long)(gb10 / 10u));
        else fmt_w(out, cap, L"%llu.%llu GB", (unsigned long long)(gb10 / 10u), (unsigned long long)(gb10 % 10u));
    }
}

static void query_files_wsearch(int plugin_idx, const wchar_t *arg,
                                PluginResult *out, int max_out, int *count) {
    const wchar_t *q = arg ? arg : L"";
    while (*q == L' ' || *q == L'\t') q++;

    if (!wsearch_service_running()) {
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, ARRAYSIZE(r.title), L"Windows Search is not running");
        copy_w(r.subtitle, ARRAYSIZE(r.subtitle), L"Enter to open Indexing Options and enable Windows Search");
        copy_w(r.local_action, ARRAYSIZE(r.local_action), L"files_open_setup");
        copy_w(r.badge, ARRAYSIZE(r.badge), L"Files");
        r.score = 60000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        return;
    }

    if (!*q) {
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, ARRAYSIZE(r.title), L"Search indexed local files");
        copy_w(r.subtitle, ARRAYSIZE(r.subtitle), L"Type: file <name> (queries Windows Search, skips network shares)");
        copy_w(r.local_action, ARRAYSIZE(r.local_action), L"noop");
        copy_w(r.badge, ARRAYSIZE(r.badge), L"Files");
        r.score = 60000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);

        memset(&r, 0, sizeof(r));
        copy_w(r.title, ARRAYSIZE(r.title), L"Open Windows Indexing Options");
        copy_w(r.subtitle, ARRAYSIZE(r.subtitle), L"Choose which local folders are indexed by Windows Search");
        copy_w(r.local_action, ARRAYSIZE(r.local_action), L"files_open_setup");
        copy_w(r.badge, ARRAYSIZE(r.badge), L"Files");
        r.score = 59000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        return;
    }

    wchar_t sql[1024] = {0};
    uint32_t sql_len = blaunch_files_build_sql(q, wcslen(q), 24, sql, ARRAYSIZE(sql));
    if (sql_len == 0 || !sql[0]) return;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool did_coinit = SUCCEEDED(hr);

    CLSID clsid;
    if (FAILED(CLSIDFromProgID(L"Search.CollatorDSO.1", &clsid))) {
        if (did_coinit) CoUninitialize();
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, ARRAYSIZE(r.title), L"Windows Search provider unavailable");
        copy_w(r.subtitle, ARRAYSIZE(r.subtitle), L"Enter to open Indexing Options");
        copy_w(r.local_action, ARRAYSIZE(r.local_action), L"files_open_setup");
        copy_w(r.badge, ARRAYSIZE(r.badge), L"Files");
        r.score = 58000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        return;
    }

    IDBInitialize *db_init = NULL;
    IDBCreateSession *db_sess = NULL;
    IDBCreateCommand *db_cmd = NULL;
    ICommandText *cmd_text = NULL;
    IRowset *rowset = NULL;
    IAccessor *accessor = NULL;
    HACCESSOR hacc = DB_NULL_HACCESSOR;

    hr = CoCreateInstance(&clsid, NULL, CLSCTX_INPROC_SERVER, &BL_IID_IDBInitialize, (void **)&db_init);
    if (SUCCEEDED(hr)) hr = IDBInitialize_Initialize(db_init);
    if (SUCCEEDED(hr)) hr = IDBInitialize_QueryInterface(db_init, &BL_IID_IDBCreateSession, (void **)&db_sess);
    if (SUCCEEDED(hr)) hr = IDBCreateSession_CreateSession(db_sess, NULL, &BL_IID_IDBCreateCommand, (IUnknown **)&db_cmd);
    if (SUCCEEDED(hr)) hr = IDBCreateCommand_CreateCommand(db_cmd, NULL, &BL_IID_ICommandText, (IUnknown **)&cmd_text);
    if (SUCCEEDED(hr)) hr = ICommandText_SetCommandText(cmd_text, &BL_DBGUID_DEFAULT, sql);
    if (SUCCEEDED(hr)) {
        DBROWCOUNT affected = 0;
        hr = ICommandText_Execute(cmd_text, NULL, &BL_IID_IRowset, NULL, &affected, (IUnknown **)&rowset);
    }
    if (SUCCEEDED(hr) && rowset) {
        hr = IRowset_QueryInterface(rowset, &BL_IID_IAccessor, (void **)&accessor);
    }
    if (SUCCEEDED(hr) && accessor) {
        DBBINDING binds[5];
        memset(binds, 0, sizeof(binds));

        binds[0].iOrdinal = 1;
        binds[0].obValue = offsetof(FileSearchRow, name);
        binds[0].obStatus = offsetof(FileSearchRow, name_status);
        binds[0].cbMaxLen = sizeof(((FileSearchRow *)0)->name);
        binds[0].dwPart = DBPART_VALUE | DBPART_STATUS;
        binds[0].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binds[0].wType = DBTYPE_WSTR;

        binds[1].iOrdinal = 2;
        binds[1].obValue = offsetof(FileSearchRow, path);
        binds[1].obStatus = offsetof(FileSearchRow, path_status);
        binds[1].cbMaxLen = sizeof(((FileSearchRow *)0)->path);
        binds[1].dwPart = DBPART_VALUE | DBPART_STATUS;
        binds[1].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binds[1].wType = DBTYPE_WSTR;

        binds[2].iOrdinal = 3;
        binds[2].obValue = offsetof(FileSearchRow, folder);
        binds[2].obStatus = offsetof(FileSearchRow, folder_status);
        binds[2].cbMaxLen = sizeof(((FileSearchRow *)0)->folder);
        binds[2].dwPart = DBPART_VALUE | DBPART_STATUS;
        binds[2].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binds[2].wType = DBTYPE_WSTR;

        binds[3].iOrdinal = 4;
        binds[3].obValue = offsetof(FileSearchRow, size);
        binds[3].obStatus = offsetof(FileSearchRow, size_status);
        binds[3].cbMaxLen = sizeof(((FileSearchRow *)0)->size);
        binds[3].dwPart = DBPART_VALUE | DBPART_STATUS;
        binds[3].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binds[3].wType = DBTYPE_UI8;

        binds[4].iOrdinal = 5;
        binds[4].obValue = offsetof(FileSearchRow, type_text);
        binds[4].obStatus = offsetof(FileSearchRow, type_status);
        binds[4].cbMaxLen = sizeof(((FileSearchRow *)0)->type_text);
        binds[4].dwPart = DBPART_VALUE | DBPART_STATUS;
        binds[4].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binds[4].wType = DBTYPE_WSTR;

        DBBINDSTATUS bstat[5] = {0};
        hr = IAccessor_CreateAccessor(accessor, DBACCESSOR_ROWDATA, 5, binds,
                                      sizeof(FileSearchRow), &hacc, bstat);
    }

    int emitted = 0;
    if (SUCCEEDED(hr) && rowset && accessor && hacc != DB_NULL_HACCESSOR) {
        HROW hrows[16];
        for (int batch = 0; batch < 2 && *count < max_out && emitted < 24; batch++) {
            HROW *prows = hrows;
            DBCOUNTITEM got = 0;
            HRESULT rh = IRowset_GetNextRows(rowset, DB_NULL_HCHAPTER, 0, 16, &got, &prows);
            if (FAILED(rh) || got == 0) break;
            for (DBCOUNTITEM i = 0; i < got && *count < max_out && emitted < 24; i++) {
                FileSearchRow fr;
                memset(&fr, 0, sizeof(fr));
                if (FAILED(IRowset_GetData(rowset, prows[i], hacc, &fr))) continue;
                if (fr.path_status != DBSTATUS_S_OK || !fr.path[0]) continue;
                /* Reject UNC/network shares and drop stale/deleted index entries. */
                if (!blaunch_files_is_local_path(fr.path, wcslen(fr.path))) continue;
                if (GetFileAttributesW(fr.path) == INVALID_FILE_ATTRIBUTES) continue;

                const wchar_t *name = (fr.name_status == DBSTATUS_S_OK && fr.name[0]) ? fr.name : fr.path;
                const wchar_t *folder = (fr.folder_status == DBSTATUS_S_OK) ? fr.folder : L"";
                const wchar_t *ty = (fr.type_status == DBSTATUS_S_OK) ? fr.type_text : L"";
                uint64_t fsz = (fr.size_status == DBSTATUS_S_OK) ? fr.size : 0;

                wchar_t sz_str[48] = {0};
                format_file_size_w(fsz, sz_str, ARRAYSIZE(sz_str));

                wchar_t sub[512] = {0};
                size_t sp = 0;
                if (folder[0]) append_w(sub, ARRAYSIZE(sub), &sp, folder);
                if (sz_str[0]) {
                    if (sp > 0) append_w(sub, ARRAYSIZE(sub), &sp, L" \x00B7 ");
                    append_w(sub, ARRAYSIZE(sub), &sp, sz_str);
                }
                if (ty[0]) {
                    if (sp > 0) append_w(sub, ARRAYSIZE(sub), &sp, L" \x00B7 ");
                    append_w(sub, ARRAYSIZE(sub), &sp, ty);
                }

                PluginResult r;
                memset(&r, 0, sizeof(r));
                copy_w(r.title, ARRAYSIZE(r.title), name);
                copy_w(r.subtitle, ARRAYSIZE(r.subtitle), sub[0] ? sub : fr.path);
                copy_w(r.local_action, ARRAYSIZE(r.local_action), L"open_file");
                copy_w(r.local_arg, ARRAYSIZE(r.local_arg), fr.path);
                copy_w(r.context_data, ARRAYSIZE(r.context_data), fr.path);
                copy_w(r.badge, ARRAYSIZE(r.badge), L"File");
                r.score = 52000 - emitted * 20;
                r.plugin_idx = plugin_idx;
                push_result(out, max_out, count, &r);
                emitted++;
            }
            IRowset_ReleaseRows(rowset, got, prows, NULL, NULL, NULL);
        }
    }

    if (accessor && hacc != DB_NULL_HACCESSOR) IAccessor_ReleaseAccessor(accessor, hacc, NULL);
    if (accessor) IAccessor_Release(accessor);
    if (rowset) IRowset_Release(rowset);
    if (cmd_text) ICommandText_Release(cmd_text);
    if (db_cmd) IDBCreateCommand_Release(db_cmd);
    if (db_sess) IDBCreateSession_Release(db_sess);
    if (db_init) {
        IDBInitialize_Uninitialize(db_init);
        IDBInitialize_Release(db_init);
    }
    if (did_coinit) CoUninitialize();
}

bool plugins_query_sync(const wchar_t *raw_query, const wchar_t *fold_query,
                        uint32_t query_gen,
                        PluginResult *out_results, int max_out, int *out_count,
                        bool *out_exclusive) {
    (void)fold_query;
    (void)query_gen;
    if (out_count) *out_count = 0;
    if (out_exclusive) *out_exclusive = false;
    if (!raw_query || !out_results || max_out <= 0) return false;

    ensure_lock();
    int count = 0;
    bool exclusive = false;

    EnterCriticalSection(&s_lock);
    PluginInfo snap[MAX_PLUGINS];
    int n = s_plugin_count;
    memcpy(snap, s_plugins, (size_t)n * sizeof(PluginInfo));
    LeaveCriticalSection(&s_lock);

    /* '?' plugin indicator: list all enabled 1P and 3P plugins with optional filter */
    const wchar_t *qtrim = raw_query;
    while (*qtrim == L' ' || *qtrim == L'\t') qtrim++;
    if (qtrim[0] == L'?') {
        const wchar_t *flt = qtrim + 1;
        while (*flt == L' ' || *flt == L'\t') flt++;
        wchar_t *ffold = (*flt) ? fold_text(flt) : NULL;
        size_t flen = ffold ? wcslen(ffold) : 0;

        for (int i = 0; i < n && count < max_out; i++) {
            if (!snap[i].enabled) continue;
            bool is_wild = (!snap[i].action_keyword[0] || wcscmp(snap[i].action_keyword, L"*") == 0);
            int32_t score = (snap[i].kind == PLUGIN_KIND_FIRST_PARTY) ? (60000 - i * 10) : (55000 - i * 10);
            if (ffold && flen > 0) {
                int32_t best = 0;
                wchar_t *nf = fold_text(snap[i].name);
                if (nf) {
                    int32_t s = blaunch_rank(ffold, flen, nf, wcslen(nf));
                    if (s > best) best = s;
                    free(nf);
                }
                wchar_t *kf = fold_text(snap[i].action_keyword);
                if (kf) {
                    int32_t s = blaunch_rank(ffold, flen, kf, wcslen(kf));
                    if (s > best) best = s;
                    free(kf);
                }
                wchar_t *df = fold_text(snap[i].description);
                if (df) {
                    int32_t s = blaunch_rank(ffold, flen, df, wcslen(df));
                    if (s > best) best = s;
                    free(df);
                }
                if (best <= 0) continue;
                score = best + ((snap[i].kind == PLUGIN_KIND_FIRST_PARTY) ? 500 : 0);
            }

            PluginResult r;
            memset(&r, 0, sizeof(r));
            copy_w(r.title, 256, snap[i].name);
            if (is_wild) {
                if (snap[i].description[0]) {
                    fmt_w(r.subtitle, 512, L"Global (*) \x00B7 %ls", snap[i].description);
                } else {
                    copy_w(r.subtitle, 512, L"Global (*)");
                }
                r.autocomplete[0] = L'\0';
                copy_w(r.local_action, 64, L"noop");
                r.local_arg[0] = L'\0';
            } else {
                if (snap[i].description[0]) {
                    fmt_w(r.subtitle, 512, L"%ls \x00B7 %ls", snap[i].action_keyword, snap[i].description);
                } else {
                    copy_w(r.subtitle, 512, snap[i].action_keyword);
                }
                fmt_w(r.autocomplete, 256, L"%ls ", snap[i].action_keyword);
                copy_w(r.local_action, 64, L"change_query");
                fmt_w(r.local_arg, 1024, L"%ls ", snap[i].action_keyword);
            }
            copy_w(r.badge, 32, (snap[i].kind == PLUGIN_KIND_FIRST_PARTY) ? L"1P" : L"3P");
            r.score = score;
            r.plugin_idx = i;
            push_result(out_results, max_out, &count, &r);
        }
        free(ffold);
        if (out_count) *out_count = count;
        if (out_exclusive) *out_exclusive = true;
        return true;
    }

    /* First check explicit action-keyword matches on enabled plugins */
    int calc_idx = -1;
    bool calc_handled = false;

    for (int i = 0; i < n; i++) {
        if (!snap[i].enabled) continue;
        if (wcscmp(snap[i].id, L"blaunch.calc") == 0) calc_idx = i;

        const wchar_t *kw = snap[i].action_keyword;
        if (!kw[0] || wcscmp(kw, L"*") == 0) continue;

        const wchar_t *arg = NULL;
        if (!match_keyword_arg(raw_query, kw, &arg)) continue;

        if (snap[i].kind == PLUGIN_KIND_FIRST_PARTY) {
            exclusive = true;
            if (wcscmp(snap[i].id, L"blaunch.calc") == 0) {
                calc_handled = true;
                query_blood_p1(i, L"blaunch.calc", arg, false, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.web") == 0) {
                query_blood_p1_with_seed(i, L"blaunch.web", arg, false,
                                         (uint64_t)(uint32_t)g_settings.search_engine,
                                         out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.sys") == 0) {
                query_blood_p1(i, L"blaunch.sys", arg, false, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.win") == 0) {
                query_win(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.clip") == 0) {
                query_clip(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.self") == 0) {
                query_self(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.bookmarks") == 0) {
                query_bookmarks_cached(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.files") == 0) {
                query_files_wsearch(i, arg, out_results, max_out, &count);
            } else if (is_blood_p1_id(snap[i].id, NULL)) {
                query_blood_p1(i, snap[i].id, arg, false, out_results, max_out, &count);
            }
        } else if (snap[i].supported_runtime) {
            exclusive = true;
        }
    }

    /* Global calculator when enabled and no explicit keyword claimed the query */
    if (!exclusive && !calc_handled && calc_idx >= 0 && g_settings.calc_global) {
        query_blood_p1(calc_idx, L"blaunch.calc", raw_query, true, out_results, max_out, &count);
    }

    /* Global smart triggers for pure-Blood 1P plugins (e.g. #hex, 100 km to mi, :fire) */
    if (!exclusive) {
        for (int i = 0; i < n && count < max_out; i++) {
            if (!snap[i].enabled || snap[i].kind != PLUGIN_KIND_FIRST_PARTY) continue;
            bool supports_global = false;
            if (is_blood_p1_id(snap[i].id, &supports_global) && supports_global) {
                query_blood_p1(i, snap[i].id, raw_query, true, out_results, max_out, &count);
            }
        }
    }

    if (out_count) *out_count = count;
    if (out_exclusive) *out_exclusive = exclusive;
    return exclusive;
}

/* -------------------------------------------------------------------------- */
/* Third-party (3P) JSON-RPC stdio runner (delegates to Blood std.sys.IoChild)*/
/* -------------------------------------------------------------------------- */

static void append_nul_arg_u8(char *buf, size_t cap, size_t *pos, const wchar_t *arg) {
    if (!buf || !pos || !arg || *pos >= cap) return;
    int ulen = 0;
    char *u = wide_to_utf8(arg, &ulen);
    if (!u) return;
    size_t n = (size_t)(ulen > 0 ? ulen : 0);
    if (*pos + n + 1 <= cap) {
        if (n > 0) memcpy(buf + *pos, u, n);
        buf[*pos + n] = '\0';
        *pos += n + 1;
    }
    free(u);
}

static bool build_plugin_spec(const PluginInfo *p, wchar_t *program, size_t prog_cap,
                              char *args_nul_u8, size_t args_cap, size_t *out_args_len) {
    if (!p || !program || prog_cap == 0 || !p->execute_file[0]) return false;
    if (out_args_len) *out_args_len = 0;
    wchar_t full_exec[1024];
    if (PathIsRelativeW(p->execute_file)) {
        join_path(full_exec, 1024, p->dir, p->execute_file);
    } else {
        copy_w(full_exec, 1024, p->execute_file);
    }
    if (!file_exists(full_exec)) return false;

    size_t pos = 0;
    wchar_t runner[MAX_PATH];

    switch (p->lang) {
    case PLUGIN_LANG_EXECUTABLE:
        copy_w(program, prog_cap, full_exec);
        if (out_args_len) *out_args_len = pos;
        return true;
    case PLUGIN_LANG_PYTHON:
        if (exe_on_path(L"python.exe", runner, MAX_PATH)) {
            copy_w(program, prog_cap, runner);
        } else if (exe_on_path(L"py.exe", runner, MAX_PATH)) {
            copy_w(program, prog_cap, runner);
            append_nul_arg_u8(args_nul_u8, args_cap, &pos, L"-3");
        } else {
            return false;
        }
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, full_exec);
        if (out_args_len) *out_args_len = pos;
        return true;
    case PLUGIN_LANG_NODE:
        if (!exe_on_path(L"node.exe", runner, MAX_PATH)) return false;
        copy_w(program, prog_cap, runner);
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, full_exec);
        if (out_args_len) *out_args_len = pos;
        return true;
    case PLUGIN_LANG_POWERSHELL:
        if (!exe_on_path(L"powershell.exe", runner, MAX_PATH)) return false;
        copy_w(program, prog_cap, runner);
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, L"-NoProfile");
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, L"-ExecutionPolicy");
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, L"Bypass");
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, L"-File");
        append_nul_arg_u8(args_nul_u8, args_cap, &pos, full_exec);
        if (out_args_len) *out_args_len = pos;
        return true;
    default:
        return false;
    }
}

/* Executes a single-shot JSON-RPC call over stdin/stdout via Blood std.sys.IoChild. */
static wchar_t *run_jsonrpc_stdio(const PluginInfo *p, const wchar_t *request_json,
                                  DWORD timeout_ms, uint32_t cancel_gen, bool check_gen) {
    wchar_t program[1024];
    char args_nul[2048];
    size_t args_len = 0;
    if (!build_plugin_spec(p, program, ARRAYSIZE(program), args_nul, sizeof(args_nul), &args_len)) {
        return NULL;
    }
    int prog_len = 0;
    char *prog_u8 = wide_to_utf8(program, &prog_len);
    if (!prog_u8 || prog_len <= 0) { free(prog_u8); return NULL; }

    int cwd_len = 0;
    char *cwd_u8 = p->dir[0] ? wide_to_utf8(p->dir, &cwd_len) : NULL;
    int req_len = 0;
    char *req_u8 = request_json ? wide_to_utf8(request_json, &req_len) : NULL;

    char *out_buf = (char *)malloc(PLUGIN_MAX_STDOUT_BYTES);
    wchar_t *wres = NULL;
    if (out_buf) {
        int32_t got = blaunch_run_plugin_stdio(
            (const uint8_t *)prog_u8, (size_t)prog_len,
            (const uint8_t *)args_nul, args_len,
            (const uint8_t *)(cwd_u8 ? cwd_u8 : ""), (size_t)(cwd_len > 0 ? cwd_len : 0),
            (const uint8_t *)(req_u8 ? req_u8 : ""), (size_t)(req_len > 0 ? req_len : 0),
            (uint32_t)timeout_ms, (uint32_t)(PLUGIN_MAX_STDOUT_BYTES - 1),
            cancel_gen, check_gen ? 1 : 0,
            (const int32_t *)&s_shutdown, (const int32_t *)&s_latest_gen,
            (uint8_t *)out_buf, (size_t)PLUGIN_MAX_STDOUT_BYTES);
        if (got > 0) {
            out_buf[got] = '\0';
            wres = utf8_to_wide(out_buf, got);
        }
        free(out_buf);
    }
    free(req_u8);
    free(cwd_u8);
    free(prog_u8);
    return wres;
}

/* JSON-RPC response parsing via Blood std.json.Cursor (src/plugins/json_manifest.blood). */
static void parse_rpc_results(const wchar_t *resp_text, int plugin_idx,
                              PluginResult *out, int max_out, int *count) {
    if (!resp_text || !resp_text[0] || *count >= max_out) return;
    int resp_len = 0;
    char *resp_u8 = wide_to_utf8(resp_text, &resp_len);
    if (!resp_u8 || resp_len <= 0) { free(resp_u8); return; }

    int n = blaunch_rpc_result_count((const uint8_t *)resp_u8, (size_t)resp_len);
    for (int i = 0; i < n && *count < max_out; i++) {
        PluginResult r;
        memset(&r, 0, sizeof(r));
        int32_t meta[2] = {40000 - i, 0};
        if (!blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 0, r.title, 256, meta, 2)) continue;
        if (!r.title[0]) continue;
        blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 1, r.subtitle, 512, meta, 2);
        blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 2, r.autocomplete, 256, meta, 2);
        blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 3, r.context_data, 512, meta, 2);
        blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 4, r.rpc_method, 128, meta, 2);
        blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 5, r.rpc_params, 1024, meta, 2);
        if (!r.rpc_params[0]) copy_w(r.rpc_params, 1024, L"[]");
        copy_w(r.badge, 32, L"3P");
        r.score = meta[0];
        r.dont_hide = meta[1] != 0;
        r.plugin_idx = plugin_idx;
        out[(*count)++] = r;
    }
    free(resp_u8);
}

static DWORD WINAPI async_query_worker(LPVOID lp) {
    (void)lp;
    for (;;) {
        uint32_t my_gen = 0;
        ULONGLONG queued_at = 0;
        wchar_t query[MAX_QUERY + 4];
        PluginInfo snap[MAX_PLUGINS];
        int n = 0;

        EnterCriticalSection(&s_lock);
        if (InterlockedCompareExchange(&s_shutdown, 0, 0) != 0 || !s_has_pending) {
            s_worker_running = false;
            LeaveCriticalSection(&s_lock);
            return 0;
        }
        my_gen = s_pending_gen;
        queued_at = s_pending_time_ms;
        copy_w(query, MAX_QUERY + 4, s_pending_query);
        s_has_pending = false;
        n = s_plugin_count;
        memcpy(snap, s_plugins, (size_t)n * sizeof(PluginInfo));
        LeaveCriticalSection(&s_lock);

        /* Trailing debounce for async 3P plugin queries only. */
        int delay_ms = blaunch_clamp_int(g_settings.query_delay_ms, 0, QUERY_DELAY_MAX);
        if (delay_ms > 0) {
            for (;;) {
                if (InterlockedCompareExchange(&s_shutdown, 0, 0) != 0) {
                    EnterCriticalSection(&s_lock);
                    s_worker_running = false;
                    LeaveCriticalSection(&s_lock);
                    return 0;
                }
                if ((uint32_t)InterlockedCompareExchange(&s_latest_gen, 0, 0) != my_gen) {
                    break;
                }
                ULONGLONG now = GetTickCount64();
                ULONGLONG elapsed = (now >= queued_at) ? (now - queued_at) : (ULONGLONG)delay_ms;
                if (elapsed >= (ULONGLONG)delay_ms) break;
                ULONGLONG rem = (ULONGLONG)delay_ms - elapsed;
                Sleep((DWORD)(rem > 10u ? 10u : rem));
            }
            if ((uint32_t)InterlockedCompareExchange(&s_latest_gen, 0, 0) != my_gen) {
                continue;
            }
        }
        if (InterlockedCompareExchange(&s_shutdown, 0, 0) != 0) {
            EnterCriticalSection(&s_lock);
            s_worker_running = false;
            LeaveCriticalSection(&s_lock);
            return 0;
        }
        if ((uint32_t)InterlockedCompareExchange(&s_latest_gen, 0, 0) != my_gen || !query[0]) {
            continue;
        }

        /* Determine if an explicit 3P keyword claimed this query */
        bool has_explicit_3p = false;
        for (int i = 0; i < n; i++) {
            if (!snap[i].enabled || snap[i].kind != PLUGIN_KIND_THIRD_PARTY || !snap[i].supported_runtime) {
                continue;
            }
            if (snap[i].action_keyword[0] && wcscmp(snap[i].action_keyword, L"*") != 0) {
                const wchar_t *arg = NULL;
                if (match_keyword_arg(query, snap[i].action_keyword, &arg)) {
                    has_explicit_3p = true;
                    break;
                }
            }
        }

        PluginResult results[MAX_PLUGIN_RESULTS];
        int rcount = 0;

        for (int i = 0; i < n && rcount < MAX_PLUGIN_RESULTS; i++) {
            if (InterlockedCompareExchange(&s_shutdown, 0, 0) != 0) break;
            if ((uint32_t)InterlockedCompareExchange(&s_latest_gen, 0, 0) != my_gen) break;
            if (!snap[i].enabled || snap[i].kind != PLUGIN_KIND_THIRD_PARTY || !snap[i].supported_runtime) {
                continue;
            }
            const wchar_t *arg = NULL;
            bool is_wild = (!snap[i].action_keyword[0] || wcscmp(snap[i].action_keyword, L"*") == 0);
            if (has_explicit_3p && is_wild) continue;
            if (!match_keyword_arg(query, snap[i].action_keyword, &arg)) continue;

            int arg_len = 0;
            char *arg_u8 = wide_to_utf8(arg ? arg : L"", &arg_len);
            char req_u8[2048] = {0};
            uint32_t rn = blaunch_encode_rpc_request((const uint8_t *)"query", 5,
                                                     (const uint8_t *)(arg_u8 ? arg_u8 : ""),
                                                     (size_t)(arg_u8 ? arg_len : 0),
                                                     (uint8_t *)req_u8, sizeof(req_u8));
            free(arg_u8);
            wchar_t *req = rn > 0 ? utf8_to_wide(req_u8, (int)rn) : NULL;
            wchar_t *resp = req ? run_jsonrpc_stdio(&snap[i], req, PLUGIN_QUERY_TIMEOUT_MS, my_gen, true) : NULL;
            free(req);
            if (resp) {
                parse_rpc_results(resp, i, results, MAX_PLUGIN_RESULTS, &rcount);
                free(resp);
            }
        }

        EnterCriticalSection(&s_lock);
        bool publish = (InterlockedCompareExchange(&s_shutdown, 0, 0) == 0 &&
                        (uint32_t)InterlockedCompareExchange(&s_latest_gen, 0, 0) == my_gen);
        HWND wnd = NULL;
        if (publish) {
            s_async_gen = my_gen;
            s_async_count = rcount;
            if (rcount > 0) {
                memcpy(s_async_results, results, (size_t)rcount * sizeof(PluginResult));
            }
            wnd = s_notify_wnd;
        }
        LeaveCriticalSection(&s_lock);

        if (publish && wnd && IsWindow(wnd)) {
            PostMessageW(wnd, PLUGIN_RESULTS_READY, (WPARAM)my_gen, 0);
        }
    }
}

bool plugins_query_async(const wchar_t *raw_query, uint32_t query_gen) {
    if (!raw_query) return false;
    ensure_lock();
    if (InterlockedCompareExchange(&s_shutdown, 0, 0) != 0) return false;
    InterlockedExchange(&s_latest_gen, (LONG)query_gen);

    /* Empty/whitespace or '?' plugin indicator is handled purely synchronously */
    const wchar_t *qtrim = raw_query;
    while (*qtrim == L' ' || *qtrim == L'\t') qtrim++;
    if (!qtrim[0] || qtrim[0] == L'?') {
        EnterCriticalSection(&s_lock);
        s_has_pending = false;
        s_pending_gen = 0;
        s_pending_query[0] = L'\0';
        s_async_gen = 0;
        s_async_count = 0;
        LeaveCriticalSection(&s_lock);
        return false;
    }

    /* Quick check whether any enabled supported 3P plugin could match, and
     * avoid firing wildcard 3P plugins when an explicit 1P keyword owns the query. */
    bool any_eligible = false;
    bool has_explicit_1p = false;
    bool has_explicit_3p = false;
    EnterCriticalSection(&s_lock);
    for (int i = 0; i < s_plugin_count; i++) {
        if (!s_plugins[i].enabled) continue;
        const wchar_t *kw = s_plugins[i].action_keyword;
        bool is_wild = (!kw[0] || wcscmp(kw, L"*") == 0);
        const wchar_t *arg = NULL;
        if (!match_keyword_arg(raw_query, kw, &arg)) continue;
        if (s_plugins[i].kind == PLUGIN_KIND_FIRST_PARTY) {
            if (!is_wild) has_explicit_1p = true;
        } else if (s_plugins[i].supported_runtime) {
            any_eligible = true;
            if (!is_wild) has_explicit_3p = true;
        }
    }
    if (!any_eligible || (has_explicit_1p && !has_explicit_3p)) {
        s_has_pending = false;
        s_pending_gen = 0;
        s_pending_query[0] = L'\0';
        s_async_gen = 0;
        s_async_count = 0;
        LeaveCriticalSection(&s_lock);
        return false;
    }

    s_pending_gen = query_gen;
    s_pending_time_ms = GetTickCount64();
    copy_w(s_pending_query, MAX_QUERY + 4, raw_query);
    s_has_pending = true;
    bool launched = true;
    if (!s_worker_running) {
        if (s_worker_thread) {
            CloseHandle(s_worker_thread);
            s_worker_thread = NULL;
        }
        s_worker_running = true;
        s_worker_thread = CreateThread(NULL, 0, async_query_worker, NULL, 0, NULL);
        if (!s_worker_thread) {
            s_worker_running = false;
            s_has_pending = false;
            s_pending_gen = 0;
            s_pending_query[0] = L'\0';
            launched = false;
        }
    }
    LeaveCriticalSection(&s_lock);
    return launched;
}

void plugins_cancel_async(uint32_t query_gen) {
    ensure_lock();
    InterlockedExchange(&s_latest_gen, (LONG)query_gen);
    EnterCriticalSection(&s_lock);
    s_has_pending = false;
    s_pending_gen = 0;
    s_pending_query[0] = L'\0';
    s_async_gen = 0;
    s_async_count = 0;
    LeaveCriticalSection(&s_lock);
}

int plugins_take_async_results(uint32_t query_gen, PluginResult *out_results, int max_out) {
    if (!out_results || max_out <= 0) return 0;
    ensure_lock();
    int n = 0;
    EnterCriticalSection(&s_lock);
    if (s_async_gen == query_gen && s_async_count > 0) {
        n = s_async_count;
        if (n > max_out) n = max_out;
        memcpy(out_results, s_async_results, (size_t)n * sizeof(PluginResult));
        s_async_count = 0;
    }
    LeaveCriticalSection(&s_lock);
    return n;
}

/* -------------------------------------------------------------------------- */
/* Execution & context menus                                                  */
/* -------------------------------------------------------------------------- */

static bool do_suspend_sleep(void) {
    typedef BOOLEAN (WINAPI *SetSuspendStateFn)(BOOLEAN, BOOLEAN, BOOLEAN);
    HMODULE mod = LoadLibraryW(L"powrprof.dll");
    if (mod) {
        SetSuspendStateFn fn = (SetSuspendStateFn)GetProcAddress(mod, "SetSuspendState");
        if (fn) {
            BOOLEAN ok = fn(FALSE, TRUE, FALSE);
            FreeLibrary(mod);
            return ok != FALSE;
        }
        FreeLibrary(mod);
    }
    ShellExecuteW(NULL, L"open", L"rundll32.exe", L"powrprof.dll,SetSuspendState 0,1,0", NULL, SW_HIDE);
    return true;
}

static bool confirm_action(const wchar_t *msg) {
    // Win32 shim: themed confirmation modal requires Win32 HWND owner dialog.
    HWND owner = s_notify_wnd ? s_notify_wnd : g_window;
    return confirm_modal(owner, L"Confirm System Action", msg, L"Continue", true);
}

static bool handle_host_rpc_action(const wchar_t *method, const wchar_t *params_json, bool *out_dont_hide) {
    if (!method || !method[0]) return false;
    bool is_open_url = (_wcsicmp(method, L"Flow.Launcher.OpenUrl") == 0 ||
                        _wcsicmp(method, L"BLaunch.OpenUrl") == 0 ||
                        _wcsicmp(method, L"openUrl") == 0);
    bool is_copy = (_wcsicmp(method, L"Flow.Launcher.CopyToClipboard") == 0 ||
                    _wcsicmp(method, L"copy") == 0);
    bool is_shell = (_wcsicmp(method, L"Flow.Launcher.ShellRun") == 0 ||
                     _wcsicmp(method, L"shellRun") == 0);
    bool is_change_q = (_wcsicmp(method, L"Flow.Launcher.ChangeQuery") == 0 ||
                        _wcsicmp(method, L"changeQuery") == 0);
    bool is_requery = (_wcsicmp(method, L"Flow.Launcher.ReQuery") == 0 ||
                       _wcsicmp(method, L"reQuery") == 0);
    bool is_show_msg = (_wcsicmp(method, L"Flow.Launcher.ShowMsg") == 0 ||
                        _wcsicmp(method, L"showMsg") == 0);
    bool is_settings = (_wcsicmp(method, L"Flow.Launcher.OpenSettingDialog") == 0);

    if (!is_open_url && !is_copy && !is_shell && !is_change_q &&
        !is_requery && !is_show_msg && !is_settings) {
        return false;
    }

    wchar_t arg0[1024] = {0}, arg1[1024] = {0};
    int32_t bool1_i = 0;
    if (params_json && params_json[0]) {
        int plen = 0;
        char *pu8 = wide_to_utf8(params_json, &plen);
        if (pu8 && plen > 0) {
            blaunch_parse_host_rpc_params((const uint8_t *)pu8, (size_t)plen, arg0, 1024, arg1, 1024, &bool1_i, 1);
        }
        free(pu8);
    }
    bool bool1 = bool1_i != 0;

    if (is_open_url && arg0[0]) {
        ShellExecuteW(NULL, L"open", arg0, NULL, NULL, SW_SHOWNORMAL);
    } else if (is_copy && arg0[0]) {
        if (copy_text_to_clipboard(arg0)) {
            show_toast(L"Copied to clipboard", false);
        }
    } else if (is_shell && arg0[0]) {
        launch_command_target(arg0, arg1, false);
    } else if (is_change_q) {
        set_palette_query(arg0, bool1);
        if (out_dont_hide) *out_dont_hide = true;
    } else if (is_requery) {
        rebuild_hits();
        if (out_dont_hide) *out_dont_hide = true;
    } else if (is_show_msg) {
        notify(arg1[0] ? arg1 : arg0);
    } else if (is_settings) {
        open_palette_settings(SET_TAB_PLUGINS);
    }

    return true;
}

static bool invoke_action(int plugin_idx, const wchar_t *local_action, const wchar_t *local_arg,
                          HWND target_hwnd, const wchar_t *rpc_method, const wchar_t *rpc_params,
                          bool res_dont_hide, bool *out_dont_hide) {
    if (out_dont_hide) *out_dont_hide = res_dont_hide;

    if (local_action && local_action[0]) {
        if (wcscmp(local_action, L"noop") == 0) {
            if (out_dont_hide) *out_dont_hide = true;
            return true;
        }
        if (wcscmp(local_action, L"change_query") == 0) {
            set_palette_query(local_arg ? local_arg : L"", false);
            if (out_dont_hide) *out_dont_hide = true;
            return true;
        }
        if (wcscmp(local_action, L"calc_copy") == 0 || wcscmp(local_action, L"clip_copy") == 0) {
            bool ok = copy_text_to_clipboard(local_arg ? local_arg : L"");
            if (ok) show_toast(L"Copied to clipboard", false);
            return ok;
        }
        if (wcscmp(local_action, L"clip_xform") == 0) {
            wchar_t *clip = read_text_from_clipboard();
            if (!clip) return false;
            wchar_t *x = transform_clipboard_text(clip, local_arg);
            free(clip);
            if (!x) return false;
            bool ok = copy_text_to_clipboard(x);
            free(x);
            if (ok) show_toast(L"Copied to clipboard", false);
            return ok;
        }
        if (wcscmp(local_action, L"open_url") == 0) {
            if (!local_arg || !local_arg[0]) return false;
            ShellExecuteW(NULL, L"open", local_arg, NULL, NULL, SW_SHOWNORMAL);
            return true;
        }
        if (wcscmp(local_action, L"open_file") == 0) {
            if (!local_arg || !local_arg[0]) return false;
            ShellExecuteW(NULL, L"open", local_arg, NULL, NULL, SW_SHOWNORMAL);
            return true;
        }
        if (wcscmp(local_action, L"open_containing_folder") == 0) {
            if (!local_arg || !local_arg[0]) return false;
            wchar_t sel_arg[1060];
            fmt_w(sel_arg, ARRAYSIZE(sel_arg), L"/select,\"%ls\"", local_arg);
            ShellExecuteW(NULL, L"open", L"explorer.exe", sel_arg, NULL, SW_SHOWNORMAL);
            return true;
        }
        if (wcscmp(local_action, L"files_open_setup") == 0) {
            ShellExecuteW(NULL, L"open", L"control.exe", L"srchadmin.dll", NULL, SW_SHOWNORMAL);
            return true;
        }
        if (wcscmp(local_action, L"sys_lock") == 0) {
            return LockWorkStation() != FALSE;
        }
        if (wcscmp(local_action, L"sys_sleep") == 0) {
            return do_suspend_sleep();
        }
        if (wcscmp(local_action, L"sys_restart") == 0) {
            if (!confirm_action(L"Restart your PC now?")) return false;
            ShellExecuteW(NULL, L"open", L"shutdown.exe", L"/r /t 0", NULL, SW_HIDE);
            return true;
        }
        if (wcscmp(local_action, L"sys_shutdown") == 0) {
            if (!confirm_action(L"Shut down your PC now?")) return false;
            ShellExecuteW(NULL, L"open", L"shutdown.exe", L"/s /t 0", NULL, SW_HIDE);
            return true;
        }
        if (wcscmp(local_action, L"sys_logoff") == 0) {
            if (!confirm_action(L"Sign out of Windows now?")) return false;
            ShellExecuteW(NULL, L"open", L"shutdown.exe", L"/l", NULL, SW_HIDE);
            return true;
        }
        if (wcscmp(local_action, L"sys_empty_bin") == 0) {
            if (!confirm_action(L"Permanently empty the Recycle Bin?")) return false;
            SHEmptyRecycleBinW(s_notify_wnd ? s_notify_wnd : g_window, NULL,
                               SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
            return true;
        }
        if (wcscmp(local_action, L"sys_toggle_theme") == 0) {
            ThemeId next = (g_theme && g_theme->is_dark) ? THEME_LIGHT : THEME_BLOOD;
            apply_theme(next);
            wchar_t err[256];
            save_settings(&g_settings, err, 256);
            return true;
        }
        if (wcscmp(local_action, L"sys_reload") == 0 || wcscmp(local_action, L"self_reload") == 0) {
            reload_config(false);
            reload_themes();
            plugins_reload();
            refresh_apps();
            return true;
        }
        if (wcscmp(local_action, L"sys_open_dir") == 0) {
            const wchar_t *dir = (local_arg && wcscmp(local_arg, L"plugins") == 0)
                                     ? s_plugins_dir
                                     : (s_config_dir[0] ? s_config_dir : g_config_dir);
            if (dir && dir[0]) {
                ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
                return true;
            }
            return false;
        }
        if (wcscmp(local_action, L"win_focus") == 0) {
            if (!target_hwnd || !IsWindow(target_hwnd)) return false;
            if (IsIconic(target_hwnd)) ShowWindow(target_hwnd, SW_RESTORE);
            BringWindowToTop(target_hwnd);
            SetForegroundWindow(target_hwnd);
            return true;
        }
        if (wcscmp(local_action, L"self_settings") == 0) {
            int tab = local_arg ? _wtoi(local_arg) : 0;
            open_palette_settings(tab);
            return true;
        }
        if (wcscmp(local_action, L"self_manager") == 0) {
            int tab = local_arg ? _wtoi(local_arg) : 0;
            open_palette_manager(tab);
            return true;
        }
        if (wcscmp(local_action, L"self_theme") == 0) {
            if (local_arg && apply_theme_by_key(local_arg)) {
                wchar_t err[256];
                save_settings(&g_settings, err, 256);
                return true;
            }
            return false;
        }
    }

    if (rpc_method && rpc_method[0]) {
        if (handle_host_rpc_action(rpc_method, rpc_params, out_dont_hide)) {
            return true;
        }
        ensure_lock();
        PluginInfo p;
        bool valid = false;
        EnterCriticalSection(&s_lock);
        if (plugin_idx >= 0 && plugin_idx < s_plugin_count &&
            s_plugins[plugin_idx].kind == PLUGIN_KIND_THIRD_PARTY &&
            s_plugins[plugin_idx].supported_runtime) {
            p = s_plugins[plugin_idx];
            valid = true;
        }
        LeaveCriticalSection(&s_lock);
        if (!valid) return false;

        wchar_t req[2048];
        fmt_w(req, 2048, L"{\"method\":\"%ls\",\"parameters\":%ls}",
              rpc_method, (rpc_params && rpc_params[0]) ? rpc_params : L"[]");

        wchar_t *resp = run_jsonrpc_stdio(&p, req, PLUGIN_ACTION_TIMEOUT_MS, 0, false);
        if (resp) free(resp);
        return true;
    }

    return false;
}

bool plugins_execute(const PluginResult *res, bool *out_dont_hide) {
    if (!res) return false;
    return invoke_action(res->plugin_idx, res->local_action, res->local_arg,
                         res->target_hwnd, res->rpc_method, res->rpc_params,
                         res->dont_hide, out_dont_hide);
}

int plugins_context_menu(const PluginResult *res, PluginContextAction *out_actions, int max_out) {
    if (!res || !out_actions || max_out <= 0) return 0;
    int count = 0;

    if (wcscmp(res->local_action, L"calc_copy") == 0) {
        PluginContextAction a;
        memset(&a, 0, sizeof(a));
        copy_w(a.title, 128, L"Copy Result");
        copy_w(a.local_action, 64, L"clip_copy");
        copy_w(a.local_arg, 1024, res->local_arg);
        out_actions[count++] = a;
        if (res->context_data[0] && count < max_out) {
            memset(&a, 0, sizeof(a));
            copy_w(a.title, 128, L"Copy Expression");
            copy_w(a.local_action, 64, L"clip_copy");
            copy_w(a.local_arg, 1024, res->context_data);
            out_actions[count++] = a;
        }
        return count;
    }
    if (wcscmp(res->local_action, L"clip_copy") == 0 && res->local_arg[0]) {
        PluginContextAction a;
        memset(&a, 0, sizeof(a));
        copy_w(a.title, 128, L"Copy Value");
        copy_w(a.local_action, 64, L"clip_copy");
        copy_w(a.local_arg, 1024, res->local_arg);
        out_actions[count++] = a;
        return count;
    }
    if (wcscmp(res->local_action, L"open_file") == 0) {
        PluginContextAction a;
        memset(&a, 0, sizeof(a));
        copy_w(a.title, 128, L"Open File");
        copy_w(a.local_action, 64, L"open_file");
        copy_w(a.local_arg, 1024, res->local_arg);
        out_actions[count++] = a;
        if (count < max_out) {
            memset(&a, 0, sizeof(a));
            copy_w(a.title, 128, L"Open Containing Folder");
            copy_w(a.local_action, 64, L"open_containing_folder");
            copy_w(a.local_arg, 1024, res->local_arg);
            out_actions[count++] = a;
        }
        if (count < max_out) {
            memset(&a, 0, sizeof(a));
            copy_w(a.title, 128, L"Copy Path");
            copy_w(a.local_action, 64, L"clip_copy");
            copy_w(a.local_arg, 1024, res->local_arg);
            out_actions[count++] = a;
        }
        return count;
    }
    if (wcscmp(res->local_action, L"open_url") == 0) {
        PluginContextAction a;
        memset(&a, 0, sizeof(a));
        copy_w(a.title, 128, L"Open in Browser");
        copy_w(a.local_action, 64, L"open_url");
        copy_w(a.local_arg, 1024, res->local_arg);
        out_actions[count++] = a;
        if (count < max_out) {
            memset(&a, 0, sizeof(a));
            copy_w(a.title, 128, L"Copy URL");
            copy_w(a.local_action, 64, L"clip_copy");
            copy_w(a.local_arg, 1024, res->local_arg);
            out_actions[count++] = a;
        }
        return count;
    }

    ensure_lock();
    PluginInfo p;
    bool is_3p = false;
    EnterCriticalSection(&s_lock);
    if (res->plugin_idx >= 0 && res->plugin_idx < s_plugin_count &&
        s_plugins[res->plugin_idx].kind == PLUGIN_KIND_THIRD_PARTY) {
        p = s_plugins[res->plugin_idx];
        is_3p = true;
    }
    LeaveCriticalSection(&s_lock);

    if (is_3p && p.supported_runtime) {
        wchar_t req[2048];
        fmt_w(req, 2048, L"{\"method\":\"context_menu\",\"parameters\":[%ls]}",
              res->context_data[0] ? res->context_data : L"null");

        wchar_t *resp = run_jsonrpc_stdio(&p, req, PLUGIN_ACTION_TIMEOUT_MS, 0, false);
        if (resp) {
            int resp_len = 0;
            char *resp_u8 = wide_to_utf8(resp, &resp_len);
            free(resp);
            if (resp_u8 && resp_len > 0) {
                int n = blaunch_rpc_result_count((const uint8_t *)resp_u8, (size_t)resp_len);
                for (int i = 0; i < n && count < max_out; i++) {
                    PluginContextAction a;
                    memset(&a, 0, sizeof(a));
                    int32_t meta[2] = {0, 0};
                    if (!blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 0, a.title, 128, meta, 2)) continue;
                    if (!a.title[0]) continue;
                    blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 4, a.rpc_method, 128, meta, 2);
                    blaunch_rpc_result_field((const uint8_t *)resp_u8, (size_t)resp_len, i, 5, a.rpc_params, 1024, meta, 2);
                    if (!a.rpc_params[0]) copy_w(a.rpc_params, 1024, L"[]");
                    a.dont_hide = meta[1] != 0;
                    out_actions[count++] = a;
                }
            }
            free(resp_u8);
        }
    }

    if (is_3p && count < max_out) {
        PluginContextAction a;
        memset(&a, 0, sizeof(a));
        copy_w(a.title, 128, L"Open Plugin Folder");
        copy_w(a.local_action, 64, L"open_url");
        copy_w(a.local_arg, 1024, p.dir);
        out_actions[count++] = a;
    }
    return count;
}

bool plugins_execute_context_action(const PluginResult *res, const PluginContextAction *act,
                                    bool *out_dont_hide) {
    if (!res || !act) return false;
    return invoke_action(res->plugin_idx, act->local_action, act->local_arg,
                         res->target_hwnd, act->rpc_method, act->rpc_params,
                         act->dont_hide, out_dont_hide);
}

/* -------------------------------------------------------------------------- */
/* 3P install / update / remove helpers                                       */
/* -------------------------------------------------------------------------- */

static bool run_powershell_cmd(const wchar_t *script, DWORD timeout_ms,
                               wchar_t *err, size_t err_cap) {
    wchar_t ps_exe[MAX_PATH];
    if (!exe_on_path(L"powershell.exe", ps_exe, MAX_PATH)) {
        fmt_err(err, err_cap, L"powershell.exe was not found on PATH.");
        return false;
    }
    wchar_t cmdline[4096];
    size_t pos = 0;
    cmdline[0] = L'\0';
    cmd_append_arg(cmdline, 4096, &pos, ps_exe);
    cmd_append_arg(cmdline, 4096, &pos, L"-NoProfile");
    cmd_append_arg(cmdline, 4096, &pos, L"-NonInteractive");
    cmd_append_arg(cmdline, 4096, &pos, L"-ExecutionPolicy");
    cmd_append_arg(cmdline, 4096, &pos, L"Bypass");
    cmd_append_arg(cmdline, 4096, &pos, L"-Command");
    cmd_append_arg(cmdline, 4096, &pos, script);

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE out_rd = NULL, out_wr = NULL;
    if (!CreatePipe(&out_rd, &out_wr, &sa, 0)) {
        fmt_err(err, err_cap, L"Failed to create process pipe.");
        return false;
    }
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = out_wr;
    si.hStdError = out_wr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                             NULL, NULL, &si, &pi);
    CloseHandle(out_wr);
    if (!ok) {
        CloseHandle(out_rd);
        fmt_err(err, err_cap, L"Failed to launch PowerShell helper.");
        return false;
    }

    char out_buf[2048];
    size_t out_len = 0;
    DWORD start = GetTickCount();
    bool timed_out = false;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(out_rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            char tmp[512];
            DWORD want = avail < sizeof(tmp) ? avail : (DWORD)sizeof(tmp);
            DWORD got = 0;
            if (ReadFile(out_rd, tmp, want, &got, NULL) && got > 0) {
                size_t room = sizeof(out_buf) - 1 - out_len;
                if (got > room) got = (DWORD)room;
                if (got > 0) {
                    memcpy(out_buf + out_len, tmp, got);
                    out_len += got;
                }
            }
        } else {
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
            if (GetTickCount() - start >= timeout_ms) {
                timed_out = true;
                TerminateProcess(pi.hProcess, 1);
                break;
            }
            Sleep(25);
        }
    }
    DWORD exit_code = 1;
    if (!timed_out) GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(out_rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (timed_out) {
        fmt_err(err, err_cap, L"Operation timed out.");
        return false;
    }
    if (exit_code != 0) {
        out_buf[out_len] = '\0';
        wchar_t *wmsg = utf8_to_wide(out_buf, (int)out_len);
        if (wmsg) {
            wchar_t *t = trim_w(wmsg);
            if (t[0]) {
                fmt_err(err, err_cap, L"%ls", t);
            } else {
                fmt_err(err, err_cap, L"PowerShell helper failed (exit %lu).", (unsigned long)exit_code);
            }
            free(wmsg);
        } else {
            fmt_err(err, err_cap, L"PowerShell helper failed (exit %lu).", (unsigned long)exit_code);
        }
        return false;
    }
    return true;
}

static bool find_plugin_manifest_root(const wchar_t *base_dir, wchar_t *out_root, size_t cap) {
    if (!base_dir || !base_dir[0] || !out_root || cap == 0) return false;
    int bl = 0;
    char *b_u8 = wide_to_utf8(base_dir, &bl);
    if (!b_u8 || bl <= 0) { free(b_u8); return false; }
    char root_u8[2048] = {0};
    int32_t ok = blaunch_find_plugin_manifest_root((const uint8_t *)b_u8, (size_t)bl,
                                                   (uint8_t *)root_u8, sizeof(root_u8));
    free(b_u8);
    if (!ok || !root_u8[0]) return false;
    wchar_t *wroot = utf8_to_wide(root_u8, (int)strlen(root_u8));
    if (!wroot) return false;
    copy_w(out_root, cap, wroot);
    free(wroot);
    return true;
}

bool plugins_install_local_folder(const wchar_t *folder_path, wchar_t *installed_id, size_t id_cap,
                                  wchar_t *err, size_t err_cap) {
    if (installed_id && id_cap > 0) installed_id[0] = L'\0';
    if (!folder_path || !dir_exists(folder_path)) {
        fmt_err(err, err_cap, L"Plugin folder does not exist.");
        return false;
    }
    if (!s_plugins_dir[0]) {
        fmt_err(err, err_cap, L"Plugin system is not initialized.");
        return false;
    }

    wchar_t root_dir[1024];
    if (!find_plugin_manifest_root(folder_path, root_dir, 1024)) {
        fmt_err(err, err_cap, L"No plugin.json found in the selected folder.");
        return false;
    }
    wchar_t manifest_path[1024];
    join_path(manifest_path, 1024, root_dir, L"plugin.json");
    wchar_t *text = read_utf8_file(manifest_path, 256u * 1024u);
    if (!text) {
        fmt_err(err, err_cap, L"Failed to read plugin.json.");
        return false;
    }
    int json_len = 0;
    char *json_u8 = wide_to_utf8(text, &json_len);
    free(text);
    wchar_t id_raw[64] = {0};
    if (!json_u8 || json_len <= 0 ||
        !blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 0, id_raw, 64)) {
        free(json_u8);
        fmt_err(err, err_cap, L"plugin.json is not valid JSON.");
        return false;
    }
    free(json_u8);

    wchar_t id[64];
    if (id_raw[0]) {
        copy_w(id, 64, id_raw);
    } else {
        const wchar_t *base = wcsrchr(root_dir, L'\\');
        copy_w(id, 64, base ? base + 1 : root_dir);
    }

    if (blaunch_valid_plugin_id(id, wcslen(id)) == 0) {
        fmt_err(err, err_cap, L"Invalid plugin ID '%ls'.", id);
        return false;
    }

    ensure_dir(s_plugins_dir);
    wchar_t dest[1024];
    join_path(dest, 1024, s_plugins_dir, id);
    if (!path_is_strictly_under(dest, s_plugins_dir)) {
        fmt_err(err, err_cap, L"Invalid destination path for plugin '%ls'.", id);
        return false;
    }

    wchar_t backup[1040] = L"";
    bool had_existing = dir_exists(dest);
    if (had_existing) {
        swprintf(backup, 1040, L"%ls.bak", dest);
        if (dir_exists(backup)) delete_dir_recursive(backup);
        if (!MoveFileW(dest, backup)) {
            fmt_err(err, err_cap, L"Failed to stage existing plugin directory for replacement.");
            return false;
        }
    }
    if (!copy_dir_recursive(root_dir, dest)) {
        delete_dir_recursive(dest);
        if (had_existing) MoveFileW(backup, dest);
        fmt_err(err, err_cap, L"Failed to copy plugin files into '%ls'.", dest);
        return false;
    }
    if (had_existing) {
        delete_dir_recursive(backup);
    }
    if (installed_id && id_cap > 0) copy_w(installed_id, id_cap, id);
    plugins_reload();
    return true;
}

bool plugins_install_local_zip(const wchar_t *zip_path, wchar_t *installed_id, size_t id_cap,
                               wchar_t *err, size_t err_cap) {
    if (installed_id && id_cap > 0) installed_id[0] = L'\0';
    if (!zip_path || !file_exists(zip_path)) {
        fmt_err(err, err_cap, L"Zip file does not exist.");
        return false;
    }
    if (has_ctrl_chars(zip_path)) {
        fmt_err(err, err_cap, L"Invalid characters in zip path.");
        return false;
    }

    wchar_t tmp_base[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp_base) == 0) {
        fmt_err(err, err_cap, L"Failed to locate temp directory.");
        return false;
    }
    wchar_t stage_dir[1024];
    fmt_w(stage_dir, 1024, L"%lsblaunch_plugin_%lu_%lu",
          tmp_base, (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    delete_dir_recursive(stage_dir);
    ensure_dir(stage_dir);

    /* Extract in-process via Blood pkg/zip with strict zip-slip validation (src/plugins/zip.blood). */
    int zp_len = 0, dd_len = 0;
    char *zp_u8 = wide_to_utf8(zip_path, &zp_len);
    char *dd_u8 = wide_to_utf8(stage_dir, &dd_len);
    char err_u8[512] = {0};
    bool ok = false;
    if (zp_u8 && zp_len > 0 && dd_u8 && dd_len > 0) {
        ok = blaunch_extract_zip_safe((const uint8_t *)zp_u8, (size_t)zp_len,
                                      (const uint8_t *)dd_u8, (size_t)dd_len,
                                      (uint8_t *)err_u8, sizeof(err_u8)) != 0;
        if (!ok && err_u8[0]) {
            wchar_t *werr = utf8_to_wide(err_u8, (int)strlen(err_u8));
            if (werr) {
                fmt_err(err, err_cap, L"%ls", werr);
                free(werr);
            }
        } else if (!ok) {
            fmt_err(err, err_cap, L"Failed to extract plugin zip archive.");
        }
    } else {
        fmt_err(err, err_cap, L"Failed to encode zip paths as UTF-8.");
    }
    free(zp_u8);
    free(dd_u8);
    if (ok) {
        ok = plugins_install_local_folder(stage_dir, installed_id, id_cap, err, err_cap);
    }
    delete_dir_recursive(stage_dir);
    return ok;
}

static bool normalize_github_repo(const wchar_t *input, wchar_t *owner_repo, size_t or_cap,
                                  wchar_t *canonical_url, size_t url_cap) {
    if (!input || !input[0]) return false;
    int il = 0;
    char *in_u8 = wide_to_utf8(input, &il);
    if (!in_u8 || il <= 0) { free(in_u8); return false; }
    int32_t ok = blaunch_normalize_github_repo((const uint8_t *)in_u8, (size_t)il,
                                                 owner_repo, or_cap,
                                                 canonical_url, url_cap);
    free(in_u8);
    return ok != 0;
}

bool plugins_install_from_github(const wchar_t *repo_or_url, wchar_t *installed_id, size_t id_cap,
                                 wchar_t *err, size_t err_cap) {
    if (installed_id && id_cap > 0) installed_id[0] = L'\0';
    wchar_t owner_repo[256], canonical_url[512];
    if (!normalize_github_repo(repo_or_url, owner_repo, 256, canonical_url, 512)) {
        fmt_err(err, err_cap, L"Invalid GitHub repository URL or owner/repo.");
        return false;
    }

    wchar_t tmp_base[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp_base) == 0) {
        fmt_err(err, err_cap, L"Failed to locate temp directory.");
        return false;
    }
    wchar_t tmp_zip[1024];
    fmt_w(tmp_zip, 1024, L"%lsblaunch_gh_%lu_%lu.zip",
          tmp_base, (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());

    wchar_t api_release[512];
    fmt_w(api_release, 512, L"https://api.github.com/repos/%ls/releases/latest", owner_repo);
    wchar_t api_zipball[512];
    fmt_w(api_zipball, 512, L"https://api.github.com/repos/%ls/zipball", owner_repo);

    wchar_t script[3072];
    size_t pos = 0;
    script[0] = L'\0';
    append_w(script, 3072, &pos,
        L"$ErrorActionPreference='Stop'; "
        L"[Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12; "
        L"$hdr=@{'User-Agent'='BLaunch'}; "
        L"$relUrl=");
    if (!ps_append_single_quoted(script, 3072, &pos, api_release)) {
        fmt_err(err, err_cap, L"Release URL is too long or contains invalid characters.");
        return false;
    }
    append_w(script, 3072, &pos, L"; $zipUrl=");
    if (!ps_append_single_quoted(script, 3072, &pos, api_zipball)) {
        fmt_err(err, err_cap, L"Zipball URL is too long or contains invalid characters.");
        return false;
    }
    append_w(script, 3072, &pos, L"; $out=");
    if (!ps_append_single_quoted(script, 3072, &pos, tmp_zip)) {
        fmt_err(err, err_cap, L"Temp zip path is too long or contains invalid characters.");
        return false;
    }
    append_w(script, 3072, &pos,
        L"; $dl=$zipUrl; "
        L"try { $rel=Invoke-RestMethod -Uri $relUrl -Headers $hdr -TimeoutSec 20; "
        L"$asset=$rel.assets | Where-Object { $_.name -match '\\.zip$' } | Select-Object -First 1; "
        L"if($asset -and $asset.browser_download_url) { $dl=$asset.browser_download_url } } catch {}; "
        L"Invoke-WebRequest -Uri $dl -Headers $hdr -OutFile $out -UseBasicParsing -TimeoutSec 60");

    bool ok = run_powershell_cmd(script, PLUGIN_ENV_TIMEOUT_MS, err, err_cap);
    wchar_t id_buf[64] = L"";
    if (ok) {
        ok = plugins_install_local_zip(tmp_zip, id_buf, 64, err, err_cap);
    }
    DeleteFileW(tmp_zip);
    if (!ok) return false;

    /* Save GitHub source marker for future updates */
    wchar_t src_file[1024];
    fmt_w(src_file, 1024, L"%ls\\%ls\\blaunch-source.txt", s_plugins_dir, id_buf);
    if (path_is_strictly_under(src_file, s_plugins_dir)) {
        write_utf8_file_atomic(src_file, canonical_url);
    }
    if (installed_id && id_cap > 0) copy_w(installed_id, id_cap, id_buf);
    plugins_reload();
    return true;
}

bool plugins_update_third_party(const wchar_t *id, wchar_t *err, size_t err_cap) {
    if (!id || !id[0]) {
        fmt_err(err, err_cap, L"Invalid plugin ID.");
        return false;
    }
    ensure_lock();
    wchar_t src_url[512] = L"";
    bool found = false;
    EnterCriticalSection(&s_lock);
    for (int i = 0; i < s_plugin_count; i++) {
        if (_wcsicmp(s_plugins[i].id, id) == 0) {
            if (s_plugins[i].kind != PLUGIN_KIND_THIRD_PARTY) {
                LeaveCriticalSection(&s_lock);
                fmt_err(err, err_cap, L"Built-in plugins cannot be updated via GitHub.");
                return false;
            }
            copy_w(src_url, 512, s_plugins[i].source_url);
            found = true;
            break;
        }
    }
    LeaveCriticalSection(&s_lock);
    if (!found) {
        fmt_err(err, err_cap, L"Plugin '%ls' not found.", id);
        return false;
    }
    if (!src_url[0]) {
        fmt_err(err, err_cap, L"No GitHub source URL recorded for '%ls'.", id);
        return false;
    }
    wchar_t new_id[64];
    return plugins_install_from_github(src_url, new_id, 64, err, err_cap);
}

bool plugins_remove_third_party(const wchar_t *id, wchar_t *err, size_t err_cap) {
    if (!id || !id[0] || blaunch_valid_plugin_id(id, wcslen(id)) == 0) {
        fmt_err(err, err_cap, L"Invalid plugin ID.");
        return false;
    }
    ensure_lock();
    wchar_t dir[1024] = L"";
    bool valid = false;
    EnterCriticalSection(&s_lock);
    for (int i = 0; i < s_plugin_count; i++) {
        if (_wcsicmp(s_plugins[i].id, id) == 0) {
            if (s_plugins[i].kind != PLUGIN_KIND_THIRD_PARTY) {
                LeaveCriticalSection(&s_lock);
                fmt_err(err, err_cap, L"Built-in plugins cannot be removed.");
                return false;
            }
            copy_w(dir, 1024, s_plugins[i].dir);
            valid = true;
            break;
        }
    }
    LeaveCriticalSection(&s_lock);
    if (!valid) {
        fmt_err(err, err_cap, L"Third-party plugin '%ls' not found.", id);
        return false;
    }
    if (!path_is_strictly_under(dir, s_plugins_dir)) {
        fmt_err(err, err_cap, L"Refusing to remove directory outside plugins folder.");
        return false;
    }
    if (!delete_dir_recursive(dir)) {
        fmt_err(err, err_cap, L"Failed to remove plugin directory.");
        return false;
    }
    plugins_reload();
    return true;
}

/* Custom JSON theme loading & scanning moved to Blood (src/themes.blood). */
