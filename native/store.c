#include "blaunch.h"

// Thin Win32 OS shim for BLaunch config store.
// All config directory seeding, INI (settings.ini, shortcuts.ini), TSV
// (commands.tsv, snippets.tsv), history/usage persistence, validation,
// escaping, sorting, and atomic UTF-8 writes live in Blood:
//   src/config_store.blood, src/store_io.blood, src/history_usage.blood,
//   src/config.blood, src/hotkeys.blood.
// Remaining C code holds only:
//   - HKCU\...\Run autostart registry key
//   - FOLDERID_LocalAppData lookup
//   - In-memory Catalog (holding COM PIDLIST_ABSOLUTE for apps)
//   - Zero-I/O in-memory usage ranking cache
//   - Background COM FOLDERID_AppsFolder Start Menu scanner

static struct {
    HANDLE thread;
    Catalog result;
    bool ok;
} index_job;

static void free_item(Item *item) {
    free(item->name);
    free(item->fold);
    CoTaskMemFree(item->id);
    free(item->target);
    free(item->args);
    free(item->expansion);
    *item = (Item){0};
}

void free_catalog(Catalog *catalog) {
    for (size_t i = 0; i < catalog->count; ++i) free_item(&catalog->items[i]);
    free(catalog->items);
    *catalog = (Catalog){0};
}

wchar_t *fold_text(const wchar_t *value) {
    int length = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value, -1,
                               NULL, 0, NULL, NULL, 0);
    if (!length) return NULL;
    wchar_t *result = malloc((size_t)length * sizeof(*result));
    if (result && !LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value, -1,
                                  result, length, NULL, NULL, 0)) {
        free(result);
        result = NULL;
    }
    return result;
}

static bool add_catalog_item(Catalog *catalog, ItemKind kind, const wchar_t *name,
                             PIDLIST_ABSOLUTE id, const wchar_t *target,
                             const wchar_t *args, const wchar_t *expansion) {
    Item item = {
        .kind = kind,
        .name = _wcsdup(name),
        .fold = fold_text(name),
        .id = id,
        .target = target ? _wcsdup(target) : NULL,
        .args = args ? _wcsdup(args) : NULL,
        .expansion = expansion ? _wcsdup(expansion) : NULL
    };
    if (!item.name || !item.fold ||
        (target && !item.target) ||
        (args && !item.args) ||
        (expansion && !item.expansion)) {
        free_item(&item);
        return false;
    }
    item.length = wcslen(item.fold);
    if (catalog->count == catalog->capacity) {
        size_t capacity = catalog->capacity ? catalog->capacity * 2 : 32;
        Item *items = realloc(catalog->items, capacity * sizeof(*items));
        if (!items) {
            free_item(&item);
            return false;
        }
        catalog->items = items;
        catalog->capacity = capacity;
    }
    catalog->items[catalog->count++] = item;
    return true;
}

static int compare_items(const void *left, const void *right) {
    return wcscmp(((const Item *)left)->fold, ((const Item *)right)->fold);
}

static void sort_catalog(Catalog *catalog) {
    if (catalog->count > 1)
        qsort(catalog->items, catalog->count, sizeof(*catalog->items), compare_items);
}

static size_t w_to_u8_buf(const wchar_t *src, uint8_t *dst, size_t dst_cap) {
    if (!src || !*src || !dst || dst_cap == 0) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, (char *)dst, (int)dst_cap, NULL, NULL);
    return n > 1 ? (size_t)(n - 1) : 0;
}

static wchar_t *u8_slice_to_wide(const uint8_t *src, size_t len) {
    if (len == 0) return _wcsdup(L"");
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, NULL, 0);
    if (wn <= 0) return NULL;
    wchar_t *out = malloc(((size_t)wn + 1) * sizeof(*out));
    if (!out) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, out, wn) != wn) {
        free(out);
        return NULL;
    }
    out[wn] = L'\0';
    return out;
}

static bool u8_to_wide_buf(const uint8_t *src, size_t len, wchar_t *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return false;
    dst[0] = L'\0';
    if (!src || len == 0) return true;
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, dst, (int)dst_cap - 1);
    if (wn <= 0) return false;
    dst[wn] = L'\0';
    return true;
}

Settings default_settings(void) {
    return (Settings){
        .theme = THEME_BLOOD,
        .theme_key = L"blood",
        .start_with_windows = false,
        .start_hidden_in_tray = true,
        .show_tray_icon = true,
        .max_results = MAX_ROWS_DEFAULT,
        .window_width = WIDTH,
        .position_mode = POS_UPPER,
        .last_x = -1,
        .last_y = -1,
        .query_delay_ms = 0,
        .wrap_selection = true,
        .show_icons = true,
        .show_subtitles = true,
        .show_badges = false,
        .show_shortcut_hints = true,
        .show_result_numbers = false,
        .calc_global = true,
        .usage_boost = true,
        .single_click_launch = true,
        .compact_empty_query = false,
        .search_engine = SEARCH_ENGINE_GOOGLE,
        .snippet_global_expand = true,
        .snippet_trigger_mode = SNIP_TRIG_TAB,
        .snippet_palette_insert = true,
        .snippet_excluded_apps = L"",
        .game_mode = false
    };
}

#ifdef _WIN32
static const wchar_t autostart_reg_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t autostart_reg_val[] = L"BLaunch";

bool platform_set_autostart(bool enabled, wchar_t *err, size_t err_cap) {
    HKEY key = NULL;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, autostart_reg_key, 0, NULL,
                              0, KEY_SET_VALUE, NULL, &key, NULL);
    if (rc != ERROR_SUCCESS) {
        if (err && err_cap) {
            wcsncpy(err, L"Could not open Windows Startup registry key.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    if (enabled) {
        wchar_t exe[MAX_PATH] = {0};
        DWORD len = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
        if (len == 0 || len >= ARRAYSIZE(exe)) {
            RegCloseKey(key);
            if (err && err_cap) {
                wcsncpy(err, L"Could not determine the BLaunch executable path.", err_cap - 1);
                err[err_cap - 1] = L'\0';
            }
            return false;
        }
        wchar_t quoted[MAX_PATH + 4];
        swprintf(quoted, ARRAYSIZE(quoted), L"\"%ls\"", exe);
        DWORD bytes = (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t));
        rc = RegSetValueExW(key, autostart_reg_val, 0, REG_SZ, (const BYTE *)quoted, bytes);
    } else {
        rc = RegDeleteValueW(key, autostart_reg_val);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        if (err && err_cap) {
            wcsncpy(err, L"Could not update the Windows Startup setting.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    return true;
}
#else
bool platform_set_autostart(bool enabled, wchar_t *err, size_t err_cap) {
    (void)enabled;
    if (err && err_cap) {
        wcsncpy(err, L"Autostart is not yet configured for this platform.", err_cap - 1);
        err[err_cap - 1] = L'\0';
    }
    return false;
}
#endif

static bool try_portable_data_dir(wchar_t *out, size_t out_cap) {
    if (!out || out_cap == 0) return false;
    wchar_t exe[1024];
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    if (n == 0 || n >= ARRAYSIZE(exe)) return false;
    exe[n] = L'\0';
    wchar_t *slash = wcsrchr(exe, L'\\');
    wchar_t *fslash = wcsrchr(exe, L'/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (!slash) return false;
    *slash = L'\0';

    int len = swprintf(out, out_cap, L"%ls\\data", exe);
    if (len < 0 || (size_t)len >= out_cap) return false;

    DWORD attrs = GetFileAttributesW(out);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return false;

    wchar_t probe[1024];
    int pn = swprintf(probe, ARRAYSIZE(probe), L"%ls\\BLaunch.wtest.%lu",
                      out, (unsigned long)GetCurrentProcessId());
    if (pn < 0 || (size_t)pn >= ARRAYSIZE(probe)) return false;
    HANDLE hf = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    CloseHandle(hf);
    return true;
}

bool setup_config(void) {
    wchar_t directory[960];
    DWORD size = GetEnvironmentVariableW(L"BLAUNCH_CONFIG_DIR", directory, ARRAYSIZE(directory));
    if (size >= ARRAYSIZE(directory)) return false;
    if (!size && !try_portable_data_dir(directory, ARRAYSIZE(directory))) {
        PWSTR local = NULL;
        if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local))) return false;
        int length = swprintf(directory, ARRAYSIZE(directory), L"%ls\\BLaunch", local);
        CoTaskMemFree(local);
        if (length < 0) return false;
    }
    wcsncpy(g_config_dir, directory, ARRAYSIZE(g_config_dir) - 1);
    g_config_dir[ARRAYSIZE(g_config_dir) - 1] = L'\0';
    if (swprintf(g_command_path, ARRAYSIZE(g_command_path), L"%ls\\commands.tsv", directory) < 0 ||
        swprintf(g_snippet_path, ARRAYSIZE(g_snippet_path), L"%ls\\snippets.tsv", directory) < 0 ||
        swprintf(g_key_path, ARRAYSIZE(g_key_path), L"%ls\\shortcuts.ini", directory) < 0 ||
        swprintf(g_settings_path, ARRAYSIZE(g_settings_path), L"%ls\\settings.ini", directory) < 0 ||
        swprintf(g_plugins_dir, ARRAYSIZE(g_plugins_dir), L"%ls\\plugins", directory) < 0 ||
        swprintf(g_plugin_data_dir, ARRAYSIZE(g_plugin_data_dir), L"%ls\\plugin-data", directory) < 0 ||
        swprintf(g_plugin_cfg_path, ARRAYSIZE(g_plugin_cfg_path), L"%ls\\plugins.ini", directory) < 0 ||
        swprintf(g_themes_dir, ARRAYSIZE(g_themes_dir), L"%ls\\themes", directory) < 0 ||
        swprintf(g_history_path, ARRAYSIZE(g_history_path), L"%ls\\history.tsv", directory) < 0 ||
        swprintf(g_usage_path, ARRAYSIZE(g_usage_path), L"%ls\\usage.tsv", directory) < 0 ||
        swprintf(g_overrides_path, ARRAYSIZE(g_overrides_path), L"%ls\\overrides.tsv", directory) < 0)
        return false;

    uint8_t dir_u8[2048];
    size_t dn = w_to_u8_buf(directory, dir_u8, sizeof(dir_u8));
    return dn > 0 && blaunch_seed_config_dir(dir_u8, dn) != 0;
}

wchar_t *read_utf8_file(const wchar_t *path, size_t max_bytes) {
    if (!path || !*path) return NULL;
    size_t limit = max_bytes ? max_bytes : (1024u * 1024u);
    HANDLE file = CreateFileW(path, GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size = {0};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        (unsigned long long)size.QuadPart > limit ||
        (unsigned long long)size.QuadPart >= (unsigned long long)MAXDWORD) {
        CloseHandle(file);
        return NULL;
    }
    DWORD length = (DWORD)size.QuadPart, read = 0;
    char *data = malloc((size_t)length + 1);
    BOOL ok = data && (length == 0 || ReadFile(file, data, length, &read, NULL));
    CloseHandle(file);
    if (!ok || read != length || memchr(data, '\0', length)) {
        free(data);
        return NULL;
    }
    size_t offset = length >= 3 && memcmp(data, "\xef\xbb\xbf", 3) == 0 ? 3 : 0;
    data[length] = '\0';
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data + offset, -1, NULL, 0);
    wchar_t *result = count ? malloc((size_t)count * sizeof(*result)) : NULL;
    if (result && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data + offset, -1,
                                        result, count)) {
        free(result);
        result = NULL;
    }
    free(data);
    return result;
}

/* Atomic UTF-8 file write via Blood std.sys.Fs.write_atomic (src/store_io.blood). */
bool write_utf8_file_atomic(const wchar_t *path, const wchar_t *text) {
    if (!path || !*path || !text) return false;
    int p_bytes = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL);
    int c_bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (p_bytes <= 1 || c_bytes <= 0) return false;
    uint8_t *p_u8 = malloc((size_t)p_bytes);
    uint8_t *c_u8 = malloc((size_t)c_bytes);
    if (!p_u8 || !c_u8) { free(p_u8); free(c_u8); return false; }
    WideCharToMultiByte(CP_UTF8, 0, path, -1, (char *)p_u8, p_bytes, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, text, -1, (char *)c_u8, c_bytes, NULL, NULL);
    bool ok = blaunch_write_file_atomic(p_u8, (size_t)(p_bytes - 1),
                                        c_u8, (size_t)(c_bytes - 1)) != 0;
    free(p_u8);
    free(c_u8);
    return ok;
}

/* --- Binary pack helpers matching src/config_store.blood --- */
enum { SETTING_INT_COUNT = 25, CONFIG_PACK_CAP = (1024u * 1024u) + 65536u };

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} BBuf;

static bool bbuf_reserve(BBuf *b, size_t extra) {
    if (b->len + extra <= b->cap) return true;
    size_t cap = b->cap ? b->cap * 2 : 4096;
    while (cap < b->len + extra) cap *= 2;
    uint8_t *p = realloc(b->data, cap);
    if (!p) return false;
    b->data = p;
    b->cap = cap;
    return true;
}

static bool bbuf_push_u32(BBuf *b, uint32_t v) {
    if (!bbuf_reserve(b, 4)) return false;
    b->data[b->len++] = (uint8_t)(v & 0xFFu);
    b->data[b->len++] = (uint8_t)((v >> 8) & 0xFFu);
    b->data[b->len++] = (uint8_t)((v >> 16) & 0xFFu);
    b->data[b->len++] = (uint8_t)((v >> 24) & 0xFFu);
    return true;
}

static bool bbuf_push_lp_wide(BBuf *b, const wchar_t *s) {
    if (!s || !*s) return bbuf_push_u32(b, 0);
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 1) return bbuf_push_u32(b, 0);
    size_t u8_len = (size_t)(n - 1);
    if (!bbuf_push_u32(b, (uint32_t)u8_len) || !bbuf_reserve(b, u8_len + 1)) return false;
    WideCharToMultiByte(CP_UTF8, 0, s, -1, (char *)(b->data + b->len), n, NULL, NULL);
    b->len += u8_len;
    return true;
}

static bool read_u32_le(const uint8_t *buf, size_t len, size_t *off, uint32_t *out) {
    if (*off + 4 > len) return false;
    *out = (uint32_t)buf[*off] |
           ((uint32_t)buf[*off + 1] << 8) |
           ((uint32_t)buf[*off + 2] << 16) |
           ((uint32_t)buf[*off + 3] << 24);
    *off += 4;
    return true;
}

static wchar_t *read_lp_wide(const uint8_t *buf, size_t len, size_t *off) {
    uint32_t slen = 0;
    if (!read_u32_le(buf, len, off, &slen) || *off + slen > len) return NULL;
    wchar_t *w = u8_slice_to_wide(buf + *off, slen);
    *off += slen;
    return w;
}

/* --- Commands & Snippets TSV (parsed, validated, sorted, written in Blood) --- */
static bool read_commands(Catalog *result, unsigned *bad_line) {
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_command_path, p_u8, sizeof(p_u8));
    uint8_t *pack = pn ? malloc(CONFIG_PACK_CAP) : NULL;
    if (!pack) return false;
    uint32_t bline = 0;
    int32_t n = blaunch_load_commands_file(p_u8, pn, pack, CONFIG_PACK_CAP, &bline, 1);
    if (n < 0) {
        free(pack);
        *bad_line = (unsigned)bline;
        return false;
    }
    size_t off = 0;
    uint32_t count = 0;
    bool ok = read_u32_le(pack, (size_t)n, &off, &count) && count <= MAX_COMMANDS;
    for (uint32_t i = 0; ok && i < count; ++i) {
        wchar_t *name = read_lp_wide(pack, (size_t)n, &off);
        wchar_t *target = read_lp_wide(pack, (size_t)n, &off);
        wchar_t *args = read_lp_wide(pack, (size_t)n, &off);
        ok = name && target && args &&
             add_catalog_item(result, ITEM_COMMAND, name, NULL, target, args, NULL);
        free(name);
        free(target);
        free(args);
    }
    free(pack);
    if (!ok) {
        free_catalog(result);
        return false;
    }
    sort_catalog(result);
    return true;
}

static bool save_commands(const Catalog *catalog) {
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_command_path, p_u8, sizeof(p_u8));
    if (!pn) return false;
    BBuf b = {0};
    bool ok = bbuf_push_u32(&b, (uint32_t)catalog->count);
    for (size_t i = 0; ok && i < catalog->count; ++i) {
        const Item *it = &catalog->items[i];
        ok = bbuf_push_lp_wide(&b, it->name) &&
             bbuf_push_lp_wide(&b, it->target ? it->target : L"") &&
             bbuf_push_lp_wide(&b, it->args ? it->args : L"");
    }
    if (ok) ok = blaunch_save_commands_file(p_u8, pn, b.data, b.len) != 0;
    free(b.data);
    return ok;
}

static bool read_snippets(Catalog *result, unsigned *bad_line) {
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_snippet_path, p_u8, sizeof(p_u8));
    uint8_t *pack = pn ? malloc(CONFIG_PACK_CAP) : NULL;
    if (!pack) return false;
    uint32_t bline = 0;
    int32_t n = blaunch_load_snippets_file(p_u8, pn, pack, CONFIG_PACK_CAP, &bline, 1);
    if (n < 0) {
        free(pack);
        *bad_line = (unsigned)bline;
        return false;
    }
    size_t off = 0;
    uint32_t count = 0;
    bool ok = read_u32_le(pack, (size_t)n, &off, &count) && count <= MAX_SNIPPETS;
    for (uint32_t i = 0; ok && i < count; ++i) {
        wchar_t *trig = read_lp_wide(pack, (size_t)n, &off);
        wchar_t *exp = read_lp_wide(pack, (size_t)n, &off);
        ok = trig && exp &&
             add_catalog_item(result, ITEM_SNIPPET, trig, NULL, NULL, NULL, exp);
        free(trig);
        free(exp);
    }
    free(pack);
    if (!ok) {
        free_catalog(result);
        return false;
    }
    sort_catalog(result);
    return true;
}

static bool save_snippets(const Catalog *catalog) {
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_snippet_path, p_u8, sizeof(p_u8));
    if (!pn) return false;
    BBuf b = {0};
    bool ok = bbuf_push_u32(&b, (uint32_t)catalog->count);
    for (size_t i = 0; ok && i < catalog->count; ++i) {
        const Item *it = &catalog->items[i];
        ok = bbuf_push_lp_wide(&b, it->name) &&
             bbuf_push_lp_wide(&b, it->expansion ? it->expansion : L"");
    }
    if (ok) ok = blaunch_save_snippets_file(p_u8, pn, b.data, b.len) != 0;
    free(b.data);
    return ok;
}

/* --- Settings INI (parsed, clamped, formatted, written in Blood) --- */
static bool read_settings_file(Settings *out) {
    Settings s = default_settings();
    uint8_t p_u8[2048], theme_u8[256] = {0}, excl_u8[1536] = {0};
    int32_t vals[SETTING_INT_COUNT] = {0};
    size_t pn = w_to_u8_buf(g_settings_path, p_u8, sizeof(p_u8));
    if (!pn || blaunch_load_settings_file(p_u8, pn, vals, SETTING_INT_COUNT,
                                          theme_u8, sizeof(theme_u8),
                                          excl_u8, sizeof(excl_u8)) == 0) {
        *out = s;
        return false;
    }
    s.theme = (ThemeId)vals[0];
    s.start_with_windows = vals[1] != 0;
    s.start_hidden_in_tray = vals[2] != 0;
    s.show_tray_icon = vals[3] != 0;
    s.max_results = vals[4];
    s.window_width = vals[5];
    s.position_mode = (PositionMode)vals[6];
    s.last_x = vals[7];
    s.last_y = vals[8];
    s.query_delay_ms = vals[9];
    s.wrap_selection = vals[10] != 0;
    s.show_icons = vals[11] != 0;
    s.show_subtitles = vals[12] != 0;
    s.show_badges = vals[13] != 0;
    s.show_shortcut_hints = vals[14] != 0;
    s.show_result_numbers = vals[15] != 0;
    s.calc_global = vals[16] != 0;
    s.usage_boost = vals[17] != 0;
    s.single_click_launch = vals[18] != 0;
    s.compact_empty_query = vals[19] != 0;
    s.search_engine = (SearchEngine)vals[20];
    s.snippet_global_expand = vals[21] != 0;
    s.snippet_trigger_mode = (SnippetTriggerMode)vals[22];
    s.snippet_palette_insert = vals[23] != 0;
    s.game_mode = vals[24] != 0;

    u8_to_wide_buf(theme_u8, strlen((const char *)theme_u8), s.theme_key, ARRAYSIZE(s.theme_key));
    if (s.theme_key[0]) s.theme = parse_theme_id(s.theme_key);
    u8_to_wide_buf(excl_u8, strlen((const char *)excl_u8),
                   s.snippet_excluded_apps, ARRAYSIZE(s.snippet_excluded_apps));
    *out = s;
    return true;
}

bool save_settings(const Settings *settings, wchar_t *err, size_t err_cap) {
    if (!settings) return false;
    uint8_t p_u8[2048], theme_u8[256] = {0}, excl_u8[1536] = {0};
    size_t pn = w_to_u8_buf(g_settings_path, p_u8, sizeof(p_u8));
    const wchar_t *tkey = settings->theme_key[0] ? settings->theme_key : get_theme(settings->theme)->key;
    size_t tn = w_to_u8_buf(tkey, theme_u8, sizeof(theme_u8));
    size_t en = w_to_u8_buf(settings->snippet_excluded_apps, excl_u8, sizeof(excl_u8));
    int32_t vals[SETTING_INT_COUNT] = {
        (int32_t)settings->theme,
        settings->start_with_windows ? 1 : 0,
        settings->start_hidden_in_tray ? 1 : 0,
        settings->show_tray_icon ? 1 : 0,
        settings->max_results,
        settings->window_width,
        (int32_t)settings->position_mode,
        settings->last_x,
        settings->last_y,
        settings->query_delay_ms,
        settings->wrap_selection ? 1 : 0,
        settings->show_icons ? 1 : 0,
        settings->show_subtitles ? 1 : 0,
        settings->show_badges ? 1 : 0,
        settings->show_shortcut_hints ? 1 : 0,
        settings->show_result_numbers ? 1 : 0,
        settings->calc_global ? 1 : 0,
        settings->usage_boost ? 1 : 0,
        settings->single_click_launch ? 1 : 0,
        settings->compact_empty_query ? 1 : 0,
        (int32_t)settings->search_engine,
        settings->snippet_global_expand ? 1 : 0,
        (int32_t)settings->snippet_trigger_mode,
        settings->snippet_palette_insert ? 1 : 0,
        settings->game_mode ? 1 : 0,
    };
    bool ok = pn > 0 && blaunch_save_settings_file(p_u8, pn, vals, SETTING_INT_COUNT,
                                                   theme_u8, tn, excl_u8, en) != 0;
    if (!ok) {
        if (err && err_cap) {
            wcsncpy(err, L"Could not write settings.ini.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    return true;
}

/* Query history persistence (delegated to Blood src/history_usage.blood). */
void history_load(void) {
}

void history_add(const wchar_t *query) {
    if (!g_history_path[0] || !query || !*query) return;
    uint8_t p_u8[2048], q_u8[1024];
    size_t pn = w_to_u8_buf(g_history_path, p_u8, sizeof(p_u8));
    size_t qn = w_to_u8_buf(query, q_u8, sizeof(q_u8));
    if (pn > 0 && qn > 0) {
        (void)blaunch_history_add_file(p_u8, pn, q_u8, qn);
    }
}

void history_clear(void) {
    if (!g_history_path[0]) return;
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_history_path, p_u8, sizeof(p_u8));
    if (pn > 0) {
        (void)blaunch_history_clear_file(p_u8, pn);
    }
}

/* Usage frequency / recency tracking (usage.tsv, max 512 entries).
   Parsing, merging, LRU eviction & atomic writes live in src/history_usage.blood;
   this small array caches entries for zero-I/O ranking lookups during search. */
enum { MAX_USAGE_ENTRIES = 512 };

typedef struct {
    wchar_t *key;       /* folded key */
    int32_t launches;
    int64_t last_ts;    /* Unix epoch seconds */
} UsageEntry;

static UsageEntry g_usage[MAX_USAGE_ENTRIES];
static int g_usage_count = 0;

static int64_t current_unix_seconds(void) {
    return blaunch_now_unix_sec();
}

static void usage_free_all(void) {
    for (int i = 0; i < g_usage_count; ++i) {
        free(g_usage[i].key);
        g_usage[i] = (UsageEntry){0};
    }
    g_usage_count = 0;
}

static int usage_find_folded(const wchar_t *folded) {
    for (int i = 0; i < g_usage_count; ++i) {
        if (g_usage[i].key && wcscmp(g_usage[i].key, folded) == 0) return i;
    }
    return -1;
}

void usage_load(void) {
    usage_free_all();
    if (!g_usage_path[0]) return;
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_usage_path, p_u8, sizeof(p_u8));
    if (pn == 0) return;
    enum { USAGE_PACK_CAP = 524288 };
    uint8_t *pack = (uint8_t *)malloc(USAGE_PACK_CAP);
    if (!pack) return;
    int32_t n = blaunch_load_usage_file(p_u8, pn, pack, USAGE_PACK_CAP);
    char *p = (char *)pack;
    for (int32_t i = 0; i < n && g_usage_count < MAX_USAGE_ENTRIES; ++i) {
        char *rec_end = strchr(p, '\x1E');
        if (!rec_end) break;
        *rec_end = '\0';
        char *sep1 = strchr(p, '\x1F');
        if (!sep1) { p = rec_end + 1; continue; }
        *sep1++ = '\0';
        char *sep2 = strchr(sep1, '\x1F');
        if (!sep2) { p = rec_end + 1; continue; }
        *sep2++ = '\0';
        long long launches = _atoi64(sep1);
        long long last_ts = _atoi64(sep2);
        if (launches > 0 && last_ts >= 0) {
            wchar_t key_w[1024];
            if (u8_to_wide_buf((const uint8_t *)p, strlen(p), key_w, ARRAYSIZE(key_w))) {
                wchar_t *folded = fold_text(key_w);
                if (folded && *folded) {
                    int existing = usage_find_folded(folded);
                    if (existing >= 0) {
                        free(folded);
                        if ((int64_t)g_usage[existing].launches + launches > INT32_MAX)
                            g_usage[existing].launches = INT32_MAX;
                        else
                            g_usage[existing].launches += (int32_t)launches;
                        if (last_ts > g_usage[existing].last_ts) g_usage[existing].last_ts = last_ts;
                    } else {
                        g_usage[g_usage_count].key = folded;
                        g_usage[g_usage_count].launches = launches > INT32_MAX ? INT32_MAX : (int32_t)launches;
                        g_usage[g_usage_count].last_ts = last_ts;
                        ++g_usage_count;
                    }
                } else {
                    free(folded);
                }
            }
        }
        p = rec_end + 1;
    }
    free(pack);
}

void usage_record(const wchar_t *key) {
    if (!g_usage_path[0] || !key || !*key) return;
    int64_t now = current_unix_seconds();
    uint8_t p_u8[2048], k_u8[1024];
    size_t pn = w_to_u8_buf(g_usage_path, p_u8, sizeof(p_u8));
    size_t kn = w_to_u8_buf(key, k_u8, sizeof(k_u8));
    if (pn > 0 && kn > 0) {
        (void)blaunch_usage_record_file(p_u8, pn, k_u8, kn, now);
    }
    usage_load();
}

void usage_clear(void) {
    usage_free_all();
    if (!g_usage_path[0]) return;
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_usage_path, p_u8, sizeof(p_u8));
    if (pn > 0) {
        (void)blaunch_usage_clear_file(p_u8, pn);
    }
}

int32_t usage_get_boost(const wchar_t *key) {
    if (!g_settings.usage_boost || !key || !*key) return 0;
    wchar_t *folded = fold_text(key);
    if (!folded) return 0;
    int idx = usage_find_folded(folded);
    free(folded);
    if (idx < 0) return 0;
    int64_t diff_sec = current_unix_seconds() - g_usage[idx].last_ts;
    if (diff_sec < 0) diff_sec = 0;
    int64_t age_hours = diff_sec / 3600;
    if (age_hours > INT32_MAX) age_hours = INT32_MAX;
    return blaunch_calc_usage_boost(g_usage[idx].launches, (int32_t)age_hours);
}

int32_t usage_get_count(const wchar_t *key) {
    if (!g_settings.usage_boost || !key || !*key) return 0;
    wchar_t *folded = fold_text(key);
    if (!folded) return 0;
    int idx = usage_find_folded(folded);
    free(folded);
    if (idx < 0) return 0;
    return g_usage[idx].launches;
}

int64_t usage_get_last_ts(const wchar_t *key) {
    if (!g_settings.usage_boost || !key || !*key) return 0;
    wchar_t *folded = fold_text(key);
    if (!folded) return 0;
    int idx = usage_find_folded(folded);
    free(folded);
    if (idx < 0) return 0;
    return g_usage[idx].last_ts;
}

/* Hotkey parsing, validation, formatting & file I/O live in Blood. */
bool validate_hotkey(Hotkey hk, wchar_t *err, size_t err_cap) {
    wchar_t dummy[1] = {0};
    return blaunch_validate_hotkey((uint32_t)hk.modifiers, (uint32_t)hk.key,
                                   err ? err : dummy, err ? err_cap : 1) != 0;
}

bool parse_hotkey_str(const wchar_t *value, Hotkey *out) {
    if (!value || !*value || !out) return false;
    uint32_t parsed[2] = {0, 0};
    if (!blaunch_parse_hotkey(value, wcslen(value), parsed, 2)) return false;
    out->modifiers = (UINT)parsed[0];
    out->key = (UINT)parsed[1];
    return true;
}

void format_hotkey_display(Hotkey hk, wchar_t *out, size_t cap) {
    if (!out || !cap) return;
    (void)blaunch_format_hotkey((uint32_t)hk.modifiers, (uint32_t)hk.key, 1, out, cap);
}

bool save_hotkeys(const Hotkey keys[2], wchar_t *err, size_t err_cap) {
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_key_path, p_u8, sizeof(p_u8));
    if (pn == 0 || blaunch_save_hotkeys_file(p_u8, pn,
                                             (uint32_t)keys[0].modifiers,
                                             (uint32_t)keys[0].key) == 0) {
        if (err && err_cap) {
            wcsncpy(err, L"Could not write shortcuts.ini.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    return true;
}

static bool read_hotkeys(Hotkey out[2]) {
    uint8_t p_u8[2048];
    size_t pn = w_to_u8_buf(g_key_path, p_u8, sizeof(p_u8));
    uint32_t mv[2] = {0, 0};
    if (pn == 0 || blaunch_load_hotkeys_file(p_u8, pn, mv, 2) == 0) return false;
    out[0].modifiers = (UINT)mv[0];
    out[0].key = (UINT)mv[1];
    out[1].modifiers = 0;
    out[1].key = 0;
    return true;
}

static bool same_key(Hotkey a, Hotkey b) {
    return a.modifiers == b.modifiers && a.key == b.key;
}

void reload_config(bool startup) {
    reload_themes();
    Settings loaded = default_settings();
    if (read_settings_file(&loaded)) {
        g_settings = loaded;
    } else if (startup) {
        g_settings = default_settings();
    }
    if (!g_settings.theme_key[0] || !apply_theme_by_key(g_settings.theme_key)) {
        apply_theme(g_settings.theme);
    }
    history_load();
    usage_load();
    if (!startup) {
        apply_tray_visibility(g_settings.show_tray_icon);
        plugins_reload();
    }
    Catalog cmd_replacement = {0};
    unsigned line = 0;
    if (read_commands(&cmd_replacement, &line)) {
        free_catalog(&g_commands);
        g_commands = cmd_replacement;
    } else if (line) {
        wchar_t message[220];
        swprintf(message, ARRAYSIZE(message),
                 L"Invalid or duplicate command on line %u of commands.tsv. Kept previous commands. Review in Library.", line);
        notify(message);
    }

    Catalog snip_replacement = {0};
    line = 0;
    if (read_snippets(&snip_replacement, &line)) {
        free_catalog(&g_snippets);
        g_snippets = snip_replacement;
    } else {
        wchar_t message[220] = L"Cannot read snippets.tsv as UTF-8. Kept the previous snippets. Review in Library.";
        if (line) swprintf(message, ARRAYSIZE(message),
                           L"Invalid or duplicate snippet on line %u. Kept the previous snippets. Review in Library.", line);
        notify(message);
    }
    rebuild_hits();

    Hotkey candidate[2];
    if (!read_hotkeys(candidate)) {
        if (!startup && g_window) request_tray_sync();
        notify(L"Invalid shortcut configuration. Using the previous shortcuts — update in Settings \u2192 Shortcuts.");
        return;
    }
    if (!startup && g_hotkeys_ok && same_key(g_keys[0], candidate[0]) &&
        same_key(g_keys[1], candidate[1])) return;
    memcpy(g_keys, candidate, sizeof(g_keys));
    /* Never call RegisterHotKey(NULL, ...) on the main thread before s_tray_hwnd exists;
       tray_thread_main registers g_keys on WM_CREATE and WM_TRAY_SYNC. */
    if (!startup && g_window) {
        request_tray_sync();
    }
}

static bool command_name_exists(const wchar_t *name, const wchar_t *ignore_name) {
    for (size_t i = 0; i < g_commands.count; ++i) {
        const wchar_t *cur = g_commands.items[i].name;
        if (ignore_name && _wcsicmp(cur, ignore_name) == 0) continue;
        if (_wcsicmp(cur, name) == 0) return true;
    }
    return false;
}

static bool snippet_trigger_exists(const wchar_t *trigger, const wchar_t *ignore_trigger) {
    for (size_t i = 0; i < g_snippets.count; ++i) {
        const wchar_t *cur = g_snippets.items[i].name;
        if (ignore_trigger && _wcsicmp(cur, ignore_trigger) == 0) continue;
        if (_wcsicmp(cur, trigger) == 0) return true;
    }
    return false;
}

static bool clone_catalog(const Catalog *src, Catalog *dst, const wchar_t *skip_name) {
    *dst = (Catalog){0};
    for (size_t i = 0; i < src->count; ++i) {
        const Item *it = &src->items[i];
        if (skip_name && _wcsicmp(it->name, skip_name) == 0) continue;
        if (!add_catalog_item(dst, it->kind, it->name, NULL, it->target, it->args, it->expansion)) {
            free_catalog(dst);
            return false;
        }
    }
    return true;
}

bool upsert_command(const wchar_t *old_name, const wchar_t *name,
                    const wchar_t *target, const wchar_t *args,
                    wchar_t *err, size_t err_cap) {
    if (!blaunch_valid_command_name(name, wcslen(name))) {
        wcsncpy(err, L"Enter a valid name (1-128 characters, no control chars).", err_cap - 1);
        return false;
    }
    if (!target || !*target || wcslen(target) > MAX_CMD_TARGET) {
        wcsncpy(err, L"Enter a target path, URL, or command.", err_cap - 1);
        return false;
    }
    if (args && wcslen(args) > MAX_CMD_ARGS) {
        wcsncpy(err, L"Arguments are too long (max 1024 characters).", err_cap - 1);
        return false;
    }
    if (command_name_exists(name, old_name)) {
        wcsncpy(err, L"A custom command with that name already exists.", err_cap - 1);
        return false;
    }
    if (!old_name && g_commands.count >= MAX_COMMANDS) {
        wcsncpy(err, L"Maximum number of custom commands reached.", err_cap - 1);
        return false;
    }
    Catalog next = {0};
    if (!clone_catalog(&g_commands, &next, old_name) ||
        !add_catalog_item(&next, ITEM_COMMAND, name, NULL, target, args ? args : L"", NULL)) {
        free_catalog(&next);
        wcsncpy(err, L"Out of memory while saving command.", err_cap - 1);
        return false;
    }
    sort_catalog(&next);
    if (!save_commands(&next)) {
        free_catalog(&next);
        wcsncpy(err, L"Could not write commands.tsv.", err_cap - 1);
        return false;
    }
    free_catalog(&g_commands);
    g_commands = next;
    rebuild_hits();
    return true;
}

bool delete_command_by_name(const wchar_t *name) {
    Catalog next = {0};
    if (!clone_catalog(&g_commands, &next, name)) return false;
    if (next.count == g_commands.count) {
        free_catalog(&next);
        return false;
    }
    sort_catalog(&next);
    if (!save_commands(&next)) {
        free_catalog(&next);
        return false;
    }
    free_catalog(&g_commands);
    g_commands = next;
    rebuild_hits();
    return true;
}

bool upsert_snippet(const wchar_t *old_trigger, const wchar_t *trigger,
                    const wchar_t *expansion, wchar_t *err, size_t err_cap) {
    if (!blaunch_valid_trigger(trigger, wcslen(trigger))) {
        wcsncpy(err, L"Trigger must start with ';' followed by ASCII letters, digits, '-' or '_'.", err_cap - 1);
        return false;
    }
    if (!expansion || !*expansion || wcslen(expansion) > MAX_EXPANSION) {
        wcsncpy(err, L"Enter expansion text (1-8192 characters).", err_cap - 1);
        return false;
    }
    if (snippet_trigger_exists(trigger, old_trigger)) {
        wcsncpy(err, L"A snippet with that trigger already exists.", err_cap - 1);
        return false;
    }
    if (!old_trigger && g_snippets.count >= MAX_SNIPPETS) {
        wcsncpy(err, L"Maximum number of snippets reached.", err_cap - 1);
        return false;
    }
    Catalog next = {0};
    if (!clone_catalog(&g_snippets, &next, old_trigger) ||
        !add_catalog_item(&next, ITEM_SNIPPET, trigger, NULL, NULL, NULL, expansion)) {
        free_catalog(&next);
        wcsncpy(err, L"Out of memory while saving snippet.", err_cap - 1);
        return false;
    }
    sort_catalog(&next);
    if (!save_snippets(&next)) {
        free_catalog(&next);
        wcsncpy(err, L"Could not write snippets.tsv.", err_cap - 1);
        return false;
    }
    free_catalog(&g_snippets);
    g_snippets = next;
    rebuild_hits();
    return true;
}

bool delete_snippet_by_trigger(const wchar_t *trigger) {
    Catalog next = {0};
    if (!clone_catalog(&g_snippets, &next, trigger)) return false;
    if (next.count == g_snippets.count) {
        free_catalog(&next);
        return false;
    }
    sort_catalog(&next);
    if (!save_snippets(&next)) {
        free_catalog(&next);
        return false;
    }
    free_catalog(&g_snippets);
    g_snippets = next;
    rebuild_hits();
    return true;
}

static wchar_t *normalize_app_identity(IShellFolder *folder, PITEMID_CHILD child) {
    STRRET parse;
    wchar_t buf[2048];
    if (FAILED(IShellFolder_GetDisplayNameOf(folder, child, SHGDN_FORPARSING, &parse)) ||
        FAILED(StrRetToBufW(&parse, child, buf, ARRAYSIZE(buf)))) {
        return NULL;
    }
    wchar_t *start = buf;
    while (*start == L' ' || *start == L'\t' || *start == L'\r' || *start == L'\n') ++start;
    size_t len = wcslen(start);
    while (len > 0 && (start[len - 1] == L' ' || start[len - 1] == L'\t' ||
                       start[len - 1] == L'\r' || start[len - 1] == L'\n')) {
        start[--len] = L'\0';
    }
    if (len == 0) return NULL;
    for (size_t i = 0; i < len; ++i) {
        if (start[i] == L'/') start[i] = L'\\';
    }
    /* Strip redundant trailing backslash unless it is a drive root like "C:\" */
    while (len > 1 && start[len - 1] == L'\\' && !(len == 3 && start[1] == L':')) {
        start[--len] = L'\0';
    }
    return fold_text(start);
}

/* Async Windows Start Menu / Store app discovery via FOLDERID_AppsFolder */
static DWORD WINAPI scan_apps(void *unused) {
    (void)unused;
    HRESULT initialized = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    PIDLIST_ABSOLUTE root = NULL;
    IShellFolder *folder = NULL;
    IEnumIDList *iter = NULL;
    Catalog result = {0};
    wchar_t **identities = NULL;
    size_t id_cap = 0;
    bool ok = SUCCEEDED(initialized) &&
        SUCCEEDED(SHGetKnownFolderIDList(&FOLDERID_AppsFolder, 0, NULL, &root)) &&
        SUCCEEDED(SHBindToObject(NULL, root, NULL, &IID_IShellFolder, (void **)&folder)) &&
        SUCCEEDED(IShellFolder_EnumObjects(folder, NULL, SHCONTF_NONFOLDERS, &iter));
    if (ok && iter) {
        PITEMID_CHILD child;
        while (IEnumIDList_Next(iter, 1, &child, NULL) == S_OK) {
            STRRET title;
            wchar_t name[512];
            if (SUCCEEDED(IShellFolder_GetDisplayNameOf(folder, child, SHGDN_NORMAL, &title)) &&
                SUCCEEDED(StrRetToBufW(&title, child, name, ARRAYSIZE(name))) && *name) {
                if (!blaunch_should_index_app(name, wcslen(name))) {
                    CoTaskMemFree(child);
                    continue;
                }
                wchar_t *folded = fold_text(name);
                if (!folded) {
                    CoTaskMemFree(child);
                    ok = false;
                    break;
                }
                wchar_t *cur_id = normalize_app_identity(folder, child);
                /* Deduplicate only true duplicates (same normalized AUMID/path identity).
                 * Two distinct apps sharing a display name are kept. Only fall back to
                 * display-name deduplication when neither item exposes a parsing identity. */
                bool is_dup = false;
                for (size_t j = 0; j < result.count; ++j) {
                    if (cur_id && identities[j]) {
                        if (wcscmp(identities[j], cur_id) == 0) {
                            is_dup = true;
                            break;
                        }
                    } else if (!cur_id && !identities[j] &&
                               result.items[j].fold && wcscmp(result.items[j].fold, folded) == 0) {
                        is_dup = true;
                        break;
                    }
                }
                free(folded);
                if (is_dup) {
                    free(cur_id);
                    CoTaskMemFree(child);
                    continue;
                }
                PIDLIST_ABSOLUTE id = ILCombine(root, child);
                if (id) {
                    if (result.count == id_cap) {
                        size_t next_cap = id_cap ? id_cap * 2 : 32;
                        wchar_t **next_ids = realloc(identities, next_cap * sizeof(*next_ids));
                        if (!next_ids) {
                            free(cur_id);
                            CoTaskMemFree(id);
                            ok = false;
                        } else {
                            identities = next_ids;
                            id_cap = next_cap;
                        }
                    }
                    if (ok) {
                        size_t idx = result.count;
                        if (!add_catalog_item(&result, ITEM_APP, name, id, NULL, NULL, NULL)) {
                            free(cur_id);
                            CoTaskMemFree(id);
                            ok = false;
                        } else {
                            identities[idx] = cur_id;
                        }
                    }
                } else {
                    free(cur_id);
                }
            }
            CoTaskMemFree(child);
            if (!ok) break;
        }
    }
    if (identities) {
        for (size_t i = 0; i < result.count; ++i) free(identities[i]);
        free(identities);
    }
    if (iter) IEnumIDList_Release(iter);
    if (folder) IShellFolder_Release(folder);
    CoTaskMemFree(root);
    if (SUCCEEDED(initialized)) CoUninitialize();
    sort_catalog(&result);
    index_job.result = result;
    index_job.ok = ok;
    PostMessageW(g_window, INDEX_READY, 0, 0);
    return 0;
}

void refresh_apps(void) {
    if (!index_job.thread) {
        index_job.thread = CreateThread(NULL, 0, scan_apps, NULL, 0, NULL);
        g_index_running = index_job.thread != NULL;
        g_index_failed = !index_job.thread;
    }
}

void finish_scan(bool use_result) {
    if (!index_job.thread) return;
    WaitForSingleObject(index_job.thread, INFINITE);
    CloseHandle(index_job.thread);
    index_job.thread = NULL;
    g_index_running = false;
    if (use_result && index_job.ok) {
        free_catalog(&g_apps);
        g_apps = index_job.result;
    } else {
        free_catalog(&index_job.result);
    }
    index_job.result = (Catalog){0};
    g_index_failed = !index_job.ok;
    if (use_result) rebuild_hits();
}
