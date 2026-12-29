#include "blaunch.h"
#include <shobjidl.h>

// Minimal shared Win32 host state and OS shims used by os_bridge.c, store.c, and plugins.c.
// All UI, built-in/JSON themes (src/themes.blood), hotkeys (src/hotkeys.blood),
// history/usage (src/history_usage.blood), and 1P pure logic (src/plugins/plugins_1p.blood) live in Blood.

typedef int  (WINAPI *SetPreferredAppModeFn)(int);
typedef void (WINAPI *FlushMenuThemesFn)(void);

static Theme g_themes[MAX_THEMES];
static int g_theme_count;

/* Shared global state */
HWND g_window;
bool g_index_failed;
bool g_index_running;
Catalog g_apps;
Catalog g_commands;
Catalog g_snippets;
Hotkey g_keys[2] = {{MOD_SHIFT, VK_ESCAPE}, {MOD_CONTROL | MOD_ALT, 'E'}};
bool g_hotkeys_ok;
Settings g_settings = {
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
    .show_result_numbers = true,
    .calc_global = true,
    .usage_boost = true,
    .single_click_launch = true,
    .esc_clears_first = true,
    .compact_empty_query = false,
    .search_engine = SEARCH_ENGINE_GOOGLE,
    .show_clock = true,
    .game_mode = false,
};
const Theme *g_theme;
wchar_t g_config_dir[960];
wchar_t g_command_path[1024];
wchar_t g_snippet_path[1024];
wchar_t g_key_path[1024];
wchar_t g_settings_path[1024];
wchar_t g_plugins_dir[1024];
wchar_t g_plugin_data_dir[1024];
wchar_t g_plugin_cfg_path[1024];
wchar_t g_themes_dir[1024];
wchar_t g_history_path[1024];
wchar_t g_usage_path[1024];

static bool g_menu_apis_loaded;
static SetPreferredAppModeFn g_p_set_preferred_app_mode;
static FlushMenuThemesFn g_p_flush_menu_themes;

// Win32 shim: uxtheme undocumented menu dark-mode ordinals 135/136 (no Blood std/pkg API).
void apply_dark_menu_theme(bool dark) {
    if (!g_menu_apis_loaded) {
        g_menu_apis_loaded = true;
        HMODULE uxtheme = LoadLibraryW(L"uxtheme.dll");
        if (uxtheme) {
            g_p_set_preferred_app_mode = (SetPreferredAppModeFn)GetProcAddress(uxtheme, MAKEINTRESOURCEA(135));
            g_p_flush_menu_themes = (FlushMenuThemesFn)GetProcAddress(uxtheme, MAKEINTRESOURCEA(136));
        }
    }
    if (g_p_set_preferred_app_mode) {
        g_p_set_preferred_app_mode(dark ? 2 /* ForceDark */ : 3 /* ForceLight */);
    }
    if (g_p_flush_menu_themes) {
        g_p_flush_menu_themes();
    }
}

static void load_builtin_themes_from_blood(void) {
    int count = blaunch_builtin_theme_count();
    if (count > MAX_THEMES) count = MAX_THEMES;
    if (count < 0) count = 0;
    for (int i = 0; i < count; ++i) {
        uint32_t dark_accent[2] = {1, 0x004E34F0u};
        Theme t = {0};
        t.id = i;
        t.is_custom = false;
        blaunch_builtin_theme_info(i, t.key, ARRAYSIZE(t.key), t.label, ARRAYSIZE(t.label), dark_accent, 2);
        t.is_dark = dark_accent[0] != 0;
        t.accent = (COLORREF)dark_accent[1];
        g_themes[i] = t;
    }
    g_theme_count = count;
    if (!g_theme && g_theme_count > 0) g_theme = &g_themes[0];
}

static void ensure_themes_loaded(void) {
    if (g_theme_count > 0) return;
    load_builtin_themes_from_blood();
}

int theme_count(void) {
    ensure_themes_loaded();
    return g_theme_count;
}

const Theme *get_theme(ThemeId id) {
    ensure_themes_loaded();
    int target = (int)id;
    for (int i = 0; i < g_theme_count; ++i) {
        if (g_themes[i].id == target) return &g_themes[i];
    }
    return &g_themes[0];
}

const Theme *get_theme_by_index(int index) {
    ensure_themes_loaded();
    if (index < 0 || index >= g_theme_count) return &g_themes[0];
    return &g_themes[index];
}

const Theme *find_theme_by_key(const wchar_t *key) {
    ensure_themes_loaded();
    if (!key || !*key) return NULL;
    for (int i = 0; i < g_theme_count; ++i) {
        if (!_wcsicmp(key, g_themes[i].key) || !_wcsicmp(key, g_themes[i].label)) {
            return &g_themes[i];
        }
    }
    return NULL;
}

ThemeId parse_theme_id(const wchar_t *name) {
    const Theme *found = find_theme_by_key(name);
    if (found) return (ThemeId)found->id;
    return THEME_BLOOD;
}

void reload_themes(void) {
    load_builtin_themes_from_blood();
    if (g_themes_dir[0] && g_theme_count < MAX_THEMES) {
        int added = themes_load_custom(g_themes + g_theme_count,
                                       MAX_THEMES - g_theme_count,
                                       g_theme_count);
        if (added > 0) {
            if (added > MAX_THEMES - g_theme_count) added = MAX_THEMES - g_theme_count;
            for (int i = 0; i < added; ++i) {
                g_themes[g_theme_count + i].id = g_theme_count + i;
                g_themes[g_theme_count + i].is_custom = true;
            }
            g_theme_count += added;
        }
    }
    const Theme *active = g_settings.theme_key[0] ? find_theme_by_key(g_settings.theme_key) : NULL;
    g_theme = active ? active : get_theme(g_settings.theme);
}

void apply_theme(ThemeId id) {
    g_theme = get_theme(id);
}

bool apply_theme_by_key(const wchar_t *key) {
    const Theme *found = find_theme_by_key(key);
    if (!found) return false;
    g_theme = found;
    return true;
}

// Win32 shim: clipboard UTF-16 read/write via OpenClipboard/SetClipboardData (no Blood std API).
bool copy_text_to_clipboard(const wchar_t *text) {
    if (!text) return false;
    size_t len = wcslen(text);
    size_t bytes = (len + 1) * sizeof(wchar_t);
    if (!OpenClipboard(g_window)) return false;
    bool ok = false;
    if (EmptyClipboard()) {
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (mem) {
            void *dst = GlobalLock(mem);
            if (dst) {
                memcpy(dst, text, bytes);
                GlobalUnlock(mem);
                if (SetClipboardData(CF_UNICODETEXT, mem)) {
                    ok = true;
                    mem = NULL; /* owned by Windows now */
                }
            }
            if (mem) GlobalFree(mem);
        }
    }
    CloseClipboard();
    return ok;
}

wchar_t *read_text_from_clipboard(void) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return NULL;
    if (!OpenClipboard(g_window)) return NULL;
    wchar_t *out = NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t *src = (const wchar_t *)GlobalLock(h);
        if (src) {
            out = _wcsdup(src);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

// Win32 shim: ShellExecuteW launch dispatch (no Blood std API).
void launch_command_target(const wchar_t *target, const wchar_t *args, bool is_shell_prefix) {
    if (!target || !*target) return;
    if (is_shell_prefix) {
        wchar_t exe[MAX_CMD_TARGET + 1] = {0};
        const wchar_t *p = target;
        while (*p == L' ') ++p;
        const wchar_t *rest = L"";
        if (*p == L'"') {
            const wchar_t *close = wcschr(p + 1, L'"');
            if (close) {
                size_t len = (size_t)(close - (p + 1));
                if (len < ARRAYSIZE(exe)) wmemcpy(exe, p + 1, len);
                rest = close + 1;
            }
        } else {
            size_t len = wcscspn(p, L" \t");
            if (len < ARRAYSIZE(exe)) wmemcpy(exe, p, len);
            rest = p + len;
        }
        while (*rest == L' ') ++rest;
        if (*exe && (INT_PTR)ShellExecuteW(NULL, L"open", exe, *rest ? rest : NULL,
                                           NULL, SW_SHOWNORMAL) > 32) {
            return;
        }
        wchar_t cmd_args[MAX_CMD_TARGET + 16];
        swprintf(cmd_args, ARRAYSIZE(cmd_args), L"/k %ls", target);
        if ((INT_PTR)ShellExecuteW(NULL, L"open", L"cmd.exe", cmd_args, NULL, SW_SHOWNORMAL) <= 32) {
            notify(L"Windows could not run that ad-hoc command.");
        }
        return;
    }
    const wchar_t *params = (args && *args) ? args : NULL;
    if ((INT_PTR)ShellExecuteW(NULL, L"open", target, params, NULL, SW_SHOWNORMAL) <= 32) {
        notify(L"Windows could not open that custom command.");
    }
}

// Win32 shim: IFileOpenDialog COM picker (ui.desktop is blocked on Blood 0.0.25 Windows:
// external package C verifier rejects win/desktop_win.c with "__asm__ is not allowed on MSVC x86 targets").
static bool pick_path_modern(HWND owner, const wchar_t *title, DWORD extra_flags,
                             wchar_t *out_path, size_t out_cap) {
    if (!out_path || out_cap == 0) return false;
    out_path[0] = L'\0';

    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool need_uninit = SUCCEEDED(hr_co);

    IFileOpenDialog *dlg = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileOpenDialog, (void **)&dlg);
    if (FAILED(hr) || !dlg) {
        if (need_uninit) CoUninitialize();
        return false;
    }

    DWORD opts = 0;
    if (SUCCEEDED(IFileOpenDialog_GetOptions(dlg, &opts))) {
        IFileOpenDialog_SetOptions(dlg, opts | extra_flags);
    }
    if (title && title[0]) {
        IFileOpenDialog_SetTitle(dlg, title);
    }

    hr = IFileOpenDialog_Show(dlg, owner);
    bool ok = false;
    if (SUCCEEDED(hr)) {
        IShellItem *item = NULL;
        if (SUCCEEDED(IFileOpenDialog_GetResult(dlg, &item)) && item) {
            PWSTR psz = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &psz)) && psz) {
                wcsncpy(out_path, psz, out_cap - 1);
                out_path[out_cap - 1] = L'\0';
                CoTaskMemFree(psz);
                ok = out_path[0] != L'\0';
            }
            IShellItem_Release(item);
        }
    }

    IFileOpenDialog_Release(dlg);
    if (need_uninit) CoUninitialize();
    return ok;
}

bool pick_folder_modern(HWND owner, const wchar_t *title, wchar_t *out_path, size_t out_cap) {
    return pick_path_modern(owner, title,
                            FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST,
                            out_path, out_cap);
}

bool pick_file_modern(HWND owner, const wchar_t *title, wchar_t *out_path, size_t out_cap) {
    return pick_path_modern(owner, title,
                            FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM,
                            out_path, out_cap);
}

// Win32 shim: OS confirmation dialog for destructive system power actions.
bool confirm_modal(HWND owner, const wchar_t *title, const wchar_t *message,
                   const wchar_t *confirm_label, bool is_danger) {
    (void)confirm_label;
    UINT flags = MB_OKCANCEL | MB_DEFBUTTON2 | (is_danger ? MB_ICONWARNING : MB_ICONQUESTION);
    return MessageBoxW(owner, message ? message : L"", title ? title : L"BLaunch", flags) == IDOK;
}
