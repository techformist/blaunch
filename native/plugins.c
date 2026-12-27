#include "blaunch.h"
#include <objbase.h>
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

static void get_themes_dir_effective(wchar_t *out, size_t cap) {
    if (s_themes_dir[0]) {
        copy_w(out, cap, s_themes_dir);
    } else if (g_themes_dir[0]) {
        copy_w(out, cap, g_themes_dir);
    } else if (g_config_dir[0]) {
        join_path(out, cap, g_config_dir, L"themes");
    } else {
        out[0] = L'\0';
    }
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

static void url_encode_utf8(const wchar_t *src, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!src || !src[0]) { out[0] = L'\0'; return; }
    (void)blaunch_url_encode_utf8(src, wcslen(src), out, cap);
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

static bool copy_dir_recursive(const wchar_t *src, const wchar_t *dst) {
    ensure_dir(dst);
    wchar_t pattern[1024];
    join_path(pattern, 1024, src, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t sp[1024], dp[1024];
        join_path(sp, 1024, src, fd.cFileName);
        join_path(dp, 1024, dst, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copy_dir_recursive(sp, dp)) {
                ok = false;
                break;
            }
        } else {
            if (!CopyFileW(sp, dp, FALSE)) {
                ok = false;
                break;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

static bool delete_dir_recursive(const wchar_t *dir) {
    if (!dir_exists(dir)) return true;
    wchar_t pattern[1024];
    join_path(pattern, 1024, dir, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[1024];
            join_path(child, 1024, dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                delete_dir_recursive(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(dir, FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(dir) != FALSE;
}

/* Append a command-line argument using Windows CreateProcessW quoting rules. */
static void cmd_append_arg(wchar_t *out, size_t cap, size_t *pos, const wchar_t *arg) {
    if (!out || cap == 0 || !pos || !arg) return;
    if (*pos > 0 && *pos + 1 < cap) {
        out[(*pos)++] = L' ';
        out[*pos] = L'\0';
    }
    bool need_quotes = (arg[0] == L'\0');
    for (const wchar_t *p = arg; *p; p++) {
        if (*p == L' ' || *p == L'\t' || *p == L'"') {
            need_quotes = true;
            break;
        }
    }
    if (!need_quotes) {
        while (*arg && *pos + 1 < cap) out[(*pos)++] = *arg++;
        out[*pos] = L'\0';
        return;
    }
    if (*pos + 1 < cap) out[(*pos)++] = L'"';
    size_t backslashes = 0;
    for (const wchar_t *p = arg; *p; p++) {
        if (*p == L'\\') {
            backslashes++;
        } else if (*p == L'"') {
            for (size_t i = 0; i < backslashes * 2 + 1 && *pos + 1 < cap; i++) {
                out[(*pos)++] = L'\\';
            }
            if (*pos + 1 < cap) out[(*pos)++] = L'"';
            backslashes = 0;
        } else {
            for (size_t i = 0; i < backslashes && *pos + 1 < cap; i++) {
                out[(*pos)++] = L'\\';
            }
            backslashes = 0;
            if (*pos + 1 < cap) out[(*pos)++] = *p;
        }
    }
    for (size_t i = 0; i < backslashes * 2 && *pos + 1 < cap; i++) {
        out[(*pos)++] = L'\\';
    }
    if (*pos + 1 < cap) out[(*pos)++] = L'"';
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

static PluginLang parse_plugin_lang(const wchar_t *lang_str, bool *out_supported, wchar_t *note, size_t note_cap) {
    *out_supported = false;
    if (!lang_str || !lang_str[0]) {
        copy_w(note, note_cap, L"Missing language in plugin.json");
        return PLUGIN_LANG_UNSUPPORTED;
    }
    switch ((PluginLang)blaunch_parse_plugin_lang(lang_str, wcslen(lang_str))) {
        case PLUGIN_LANG_EXECUTABLE:
            *out_supported = true;
            copy_w(note, note_cap, L"Executable JSON-RPC plugin");
            return PLUGIN_LANG_EXECUTABLE;
        case PLUGIN_LANG_PYTHON:
            *out_supported = true;
            copy_w(note, note_cap, L"Python JSON-RPC plugin");
            return PLUGIN_LANG_PYTHON;
        case PLUGIN_LANG_NODE:
            *out_supported = true;
            copy_w(note, note_cap, L"Node.js JSON-RPC plugin");
            return PLUGIN_LANG_NODE;
        case PLUGIN_LANG_POWERSHELL:
            *out_supported = true;
            copy_w(note, note_cap, L"PowerShell JSON-RPC plugin");
            return PLUGIN_LANG_POWERSHELL;
        default:
            copy_w(note, note_cap, L"Unsupported runtime; use executable/python/node/powershell");
            return PLUGIN_LANG_UNSUPPORTED;
    }
}

static void load_third_party_dir(const wchar_t *dir, const wchar_t *folder_name) {
    if (s_plugin_count >= MAX_PLUGINS) return;
    wchar_t manifest_path[1024];
    join_path(manifest_path, 1024, dir, L"plugin.json");
    if (!file_exists(manifest_path)) return;

    wchar_t *text = read_utf8_file(manifest_path, 256u * 1024u);
    if (!text) return;
    int json_len = 0;
    char *json_u8 = wide_to_utf8(text, &json_len);
    free(text);
    if (!json_u8 || json_len <= 0) { free(json_u8); return; }

    wchar_t id[64] = {0};
    if (!blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 0, id, 64)) {
        free(json_u8);
        return;
    }
    if (!id[0]) copy_w(id, 64, folder_name);
    if (blaunch_valid_plugin_id(id, wcslen(id)) == 0) {
        free(json_u8);
        return;
    }
    /* Avoid duplicate IDs (never override a 1P plugin) */
    for (int i = 0; i < s_plugin_count; i++) {
        if (_wcsicmp(s_plugins[i].id, id) == 0) {
            free(json_u8);
            return;
        }
    }

    PluginInfo *p = &s_plugins[s_plugin_count++];
    memset(p, 0, sizeof(*p));
    copy_w(p->id, 64, id);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 1, p->name, 96);
    if (!p->name[0]) copy_w(p->name, 96, id);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 2, p->description, 256);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 3, p->author, 64);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 4, p->version, 32);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 5, p->website, 256);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 6, p->icon_path, 256);
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 7, p->execute_file, 256);
    copy_w(p->dir, 1024, dir);

    wchar_t kw[32] = {0};
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 8, kw, 32);
    if (!kw[0]) copy_w(kw, 32, L"*");
    copy_w(p->default_keyword, 32, kw);
    copy_w(p->action_keyword, 32, kw);

    wchar_t lang[64] = {0};
    blaunch_json_manifest_field((const uint8_t *)json_u8, (size_t)json_len, 9, lang, 64);
    free(json_u8);
    p->lang = parse_plugin_lang(lang, &p->supported_runtime, p->status_note, 160);
    p->kind = PLUGIN_KIND_THIRD_PARTY;
    p->enabled = p->supported_runtime;

    /* Optional GitHub source marker */
    wchar_t src_file[1024];
    join_path(src_file, 1024, dir, L"blaunch-source.txt");
    if (file_exists(src_file)) {
        wchar_t *src_text = read_utf8_file(src_file, 4096);
        if (src_text) {
            wchar_t *t = trim_w(src_text);
            if (t[0] && blaunch_valid_github_url(t, wcslen(t)) != 0) {
                copy_w(p->source_url, 512, t);
            }
            free(src_text);
        }
    }
}

static void scan_third_party_plugins(void) {
    if (!s_plugins_dir[0] || !dir_exists(s_plugins_dir)) return;
    wchar_t pattern[1024];
    join_path(pattern, 1024, s_plugins_dir, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t sub[1024];
        join_path(sub, 1024, s_plugins_dir, fd.cFileName);
        load_third_party_dir(sub, fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void load_plugin_overrides(void) {
    if (!s_plugin_cfg_path[0] || !file_exists(s_plugin_cfg_path)) return;
    wchar_t *text = read_utf8_file(s_plugin_cfg_path, 256u * 1024u);
    if (!text) return;

    wchar_t *line = text;
    while (line && *line) {
        wchar_t *nl = wcspbrk(line, L"\r\n");
        if (nl) {
            *nl++ = L'\0';
            while (*nl == L'\r' || *nl == L'\n') nl++;
        }
        wchar_t *t = trim_w(line);
        if (t[0] && t[0] != L'#') {
            wchar_t *tab1 = wcschr(t, L'\t');
            if (tab1) {
                *tab1++ = L'\0';
                wchar_t *tab2 = wcschr(tab1, L'\t');
                wchar_t *kw = L"";
                if (tab2) {
                    *tab2++ = L'\0';
                    kw = trim_w(tab2);
                }
                wchar_t *id = trim_w(t);
                wchar_t *en = trim_w(tab1);
                for (int i = 0; i < s_plugin_count; i++) {
                    if (_wcsicmp(s_plugins[i].id, id) == 0) {
                        if (en[0] == L'0') s_plugins[i].enabled = false;
                        else if (en[0] == L'1') s_plugins[i].enabled = true;
                        if (kw[0] && blaunch_valid_action_keyword(kw, wcslen(kw)) != 0) {
                            copy_w(s_plugins[i].action_keyword, 32, kw);
                        }
                        break;
                    }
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
    const wchar_t *hdr = L"# BLaunch plugin overrides: id<TAB>enabled(0|1)<TAB>action_keyword\n";
    size_t hl = wcslen(hdr);
    memcpy(buf, hdr, hl * sizeof(wchar_t));
    pos = hl;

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
    bool ok = write_utf8_file_atomic(s_plugin_cfg_path, buf);
    free(buf);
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

static bool looks_like_math_expr(const wchar_t *s) {
    if (!s || !s[0]) return false;
    return blaunch_looks_like_math(s, wcslen(s)) != 0;
}

static void format_calc_number(double val, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    (void)blaunch_format_calc_number(val, out, cap);
}

static void query_calc(int plugin_idx, const wchar_t *expr, bool explicit_kw,
                       PluginResult *out, int max_out, int *count) {
    if (!expr || !expr[0]) {
        if (explicit_kw) {
            PluginResult r;
            memset(&r, 0, sizeof(r));
            copy_w(r.title, 256, L"Calculator");
            copy_w(r.subtitle, 512, L"Type an arithmetic expression, e.g. = (12 + 8) * 3");
            copy_w(r.local_action, 64, L"noop");
            r.autocomplete[0] = L'\0';
            copy_w(r.badge, 32, L"Calc");
            r.score = 60000;
            r.plugin_idx = plugin_idx;
            push_result(out, max_out, count, &r);
        }
        return;
    }
    if (!explicit_kw && !looks_like_math_expr(expr)) return;

    double val = 0.0;
    int32_t rc = blaunch_eval_math(expr, wcslen(expr), &val, 1);
    if (rc == 0) return;

    PluginResult r;
    memset(&r, 0, sizeof(r));
    copy_w(r.badge, 32, L"Calc");
    r.plugin_idx = plugin_idx;
    r.score = explicit_kw ? 62000 : 48000;

    if (rc != 1 || !isfinite(val)) {
        copy_w(r.title, 256, L"Cannot divide by zero");
        fmt_w(r.subtitle, 512, L"Expression: %ls", expr);
        copy_w(r.local_action, 64, L"noop");
        r.autocomplete[0] = L'\0';
    } else {
        wchar_t formatted[128];
        format_calc_number(val, formatted, 128);
        copy_w(r.title, 256, formatted);
        fmt_w(r.subtitle, 512, L"%ls \x00B7 Press Enter to copy result", expr);
        copy_w(r.autocomplete, 256, formatted);
        copy_w(r.local_action, 64, L"calc_copy");
        copy_w(r.local_arg, 1024, formatted);
        copy_w(r.context_data, 512, expr);
        r.is_calc_hero = true;
    }
    push_result(out, max_out, count, &r);
}

/* Web search engine table & alias resolution live in Blood (src/plugins/runtime.blood). */
static void query_web(int plugin_idx, const wchar_t *arg,
                      PluginResult *out, int max_out, int *count) {
    const int n_eng = blaunch_web_engine_count();
    if (!arg || !arg[0] || n_eng <= 0) {
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, 256, L"Search the web");
        copy_w(r.subtitle, 512, L"Type: w <query> or w gh|yt|wiki|ddg|g|b <query>");
        copy_w(r.local_action, 64, L"noop");
        r.autocomplete[0] = L'\0';
        copy_w(r.badge, 32, L"Web");
        r.score = 60000;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        return;
    }

    int32_t term_start = 0;
    int primary_idx = blaunch_resolve_web_engine(arg, wcslen(arg), (int32_t)g_settings.search_engine, &term_start, 1);
    if (primary_idx < 0 || primary_idx >= n_eng) primary_idx = 0;
    const wchar_t *search_term = arg + (term_start >= 0 ? term_start : 0);

    wchar_t encoded[768];
    url_encode_utf8(search_term, encoded, 768);

    int emitted = 0;
    for (int step = 0; step < n_eng; step++) {
        int i = (step == 0) ? primary_idx : (step - 1);
        if (step > 0 && i >= primary_idx) i++;
        if (i >= n_eng) continue;

        wchar_t name[64] = {0}, domain[128] = {0}, url_prefix[256] = {0}, url[1024];
        blaunch_web_engine_field(i, 1, name, 64);
        blaunch_web_engine_field(i, 2, domain, 128);
        blaunch_web_engine_field(i, 3, url_prefix, 256);
        fmt_w(url, 1024, L"%ls%ls", url_prefix, encoded);

        PluginResult r;
        memset(&r, 0, sizeof(r));
        fmt_w(r.title, 256, L"Search %ls for \"%ls\"", name, search_term);
        if (domain[0]) {
            fmt_w(r.subtitle, 512, L"Open in default browser \x00B7 %ls", domain);
        } else {
            copy_w(r.subtitle, 512, L"Open in default browser");
        }
        copy_w(r.local_action, 64, L"open_url");
        copy_w(r.local_arg, 1024, url);
        copy_w(r.context_data, 512, url);
        copy_w(r.badge, 32, L"Web");
        r.score = 60000 - emitted * 200;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
        emitted++;
    }
}

typedef struct {
    const wchar_t *title;
    const wchar_t *subtitle;
    const wchar_t *action;
    const wchar_t *arg;
} SysCmd;

static const SysCmd k_sys_cmds[] = {
    { L"Lock PC",                 L"Lock the Windows workstation",                   L"sys_lock",         L"" },
    { L"Sleep",                   L"Put the PC to sleep",                            L"sys_sleep",        L"" },
    { L"Restart PC",              L"Restart Windows (asks for confirmation)",        L"sys_restart",      L"" },
    { L"Shutdown PC",             L"Shut down Windows (asks for confirmation)",      L"sys_shutdown",     L"" },
    { L"Sign Out",                L"Sign out current user (asks for confirmation)",  L"sys_logoff",       L"" },
    { L"Empty Recycle Bin",       L"Empty Recycle Bin (asks for confirmation)",      L"sys_empty_bin",    L"" },
    { L"Toggle Dark/Light Theme", L"Switch between Blood dark and Light themes",     L"sys_toggle_theme", L"" },
    { L"Reload BLaunch",          L"Reload settings, commands, snippets, plugins",   L"sys_reload",       L"" },
    { L"Open Config Folder",      L"Open BLaunch configuration directory",           L"sys_open_dir",     L"config" },
    { L"Open Plugins Folder",     L"Open BLaunch plugins directory",                 L"sys_open_dir",     L"plugins" },
};

static void query_sys(int plugin_idx, const wchar_t *arg,
                      PluginResult *out, int max_out, int *count) {
    wchar_t *qfold = (arg && arg[0]) ? fold_text(arg) : NULL;
    size_t qlen = qfold ? wcslen(qfold) : 0;
    const int n = (int)(sizeof(k_sys_cmds) / sizeof(k_sys_cmds[0]));

    for (int i = 0; i < n; i++) {
        int32_t score = 55000 - i * 10;
        if (qfold && qlen > 0) {
            wchar_t *tfold = fold_text(k_sys_cmds[i].title);
            score = tfold ? blaunch_rank(qfold, qlen, tfold, wcslen(tfold)) : 0;
            free(tfold);
            if (score <= 0) continue;
        }
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, 256, k_sys_cmds[i].title);
        copy_w(r.subtitle, 512, k_sys_cmds[i].subtitle);
        copy_w(r.local_action, 64, k_sys_cmds[i].action);
        copy_w(r.local_arg, 1024, k_sys_cmds[i].arg);
        copy_w(r.badge, 32, L"Sys");
        r.score = score;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
    }
    free(qfold);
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

    /* 2. ISO-8601 UTC timestamp */
    SYSTEMTIME st;
    GetSystemTime(&st);
    wchar_t iso_str[64];
    fmt_w(iso_str, 64, L"%04u-%02u-%02uT%02u:%02u:%02uZ",
          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    /* 3. Unix timestamp */
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    uint64_t unix_sec = 0;
    if (ui.QuadPart >= 116444736000000000ULL) {
        unix_sec = (ui.QuadPart - 116444736000000000ULL) / 10000000ULL;
    }
    wchar_t unix_str[64];
    fmt_w(unix_str, 64, L"%llu", (unsigned long long)unix_sec);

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

static void query_self(int plugin_idx, const wchar_t *arg,
                       PluginResult *out, int max_out, int *count) {
    wchar_t *qfold = (arg && arg[0]) ? fold_text(arg) : NULL;
    size_t qlen = qfold ? wcslen(qfold) : 0;

    static const struct {
        const wchar_t *title;
        const wchar_t *sub;
        const wchar_t *action;
        const wchar_t *arg;
    } fixed[] = {
        { L"Open Settings",         L"General BLaunch settings",               L"self_settings", L"0" },
        { L"Appearance & Themes",   L"Customize theme, opacity, backdrop",     L"self_settings", L"1" },
        { L"Search & UX",           L"Customize ranking, icons, calculator",   L"self_settings", L"2" },
        { L"Shortcuts",             L"Configure launcher hotkey",              L"self_settings", L"3" },
        { L"Plugins",               L"Manage 1P and 3P plugins",               L"self_settings", L"4" },
        { L"Manager",               L"Manage custom commands and snippets",    L"self_manager",  L"0" },
        { L"Reload Config & Apps",  L"Reload settings, apps, themes, plugins", L"self_reload",   L""  },
    };
    const int nf = (int)(sizeof(fixed) / sizeof(fixed[0]));
    for (int i = 0; i < nf; i++) {
        int32_t score = 58000 - i * 15;
        if (qfold && qlen > 0) {
            wchar_t *tfold = fold_text(fixed[i].title);
            score = tfold ? blaunch_rank(qfold, qlen, tfold, wcslen(tfold)) : 0;
            free(tfold);
            if (score <= 0) continue;
        }
        PluginResult r;
        memset(&r, 0, sizeof(r));
        copy_w(r.title, 256, fixed[i].title);
        copy_w(r.subtitle, 512, fixed[i].sub);
        copy_w(r.local_action, 64, fixed[i].action);
        copy_w(r.local_arg, 1024, fixed[i].arg);
        copy_w(r.badge, 32, L"BL");
        r.score = score;
        r.plugin_idx = plugin_idx;
        push_result(out, max_out, count, &r);
    }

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

static void query_blood_p1(int plugin_idx, const wchar_t *id, const wchar_t *arg,
                           bool is_global, PluginResult *out, int max_out, int *count) {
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
        0, /* 0 = Blood draws fresh seed from std.sys.Random */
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
                query_calc(i, arg, true, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.web") == 0) {
                query_web(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.sys") == 0) {
                query_sys(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.win") == 0) {
                query_win(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.clip") == 0) {
                query_clip(i, arg, out_results, max_out, &count);
            } else if (wcscmp(snap[i].id, L"blaunch.self") == 0) {
                query_self(i, arg, out_results, max_out, &count);
            } else if (is_blood_p1_id(snap[i].id, NULL)) {
                query_blood_p1(i, snap[i].id, arg, false, out_results, max_out, &count);
            }
        } else if (snap[i].supported_runtime) {
            exclusive = true;
        }
    }

    /* Global calculator when enabled and no explicit keyword claimed the query */
    if (!exclusive && !calc_handled && calc_idx >= 0 && g_settings.calc_global) {
        query_calc(calc_idx, raw_query, false, out_results, max_out, &count);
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
        copy_w(query, MAX_QUERY + 4, s_pending_query);
        s_has_pending = false;
        n = s_plugin_count;
        memcpy(snap, s_plugins, (size_t)n * sizeof(PluginInfo));
        LeaveCriticalSection(&s_lock);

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

        if (InterlockedCompareExchange(&s_shutdown, 0, 0) == 0 &&
            (uint32_t)InterlockedCompareExchange(&s_latest_gen, 0, 0) == my_gen) {
            EnterCriticalSection(&s_lock);
            s_async_gen = my_gen;
            s_async_count = rcount;
            if (rcount > 0) {
                memcpy(s_async_results, results, (size_t)rcount * sizeof(PluginResult));
            }
            HWND wnd = s_notify_wnd;
            LeaveCriticalSection(&s_lock);

            if (wnd && IsWindow(wnd)) {
                PostMessageW(wnd, PLUGIN_RESULTS_READY, (WPARAM)my_gen, 0);
            }
        }
    }
}

bool plugins_query_async(const wchar_t *raw_query, uint32_t query_gen) {
    if (!raw_query) return false;
    ensure_lock();
    InterlockedExchange(&s_latest_gen, (LONG)query_gen);

    /* '?' plugin indicator is handled purely synchronously */
    const wchar_t *qtrim = raw_query;
    while (*qtrim == L' ' || *qtrim == L'\t') qtrim++;
    if (qtrim[0] == L'?') {
        EnterCriticalSection(&s_lock);
        s_has_pending = false;
        s_async_count = 0;
        LeaveCriticalSection(&s_lock);
        return false;
    }

    /* Quick check whether any enabled supported 3P plugin could match */
    bool any_eligible = false;
    EnterCriticalSection(&s_lock);
    for (int i = 0; i < s_plugin_count; i++) {
        if (!s_plugins[i].enabled || s_plugins[i].kind != PLUGIN_KIND_THIRD_PARTY ||
            !s_plugins[i].supported_runtime) {
            continue;
        }
        const wchar_t *arg = NULL;
        if (match_keyword_arg(raw_query, s_plugins[i].action_keyword, &arg)) {
            any_eligible = true;
            break;
        }
    }
    if (!any_eligible) {
        s_has_pending = false;
        s_async_count = 0;
        LeaveCriticalSection(&s_lock);
        return false;
    }

    s_pending_gen = query_gen;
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
            launched = false;
        }
    }
    LeaveCriticalSection(&s_lock);
    return launched;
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
    wchar_t direct[1024];
    join_path(direct, 1024, base_dir, L"plugin.json");
    if (file_exists(direct)) {
        copy_w(out_root, cap, base_dir);
        return true;
    }
    /* Check single top-level subfolder (common in GitHub zipballs) */
    wchar_t pattern[1024];
    join_path(pattern, 1024, base_dir, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    wchar_t only_sub[1024] = L"";
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            join_path(only_sub, 1024, base_dir, fd.cFileName);
            wchar_t sub_manifest[1024];
            join_path(sub_manifest, 1024, only_sub, L"plugin.json");
            if (file_exists(sub_manifest)) {
                FindClose(h);
                copy_w(out_root, cap, only_sub);
                return true;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return false;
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
    wchar_t buf[512];
    copy_w(buf, 512, input);
    wchar_t *t = trim_w(buf);
    if (blaunch_valid_github_url(t, wcslen(t)) == 0) return false;

    const wchar_t *p = t;
    if (_wcsnicmp(p, L"https://github.com/", 19) == 0) p += 19;
    else if (_wcsnicmp(p, L"http://github.com/", 18) == 0) p += 18;
    else if (_wcsnicmp(p, L"github.com/", 11) == 0) p += 11;

    wchar_t owner[128] = L"", repo[128] = L"";
    const wchar_t *slash = wcschr(p, L'/');
    if (!slash) return false;
    size_t ol = (size_t)(slash - p);
    if (ol == 0 || ol >= 128) return false;
    memcpy(owner, p, ol * sizeof(wchar_t));
    owner[ol] = L'\0';

    const wchar_t *rstart = slash + 1;
    size_t rl = wcscspn(rstart, L"/#?");
    if (rl == 0 || rl >= 128) return false;
    memcpy(repo, rstart, rl * sizeof(wchar_t));
    repo[rl] = L'\0';
    size_t rlen = wcslen(repo);
    if (rlen > 4 && _wcsicmp(repo + rlen - 4, L".git") == 0) repo[rlen - 4] = L'\0';
    if (!owner[0] || !repo[0]) return false;

    fmt_w(owner_repo, or_cap, L"%ls/%ls", owner, repo);
    fmt_w(canonical_url, url_cap, L"https://github.com/%ls/%ls", owner, repo);
    return true;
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

/* -------------------------------------------------------------------------- */
/* Custom JSON theme loader & importer                                        */
/* -------------------------------------------------------------------------- */

/* Custom JSON theme loading — parsing & validation run in Blood (src/themes.blood, std.json). */
int themes_load_custom(Theme *out_themes, int max_themes, int base_id) {
    if (!out_themes || max_themes <= 0) return 0;
    wchar_t dir[1024];
    get_themes_dir_effective(dir, 1024);
    if (!dir[0] || !dir_exists(dir)) return 0;

    wchar_t pattern[1024];
    join_path(pattern, 1024, dir, L"*.json");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;

    int loaded = 0;
    do {
        if (loaded >= max_themes) break;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        wchar_t path[1024];
        join_path(path, 1024, dir, fd.cFileName);
        wchar_t *text = read_utf8_file(path, 128u * 1024u);
        if (!text) continue;
        int json_len = 0;
        char *json_u8 = wide_to_utf8(text, &json_len);
        free(text);
        if (!json_u8 || json_len <= 0) { free(json_u8); continue; }

        wchar_t stem[64];
        copy_w(stem, 64, fd.cFileName);
        wchar_t *dot = wcsrchr(stem, L'.');
        if (dot) *dot = L'\0';
        int stem_len = 0;
        char *stem_u8 = wide_to_utf8(stem, &stem_len);

        Theme t = {0};
        uint32_t dark_accent[2] = {1, 0x004E34F0u};
        int ok = blaunch_parse_theme_json((const uint8_t *)json_u8, (size_t)json_len,
                                          (const uint8_t *)(stem_u8 ? stem_u8 : ""),
                                          (size_t)(stem_u8 ? stem_len : 0),
                                          t.key, 64, t.label, 64, dark_accent, 2);
        free(json_u8);
        free(stem_u8);
        if (!ok) continue;

        t.id = base_id + loaded;
        t.is_dark = dark_accent[0] != 0;
        t.is_custom = true;
        t.accent = (COLORREF)dark_accent[1];
        out_themes[loaded++] = t;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return loaded;
}
