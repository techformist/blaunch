#ifndef BLAUNCH_H
#define BLAUNCH_H

#define UNICODE
#define _UNICODE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* Blood exported functions (src/main.blood, src/plugins/plugins.blood, src/config.blood) */
extern int32_t blaunch_rank(const wchar_t *query, size_t query_len,
                            const wchar_t *name, size_t name_len);
extern int32_t blaunch_valid_trigger(const wchar_t *trigger, size_t len);
extern int32_t blaunch_valid_command_name(const wchar_t *name, size_t len);
extern int32_t blaunch_is_adhoc_input(const wchar_t *query, size_t len);
extern int32_t blaunch_match_keyword(const wchar_t *query, size_t query_len,
                                     const wchar_t *keyword, size_t keyword_len);
extern int32_t blaunch_valid_plugin_id(const wchar_t *id, size_t len);
extern int32_t blaunch_normalize_github_repo(const uint8_t *input_u8, size_t input_len,
                                             wchar_t *owner_repo_out, size_t owner_repo_len,
                                             wchar_t *canonical_url_out, size_t canonical_url_len);
extern int32_t blaunch_valid_action_keyword(const wchar_t *kw, size_t len);
extern int32_t blaunch_calc_usage_boost(int32_t launches, int32_t age_hours);
extern int32_t blaunch_clamp_int(int32_t val, int32_t min_v, int32_t max_v);
extern int32_t blaunch_parse_hex_color(const wchar_t *value, size_t len,
                                       uint32_t *out, size_t out_len);
extern uint32_t blaunch_sanitize_theme_key(const wchar_t *src, size_t src_len,
                                           wchar_t *out, size_t out_len);
extern int32_t blaunch_fuzzy_match_span(const wchar_t *query, size_t query_len,
                                        const wchar_t *name, size_t name_len,
                                        int32_t *out_sl, size_t out_sl_len);
extern int32_t blaunch_expand_template(const wchar_t *tmpl, size_t tmpl_len,
                                       const wchar_t *date_str, size_t date_len,
                                       const wchar_t *time_str, size_t time_len,
                                       const wchar_t *clip_str, size_t clip_len,
                                       wchar_t *out, size_t out_len,
                                       int32_t *cursor_from_end, size_t cursor_len);
extern int32_t blaunch_should_index_app(const wchar_t *name, size_t name_len);
extern int32_t blaunch_match_expander_buffer(const wchar_t *buf, size_t buf_len,
                                             const wchar_t *trig, size_t trig_len,
                                             int32_t require_boundary);
extern int32_t blaunch_expander_app_excluded(const wchar_t *exe_name, size_t exe_len,
                                             const wchar_t *list, size_t list_len);
extern int32_t blaunch_load_themes_all(const uint8_t *themes_dir_u8, size_t themes_dir_len,
                                       int32_t max_themes,
                                       wchar_t *text_out, size_t text_len,
                                       uint32_t *meta_out, size_t meta_len);
extern int32_t blaunch_validate_hotkey(uint32_t mods, uint32_t vk,
                                       wchar_t *err_out, size_t err_len);
extern int32_t blaunch_parse_hotkey(const wchar_t *value, size_t len,
                                    uint32_t *out_mods_vk, size_t out_len);
extern uint32_t blaunch_format_hotkey(uint32_t mods, uint32_t vk, int32_t spaced,
                                      wchar_t *out, size_t out_len);
extern int32_t blaunch_history_add_file(const uint8_t *path_u8, size_t path_len,
                                        const uint8_t *query_u8, size_t query_len);
extern int32_t blaunch_history_clear_file(const uint8_t *path_u8, size_t path_len);
extern int32_t blaunch_usage_record_file(const uint8_t *path_u8, size_t path_len,
                                         const uint8_t *key_u8, size_t key_len,
                                         int64_t now_ts);
extern int32_t blaunch_usage_clear_file(const uint8_t *path_u8, size_t path_len);
extern int32_t blaunch_load_usage_file(const uint8_t *path_u8, size_t path_len,
                                       uint8_t *out_u8, size_t out_len);
extern uint32_t blaunch_format_preview(const wchar_t *src, size_t src_len,
                                       wchar_t *out, size_t out_len);
extern uint32_t blaunch_count_words(const wchar_t *src, size_t src_len);
extern uint32_t blaunch_transform_text(const wchar_t *src, size_t src_len,
                                       const wchar_t *mode, size_t mode_len,
                                       wchar_t *out, size_t out_len);
extern int32_t blaunch_json_manifest_field(const uint8_t *json_utf8, size_t json_len,
                                           int32_t field_id, wchar_t *out, size_t out_len);
extern uint32_t blaunch_encode_rpc_request(const uint8_t *method_u8, size_t method_len,
                                           const uint8_t *param_u8, size_t param_len,
                                           uint8_t *out_u8, size_t out_len);
extern int32_t blaunch_rpc_result_count(const uint8_t *resp_utf8, size_t resp_len);
extern int32_t blaunch_rpc_result_field(const uint8_t *resp_utf8, size_t resp_len,
                                        int32_t idx, int32_t field_id,
                                        wchar_t *out, size_t out_len,
                                        int32_t *out_meta, size_t out_meta_len);
extern int32_t blaunch_parse_host_rpc_params(const uint8_t *params_utf8, size_t params_len,
                                             wchar_t *arg0_out, size_t arg0_len,
                                             wchar_t *arg1_out, size_t arg1_len,
                                             int32_t *bool1_out, size_t bool1_len);
extern int32_t blaunch_write_file_atomic(const uint8_t *path_u8, size_t path_len,
                                         const uint8_t *content_u8, size_t content_len);
extern int32_t blaunch_ensure_dir(const uint8_t *path_u8, size_t path_len);
extern int32_t blaunch_seed_config_dir(const uint8_t *dir_u8, size_t dir_len);
extern int32_t blaunch_load_settings_file(const uint8_t *path_u8, size_t path_len,
                                          int32_t *out_ints, size_t ints_len,
                                          uint8_t *theme_out, size_t theme_len,
                                          uint8_t *excl_out, size_t excl_len);
extern int32_t blaunch_save_settings_file(const uint8_t *path_u8, size_t path_len,
                                          const int32_t *vals, size_t vals_len,
                                          const uint8_t *theme_u8, size_t theme_len,
                                          const uint8_t *excl_u8, size_t excl_len);
extern int32_t blaunch_load_hotkeys_file(const uint8_t *path_u8, size_t path_len,
                                         uint32_t *out_mods_vk, size_t out_len);
extern int32_t blaunch_save_hotkeys_file(const uint8_t *path_u8, size_t path_len,
                                         uint32_t mods, uint32_t vk);
extern int32_t blaunch_load_commands_file(const uint8_t *path_u8, size_t path_len,
                                          uint8_t *out_packed, size_t out_len,
                                          uint32_t *out_bad_line, size_t bad_len);
extern int32_t blaunch_save_commands_file(const uint8_t *path_u8, size_t path_len,
                                          const uint8_t *packed, size_t packed_len);
extern int32_t blaunch_load_snippets_file(const uint8_t *path_u8, size_t path_len,
                                          uint8_t *out_packed, size_t out_len,
                                          uint32_t *out_bad_line, size_t bad_len);
extern int32_t blaunch_save_snippets_file(const uint8_t *path_u8, size_t path_len,
                                          const uint8_t *packed, size_t packed_len);
extern uint32_t blaunch_generate_uuid_v4(wchar_t *out, size_t out_len);
extern uint32_t blaunch_extract_initial(const wchar_t *name, size_t name_len,
                                        wchar_t *out, size_t out_len);
extern uint32_t blaunch_first_line_preview(const wchar_t *src, size_t src_len,
                                           wchar_t *out, size_t out_len);
extern int64_t blaunch_now_unix_sec(void);
extern uint32_t blaunch_now_iso_utc(wchar_t *out, size_t out_len);
extern int32_t blaunch_now_local_date_time(wchar_t *date_out, size_t date_len,
                                           wchar_t *time_out, size_t time_len);
extern int32_t blaunch_copy_dir_recursive(const uint8_t *src_u8, size_t src_len,
                                          const uint8_t *dst_u8, size_t dst_len);
extern int32_t blaunch_delete_dir_recursive(const uint8_t *dir_u8, size_t dir_len);
extern int32_t blaunch_load_plugins_ini(const uint8_t *path_u8, size_t path_len,
                                        uint8_t *out_u8, size_t out_len);
extern int32_t blaunch_save_plugins_ini(const uint8_t *path_u8, size_t path_len,
                                        const uint8_t *content_u8, size_t content_len);
extern int32_t blaunch_find_plugin_manifest_root(const uint8_t *base_u8, size_t base_len,
                                                 uint8_t *out_u8, size_t out_len);
extern int32_t blaunch_scan_third_party_plugins(const uint8_t *plugins_dir_u8, size_t plugins_dir_len,
                                                int32_t max_plugins,
                                                wchar_t *text_out, size_t text_len,
                                                int32_t *meta_out, size_t meta_len);
extern uint32_t blaunch_quote_windows_arg(const wchar_t *arg, size_t arg_len,
                                          wchar_t *out, size_t out_len);
extern int32_t blaunch_extract_zip_safe(const uint8_t *zip_path_u8, size_t zip_path_len,
                                        const uint8_t *dest_dir_u8, size_t dest_dir_len,
                                        uint8_t *err_out_u8, size_t err_out_len);
extern int32_t blaunch_run_plugin_stdio(const uint8_t *program_u8, size_t program_len,
                                        const uint8_t *args_u8, size_t args_len,
                                        const uint8_t *cwd_u8, size_t cwd_len,
                                        const uint8_t *req_u8, size_t req_len,
                                        uint32_t timeout_ms, uint32_t max_stdout_bytes,
                                        uint32_t cancel_gen, int32_t check_gen,
                                        const int32_t *shutdown_ptr, const int32_t *latest_gen_ptr,
                                        uint8_t *out_u8, size_t out_len);
extern int32_t blaunch_p1_count(void);
extern uint32_t blaunch_p1_meta(int32_t idx, int32_t field_id,
                                wchar_t *out, size_t out_len);
extern int32_t blaunch_p1_query_pack(const wchar_t *id, size_t id_len,
                                     const wchar_t *arg, size_t arg_len,
                                     int32_t is_global, uint64_t seed,
                                     wchar_t *out_text, size_t out_text_len,
                                     int32_t *out_meta, size_t out_meta_len);
extern uint32_t blaunch_bm_parse_pack(const uint8_t *json_u8, size_t json_len,
                                      const wchar_t *source_u16, size_t source_len,
                                      wchar_t *out_packed, size_t out_packed_len);
extern int32_t blaunch_bm_rank_packed(const wchar_t *packed_u16, size_t packed_len,
                                      const wchar_t *query_u16, size_t query_len,
                                      wchar_t *out_text, size_t out_text_len,
                                      int32_t *out_meta, size_t out_meta_len);
extern uint32_t blaunch_files_build_sql(const wchar_t *query_u16, size_t query_len,
                                        int32_t max_results,
                                        wchar_t *out_sql_u16, size_t out_sql_len);
extern int32_t blaunch_files_is_local_path(const wchar_t *path_u16, size_t path_len);
extern int32_t blaunch_load_overrides_file(const uint8_t *path_u8, size_t path_len,
                                             uint8_t *out_packed, size_t out_len);
extern int32_t blaunch_save_overrides_file(const uint8_t *path_u8, size_t path_len,
                                             const uint8_t *packed, size_t packed_len);

/* Window messages, tray menu IDs, and limits */
enum {
    TRAY = WM_APP + 1,
    INDEX_READY,
    OPEN_LAUNCHER,
    PLUGIN_RESULTS_READY,
    PLUGIN_INSTALL_DONE,
    HOT_LAUNCH = 1,
    HOT_PROBE = 99,
    MENU_OPEN = 101,
    MENU_MANAGE,
    MENU_SETTINGS,
    MENU_PLUGINS,
    MENU_RELOAD,
    MENU_EXIT,
    MAX_ROWS_DEFAULT = 7,
    MAX_ROWS_MIN = 5,
    MAX_ROWS_CAP = 12,
    MAX_QUERY = 256,
    MAX_CMD_NAME = 128,
    MAX_CMD_TARGET = 1024,
    MAX_CMD_ARGS = 1024,
    MAX_COMMANDS = 1024,
    MAX_EXPANSION = 8192,
    MAX_SNIPPETS = 1024,
    MAX_THEMES = 32,
    MAX_PLUGINS = 128,
    MAX_PLUGIN_RESULTS = 32,
    MAX_PLUGIN_CTX = 16,
    MAX_HISTORY = 50,
    MAX_OVERRIDES = 256,
    MAX_TOTAL_HITS = 50,
    WIDTH = 660,
    WIDTH_MIN = 520,
    WIDTH_MAX = 920,
    QUERY_DELAY_MAX = 300,
    IDI_BLAUNCH = 1
};

/* Settings tab indices (matches src/settings_ui.blood) */
enum {
    SET_TAB_GENERAL = 0,
    SET_TAB_APPEARANCE = 1,
    SET_TAB_SEARCH = 2,
    SET_TAB_SHORTCUTS = 3,
    SET_TAB_PLUGINS = 4
};

/* Theme system (10 built-in + custom JSON themes from %ConfigDir%\themes\*.json) */
typedef enum {
    THEME_BLOOD = 0,
    THEME_CHARCOAL = 1,
    THEME_BLACK = 2,
    THEME_NORD = 3,
    THEME_CATPPUCCIN_MOCHA = 4,
    THEME_TOKYO_NIGHT = 5,
    THEME_LIGHT = 6,
    THEME_CATPPUCCIN_LATTE = 7,
    THEME_SOLARIZED_LIGHT = 8,
    THEME_ROSE_PINE_DAWN = 9,
    THEME_BUILTIN_COUNT = 10,
    THEME_COUNT = 10
} ThemeId;

typedef struct {
    int id;
    wchar_t key[64];
    wchar_t label[64];
    bool is_dark;
    bool is_custom;
    COLORREF accent;
} Theme;

typedef enum {
    POS_UPPER = 0,
    POS_CENTER = 1,
    POS_TOP_LEFT = 2,
    POS_TOP_RIGHT = 3,
    POS_LEFT = 4,
    POS_RIGHT = 5,
    POS_BOTTOM_LEFT = 6,
    POS_BOTTOM_CENTER = 7,
    POS_BOTTOM_RIGHT = 8
} PositionMode;

typedef enum {
    SEARCH_ENGINE_GOOGLE = 0,
    SEARCH_ENGINE_DDG = 1,
    SEARCH_ENGINE_BING = 2,
    SEARCH_ENGINE_GITHUB = 3
} SearchEngine;

typedef enum {
    SNIP_TRIG_IMMEDIATE = 0,
    SNIP_TRIG_TAB = 1,
    SNIP_TRIG_SPACE = 2,
    SNIP_TRIG_ENTER = 3,
    SNIP_TRIG_SPACE_TAB = 4
} SnippetTriggerMode;

/* Launcher preferences (stored in settings.ini; unknown keys ignored) */
typedef struct {
    ThemeId theme;
    wchar_t theme_key[64];
    bool start_with_windows;
    bool start_hidden_in_tray;
    bool show_tray_icon;
    int max_results;
    int window_width;
    PositionMode position_mode;
    int last_x;
    int last_y;
    int query_delay_ms;
    bool wrap_selection;
    bool show_icons;
    bool show_subtitles;
    bool show_badges;
    bool show_shortcut_hints;
    bool show_result_numbers;
    bool calc_global;
    bool usage_boost;
    bool single_click_launch;
    bool compact_empty_query;
    SearchEngine search_engine;
    bool snippet_global_expand;
    SnippetTriggerMode snippet_trigger_mode;
    bool snippet_palette_insert;
    wchar_t snippet_excluded_apps[512];
    bool game_mode;
} Settings;

typedef enum {
    ITEM_APP = 0,     /* Windows Start Menu / Store app (read-only) */
    ITEM_COMMAND = 1, /* User-created custom command/shortcut (editable/deletable) */
    ITEM_SNIPPET = 2, /* User-created text expander snippet (editable/deletable) */
    ITEM_ADHOC = 3,   /* Transient ad-hoc URL/path/>cmd typed in launcher */
    ITEM_PLUGIN = 4   /* Result produced by a 1P OOB or 3P external plugin */
} ItemKind;

typedef struct {
    ItemKind kind;
    wchar_t *name;
    wchar_t *fold;
    size_t length;
    PIDLIST_ABSOLUTE id;   /* ITEM_APP */
    wchar_t *target;       /* ITEM_COMMAND / ITEM_ADHOC / ITEM_PLUGIN subtitle */
    wchar_t *args;         /* ITEM_COMMAND (optional) */
    wchar_t *expansion;    /* ITEM_SNIPPET */
    int plugin_idx;        /* ITEM_PLUGIN index into plugin registry (-1 otherwise) */
    int plugin_result_idx; /* ITEM_PLUGIN index into active result buffer */
} Item;

typedef struct {
    Item *items;
    size_t count;
    size_t capacity;
} Catalog;

typedef struct {
    UINT modifiers;
    UINT key;
} Hotkey;

/* Plugin ecosystem metadata & results */
typedef enum {
    PLUGIN_KIND_FIRST_PARTY = 0, /* Built-in, OOB, officially supported */
    PLUGIN_KIND_THIRD_PARTY = 1  /* External JSON-RPC / user-managed / unsupported */
} PluginKind;

typedef enum {
    PLUGIN_LANG_BUILTIN = 0,
    PLUGIN_LANG_EXECUTABLE = 1,
    PLUGIN_LANG_PYTHON = 2,
    PLUGIN_LANG_NODE = 3,
    PLUGIN_LANG_POWERSHELL = 4,
    PLUGIN_LANG_UNSUPPORTED = 5
} PluginLang;

typedef struct {
    wchar_t id[64];
    wchar_t name[96];
    wchar_t description[256];
    wchar_t author[64];
    wchar_t version[32];
    wchar_t action_keyword[32];
    wchar_t default_keyword[32];
    wchar_t website[256];
    wchar_t source_url[512];  /* GitHub URL when installed from GitHub */
    wchar_t dir[1024];        /* 3P folder on disk */
    wchar_t execute_file[256];
    wchar_t icon_path[256];
    PluginKind kind;
    PluginLang lang;
    bool enabled;
    bool supported_runtime;
    wchar_t status_note[160];
} PluginInfo;

typedef struct {
    wchar_t title[256];
    wchar_t subtitle[512];
    wchar_t autocomplete[256];
    wchar_t rpc_method[128];
    wchar_t rpc_params[1024];   /* JSON array string */
    wchar_t context_data[512];  /* JSON string/value passed to context_menu */
    wchar_t local_action[64];   /* 1P action verb or host action */
    wchar_t local_arg[1024];    /* 1P action argument */
    wchar_t badge[32];          /* Short badge text (e.g. "Calc", "Web", "3P") */
    HWND target_hwnd;           /* For Window Switcher 1P plugin */
    COLORREF swatch_color;      /* Live theme swatch color (blaunch.self) */
    int32_t score;
    int plugin_idx;
    bool dont_hide;
    bool has_swatch;
    bool is_calc_hero;
    bool is_mono_preview;
} PluginResult;

typedef struct {
    wchar_t title[128];
    wchar_t rpc_method[128];
    wchar_t rpc_params[1024];
    wchar_t local_action[64];
    wchar_t local_arg[1024];
    bool dont_hide;
} PluginContextAction;

/* Shared host state (defined in host.c) */
extern HWND g_window;
extern bool g_index_failed;
extern bool g_index_running;
extern Catalog g_apps;
extern Catalog g_commands;
extern Catalog g_snippets;
extern Hotkey g_keys[2];
extern bool g_hotkeys_ok;
extern Settings g_settings;
extern const Theme *g_theme;
extern wchar_t g_config_dir[960];
extern wchar_t g_command_path[1024];
extern wchar_t g_snippet_path[1024];
extern wchar_t g_key_path[1024];
extern wchar_t g_settings_path[1024];
extern wchar_t g_plugins_dir[1024];
extern wchar_t g_plugin_data_dir[1024];
extern wchar_t g_plugin_cfg_path[1024];
extern wchar_t g_themes_dir[1024];
extern wchar_t g_history_path[1024];
extern wchar_t g_usage_path[1024];
extern wchar_t g_overrides_path[1024];

/* Theme & host helpers (host.c) */
int theme_count(void);
const Theme *get_theme(ThemeId id);
const Theme *get_theme_by_index(int index);
const Theme *find_theme_by_key(const wchar_t *key);
ThemeId parse_theme_id(const wchar_t *name);
void reload_themes(void);
void apply_theme(ThemeId id);
bool apply_theme_by_key(const wchar_t *key);
void apply_dark_menu_theme(bool dark);
bool copy_text_to_clipboard(const wchar_t *text);
wchar_t *read_text_from_clipboard(void);
void launch_command_target(const wchar_t *target, const wchar_t *args, bool is_shell_prefix);
bool pick_folder_modern(HWND owner, const wchar_t *title, wchar_t *out_path, size_t out_cap);
bool pick_file_modern(HWND owner, const wchar_t *title, wchar_t *out_path, size_t out_cap);
bool confirm_modal(HWND owner, const wchar_t *title, const wchar_t *message,
                   const wchar_t *confirm_label, bool is_danger);

/* OS bridge callbacks for store.c / plugins.c / host.c (os_bridge.c) */
void notify(const wchar_t *message);
void show_toast(const wchar_t *message, bool is_error);
void rebuild_hits(void);
void set_palette_query(const wchar_t *query, bool select_all);
void open_palette_settings(int tab);
void open_palette_manager(int tab);
void apply_tray_visibility(bool visible);
void request_tray_sync(void);
void blaunch_os_begin_window_drag(void);
void blaunch_os_set_wake_hwnd(uint64_t hwnd);
int32_t blaunch_os_palette_origin(float width, float height, float *out, size_t cap);
int32_t blaunch_os_app_icon_rgba(const uint8_t *app_name, size_t name_len,
                                 uint8_t *out_rgba, size_t out_cap);
int32_t blaunch_os_open_url(const uint8_t *url, size_t len);
int32_t blaunch_os_update_check_start(const uint8_t *url, size_t url_len,
                                      const uint8_t *etag, size_t etag_len);
int32_t blaunch_os_update_download_start(const uint8_t *url, size_t url_len,
                                         const uint8_t *dest_path, size_t dest_len,
                                         const uint8_t *expected_sha256, size_t sha_len);
int32_t blaunch_os_update_take_result(int32_t *out_meta, size_t meta_len,
                                      uint8_t *out_body, size_t body_len,
                                      uint8_t *out_etag, size_t etag_len);
int32_t blaunch_os_update_apply_exe(const uint8_t *staged_path, size_t staged_len,
                                    const uint8_t *expected_sha256, size_t sha_len,
                                    uint8_t *out_err, size_t err_len);
int32_t blaunch_os_config_dir(uint8_t *out, size_t out_len);
int32_t blaunch_os_can_write_exe_dir(void);

/* Store & sync functions (store.c) */
void free_catalog(Catalog *catalog);
wchar_t *fold_text(const wchar_t *value);
wchar_t *read_utf8_file(const wchar_t *path, size_t max_bytes);
bool write_utf8_file_atomic(const wchar_t *path, const wchar_t *text);
Settings default_settings(void);
bool setup_config(void);
void reload_config(bool startup);
void refresh_apps(void);
void finish_scan(bool use_result);
bool save_settings(const Settings *settings, wchar_t *err, size_t err_cap);
bool parse_hotkey_str(const wchar_t *value, Hotkey *out);
bool validate_hotkey(Hotkey hk, wchar_t *err, size_t err_cap);
void format_hotkey_display(Hotkey hk, wchar_t *out, size_t cap);
bool save_hotkeys(const Hotkey keys[2], wchar_t *err, size_t err_cap);
bool platform_set_autostart(bool enabled, wchar_t *err, size_t err_cap);

/* Query history & usage ranking (store.c) */
void history_load(void);
void history_add(const wchar_t *query);
void history_clear(void);
void usage_load(void);
void usage_record(const wchar_t *key);
void usage_clear(void);
int32_t usage_get_boost(const wchar_t *key);
int32_t usage_get_count(const wchar_t *key);
int64_t usage_get_last_ts(const wchar_t *key);

bool upsert_command(const wchar_t *old_name, const wchar_t *name,
                    const wchar_t *target, const wchar_t *args, wchar_t *err, size_t err_cap);
bool delete_command_by_name(const wchar_t *name);
bool upsert_snippet(const wchar_t *old_trigger, const wchar_t *trigger,
                    const wchar_t *expansion, wchar_t *err, size_t err_cap);
bool delete_snippet_by_trigger(const wchar_t *trigger);

/* Plugin ecosystem (plugins.c) */
void plugins_init(const wchar_t *config_dir, HWND notify_wnd);
void plugins_reload(void);
void plugins_shutdown(void);
int plugins_count(void);
const PluginInfo *plugins_get(int index);
bool plugins_set_enabled(const wchar_t *id, bool enabled, wchar_t *err, size_t err_cap);
bool plugins_set_keyword(const wchar_t *id, const wchar_t *keyword, wchar_t *err, size_t err_cap);
bool plugins_query_sync(const wchar_t *raw_query, const wchar_t *fold_query,
                        uint32_t query_gen,
                        PluginResult *out_results, int max_out, int *out_count,
                        bool *out_exclusive);
bool plugins_query_async(const wchar_t *raw_query, uint32_t query_gen);
void plugins_cancel_async(uint32_t query_gen);
bool plugins_open_folder(int index);
int plugins_take_async_results(uint32_t query_gen, PluginResult *out_results, int max_out);
bool plugins_execute(const PluginResult *res, bool *out_dont_hide);
int plugins_context_menu(const PluginResult *res, PluginContextAction *out_actions, int max_out);
bool plugins_execute_context_action(const PluginResult *res, const PluginContextAction *act, bool *out_dont_hide);
bool plugins_install_local_zip(const wchar_t *zip_path, wchar_t *installed_id, size_t id_cap,
                               wchar_t *err, size_t err_cap);
bool plugins_install_local_folder(const wchar_t *folder_path, wchar_t *installed_id, size_t id_cap,
                                  wchar_t *err, size_t err_cap);
bool plugins_install_from_github(const wchar_t *repo_or_url, wchar_t *installed_id, size_t id_cap,
                                 wchar_t *err, size_t err_cap);
bool plugins_update_third_party(const wchar_t *id, wchar_t *err, size_t err_cap);
bool plugins_remove_third_party(const wchar_t *id, wchar_t *err, size_t err_cap);

#endif /* BLAUNCH_H */
