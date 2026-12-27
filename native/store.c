#include "blaunch.h"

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

Settings default_settings(void) {
    return (Settings){
        .theme = THEME_BLOOD,
        .theme_key = L"blood",
        .start_with_windows = false,
        .start_hidden_in_tray = true,
        .show_tray_icon = true,
        .always_on_top = true,
        .hide_on_blur = true,
        .open_on_cursor_monitor = false,
        .remember_last_query = false,
        .max_results = MAX_ROWS_DEFAULT,
        .window_width = WIDTH,
        .opacity = 100,
        .backdrop = BACKDROP_NONE,
        .corners = CORNERS_ROUND,
        .position_mode = POS_UPPER,
        .last_x = -1,
        .last_y = -1,
        .query_delay_ms = 0,
        .wrap_selection = true,
        .show_icons = true,
        .show_subtitles = true,
        .show_badges = true,
        .show_shortcut_hints = true,
        .show_result_numbers = false,
        .calc_global = true,
        .usage_boost = true,
        .single_click_launch = true,
        .esc_clears_first = true,
        .compact_empty_query = false,
        .search_engine = SEARCH_ENGINE_GOOGLE,
        .snippet_global_expand = true,
        .snippet_trigger_mode = SNIP_TRIG_IMMEDIATE,
        .snippet_palette_insert = true,
        .snippet_excluded_apps = L""
    };
}

#ifdef _WIN32
static const wchar_t autostart_reg_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t autostart_reg_val[] = L"BLaunch";

bool platform_set_autostart(bool enabled, wchar_t *err, size_t err_cap) {
    HKEY key = NULL;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, autostart_reg_key, 0, NULL,
                              REG_OPTION_NON_VOLATILE, KEY_SET_VALUE | KEY_QUERY_VALUE,
                              NULL, &key, NULL);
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

static bool seed_file(const wchar_t *path, const char *data) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS;
    }
    DWORD length = (DWORD)strlen(data), written = 0;
    BOOL ok = WriteFile(file, data, length, &written, NULL);
    CloseHandle(file);
    if (!ok || written != length) {
        DeleteFileW(path);
        return false;
    }
    return true;
}

bool setup_config(void) {
    wchar_t directory[960];
    DWORD size = GetEnvironmentVariableW(L"BLAUNCH_CONFIG_DIR", directory, ARRAYSIZE(directory));
    if (size >= ARRAYSIZE(directory)) return false;
    if (!size) {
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
        swprintf(g_usage_path, ARRAYSIZE(g_usage_path), L"%ls\\usage.tsv", directory) < 0)
        return false;
    int created = SHCreateDirectoryExW(NULL, directory, NULL);
    if (created != ERROR_SUCCESS && created != ERROR_ALREADY_EXISTS &&
        created != ERROR_FILE_EXISTS) return false;
    int created_plugins = SHCreateDirectoryExW(NULL, g_plugins_dir, NULL);
    if (created_plugins != ERROR_SUCCESS && created_plugins != ERROR_ALREADY_EXISTS &&
        created_plugins != ERROR_FILE_EXISTS) return false;
    int created_pdata = SHCreateDirectoryExW(NULL, g_plugin_data_dir, NULL);
    if (created_pdata != ERROR_SUCCESS && created_pdata != ERROR_ALREADY_EXISTS &&
        created_pdata != ERROR_FILE_EXISTS) return false;
    int created_themes = SHCreateDirectoryExW(NULL, g_themes_dir, NULL);
    if (created_themes != ERROR_SUCCESS && created_themes != ERROR_ALREADY_EXISTS &&
        created_themes != ERROR_FILE_EXISTS) return false;
    bool cmds = seed_file(g_command_path,
        "# Name<TAB>Target<TAB>OptionalArgs. Save as UTF-8.\r\n"
        "# Add custom commands, URLs, scripts, or shortcuts here, or press Ctrl+N in BLaunch.\r\n");
    bool snips = seed_file(g_snippet_path,
        "# Trigger<TAB>Text. Save as UTF-8.\r\n"
        ";thanks\tThanks for your help!\r\n"
        ";brb\tBe right back.\r\n"
        ";sign\tBest,\\nYour name\r\n");
    bool shortcuts = seed_file(g_key_path,
        "# Save and choose Reload configuration in the tray, or configure in Settings > Shortcuts.\r\n"
        "launcher=Shift+Esc\r\n");
    bool prefs = seed_file(g_settings_path,
        "# BLaunch preferences. Unknown keys are ignored for future compatibility.\r\n"
        "theme=blood\r\n"
        "start_with_windows=false\r\n"
        "start_hidden_in_tray=true\r\n"
        "show_tray_icon=true\r\n"
        "always_on_top=true\r\n"
        "hide_on_blur=true\r\n"
        "open_on_cursor_monitor=false\r\n"
        "remember_last_query=false\r\n"
        "max_results=7\r\n"
        "window_width=660\r\n"
        "opacity=100\r\n"
        "backdrop=none\r\n"
        "corners=round\r\n"
        "position_mode=upper\r\n"
        "last_x=-1\r\n"
        "last_y=-1\r\n"
        "query_delay_ms=0\r\n"
        "wrap_selection=true\r\n"
        "show_icons=true\r\n"
        "show_subtitles=true\r\n"
        "show_badges=true\r\n"
        "show_shortcut_hints=true\r\n"
        "show_result_numbers=false\r\n"
        "calc_global=true\r\n"
        "usage_boost=true\r\n"
        "single_click_launch=true\r\n"
        "esc_clears_first=true\r\n"
        "compact_empty_query=false\r\n"
        "search_engine=google\r\n"
        "snippet_global_expand=true\r\n"
        "snippet_trigger_mode=immediate\r\n"
        "snippet_palette_insert=true\r\n"
        "snippet_excluded_apps=\r\n");
    bool plugin_cfg = seed_file(g_plugin_cfg_path,
        "# BLaunch plugin configuration.\r\n"
        "# First-party (1P) plugins are built-in, out-of-the-box (OOB), and officially supported.\r\n"
        "# Third-party (3P) plugins are external JSON-RPC extensions in plugins\\; they are user-managed and unsupported.\r\n"
        "# Format: <plugin_id><Tab><enabled 0|1><Tab><action_keyword>\r\n");
    return cmds && snips && shortcuts && prefs && plugin_cfg;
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

static wchar_t *read_utf8(const wchar_t *path) {
    return read_utf8_file(path, 1024u * 1024u);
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

static bool write_utf8_atomic(const wchar_t *path, const wchar_t *wide_text) {
    return write_utf8_file_atomic(path, wide_text);
}

static wchar_t *next_line(wchar_t **rest) {
    if (!*rest) return NULL;
    wchar_t *line = *rest, *eol = wcschr(line, L'\n');
    *rest = eol ? eol + 1 : NULL;
    if (!eol) eol = line + wcslen(line);
    if (eol > line && eol[-1] == L'\r') --eol;
    *eol = L'\0';
    return line;
}

/* TSV escaping/unescaping delegated to Blood (src/store_io.blood). */
static bool unescape_text(wchar_t *value, bool allow_empty, size_t max_len) {
    if (!value) return false;
    size_t cap = max_len + 2;
    wchar_t *tmp = malloc(cap * sizeof(*tmp));
    if (!tmp) return false;
    int ok = blaunch_unescape_tsv(value, wcslen(value), allow_empty ? 1 : 0, (int32_t)max_len, tmp, cap);
    if (ok) wcsncpy(value, tmp, wcslen(tmp) + 1);
    free(tmp);
    return ok != 0;
}

typedef struct {
    wchar_t *data;
    size_t len;
    size_t cap;
} WBuf;

static bool wbuf_append_n(WBuf *b, const wchar_t *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->len + n + 1) cap *= 2;
        wchar_t *p = realloc(b->data, cap * sizeof(*p));
        if (!p) return false;
        b->data = p;
        b->cap = cap;
    }
    wmemcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = L'\0';
    return true;
}

static bool wbuf_append(WBuf *b, const wchar_t *s) {
    return wbuf_append_n(b, s, wcslen(s));
}

static bool wbuf_append_escaped(WBuf *b, const wchar_t *s) {
    if (!s) return true;
    size_t len = wcslen(s);
    size_t cap = len * 2 + 2;
    wchar_t *tmp = malloc(cap * sizeof(*tmp));
    if (!tmp) return false;
    uint32_t n = blaunch_escape_tsv(s, len, tmp, cap);
    bool ok = wbuf_append_n(b, tmp, (size_t)n);
    free(tmp);
    return ok;
}

static bool read_commands(Catalog *result, unsigned *bad_line) {
    wchar_t *data = read_utf8(g_command_path);
    if (!data) return false;
    wchar_t *rest = data, *line;
    unsigned n = 0;
    bool ok = true;
    while ((line = next_line(&rest))) {
        ++n;
        if (!*line || *line == L'#') continue;
        wchar_t *tab1 = wcschr(line, L'\t');
        if (!tab1) { ok = false; break; }
        *tab1 = L'\0';
        wchar_t *target = tab1 + 1;
        wchar_t *tab2 = wcschr(target, L'\t');
        wchar_t *args = L"";
        if (tab2) {
            *tab2 = L'\0';
            args = tab2 + 1;
        }
        if (result->count == MAX_COMMANDS ||
            !blaunch_valid_command_name(line, wcslen(line)) ||
            !unescape_text(target, false, MAX_CMD_TARGET) ||
            !unescape_text(args, true, MAX_CMD_ARGS)) {
            ok = false;
            break;
        }
        for (size_t i = 0; i < result->count; ++i) {
            if (_wcsicmp(line, result->items[i].name) == 0) { ok = false; break; }
        }
        if (!ok || !add_catalog_item(result, ITEM_COMMAND, line, NULL, target, args, NULL)) {
            ok = false;
            break;
        }
    }
    free(data);
    if (!ok) {
        *bad_line = n;
        free_catalog(result);
        return false;
    }
    sort_catalog(result);
    return true;
}

static bool save_commands(const Catalog *catalog) {
    WBuf b = {0};
    bool ok = wbuf_append(&b,
        L"# Name<TAB>Target<TAB>OptionalArgs. Save as UTF-8.\r\n"
        L"# Managed by BLaunch. Press Ctrl+N in the launcher to add a command.\r\n");
    for (size_t i = 0; ok && i < catalog->count; ++i) {
        const Item *it = &catalog->items[i];
        ok = wbuf_append(&b, it->name) &&
             wbuf_append(&b, L"\t") &&
             wbuf_append_escaped(&b, it->target ? it->target : L"");
        if (ok && it->args && *it->args) {
            ok = wbuf_append(&b, L"\t") && wbuf_append_escaped(&b, it->args);
        }
        if (ok) ok = wbuf_append(&b, L"\r\n");
    }
    if (ok) ok = write_utf8_atomic(g_command_path, b.data);
    free(b.data);
    return ok;
}

static bool read_snippets(Catalog *result, unsigned *bad_line) {
    wchar_t *data = read_utf8(g_snippet_path);
    if (!data) return false;
    wchar_t *rest = data, *line;
    unsigned n = 0;
    bool ok = true;
    while ((line = next_line(&rest))) {
        ++n;
        if (!*line || *line == L'#') continue;
        wchar_t *tab = wcschr(line, L'\t');
        if (!tab) { ok = false; break; }
        *tab = L'\0';
        if (result->count == MAX_SNIPPETS ||
            !blaunch_valid_trigger(line, wcslen(line)) ||
            !unescape_text(tab + 1, false, MAX_EXPANSION)) {
            ok = false;
            break;
        }
        for (size_t i = 0; i < result->count; ++i) {
            if (_wcsicmp(line, result->items[i].name) == 0) { ok = false; break; }
        }
        if (!ok || !add_catalog_item(result, ITEM_SNIPPET, line, NULL, NULL, NULL, tab + 1)) {
            ok = false;
            break;
        }
    }
    free(data);
    if (!ok) {
        *bad_line = n;
        free_catalog(result);
        return false;
    }
    sort_catalog(result);
    return true;
}

static bool save_snippets(const Catalog *catalog) {
    WBuf b = {0};
    bool ok = wbuf_append(&b, L"# Trigger<TAB>Text. Save as UTF-8.\r\n");
    for (size_t i = 0; ok && i < catalog->count; ++i) {
        const Item *it = &catalog->items[i];
        ok = wbuf_append(&b, it->name) &&
             wbuf_append(&b, L"\t") &&
             wbuf_append_escaped(&b, it->expansion ? it->expansion : L"") &&
             wbuf_append(&b, L"\r\n");
    }
    if (ok) ok = write_utf8_atomic(g_snippet_path, b.data);
    free(b.data);
    return ok;
}

static bool parse_bool_val(const wchar_t *v, bool fallback) {
    if (!v) return fallback;
    return blaunch_parse_bool(v, wcslen(v), fallback ? 1 : 0) != 0;
}

static int clamp_int(int val, int min_v, int max_v) {
    return (int)blaunch_clamp_int((int32_t)val, (int32_t)min_v, (int32_t)max_v);
}

static bool parse_int_val(const wchar_t *v, int *out) {
    if (!v || !out) return false;
    int32_t parsed = 0;
    if (!blaunch_parse_int(v, wcslen(v), &parsed, 1)) return false;
    *out = (int)parsed;
    return true;
}

static BackdropMode parse_backdrop_mode(const wchar_t *v, BackdropMode fallback) {
    if (!v) return fallback;
    return (BackdropMode)blaunch_parse_backdrop_mode(v, wcslen(v), (int32_t)fallback);
}

static const wchar_t *backdrop_mode_name(BackdropMode mode) {
    switch (mode) {
        case BACKDROP_MICA:    return L"mica";
        case BACKDROP_ACRYLIC: return L"acrylic";
        case BACKDROP_TABBED:  return L"tabbed";
        default:               return L"none";
    }
}

static CornerMode parse_corner_mode(const wchar_t *v, CornerMode fallback) {
    if (!v) return fallback;
    return (CornerMode)blaunch_parse_corner_mode(v, wcslen(v), (int32_t)fallback);
}

static const wchar_t *corner_mode_name(CornerMode mode) {
    switch (mode) {
        case CORNERS_SMALL:  return L"small";
        case CORNERS_SQUARE: return L"square";
        default:             return L"round";
    }
}

static PositionMode parse_position_mode(const wchar_t *v, PositionMode fallback) {
    if (!v) return fallback;
    return (PositionMode)blaunch_parse_position_mode(v, wcslen(v), (int32_t)fallback);
}

static const wchar_t *position_mode_name(PositionMode mode) {
    switch (mode) {
        case POS_CENTER:   return L"center";
        case POS_REMEMBER: return L"remember";
        default:           return L"upper";
    }
}

static SearchEngine parse_search_engine(const wchar_t *v, SearchEngine fallback) {
    if (!v) return fallback;
    return (SearchEngine)blaunch_parse_search_engine(v, wcslen(v), (int32_t)fallback);
}

static const wchar_t *search_engine_name(SearchEngine engine) {
    switch (engine) {
        case SEARCH_ENGINE_DDG:    return L"duckduckgo";
        case SEARCH_ENGINE_BING:   return L"bing";
        case SEARCH_ENGINE_GITHUB: return L"github";
        default:                   return L"google";
    }
}

static SnippetTriggerMode parse_expander_trigger_mode(const wchar_t *v, SnippetTriggerMode fallback) {
    if (!v) return fallback;
    return (SnippetTriggerMode)blaunch_parse_expander_trigger_mode(v, wcslen(v), (int32_t)fallback);
}

static const wchar_t *expander_trigger_mode_name(SnippetTriggerMode mode) {
    switch (mode) {
        case SNIP_TRIG_TAB:       return L"tab";
        case SNIP_TRIG_SPACE:     return L"space";
        case SNIP_TRIG_ENTER:     return L"enter";
        case SNIP_TRIG_SPACE_TAB: return L"space_tab";
        default:                  return L"immediate";
    }
}

static bool wbuf_append_kv_bool(WBuf *b, const wchar_t *key, bool val) {
    return wbuf_append(b, key) &&
           wbuf_append(b, L"=") &&
           wbuf_append(b, val ? L"true\r\n" : L"false\r\n");
}

static bool wbuf_append_kv_str(WBuf *b, const wchar_t *key, const wchar_t *val) {
    return wbuf_append(b, key) &&
           wbuf_append(b, L"=") &&
           wbuf_append(b, val) &&
           wbuf_append(b, L"\r\n");
}

static bool wbuf_append_kv_int(WBuf *b, const wchar_t *key, int val) {
    wchar_t num[32];
    if (swprintf(num, ARRAYSIZE(num), L"%d\r\n", val) < 0) return false;
    return wbuf_append(b, key) && wbuf_append(b, L"=") && wbuf_append(b, num);
}

static bool read_settings_file(Settings *out) {
    Settings s = default_settings();
    wchar_t *data = read_utf8(g_settings_path);
    if (!data) {
        *out = s;
        return false;
    }
    wchar_t *rest = data, *line;
    while ((line = next_line(&rest))) {
        while (*line == L' ' || *line == L'\t') ++line;
        if (!*line || *line == L'#' || *line == L';' || *line == L'[') continue;
        wchar_t *sep = wcschr(line, L'=');
        if (!sep) continue;
        *sep = L'\0';
        wchar_t *k = line;
        wchar_t *v = sep + 1;
        size_t kl = wcslen(k);
        while (kl && (k[kl - 1] == L' ' || k[kl - 1] == L'\t')) k[--kl] = L'\0';
        while (*v == L' ' || *v == L'\t') ++v;
        size_t vl = wcslen(v);
        while (vl && (v[vl - 1] == L' ' || v[vl - 1] == L'\t')) v[--vl] = L'\0';

        int iv = 0;
        if (!_wcsicmp(k, L"theme")) {
            if (*v) {
                wchar_t *folded = fold_text(v);
                wcsncpy(s.theme_key, folded ? folded : v, ARRAYSIZE(s.theme_key) - 1);
                s.theme_key[ARRAYSIZE(s.theme_key) - 1] = L'\0';
                free(folded);
                s.theme = parse_theme_id(v);
            }
        }
        else if (!_wcsicmp(k, L"start_with_windows")) s.start_with_windows = parse_bool_val(v, s.start_with_windows);
        else if (!_wcsicmp(k, L"start_hidden_in_tray")) s.start_hidden_in_tray = parse_bool_val(v, s.start_hidden_in_tray);
        else if (!_wcsicmp(k, L"show_tray_icon")) s.show_tray_icon = parse_bool_val(v, s.show_tray_icon);
        else if (!_wcsicmp(k, L"always_on_top")) s.always_on_top = parse_bool_val(v, s.always_on_top);
        else if (!_wcsicmp(k, L"hide_on_blur")) s.hide_on_blur = parse_bool_val(v, s.hide_on_blur);
        else if (!_wcsicmp(k, L"open_on_cursor_monitor")) s.open_on_cursor_monitor = parse_bool_val(v, s.open_on_cursor_monitor);
        else if (!_wcsicmp(k, L"remember_last_query")) s.remember_last_query = parse_bool_val(v, s.remember_last_query);
        else if (!_wcsicmp(k, L"max_results")) {
            if (parse_int_val(v, &iv)) s.max_results = clamp_int(iv, MAX_ROWS_MIN, MAX_ROWS_CAP);
        }
        else if (!_wcsicmp(k, L"window_width")) {
            if (parse_int_val(v, &iv)) s.window_width = clamp_int(iv, WIDTH_MIN, WIDTH_MAX);
        }
        else if (!_wcsicmp(k, L"opacity")) {
            if (parse_int_val(v, &iv)) s.opacity = clamp_int(iv, OPACITY_MIN, OPACITY_MAX);
        }
        else if (!_wcsicmp(k, L"backdrop")) s.backdrop = parse_backdrop_mode(v, s.backdrop);
        else if (!_wcsicmp(k, L"corners")) s.corners = parse_corner_mode(v, s.corners);
        else if (!_wcsicmp(k, L"position_mode")) s.position_mode = parse_position_mode(v, s.position_mode);
        else if (!_wcsicmp(k, L"last_x")) {
            if (parse_int_val(v, &iv)) s.last_x = iv;
        }
        else if (!_wcsicmp(k, L"last_y")) {
            if (parse_int_val(v, &iv)) s.last_y = iv;
        }
        else if (!_wcsicmp(k, L"query_delay_ms")) {
            if (parse_int_val(v, &iv)) s.query_delay_ms = clamp_int(iv, 0, QUERY_DELAY_MAX);
        }
        else if (!_wcsicmp(k, L"wrap_selection")) s.wrap_selection = parse_bool_val(v, s.wrap_selection);
        else if (!_wcsicmp(k, L"show_icons")) s.show_icons = parse_bool_val(v, s.show_icons);
        else if (!_wcsicmp(k, L"show_subtitles")) s.show_subtitles = parse_bool_val(v, s.show_subtitles);
        else if (!_wcsicmp(k, L"show_badges")) s.show_badges = parse_bool_val(v, s.show_badges);
        else if (!_wcsicmp(k, L"show_shortcut_hints")) s.show_shortcut_hints = parse_bool_val(v, s.show_shortcut_hints);
        else if (!_wcsicmp(k, L"show_result_numbers")) s.show_result_numbers = parse_bool_val(v, s.show_result_numbers);
        else if (!_wcsicmp(k, L"calc_global")) s.calc_global = parse_bool_val(v, s.calc_global);
        else if (!_wcsicmp(k, L"usage_boost")) s.usage_boost = parse_bool_val(v, s.usage_boost);
        else if (!_wcsicmp(k, L"single_click_launch")) s.single_click_launch = parse_bool_val(v, s.single_click_launch);
        else if (!_wcsicmp(k, L"esc_clears_first")) s.esc_clears_first = parse_bool_val(v, s.esc_clears_first);
        else if (!_wcsicmp(k, L"compact_empty_query")) s.compact_empty_query = parse_bool_val(v, s.compact_empty_query);
        else if (!_wcsicmp(k, L"search_engine")) s.search_engine = parse_search_engine(v, s.search_engine);
        else if (!_wcsicmp(k, L"snippet_global_expand")) s.snippet_global_expand = parse_bool_val(v, s.snippet_global_expand);
        else if (!_wcsicmp(k, L"snippet_trigger_mode")) s.snippet_trigger_mode = parse_expander_trigger_mode(v, s.snippet_trigger_mode);
        else if (!_wcsicmp(k, L"snippet_palette_insert")) s.snippet_palette_insert = parse_bool_val(v, s.snippet_palette_insert);
        else if (!_wcsicmp(k, L"snippet_excluded_apps")) {
            wcsncpy(s.snippet_excluded_apps, v, ARRAYSIZE(s.snippet_excluded_apps) - 1);
            s.snippet_excluded_apps[ARRAYSIZE(s.snippet_excluded_apps) - 1] = L'\0';
        }
        /* Unknown keys are silently ignored so future/cross-platform options remain safe */
    }
    free(data);
    *out = s;
    return true;
}

bool save_settings(const Settings *settings, wchar_t *err, size_t err_cap) {
    if (!settings) return false;
    int max_r = clamp_int(settings->max_results, MAX_ROWS_MIN, MAX_ROWS_CAP);
    int win_w = clamp_int(settings->window_width, WIDTH_MIN, WIDTH_MAX);
    int opac = clamp_int(settings->opacity, OPACITY_MIN, OPACITY_MAX);
    int delay = clamp_int(settings->query_delay_ms, 0, QUERY_DELAY_MAX);
    const wchar_t *tkey = settings->theme_key[0] ? settings->theme_key : get_theme(settings->theme)->key;

    WBuf b = {0};
    bool ok = wbuf_append(&b, L"# BLaunch preferences. Unknown keys are ignored for future compatibility.\r\n") &&
              wbuf_append_kv_str(&b, L"theme", tkey) &&
              wbuf_append_kv_bool(&b, L"start_with_windows", settings->start_with_windows) &&
              wbuf_append_kv_bool(&b, L"start_hidden_in_tray", settings->start_hidden_in_tray) &&
              wbuf_append_kv_bool(&b, L"show_tray_icon", settings->show_tray_icon) &&
              wbuf_append_kv_bool(&b, L"always_on_top", settings->always_on_top) &&
              wbuf_append_kv_bool(&b, L"hide_on_blur", settings->hide_on_blur) &&
              wbuf_append_kv_bool(&b, L"open_on_cursor_monitor", settings->open_on_cursor_monitor) &&
              wbuf_append_kv_bool(&b, L"remember_last_query", settings->remember_last_query) &&
              wbuf_append_kv_int(&b, L"max_results", max_r) &&
              wbuf_append_kv_int(&b, L"window_width", win_w) &&
              wbuf_append_kv_int(&b, L"opacity", opac) &&
              wbuf_append_kv_str(&b, L"backdrop", backdrop_mode_name(settings->backdrop)) &&
              wbuf_append_kv_str(&b, L"corners", corner_mode_name(settings->corners)) &&
              wbuf_append_kv_str(&b, L"position_mode", position_mode_name(settings->position_mode)) &&
              wbuf_append_kv_int(&b, L"last_x", settings->last_x) &&
              wbuf_append_kv_int(&b, L"last_y", settings->last_y) &&
              wbuf_append_kv_int(&b, L"query_delay_ms", delay) &&
              wbuf_append_kv_bool(&b, L"wrap_selection", settings->wrap_selection) &&
              wbuf_append_kv_bool(&b, L"show_icons", settings->show_icons) &&
              wbuf_append_kv_bool(&b, L"show_subtitles", settings->show_subtitles) &&
              wbuf_append_kv_bool(&b, L"show_badges", settings->show_badges) &&
              wbuf_append_kv_bool(&b, L"show_shortcut_hints", settings->show_shortcut_hints) &&
              wbuf_append_kv_bool(&b, L"show_result_numbers", settings->show_result_numbers) &&
              wbuf_append_kv_bool(&b, L"calc_global", settings->calc_global) &&
              wbuf_append_kv_bool(&b, L"usage_boost", settings->usage_boost) &&
              wbuf_append_kv_bool(&b, L"single_click_launch", settings->single_click_launch) &&
              wbuf_append_kv_bool(&b, L"esc_clears_first", settings->esc_clears_first) &&
              wbuf_append_kv_bool(&b, L"compact_empty_query", settings->compact_empty_query) &&
              wbuf_append_kv_str(&b, L"search_engine", search_engine_name(settings->search_engine)) &&
              wbuf_append_kv_bool(&b, L"snippet_global_expand", settings->snippet_global_expand) &&
              wbuf_append_kv_str(&b, L"snippet_trigger_mode", expander_trigger_mode_name(settings->snippet_trigger_mode)) &&
              wbuf_append_kv_bool(&b, L"snippet_palette_insert", settings->snippet_palette_insert) &&
              wbuf_append_kv_str(&b, L"snippet_excluded_apps", settings->snippet_excluded_apps);
    if (ok) ok = write_utf8_file_atomic(g_settings_path, b.data);
    free(b.data);
    if (!ok) {
        if (err && err_cap) {
            wcsncpy(err, L"Could not write settings.ini.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    return true;
}

/* Query history (history.tsv) — parsing, dedup, MRU & atomic writes live in src/history_usage.blood */
static size_t w_to_u8_buf(const wchar_t *src, uint8_t *dst, size_t cap) {
    if (!src || !dst || cap == 0) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, (char *)dst, (int)cap, NULL, NULL);
    if (n <= 1) return 0;
    return (size_t)(n - 1);
}

void history_load(void) {
    /* Blood history_add_file reads/updates history.tsv directly on disk via std.sys.Fs. */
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
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    const uint64_t WINDOWS_TICK = 10000000ULL;
    const uint64_t SEC_TO_UNIX_EPOCH = 11644473600ULL;
    if (uli.QuadPart < SEC_TO_UNIX_EPOCH * WINDOWS_TICK) return 0;
    return (int64_t)(uli.QuadPart / WINDOWS_TICK - SEC_TO_UNIX_EPOCH);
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
    wchar_t *data = read_utf8_file(g_usage_path, 512u * 1024u);
    if (!data) return;
    wchar_t *rest = data, *line;
    while ((line = next_line(&rest)) && g_usage_count < MAX_USAGE_ENTRIES) {
        if (!*line || *line == L'#') continue;
        uint8_t line_u8[2048], key_u8[1024];
        size_t ln = w_to_u8_buf(line, line_u8, sizeof(line_u8));
        if (ln == 0) continue;
        int64_t vals[2] = {0, 0};
        int32_t kn = blaunch_parse_usage_line(line_u8, ln, key_u8, sizeof(key_u8), vals, 2);
        if (kn <= 0) continue;
        wchar_t key_w[1024];
        int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)key_u8, kn, key_w, (int)ARRAYSIZE(key_w) - 1);
        if (wn <= 0) continue;
        key_w[wn] = L'\0';
        wchar_t *folded = fold_text(key_w);
        if (!folded || !*folded) {
            free(folded);
            continue;
        }
        int existing = usage_find_folded(folded);
        if (existing >= 0) {
            free(folded);
            if ((int64_t)g_usage[existing].launches + vals[0] > INT32_MAX)
                g_usage[existing].launches = INT32_MAX;
            else
                g_usage[existing].launches += (int32_t)vals[0];
            if (vals[1] > g_usage[existing].last_ts) g_usage[existing].last_ts = vals[1];
            continue;
        }
        g_usage[g_usage_count].key = folded;
        g_usage[g_usage_count].launches = vals[0] > INT32_MAX ? INT32_MAX : (int32_t)vals[0];
        g_usage[g_usage_count].last_ts = vals[1];
        ++g_usage_count;
    }
    free(data);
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

/* Hotkey parsing, validation & formatting live in src/hotkeys.blood. */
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

static bool parse_hotkey(wchar_t *value, Hotkey *out) {
    return parse_hotkey_str(value, out);
}

static void format_hotkey(Hotkey hk, wchar_t *out, size_t cap) {
    if (!out || !cap) return;
    (void)blaunch_format_hotkey((uint32_t)hk.modifiers, (uint32_t)hk.key, 0, out, cap);
}

void format_hotkey_display(Hotkey hk, wchar_t *out, size_t cap) {
    if (!out || !cap) return;
    (void)blaunch_format_hotkey((uint32_t)hk.modifiers, (uint32_t)hk.key, 1, out, cap);
}

bool save_hotkeys(const Hotkey keys[2], wchar_t *err, size_t err_cap) {
    wchar_t l_str[64] = {0};
    format_hotkey(keys[0], l_str, ARRAYSIZE(l_str));
    wchar_t buf[512];
    swprintf(buf, ARRAYSIZE(buf),
             L"# Save and choose Reload configuration in the tray, or configure in Settings > Shortcuts.\r\n"
             L"launcher=%ls\r\n",
             l_str);
    if (!write_utf8_atomic(g_key_path, buf)) {
        if (err && err_cap) {
            wcsncpy(err, L"Could not write shortcuts.ini.", err_cap - 1);
            err[err_cap - 1] = L'\0';
        }
        return false;
    }
    return true;
}

static bool read_hotkeys(Hotkey out[2]) {
    wchar_t *data = read_utf8(g_key_path);
    if (!data) return false;
    wchar_t *rest = data, *line;
    bool seen[2] = {false, false}, ok = true;
    out[1].modifiers = 0;
    out[1].key = 0;
    while ((line = next_line(&rest))) {
        if (!*line || *line == L'#') continue;
        wchar_t *sep = wcschr(line, L'=');
        if (!sep) { ok = false; break; }
        *sep = L'\0';
        int i = !_wcsicmp(line, L"launcher") ? 0 : (!_wcsicmp(line, L"snippets") ? 1 : -1);
        if (i < 0 || seen[i]) { ok = false; break; }
        wchar_t *val = sep + 1;
        if (i == 1) {
            /* Legacy snippets= key is ignored; Text Expander is integrated without a separate hotkey. */
            out[1].modifiers = 0;
            out[1].key = 0;
        } else if (!parse_hotkey(val, &out[i])) {
            ok = false;
            break;
        }
        seen[i] = true;
    }
    free(data);
    return ok && seen[0];
}

static bool same_key(Hotkey a, Hotkey b) {
    return a.modifiers == b.modifiers && a.key == b.key;
}

static bool register_keys(const Hotkey candidate[2]) {
    return RegisterHotKey(g_window, HOT_LAUNCH, candidate[0].modifiers | MOD_NOREPEAT,
                          candidate[0].key) != FALSE;
}

static void unregister_keys(void) {
    UnregisterHotKey(g_window, HOT_LAUNCH);
    UnregisterHotKey(g_window, HOT_SNIPPETS);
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
        if (startup) g_hotkeys_ok = register_keys(g_keys);
        notify(L"Invalid shortcut configuration. Using the previous shortcuts — update in Settings \u2192 Shortcuts.");
        return;
    }
    if (!startup && g_hotkeys_ok && same_key(g_keys[0], candidate[0]) &&
        same_key(g_keys[1], candidate[1])) return;
    unregister_keys();
    g_hotkeys_ok = register_keys(candidate);
    if (g_hotkeys_ok) {
        memcpy(g_keys, candidate, sizeof(g_keys));
    } else {
        if (!same_key(g_keys[0], candidate[0]) || !same_key(g_keys[1], candidate[1])) {
            unregister_keys();
            g_hotkeys_ok = register_keys(g_keys);
        }
        notify(L"A global shortcut is unavailable. Change it in Settings \u2192 Shortcuts.");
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

/* Async Windows Start Menu / Store app discovery via FOLDERID_AppsFolder */
static DWORD WINAPI scan_apps(void *unused) {
    (void)unused;
    HRESULT initialized = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    PIDLIST_ABSOLUTE root = NULL;
    IShellFolder *folder = NULL;
    IEnumIDList *iter = NULL;
    Catalog result = {0};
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
                PIDLIST_ABSOLUTE id = ILCombine(root, child);
                if (id && !add_catalog_item(&result, ITEM_APP, name, id, NULL, NULL, NULL))
                    ok = false;
            }
            CoTaskMemFree(child);
            if (!ok) break;
        }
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
        if (g_window) InvalidateRect(g_window, NULL, FALSE);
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
