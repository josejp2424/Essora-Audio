/*
 * Essora Audio - simple PipeWire / WirePlumber volume control
 * Copyright (C) 2026 josejp2424 and contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include <gtk/gtk.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <locale.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>

#define APP_ID "org.essora.Audio"
#define APP_NAME "Essora Audio"
#define APP_VERSION "0.3.2"
#define DATA_DIR "/usr/share/essora-audio"
#define ICON_FILE "/usr/share/icons/hicolor/scalable/apps/essora-audio.svg"
#define TRAY_ICON_DIR DATA_DIR "/tray"

#ifndef G_OS_WIN32
#define DEV_NULL "/dev/null"
#endif

typedef struct _AppState AppState;
typedef struct _NodeRow NodeRow;

typedef struct {
    guint id;
    gchar *name;
    gdouble volume;
    gboolean muted;
    gboolean is_default;
} NodeInfo;

struct _AppState {
    GtkApplication *application;
    GtkWidget *window;
    GtkWidget *stack;
    GtkWidget *output_list;
    GtkWidget *input_list;
    GtkWidget *status_label;
    GtkWidget *runtime_label;
    GtkWidget *diagnostic_view;
    GtkWidget *test_button;
    GtkStatusIcon *tray_icon;
    GtkWidget *tray_popup;
    GtkWidget *tray_popup_scale;
    GtkWidget *tray_popup_percent;
    GtkWidget *tray_popup_mute;
    GtkWidget *tray_popup_icon;
    guint tray_popup_volume_timer;
    guint tray_popup_hide_timer;
    gboolean updating_tray_popup;
    gboolean tray_popup_pinned;
    GHashTable *translations;
    gchar *language;
    gchar *runtime_dir;
    gboolean override_runtime;
    gchar *gtk_settings_path;
    gchar *gtk_theme_name;
    gchar *gtk_icon_theme_name;
    gchar *gtk_font_name;
    GFileMonitor *gtk_settings_monitor;
    guint gtk_theme_reload_timer;
    gchar *last_status_output;
    gchar *last_error;
    guint refresh_timer;
    gint64 last_user_action;
    guint default_sink_id;
    gdouble default_sink_volume;
    gboolean default_sink_muted;
    gboolean have_default_sink;
    gboolean refreshing;
    gboolean start_hidden;
    gboolean quitting;
};

struct _NodeRow {
    AppState *state;
    guint id;
    gboolean is_sink;
    gboolean muted;
    gboolean is_default;
    GtkWidget *row;
    GtkWidget *scale;
    GtkWidget *percent_label;
    GtkWidget *mute_button;
    GtkWidget *default_button;
    guint volume_timer;
};

static void refresh_devices(AppState *state);
static void update_diagnostics(AppState *state);
static void update_tray_icon(AppState *state);
static void update_tray_popup(AppState *state);
static void show_tray_popup(AppState *state, gboolean temporary);
static void hide_tray_popup(AppState *state);
static void show_main_window(AppState *state);
static void hide_main_window(AppState *state);
static gboolean delayed_refresh_cb(gpointer user_data);
static void apply_configured_gtk3_theme(AppState *state);

static const gchar *tr(AppState *state, const gchar *key)
{
    const gchar *value;

    if (!state || !state->translations)
        return key;

    value = g_hash_table_lookup(state->translations, key);
    return value ? value : key;
}

static gchar *detect_language(void)
{
    const gchar *lang = g_getenv("LANGUAGE");
    gchar code[3] = { 'e', 'n', '\0' };

    if (!lang || !*lang)
        lang = g_getenv("LC_ALL");
    if (!lang || !*lang)
        lang = g_getenv("LC_MESSAGES");
    if (!lang || !*lang)
        lang = g_getenv("LANG");

    if (lang && g_ascii_isalpha(lang[0]) && g_ascii_isalpha(lang[1])) {
        code[0] = g_ascii_tolower(lang[0]);
        code[1] = g_ascii_tolower(lang[1]);
    }

    return g_strdup(code);
}

static void load_translations(AppState *state)
{
    gchar *installed_path;
    gchar *local_path;
    gchar *contents = NULL;
    gsize length = 0;
    gchar **lines;
    guint i;

    state->translations = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    state->language = detect_language();

    installed_path = g_strdup_printf(DATA_DIR "/locale/%s.lang", state->language);
    local_path = g_strdup_printf("data/locale/%s.lang", state->language);

    if (!g_file_get_contents(installed_path, &contents, &length, NULL)) {
        if (!g_file_get_contents(local_path, &contents, &length, NULL)) {
            g_free(installed_path);
            installed_path = g_strdup(DATA_DIR "/locale/en.lang");
            if (!g_file_get_contents(installed_path, &contents, &length, NULL))
                g_file_get_contents("data/locale/en.lang", &contents, &length, NULL);
        }
    }

    if (contents) {
        lines = g_strsplit(contents, "\n", -1);
        for (i = 0; lines[i]; ++i) {
            gchar *line = g_strstrip(lines[i]);
            gchar *equals;
            gchar *key;
            gchar *value;

            if (!*line || *line == '#' || *line == ';')
                continue;

            equals = strchr(line, '=');
            if (!equals)
                continue;

            *equals = '\0';
            key = g_strstrip(line);
            value = g_strstrip(equals + 1);
            if (*key)
                g_hash_table_replace(state->translations, g_strdup(key), g_strdup(value));
        }
        g_strfreev(lines);
        g_free(contents);
    }

    g_free(installed_path);
    g_free(local_path);
}

static void apply_string_gtk_setting(GKeyFile *key_file,
                                     GtkSettings *settings,
                                     const gchar *key)
{
    gchar *value;

    if (!g_key_file_has_key(key_file, "Settings", key, NULL))
        return;

    value = g_key_file_get_string(key_file, "Settings", key, NULL);
    if (value && *value)
        g_object_set(settings, key, value, NULL);
    g_free(value);
}

static void apply_boolean_gtk_setting(GKeyFile *key_file,
                                      GtkSettings *settings,
                                      const gchar *key)
{
    GError *error = NULL;
    gboolean value;

    if (!g_key_file_has_key(key_file, "Settings", key, NULL))
        return;

    value = g_key_file_get_boolean(key_file, "Settings", key, &error);
    if (!error)
        g_object_set(settings, key, value, NULL);
    g_clear_error(&error);
}

static void apply_integer_gtk_setting(GKeyFile *key_file,
                                      GtkSettings *settings,
                                      const gchar *key)
{
    GError *error = NULL;
    gint value;

    if (!g_key_file_has_key(key_file, "Settings", key, NULL))
        return;

    value = g_key_file_get_integer(key_file, "Settings", key, &error);
    if (!error)
        g_object_set(settings, key, value, NULL);
    g_clear_error(&error);
}

/* GTK already reads this file itself.  We also load it explicitly because
 * lightweight Puppy/Essora sessions do not always run an XSettings daemon.
 * This keeps the program in sync with the same GTK3 theme used by the rest
 * of the desktop without applying any application-specific colour scheme. */
static void apply_configured_gtk3_theme(AppState *state)
{
    GtkSettings *settings;
    GKeyFile *key_file;
    gchar *path;
    gboolean loaded = FALSE;

    settings = gtk_settings_get_default();
    if (!settings)
        return;

    g_clear_pointer(&state->gtk_settings_path, g_free);
    g_clear_pointer(&state->gtk_theme_name, g_free);
    g_clear_pointer(&state->gtk_icon_theme_name, g_free);
    g_clear_pointer(&state->gtk_font_name, g_free);

    path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "settings.ini", NULL);
    key_file = g_key_file_new();
    if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
        loaded = g_key_file_load_from_file(key_file, path, G_KEY_FILE_NONE, NULL);

    if (!loaded && g_file_test("/etc/gtk-3.0/settings.ini", G_FILE_TEST_IS_REGULAR)) {
        g_free(path);
        path = g_strdup("/etc/gtk-3.0/settings.ini");
        loaded = g_key_file_load_from_file(key_file, path, G_KEY_FILE_NONE, NULL);
    }

    if (loaded) {
        apply_string_gtk_setting(key_file, settings, "gtk-theme-name");
        apply_string_gtk_setting(key_file, settings, "gtk-icon-theme-name");
        apply_string_gtk_setting(key_file, settings, "gtk-font-name");
        apply_string_gtk_setting(key_file, settings, "gtk-cursor-theme-name");
        apply_integer_gtk_setting(key_file, settings, "gtk-cursor-theme-size");
        apply_boolean_gtk_setting(key_file, settings, "gtk-application-prefer-dark-theme");
        apply_boolean_gtk_setting(key_file, settings, "gtk-enable-animations");
        state->gtk_settings_path = g_strdup(path);
    }

    g_object_get(settings,
                 "gtk-theme-name", &state->gtk_theme_name,
                 "gtk-icon-theme-name", &state->gtk_icon_theme_name,
                 "gtk-font-name", &state->gtk_font_name,
                 NULL);

    g_key_file_unref(key_file);
    g_free(path);

    if (state->window) {
        gtk_widget_reset_style(state->window);
        gtk_widget_queue_resize(state->window);
        gtk_widget_queue_draw(state->window);
    }
    if (state->tray_popup) {
        gtk_widget_reset_style(state->tray_popup);
        gtk_widget_queue_resize(state->tray_popup);
        gtk_widget_queue_draw(state->tray_popup);
    }
}

static gboolean reload_gtk_theme_cb(gpointer user_data)
{
    AppState *state = user_data;

    state->gtk_theme_reload_timer = 0;
    apply_configured_gtk3_theme(state);
    update_diagnostics(state);
    return G_SOURCE_REMOVE;
}

static void on_gtk_settings_directory_changed(GFileMonitor *monitor,
                                              GFile *file,
                                              GFile *other_file,
                                              GFileMonitorEvent event_type,
                                              gpointer user_data)
{
    AppState *state = user_data;
    gchar *basename = file ? g_file_get_basename(file) : NULL;
    gchar *other_basename = other_file ? g_file_get_basename(other_file) : NULL;
    gboolean settings_changed;

    (void) monitor;
    settings_changed = (g_strcmp0(basename, "settings.ini") == 0 ||
                        g_strcmp0(other_basename, "settings.ini") == 0);

    if (settings_changed &&
        (event_type == G_FILE_MONITOR_EVENT_CHANGED ||
         event_type == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT ||
         event_type == G_FILE_MONITOR_EVENT_CREATED ||
         event_type == G_FILE_MONITOR_EVENT_MOVED_IN ||
         event_type == G_FILE_MONITOR_EVENT_RENAMED)) {
        if (state->gtk_theme_reload_timer)
            g_source_remove(state->gtk_theme_reload_timer);
        state->gtk_theme_reload_timer = g_timeout_add(250, reload_gtk_theme_cb, state);
    }

    g_free(basename);
    g_free(other_basename);
}

static void watch_gtk3_settings(AppState *state)
{
    gchar *directory_path;
    GFile *directory;

    if (!state || state->gtk_settings_monitor)
        return;

    directory_path = g_build_filename(g_get_user_config_dir(), "gtk-3.0", NULL);
    if (!g_file_test(directory_path, G_FILE_TEST_IS_DIR)) {
        g_free(directory_path);
        return;
    }

    directory = g_file_new_for_path(directory_path);
    state->gtk_settings_monitor = g_file_monitor_directory(directory,
                                                            G_FILE_MONITOR_NONE,
                                                            NULL,
                                                            NULL);
    if (state->gtk_settings_monitor) {
        g_signal_connect(state->gtk_settings_monitor,
                         "changed",
                         G_CALLBACK(on_gtk_settings_directory_changed),
                         state);
    }

    g_object_unref(directory);
    g_free(directory_path);
}

static void set_label_weight(GtkWidget *label, PangoWeight weight, gdouble scale)
{
    PangoAttrList *attributes;

    attributes = pango_attr_list_new();
    pango_attr_list_insert(attributes, pango_attr_weight_new(weight));
    if (scale > 0.0 && scale != 1.0)
        pango_attr_list_insert(attributes, pango_attr_scale_new(scale));
    gtk_label_set_attributes(GTK_LABEL(label), attributes);
    pango_attr_list_unref(attributes);
}

static gboolean directory_has_pipewire_socket(const gchar *directory)
{
    gchar *socket_path;
    gboolean exists;

    if (!directory || !*directory || !g_file_test(directory, G_FILE_TEST_IS_DIR))
        return FALSE;

    socket_path = g_build_filename(directory, "pipewire-0", NULL);
    exists = g_file_test(socket_path, G_FILE_TEST_EXISTS);
    g_free(socket_path);
    return exists;
}

static gchar *detect_runtime_dir(gboolean *override_runtime)
{
    const gchar *pipewire_runtime = g_getenv("PIPEWIRE_RUNTIME_DIR");
    const gchar *xdg_runtime = g_getenv("XDG_RUNTIME_DIR");
    uid_t uid = geteuid();
    gchar *candidate;

    *override_runtime = FALSE;

    if (directory_has_pipewire_socket(pipewire_runtime))
        return g_strdup(pipewire_runtime);

    if (directory_has_pipewire_socket(xdg_runtime)) {
        *override_runtime = (pipewire_runtime && g_strcmp0(pipewire_runtime, xdg_runtime) != 0);
        return g_strdup(xdg_runtime);
    }

    candidate = g_strdup_printf("/run/user/%u", (guint) uid);
    if (directory_has_pipewire_socket(candidate)) {
        *override_runtime = (!xdg_runtime || g_strcmp0(candidate, xdg_runtime) != 0 ||
                             (pipewire_runtime && g_strcmp0(candidate, pipewire_runtime) != 0));
        return candidate;
    }
    g_free(candidate);

    candidate = g_strdup_printf("/tmp/runtime-%u", (guint) uid);
    if (directory_has_pipewire_socket(candidate)) {
        *override_runtime = TRUE;
        return candidate;
    }
    g_free(candidate);

    if (uid == 0 && directory_has_pipewire_socket("/tmp/runtime-root")) {
        *override_runtime = TRUE;
        return g_strdup("/tmp/runtime-root");
    }

    if (xdg_runtime && g_file_test(xdg_runtime, G_FILE_TEST_IS_DIR))
        return g_strdup(xdg_runtime);

    return NULL;
}

static gchar **build_child_environment(AppState *state)
{
    gchar **environment = g_get_environ();

    environment = g_environ_setenv(environment, "LC_ALL", "C", TRUE);
    environment = g_environ_setenv(environment, "LANG", "C", TRUE);

    if (state->runtime_dir && state->override_runtime) {
        environment = g_environ_setenv(environment, "XDG_RUNTIME_DIR", state->runtime_dir, TRUE);
        environment = g_environ_setenv(environment, "PIPEWIRE_RUNTIME_DIR", state->runtime_dir, TRUE);
    }

    return environment;
}

static gboolean run_command(AppState *state,
                            gchar **argv,
                            gchar **stdout_text,
                            gchar **stderr_text,
                            gint *exit_code)
{
    gchar **environment;
    GError *error = NULL;
    gint wait_status = 0;
    gboolean spawned;
    gboolean success = FALSE;

    if (stdout_text)
        *stdout_text = NULL;
    if (stderr_text)
        *stderr_text = NULL;
    if (exit_code)
        *exit_code = -1;

    environment = build_child_environment(state);
    spawned = g_spawn_sync(NULL,
                           argv,
                           environment,
                           G_SPAWN_SEARCH_PATH,
                           NULL,
                           NULL,
                           stdout_text,
                           stderr_text,
                           &wait_status,
                           &error);
    g_strfreev(environment);

    if (!spawned) {
        g_free(state->last_error);
        state->last_error = g_strdup(error ? error->message : "Unable to start command");
        g_clear_error(&error);
        return FALSE;
    }

    if (WIFEXITED(wait_status)) {
        gint code = WEXITSTATUS(wait_status);
        if (exit_code)
            *exit_code = code;
        success = (code == 0);
    }

    if (!success && stderr_text && *stderr_text && **stderr_text) {
        g_free(state->last_error);
        state->last_error = g_strdup(g_strstrip(*stderr_text));
    }

    return success;
}

static gboolean run_control_command(AppState *state, gchar **argv)
{
    gchar *output = NULL;
    gchar *error_output = NULL;
    gint exit_code = -1;
    gboolean success;

    success = run_command(state, argv, &output, &error_output, &exit_code);
    g_free(output);
    g_free(error_output);

    state->last_user_action = g_get_monotonic_time();
    return success;
}

static gchar *find_tray_icon_file(const gchar *kind)
{
    gchar *installed;
    gchar *local;

    installed = g_strdup_printf(TRAY_ICON_DIR "/essora-audio-%s.svg", kind);
    if (g_file_test(installed, G_FILE_TEST_IS_REGULAR))
        return installed;
    g_free(installed);

    local = g_strdup_printf("data/tray/essora-audio-%s.svg", kind);
    if (g_file_test(local, G_FILE_TEST_IS_REGULAR))
        return local;
    g_free(local);
    return NULL;
}

static void update_tray_icon(AppState *state)
{
    const gchar *kind;
    const gchar *fallback_name;
    gchar *path;
    gchar *tooltip;
    gint percent;

    if (!state || !state->tray_icon)
        return;

    if (!state->have_default_sink) {
        kind = "disconnected";
        fallback_name = "audio-volume-muted";
        tooltip = g_strdup_printf("%s\n%s", APP_NAME, tr(state, "Audio disconnected"));
    } else if (state->default_sink_muted || state->default_sink_volume <= 0.001) {
        kind = "muted";
        fallback_name = "audio-volume-muted";
        tooltip = g_strdup_printf("%s\n%s", APP_NAME, tr(state, "Muted"));
    } else {
        percent = (gint) (state->default_sink_volume * 100.0 + 0.5);
        if (state->default_sink_volume < 0.34) {
            kind = "low";
            fallback_name = "audio-volume-low";
        } else if (state->default_sink_volume < 0.67) {
            kind = "medium";
            fallback_name = "audio-volume-medium";
        } else {
            kind = "high";
            fallback_name = "audio-volume-high";
        }
        tooltip = g_strdup_printf("%s\n%s: %d%%", APP_NAME, tr(state, "Volume"), percent);
    }

    path = find_tray_icon_file(kind);
    if (path) {
        gtk_status_icon_set_from_file(state->tray_icon, path);
        g_free(path);
    } else {
        gtk_status_icon_set_from_icon_name(state->tray_icon, fallback_name);
    }

    gtk_status_icon_set_tooltip_text(state->tray_icon, tooltip);
    gtk_status_icon_set_visible(state->tray_icon, TRUE);
    g_free(tooltip);
    update_tray_popup(state);
}

static void update_default_sink_state(AppState *state, GPtrArray *sinks)
{
    NodeInfo *selected = NULL;
    guint i;

    state->have_default_sink = FALSE;
    state->default_sink_id = 0;
    state->default_sink_volume = 0.0;
    state->default_sink_muted = TRUE;

    for (i = 0; sinks && i < sinks->len; ++i) {
        NodeInfo *info = g_ptr_array_index(sinks, i);
        if (info->is_default) {
            selected = info;
            break;
        }
    }

    /* A few wpctl versions omit the marker briefly while routes change. */
    if (!selected && sinks && sinks->len == 1)
        selected = g_ptr_array_index(sinks, 0);

    if (selected) {
        state->have_default_sink = TRUE;
        state->default_sink_id = selected->id;
        state->default_sink_volume = selected->volume;
        state->default_sink_muted = selected->muted;
    }

    update_tray_icon(state);
}

static void node_info_free(gpointer data)
{
    NodeInfo *info = data;
    if (!info)
        return;
    g_free(info->name);
    g_free(info);
}

static gboolean parse_node_line(const gchar *line, NodeInfo **out_info)
{
    const gchar *digit;
    gchar *end = NULL;
    unsigned long id;
    const gchar *name_start;
    gchar *name;
    gchar *volume_marker;
    gchar *closing;
    gboolean is_default = FALSE;
    gboolean muted;
    gdouble volume = 1.0;
    const gchar *cursor;

    *out_info = NULL;
    if (!line)
        return FALSE;

    digit = line;
    while (*digit && !g_ascii_isdigit(*digit)) {
        if (*digit == '*')
            is_default = TRUE;
        ++digit;
    }

    if (!*digit)
        return FALSE;

    errno = 0;
    id = strtoul(digit, &end, 10);
    if (errno != 0 || end == digit || *end != '.' || id > G_MAXUINT)
        return FALSE;

    name_start = end + 1;
    while (*name_start && g_ascii_isspace(*name_start))
        ++name_start;
    if (!*name_start)
        return FALSE;

    name = g_strdup(name_start);
    muted = (g_strrstr(name, "MUTED") != NULL);

    volume_marker = g_strrstr(name, "[vol:");
    if (volume_marker) {
        gchar *number = volume_marker + strlen("[vol:");
        while (*number && g_ascii_isspace(*number))
            ++number;
        volume = g_ascii_strtod(number, NULL);
        *volume_marker = '\0';
    } else {
        /* Some versions display the volume without the "vol:" prefix. */
        cursor = g_strrstr(name, "[");
        if (cursor && g_ascii_isdigit(cursor[1])) {
            volume = g_ascii_strtod(cursor + 1, NULL);
            ((gchar *) cursor)[0] = '\0';
        }
    }

    closing = g_strrstr(name, "[");
    if (closing && g_strrstr(closing, "MUTED"))
        *closing = '\0';

    g_strchomp(name);
    if (!*name) {
        g_free(name);
        return FALSE;
    }

    *out_info = g_new0(NodeInfo, 1);
    (*out_info)->id = (guint) id;
    (*out_info)->name = name;
    (*out_info)->volume = CLAMP(volume, 0.0, 1.5);
    (*out_info)->muted = muted;
    (*out_info)->is_default = is_default;
    return TRUE;
}

static void parse_wpctl_status(const gchar *status,
                               GPtrArray *sinks,
                               GPtrArray *sources)
{
    typedef enum {
        SECTION_NONE,
        SECTION_SINKS,
        SECTION_SOURCES
    } Section;

    gchar **lines;
    guint i;
    Section section = SECTION_NONE;

    if (!status)
        return;

    lines = g_strsplit(status, "\n", -1);
    for (i = 0; lines[i]; ++i) {
        gchar *trimmed = g_strstrip(lines[i]);
        NodeInfo *info = NULL;

        if (strstr(trimmed, "Sinks:")) {
            section = SECTION_SINKS;
            continue;
        }
        if (strstr(trimmed, "Sources:")) {
            section = SECTION_SOURCES;
            continue;
        }

        if (section != SECTION_NONE && parse_node_line(trimmed, &info)) {
            if (section == SECTION_SINKS)
                g_ptr_array_add(sinks, info);
            else
                g_ptr_array_add(sources, info);
            continue;
        }

        if (strstr(trimmed, "Filters:") || strstr(trimmed, "Streams:") ||
            strstr(trimmed, "Devices:") || g_str_has_suffix(trimmed, "Video")) {
            section = SECTION_NONE;
            continue;
        }
    }

    g_strfreev(lines);
}

static void set_status_message(AppState *state, const gchar *message, gboolean error)
{
    gchar *text;

    text = g_strdup_printf("%s %s", error ? "⚠" : "●", message ? message : "");
    gtk_label_set_text(GTK_LABEL(state->status_label), text);
    gtk_widget_set_tooltip_text(state->status_label, message);
    g_free(text);
}

static void node_row_free(gpointer data)
{
    NodeRow *node = data;
    if (!node)
        return;
    if (node->volume_timer)
        g_source_remove(node->volume_timer);
    g_free(node);
}

static gboolean apply_volume_cb(gpointer user_data)
{
    NodeRow *node = user_data;
    gchar id[16];
    gchar volume[32];
    gchar *argv[] = { "wpctl", "set-volume", id, volume, "-l", "1.5", NULL };
    gdouble percent;

    node->volume_timer = 0;
    if (!GTK_IS_RANGE(node->scale))
        return G_SOURCE_REMOVE;

    percent = gtk_range_get_value(GTK_RANGE(node->scale));
    g_snprintf(id, sizeof(id), "%u", node->id);
    g_snprintf(volume, sizeof(volume), "%.0f%%", percent);

    run_control_command(node->state, argv);
    return G_SOURCE_REMOVE;
}

static void on_volume_changed(GtkRange *range, gpointer user_data)
{
    NodeRow *node = user_data;
    gdouble value = gtk_range_get_value(range);
    gchar percent[32];

    g_snprintf(percent, sizeof(percent), "%.0f%%", value);
    gtk_label_set_text(GTK_LABEL(node->percent_label), percent);
    node->state->last_user_action = g_get_monotonic_time();

    if (node->is_sink && node->is_default) {
        node->state->have_default_sink = TRUE;
        node->state->default_sink_id = node->id;
        node->state->default_sink_volume = value / 100.0;
        update_tray_icon(node->state);
    }

    if (node->volume_timer)
        g_source_remove(node->volume_timer);
    node->volume_timer = g_timeout_add(140, apply_volume_cb, node);
}

static void on_mute_clicked(GtkButton *button, gpointer user_data)
{
    NodeRow *node = user_data;
    gchar id[16];
    gchar *argv[] = { "wpctl", "set-mute", id, "toggle", NULL };

    (void) button;
    g_snprintf(id, sizeof(id), "%u", node->id);
    if (run_control_command(node->state, argv)) {
        node->muted = !node->muted;
        gtk_button_set_label(GTK_BUTTON(node->mute_button),
                             node->muted ? tr(node->state, "Unmute") : tr(node->state, "Mute"));
        if (node->is_sink && node->is_default) {
            node->state->have_default_sink = TRUE;
            node->state->default_sink_id = node->id;
            node->state->default_sink_muted = node->muted;
            update_tray_icon(node->state);
        }
        g_timeout_add(120, delayed_refresh_cb, node->state);
    }
}

static gboolean delayed_refresh_cb(gpointer user_data)
{
    AppState *state = user_data;
    state->last_user_action = 0;
    refresh_devices(state);
    return G_SOURCE_REMOVE;
}

static void on_default_clicked(GtkButton *button, gpointer user_data)
{
    NodeRow *node = user_data;
    gchar id[16];
    gchar *argv[] = { "wpctl", "set-default", id, NULL };

    (void) button;
    g_snprintf(id, sizeof(id), "%u", node->id);
    if (run_control_command(node->state, argv))
        g_timeout_add(150, delayed_refresh_cb, node->state);
}

static GtkWidget *create_node_row(AppState *state, const NodeInfo *info, gboolean is_sink)
{
    NodeRow *node = g_new0(NodeRow, 1);
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
    GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
    GtkWidget *icon = gtk_image_new_from_icon_name(is_sink ? "audio-speakers-symbolic" : "audio-input-microphone-symbolic",
                                                   GTK_ICON_SIZE_DIALOG);
    GtkWidget *name = gtk_label_new(info->name);
    GtkWidget *id_label;
    GtkWidget *default_indicator = NULL;
    GtkWidget *scale;
    GtkWidget *percent;
    GtkWidget *mute;
    GtkWidget *set_default = NULL;
    gchar id_text[32];
    gchar percent_text[32];

    node->state = state;
    node->id = info->id;
    node->is_sink = is_sink;
    node->muted = info->muted;
    node->is_default = info->is_default;
    node->row = row;

    gtk_widget_set_margin_start(card, 12);
    gtk_widget_set_margin_end(card, 12);
    gtk_widget_set_margin_top(card, 10);
    gtk_widget_set_margin_bottom(card, 10);

    gtk_widget_set_valign(icon, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(top), icon, FALSE, FALSE, 0);

    gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(name, TRUE);
    set_label_weight(name, PANGO_WEIGHT_BOLD, 1.0);
    gtk_box_pack_start(GTK_BOX(top), name, TRUE, TRUE, 0);

    g_snprintf(id_text, sizeof(id_text), "ID %u", info->id);
    id_label = gtk_label_new(id_text);
    gtk_box_pack_start(GTK_BOX(top), id_label, FALSE, FALSE, 0);

    if (info->is_default) {
        GtkWidget *default_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        GtkWidget *default_icon = gtk_image_new_from_icon_name("emblem-default-symbolic",
                                                               GTK_ICON_SIZE_MENU);
        default_indicator = gtk_label_new(tr(state, "Default"));
        set_label_weight(default_indicator, PANGO_WEIGHT_BOLD, 1.0);
        gtk_box_pack_start(GTK_BOX(default_box), default_icon, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(default_box), default_indicator, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(top), default_box, FALSE, FALSE, 0);
    }

    scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 150.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_range_set_value(GTK_RANGE(scale), info->volume * 100.0);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_scale_add_mark(GTK_SCALE(scale), 100.0, GTK_POS_BOTTOM, "100%");
    node->scale = scale;

    g_snprintf(percent_text, sizeof(percent_text), "%.0f%%", info->volume * 100.0);
    percent = gtk_label_new(percent_text);
    gtk_widget_set_size_request(percent, 48, -1);
    node->percent_label = percent;

    mute = gtk_button_new_with_label(info->muted ? tr(state, "Unmute") : tr(state, "Mute"));
    node->mute_button = mute;

    if (!info->is_default) {
        set_default = gtk_button_new_with_label(tr(state, "Set default"));
        node->default_button = set_default;
    }

    gtk_box_pack_start(GTK_BOX(bottom), scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bottom), percent, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bottom), mute, FALSE, FALSE, 0);
    if (set_default)
        gtk_box_pack_start(GTK_BOX(bottom), set_default, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(card), top, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), bottom, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(row), card);

    g_signal_connect(scale, "value-changed", G_CALLBACK(on_volume_changed), node);
    g_signal_connect(mute, "clicked", G_CALLBACK(on_mute_clicked), node);
    if (set_default)
        g_signal_connect(set_default, "clicked", G_CALLBACK(on_default_clicked), node);

    g_object_set_data_full(G_OBJECT(row), "essora-node-row", node, node_row_free);
    return row;
}

static void clear_list_box(GtkWidget *list)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(list));
    GList *item;

    for (item = children; item; item = item->next)
        gtk_widget_destroy(GTK_WIDGET(item->data));
    g_list_free(children);
}

static void fill_device_list(AppState *state,
                             GtkWidget *list,
                             GPtrArray *nodes,
                             gboolean is_sink)
{
    guint i;

    clear_list_box(list);

    if (nodes->len == 0) {
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *label = gtk_label_new(tr(state, is_sink ? "No output devices" : "No input devices"));
        gtk_widget_set_margin_top(label, 40);
        gtk_widget_set_margin_bottom(label, 40);
        gtk_widget_set_sensitive(row, FALSE);
        gtk_container_add(GTK_CONTAINER(row), label);
        gtk_container_add(GTK_CONTAINER(list), row);
    } else {
        for (i = 0; i < nodes->len; ++i) {
            GtkWidget *row = create_node_row(state, g_ptr_array_index(nodes, i), is_sink);
            gtk_container_add(GTK_CONTAINER(list), row);
        }
    }

    gtk_widget_show_all(list);
}

static void refresh_devices(AppState *state)
{
    gchar *argv[] = { "wpctl", "status", NULL };
    gchar *output = NULL;
    gchar *error_output = NULL;
    gint exit_code = -1;
    gboolean success;
    GPtrArray *sinks;
    GPtrArray *sources;
    gint64 now;

    if (!state || state->refreshing)
        return;

    now = g_get_monotonic_time();
    if (state->last_user_action > 0 && now - state->last_user_action < 600000)
        return;

    state->refreshing = TRUE;

    {
        gchar *wpctl_path = g_find_program_in_path("wpctl");
        if (!wpctl_path) {
            set_status_message(state, tr(state, "wpctl not found"), TRUE);
            clear_list_box(state->output_list);
            clear_list_box(state->input_list);
            state->have_default_sink = FALSE;
            update_tray_icon(state);
            update_diagnostics(state);
            state->refreshing = FALSE;
            return;
        }
        g_free(wpctl_path);
    }

    success = run_command(state, argv, &output, &error_output, &exit_code);
    if (!success) {
        const gchar *message = (error_output && *error_output) ? g_strstrip(error_output) : tr(state, "Cannot connect to PipeWire");
        set_status_message(state, message, TRUE);
        g_free(state->last_status_output);
        state->last_status_output = output ? g_strdup(output) : NULL;
        g_free(output);
        g_free(error_output);
        state->have_default_sink = FALSE;
        update_tray_icon(state);
        update_diagnostics(state);
        state->refreshing = FALSE;
        return;
    }

    sinks = g_ptr_array_new_with_free_func(node_info_free);
    sources = g_ptr_array_new_with_free_func(node_info_free);
    parse_wpctl_status(output, sinks, sources);
    update_default_sink_state(state, sinks);

    fill_device_list(state, state->output_list, sinks, TRUE);
    fill_device_list(state, state->input_list, sources, FALSE);
    set_status_message(state, tr(state, "Connected to PipeWire"), FALSE);

    g_free(state->last_status_output);
    state->last_status_output = g_strdup(output);

    g_ptr_array_free(sinks, TRUE);
    g_ptr_array_free(sources, TRUE);
    g_free(output);
    g_free(error_output);
    update_diagnostics(state);
    state->refreshing = FALSE;
}

static gboolean periodic_refresh_cb(gpointer user_data)
{
    refresh_devices(user_data);
    return G_SOURCE_CONTINUE;
}

static void on_refresh_clicked(GtkButton *button, gpointer user_data)
{
    AppState *state = user_data;
    (void) button;
    state->last_user_action = 0;
    refresh_devices(state);
}

static gchar *find_test_sample(void)
{
    static const gchar *paths[] = {
        "/usr/share/sounds/alsa/Front_Center.wav",
        "/usr/share/sounds/freedesktop/stereo/audio-volume-change.oga",
        "/usr/share/sounds/freedesktop/stereo/complete.oga",
        NULL
    };
    guint i;

    for (i = 0; paths[i]; ++i) {
        if (g_file_test(paths[i], G_FILE_TEST_IS_REGULAR))
            return g_strdup(paths[i]);
    }
    return NULL;
}

static void on_test_sound_clicked(GtkButton *button, gpointer user_data)
{
    AppState *state = user_data;
    gchar *sample = find_test_sample();
    gchar *player = NULL;
    gchar **environment;
    GError *error = NULL;
    gchar *argv[3] = { NULL, NULL, NULL };

    (void) button;

    player = g_find_program_in_path("pw-play");
    if (!player)
        player = g_find_program_in_path("aplay");

    if (!sample || !player) {
        set_status_message(state, tr(state, "Audio test unavailable"), TRUE);
        g_free(sample);
        g_free(player);
        return;
    }

    argv[0] = player;
    argv[1] = sample;
    environment = build_child_environment(state);

    if (g_spawn_async(NULL,
                      argv,
                      environment,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL,
                      NULL,
                      NULL,
                      &error)) {
        set_status_message(state, tr(state, "Audio test started"), FALSE);
    } else {
        set_status_message(state, error ? error->message : tr(state, "Audio test unavailable"), TRUE);
        g_clear_error(&error);
    }

    g_strfreev(environment);
    g_free(sample);
    g_free(player);
}

static void change_default_sink_volume(AppState *state, gboolean increase)
{
    gchar *argv_up[] = { "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%+", "-l", "1.5", NULL };
    gchar *argv_down[] = { "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%-", "-l", "1.5", NULL };

    if (!state || !state->have_default_sink)
        return;

    if (run_control_command(state, increase ? argv_up : argv_down)) {
        state->default_sink_volume = CLAMP(state->default_sink_volume + (increase ? 0.05 : -0.05), 0.0, 1.5);
        update_tray_icon(state);
        g_timeout_add(140, delayed_refresh_cb, state);
    }
}

static void toggle_default_sink_mute(AppState *state)
{
    gchar *argv[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL };

    if (!state || !state->have_default_sink)
        return;

    if (run_control_command(state, argv)) {
        state->default_sink_muted = !state->default_sink_muted;
        update_tray_icon(state);
        g_timeout_add(140, delayed_refresh_cb, state);
    }
}

static const gchar *tray_icon_kind(AppState *state, const gchar **fallback_name)
{
    if (!state->have_default_sink) {
        *fallback_name = "audio-volume-muted";
        return "disconnected";
    }

    if (state->default_sink_muted || state->default_sink_volume <= 0.001) {
        *fallback_name = "audio-volume-muted";
        return "muted";
    }

    if (state->default_sink_volume < 0.34) {
        *fallback_name = "audio-volume-low";
        return "low";
    }

    if (state->default_sink_volume < 0.67) {
        *fallback_name = "audio-volume-medium";
        return "medium";
    }

    *fallback_name = "audio-volume-high";
    return "high";
}

static void set_popup_audio_icon(AppState *state)
{
    const gchar *fallback_name;
    const gchar *kind;
    gchar *path;
    GdkPixbuf *pixbuf = NULL;

    if (!state || !state->tray_popup_icon)
        return;

    kind = tray_icon_kind(state, &fallback_name);
    path = find_tray_icon_file(kind);
    if (path) {
        pixbuf = gdk_pixbuf_new_from_file_at_scale(path, 34, 34, TRUE, NULL);
        g_free(path);
    }

    if (pixbuf) {
        gtk_image_set_from_pixbuf(GTK_IMAGE(state->tray_popup_icon), pixbuf);
        g_object_unref(pixbuf);
    } else {
        gtk_image_set_from_icon_name(GTK_IMAGE(state->tray_popup_icon),
                                     fallback_name,
                                     GTK_ICON_SIZE_LARGE_TOOLBAR);
    }
}

static void update_tray_popup(AppState *state)
{
    gchar percent[32];

    if (!state || !state->tray_popup)
        return;

    state->updating_tray_popup = TRUE;
    set_popup_audio_icon(state);

    if (state->have_default_sink) {
        gdouble value = CLAMP(state->default_sink_volume * 100.0, 0.0, 150.0);
        g_snprintf(percent, sizeof(percent), "%.0f%%", value);
        gtk_range_set_value(GTK_RANGE(state->tray_popup_scale), value);
        gtk_label_set_text(GTK_LABEL(state->tray_popup_percent), percent);
        gtk_button_set_label(GTK_BUTTON(state->tray_popup_mute),
                             state->default_sink_muted ? tr(state, "Unmute") : tr(state, "Mute"));
        gtk_widget_set_sensitive(state->tray_popup_scale, TRUE);
        gtk_widget_set_sensitive(state->tray_popup_mute, TRUE);
    } else {
        gtk_range_set_value(GTK_RANGE(state->tray_popup_scale), 0.0);
        gtk_label_set_text(GTK_LABEL(state->tray_popup_percent), "--");
        gtk_button_set_label(GTK_BUTTON(state->tray_popup_mute), tr(state, "Mute"));
        gtk_widget_set_sensitive(state->tray_popup_scale, FALSE);
        gtk_widget_set_sensitive(state->tray_popup_mute, FALSE);
    }

    state->updating_tray_popup = FALSE;
}

static gboolean hide_tray_popup_cb(gpointer user_data)
{
    AppState *state = user_data;

    state->tray_popup_hide_timer = 0;
    if (!state->tray_popup_pinned)
        hide_tray_popup(state);
    return G_SOURCE_REMOVE;
}

static void cancel_tray_popup_hide(AppState *state)
{
    if (state && state->tray_popup_hide_timer) {
        g_source_remove(state->tray_popup_hide_timer);
        state->tray_popup_hide_timer = 0;
    }
}

static void schedule_tray_popup_hide(AppState *state)
{
    if (!state || state->tray_popup_pinned)
        return;

    cancel_tray_popup_hide(state);
    state->tray_popup_hide_timer = g_timeout_add(1800, hide_tray_popup_cb, state);
}

static void position_tray_popup(AppState *state)
{
    GdkScreen *screen = NULL;
    GdkRectangle tray = { 0, 0, 0, 0 };
    GdkRectangle monitor = { 0, 0, 0, 0 };
    GtkOrientation orientation = GTK_ORIENTATION_HORIZONTAL;
    gint width = 0;
    gint height = 0;
    gint x;
    gint y;
    gint monitor_number;

    if (!state || !state->tray_popup)
        return;

    gtk_window_get_size(GTK_WINDOW(state->tray_popup), &width, &height);
    if (width <= 1 || height <= 1) {
        GtkRequisition minimum;
        GtkRequisition natural;
        gtk_widget_get_preferred_size(state->tray_popup, &minimum, &natural);
        width = MAX(natural.width, 320);
        height = MAX(natural.height, 120);
    }

    if (!state->tray_icon ||
        !gtk_status_icon_get_geometry(state->tray_icon, &screen, &tray, &orientation) ||
        !screen) {
        gtk_window_set_position(GTK_WINDOW(state->tray_popup), GTK_WIN_POS_MOUSE);
        return;
    }

    monitor_number = gdk_screen_get_monitor_at_point(screen,
                                                      tray.x + tray.width / 2,
                                                      tray.y + tray.height / 2);
    gdk_screen_get_monitor_geometry(screen, monitor_number, &monitor);

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        x = tray.x + tray.width / 2 - width / 2;
        if (tray.y < monitor.y + monitor.height / 2)
            y = tray.y + tray.height + 6;
        else
            y = tray.y - height - 6;
    } else {
        y = tray.y + tray.height / 2 - height / 2;
        if (tray.x < monitor.x + monitor.width / 2)
            x = tray.x + tray.width + 6;
        else
            x = tray.x - width - 6;
    }

    x = CLAMP(x, monitor.x + 4, monitor.x + monitor.width - width - 4);
    y = CLAMP(y, monitor.y + 4, monitor.y + monitor.height - height - 4);
    gtk_window_move(GTK_WINDOW(state->tray_popup), x, y);
}

static void hide_tray_popup(AppState *state)
{
    if (!state || !state->tray_popup)
        return;

    cancel_tray_popup_hide(state);
    state->tray_popup_pinned = FALSE;
    gtk_widget_hide(state->tray_popup);
}

static void show_tray_popup(AppState *state, gboolean temporary)
{
    if (!state || !state->tray_popup)
        return;

    cancel_tray_popup_hide(state);
    state->tray_popup_pinned = !temporary;
    gtk_window_set_accept_focus(GTK_WINDOW(state->tray_popup), !temporary);
    gtk_window_set_focus_on_map(GTK_WINDOW(state->tray_popup), !temporary);
    update_tray_popup(state);
    gtk_widget_show_all(state->tray_popup);
    position_tray_popup(state);
    if (!temporary)
        gtk_window_present(GTK_WINDOW(state->tray_popup));

    if (temporary)
        schedule_tray_popup_hide(state);
}

static gboolean apply_tray_popup_volume_cb(gpointer user_data)
{
    AppState *state = user_data;
    gchar volume[32];
    gchar *argv[] = { "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", volume, "-l", "1.5", NULL };
    gdouble value;

    state->tray_popup_volume_timer = 0;
    if (!state->tray_popup_scale || !state->have_default_sink)
        return G_SOURCE_REMOVE;

    value = gtk_range_get_value(GTK_RANGE(state->tray_popup_scale));
    g_snprintf(volume, sizeof(volume), "%.0f%%", value);
    if (run_control_command(state, argv))
        g_timeout_add(140, delayed_refresh_cb, state);
    return G_SOURCE_REMOVE;
}

static void on_tray_popup_volume_changed(GtkRange *range, gpointer user_data)
{
    AppState *state = user_data;
    gchar percent[32];
    gdouble value;

    if (state->updating_tray_popup)
        return;

    value = gtk_range_get_value(range);
    g_snprintf(percent, sizeof(percent), "%.0f%%", value);
    gtk_label_set_text(GTK_LABEL(state->tray_popup_percent), percent);
    state->default_sink_volume = value / 100.0;
    state->last_user_action = g_get_monotonic_time();
    update_tray_icon(state);

    if (state->tray_popup_volume_timer)
        g_source_remove(state->tray_popup_volume_timer);
    state->tray_popup_volume_timer = g_timeout_add(120, apply_tray_popup_volume_cb, state);
}

static void on_tray_popup_mute_clicked(GtkButton *button, gpointer user_data)
{
    (void) button;
    toggle_default_sink_mute(user_data);
}

static void on_tray_popup_open_clicked(GtkButton *button, gpointer user_data)
{
    AppState *state = user_data;

    (void) button;
    hide_tray_popup(state);
    show_main_window(state);
}

static gboolean on_tray_popup_focus_out(GtkWidget *widget,
                                         GdkEventFocus *event,
                                         gpointer user_data)
{
    (void) widget;
    (void) event;
    hide_tray_popup(user_data);
    return FALSE;
}

static gboolean on_tray_popup_key_press(GtkWidget *widget,
                                         GdkEventKey *event,
                                         gpointer user_data)
{
    (void) widget;
    if (event->keyval == GDK_KEY_Escape) {
        hide_tray_popup(user_data);
        return TRUE;
    }
    return FALSE;
}

static gboolean on_tray_popup_delete(GtkWidget *widget,
                                      GdkEvent *event,
                                      gpointer user_data)
{
    (void) widget;
    (void) event;
    hide_tray_popup(user_data);
    return TRUE;
}

static gboolean on_tray_popup_enter(GtkWidget *widget,
                                     GdkEventCrossing *event,
                                     gpointer user_data)
{
    (void) widget;
    (void) event;
    cancel_tray_popup_hide(user_data);
    return FALSE;
}

static gboolean on_tray_popup_leave(GtkWidget *widget,
                                     GdkEventCrossing *event,
                                     gpointer user_data)
{
    AppState *state = user_data;

    (void) widget;
    if (event->detail != GDK_NOTIFY_INFERIOR)
        schedule_tray_popup_hide(state);
    return FALSE;
}

static void create_tray_popup(AppState *state)
{
    GtkWidget *popup;
    GtkWidget *frame;
    GtkWidget *outer;
    GtkWidget *header;
    GtkWidget *title;
    GtkWidget *percent;
    GtkWidget *scale;
    GtkWidget *buttons;
    GtkWidget *mute;
    GtkWidget *open;
    GtkWidget *icon;

    if (!state || state->tray_popup)
        return;

    popup = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(popup), APP_NAME);
    gtk_window_set_decorated(GTK_WINDOW(popup), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(popup), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(popup), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(popup), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(popup), TRUE);
    gtk_window_set_type_hint(GTK_WINDOW(popup), GDK_WINDOW_TYPE_HINT_POPUP_MENU);
    gtk_window_set_default_size(GTK_WINDOW(popup), 340, 138);
    gtk_widget_add_events(popup, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);

    frame = gtk_frame_new(NULL);
    gtk_frame_set_shadow_type(GTK_FRAME(frame), GTK_SHADOW_OUT);

    outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(outer, 12);
    gtk_widget_set_margin_end(outer, 12);
    gtk_widget_set_margin_top(outer, 12);
    gtk_widget_set_margin_bottom(outer, 12);

    header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
    icon = gtk_image_new();
    title = gtk_label_new(tr(state, "Volume"));
    percent = gtk_label_new("--");
    set_label_weight(title, PANGO_WEIGHT_BOLD, 1.0);
    set_label_weight(percent, PANGO_WEIGHT_BOLD, 1.0);
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_box_pack_start(GTK_BOX(header), icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), title, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(header), percent, FALSE, FALSE, 0);

    scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 150.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_scale_add_mark(GTK_SCALE(scale), 100.0, GTK_POS_BOTTOM, "100%");

    buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    mute = gtk_button_new_with_label(tr(state, "Mute"));
    open = gtk_button_new_with_label(tr(state, "Open Essora Audio"));
    gtk_box_pack_start(GTK_BOX(buttons), mute, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(buttons), open, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(outer), header, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(outer), scale, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(outer), buttons, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(frame), outer);
    gtk_container_add(GTK_CONTAINER(popup), frame);

    state->tray_popup = popup;
    state->tray_popup_scale = scale;
    state->tray_popup_percent = percent;
    state->tray_popup_mute = mute;
    state->tray_popup_icon = icon;

    g_signal_connect(scale, "value-changed", G_CALLBACK(on_tray_popup_volume_changed), state);
    g_signal_connect(mute, "clicked", G_CALLBACK(on_tray_popup_mute_clicked), state);
    g_signal_connect(open, "clicked", G_CALLBACK(on_tray_popup_open_clicked), state);
    g_signal_connect(popup, "focus-out-event", G_CALLBACK(on_tray_popup_focus_out), state);
    g_signal_connect(popup, "key-press-event", G_CALLBACK(on_tray_popup_key_press), state);
    g_signal_connect(popup, "delete-event", G_CALLBACK(on_tray_popup_delete), state);
    g_signal_connect(popup, "enter-notify-event", G_CALLBACK(on_tray_popup_enter), state);
    g_signal_connect(popup, "leave-notify-event", G_CALLBACK(on_tray_popup_leave), state);

    update_tray_popup(state);
}

static void show_main_window(AppState *state)
{
    if (!state || !state->window)
        return;

    gtk_widget_show_all(state->window);
    gtk_window_deiconify(GTK_WINDOW(state->window));
    gtk_window_present(GTK_WINDOW(state->window));
    state->last_user_action = 0;
    refresh_devices(state);
}

static void hide_main_window(AppState *state)
{
    if (state && state->window)
        gtk_widget_hide(state->window);
}

static gboolean on_window_delete_event(GtkWidget *widget, GdkEvent *event, gpointer user_data)
{
    AppState *state = user_data;

    (void) event;
    if (state->quitting)
        return FALSE;

    gtk_widget_hide(widget);
    return TRUE;
}

static void on_tray_activate(GtkStatusIcon *icon, gpointer user_data)
{
    AppState *state = user_data;

    (void) icon;
    if (state->tray_popup && gtk_widget_get_visible(state->tray_popup)) {
        if (state->tray_popup_pinned)
            hide_tray_popup(state);
        else
            show_tray_popup(state, FALSE);
    } else {
        show_tray_popup(state, FALSE);
    }
}

static gboolean on_tray_scroll(GtkStatusIcon *icon, GdkEventScroll *event, gpointer user_data)
{
    AppState *state = user_data;
    gboolean increase;

    (void) icon;
    switch (event->direction) {
    case GDK_SCROLL_UP:
    case GDK_SCROLL_RIGHT:
        increase = TRUE;
        break;
    case GDK_SCROLL_DOWN:
    case GDK_SCROLL_LEFT:
        increase = FALSE;
        break;
    case GDK_SCROLL_SMOOTH:
        if (event->delta_y == 0.0)
            return FALSE;
        increase = event->delta_y < 0.0;
        break;
    default:
        return FALSE;
    }

    change_default_sink_volume(state, increase);
    show_tray_popup(state, TRUE);
    return TRUE;
}

static gboolean on_tray_button_press(GtkStatusIcon *icon, GdkEventButton *event, gpointer user_data)
{
    AppState *state = user_data;

    (void) icon;
    if (event->button != 2)
        return FALSE;

    toggle_default_sink_mute(state);
    show_tray_popup(state, TRUE);
    return TRUE;
}

static void on_tray_open_menu(GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    show_main_window(user_data);
}

static void on_tray_mute_menu(GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    toggle_default_sink_mute(user_data);
}

static void on_tray_test_menu(GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    on_test_sound_clicked(NULL, user_data);
}

static void on_tray_quit_menu(GtkMenuItem *item, gpointer user_data)
{
    AppState *state = user_data;

    (void) item;
    state->quitting = TRUE;
    g_application_quit(G_APPLICATION(state->application));
}

static void on_tray_popup_menu(GtkStatusIcon *icon,
                               guint button,
                               guint activate_time,
                               gpointer user_data)
{
    AppState *state = user_data;
    GtkWidget *menu = gtk_menu_new();

    hide_tray_popup(state);
    GtkWidget *open_item = gtk_menu_item_new_with_label(tr(state, "Open Essora Audio"));
    GtkWidget *mute_item = gtk_menu_item_new_with_label(tr(state,
                                                           state->default_sink_muted ? "Unmute" : "Mute"));
    GtkWidget *test_item = gtk_menu_item_new_with_label(tr(state, "Test sound"));
    GtkWidget *quit_item = gtk_menu_item_new_with_label(tr(state, "Quit"));
    GtkWidget *separator1 = gtk_separator_menu_item_new();
    GtkWidget *separator2 = gtk_separator_menu_item_new();

    gtk_widget_set_sensitive(mute_item, state->have_default_sink);
    gtk_widget_set_sensitive(test_item, state->have_default_sink);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), open_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mute_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), separator1);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), test_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), separator2);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), quit_item);

    g_signal_connect(open_item, "activate", G_CALLBACK(on_tray_open_menu), state);
    g_signal_connect(mute_item, "activate", G_CALLBACK(on_tray_mute_menu), state);
    g_signal_connect(test_item, "activate", G_CALLBACK(on_tray_test_menu), state);
    g_signal_connect(quit_item, "activate", G_CALLBACK(on_tray_quit_menu), state);
    g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);

    gtk_widget_show_all(menu);
    gtk_menu_popup(GTK_MENU(menu), NULL, NULL, gtk_status_icon_position_menu,
                   icon, button, activate_time);
}

static void create_tray_icon(AppState *state)
{
    if (!state || state->tray_icon)
        return;

    state->tray_icon = gtk_status_icon_new();
    create_tray_popup(state);
    g_signal_connect(state->tray_icon, "activate", G_CALLBACK(on_tray_activate), state);
    g_signal_connect(state->tray_icon, "popup-menu", G_CALLBACK(on_tray_popup_menu), state);
    g_signal_connect(state->tray_icon, "scroll-event", G_CALLBACK(on_tray_scroll), state);
    g_signal_connect(state->tray_icon, "button-press-event", G_CALLBACK(on_tray_button_press), state);
    update_tray_icon(state);
}

static gchar *command_location(const gchar *name)
{
    gchar *path = g_find_program_in_path(name);
    if (!path)
        return g_strdup("not found");
    return path;
}

static void update_diagnostics(AppState *state)
{
    GtkTextBuffer *buffer;
    GString *report;
    gchar *wpctl_path;
    gchar *pw_dump_path;
    gchar *pw_play_path;
    gchar *socket_path = NULL;
    gboolean socket_exists = FALSE;
    const gchar *session_type = g_getenv("XDG_SESSION_TYPE");
    const gchar *display = g_getenv("DISPLAY");
    const gchar *lang = g_getenv("LANG");

    if (!state->diagnostic_view)
        return;

    wpctl_path = command_location("wpctl");
    pw_dump_path = command_location("pw-dump");
    pw_play_path = command_location("pw-play");

    if (state->runtime_dir) {
        socket_path = g_build_filename(state->runtime_dir, "pipewire-0", NULL);
        socket_exists = g_file_test(socket_path, G_FILE_TEST_EXISTS);
    }

    report = g_string_new(NULL);
    g_string_append_printf(report, "%s %s\n", APP_NAME, APP_VERSION);
    g_string_append(report, "========================================\n");
    g_string_append_printf(report, "UID: %u\n", (guint) geteuid());
    g_string_append_printf(report, "Language: %s\n", lang ? lang : "(unset)");
    g_string_append_printf(report, "Session type: %s\n", session_type ? session_type : "(unset)");
    g_string_append_printf(report, "DISPLAY: %s\n", display ? display : "(unset)");
    g_string_append_printf(report, "GTK3 settings: %s\n", state->gtk_settings_path ? state->gtk_settings_path : "GTK defaults / XSettings");
    g_string_append_printf(report, "GTK theme: %s\n", state->gtk_theme_name ? state->gtk_theme_name : "(unknown)");
    g_string_append_printf(report, "GTK icon theme: %s\n", state->gtk_icon_theme_name ? state->gtk_icon_theme_name : "(unknown)");
    g_string_append_printf(report, "GTK font: %s\n", state->gtk_font_name ? state->gtk_font_name : "(unknown)");
    g_string_append_printf(report, "XDG_RUNTIME_DIR: %s\n", g_getenv("XDG_RUNTIME_DIR") ? g_getenv("XDG_RUNTIME_DIR") : "(unset)");
    g_string_append_printf(report, "Selected runtime: %s\n", state->runtime_dir ? state->runtime_dir : "(not detected)");
    g_string_append_printf(report, "Runtime override: %s\n", state->override_runtime ? "yes" : "no");
    g_string_append_printf(report, "PipeWire socket: %s\n", socket_exists ? "present" : "not found");
    g_string_append_printf(report, "wpctl: %s\n", wpctl_path);
    g_string_append_printf(report, "pw-dump: %s\n", pw_dump_path);
    g_string_append_printf(report, "pw-play: %s\n", pw_play_path);

    if (state->last_error && *state->last_error)
        g_string_append_printf(report, "Last error: %s\n", state->last_error);

    g_string_append(report, "\n--- wpctl status ---\n");
    if (state->last_status_output && *state->last_status_output)
        g_string_append(report, state->last_status_output);
    else
        g_string_append(report, "No status output available.\n");

    buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(state->diagnostic_view));
    gtk_text_buffer_set_text(buffer, report->str, -1);

    if (state->runtime_label) {
        gchar *runtime_text = g_strdup_printf("%s: %s",
                                              tr(state, "Runtime directory"),
                                              state->runtime_dir ? state->runtime_dir : tr(state, "Not detected"));
        gtk_label_set_text(GTK_LABEL(state->runtime_label), runtime_text);
        g_free(runtime_text);
    }

    g_string_free(report, TRUE);
    g_free(wpctl_path);
    g_free(pw_dump_path);
    g_free(pw_play_path);
    g_free(socket_path);
}

static void on_copy_report_clicked(GtkButton *button, gpointer user_data)
{
    AppState *state = user_data;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(state->diagnostic_view));
    GtkTextIter start;
    GtkTextIter end;
    gchar *text;
    GtkClipboard *clipboard;

    (void) button;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(clipboard, text, -1);
    g_free(text);
    set_status_message(state, tr(state, "Report copied"), FALSE);
}

static void on_about_clicked(GtkButton *button, gpointer user_data)
{
    AppState *state = user_data;
    const gchar *authors[] = { "josejp2424", NULL };

    (void) button;
    gtk_show_about_dialog(GTK_WINDOW(state->window),
                          "program-name", APP_NAME,
                          "version", APP_VERSION,
                          "comments", tr(state, "Simple PipeWire control for Essora and Puppy Linux"),
                          "website", "https://www.essora.org",
                          "website-label", "Essora",
                          "authors", authors,
                          "license-type", GTK_LICENSE_GPL_3_0,
                          "logo-icon-name", "essora-audio",
                          NULL);
}

static GtkWidget *make_page_header(AppState *state,
                                   const gchar *title,
                                   const gchar *subtitle,
                                   gboolean with_test)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *labels = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *title_label = gtk_label_new(title);
    GtkWidget *subtitle_label = gtk_label_new(subtitle);
    GtkWidget *refresh = gtk_button_new_with_label(tr(state, "Refresh"));

    gtk_widget_set_margin_start(box, 18);
    gtk_widget_set_margin_end(box, 18);
    gtk_widget_set_margin_top(box, 15);
    gtk_widget_set_margin_bottom(box, 8);

    gtk_label_set_xalign(GTK_LABEL(title_label), 0.0f);
    set_label_weight(title_label, PANGO_WEIGHT_BOLD, 1.18);
    gtk_label_set_xalign(GTK_LABEL(subtitle_label), 0.0f);
    gtk_box_pack_start(GTK_BOX(labels), title_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(labels), subtitle_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), labels, TRUE, TRUE, 0);

    if (with_test) {
        state->test_button = gtk_button_new_with_label(tr(state, "Test sound"));
        gtk_box_pack_start(GTK_BOX(box), state->test_button, FALSE, FALSE, 0);
        g_signal_connect(state->test_button, "clicked", G_CALLBACK(on_test_sound_clicked), state);
    }

    gtk_box_pack_start(GTK_BOX(box), refresh, FALSE, FALSE, 0);
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_refresh_clicked), state);
    return box;
}

static GtkWidget *create_device_page(AppState *state, gboolean is_sink)
{
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *header = make_page_header(state,
                                         tr(state, is_sink ? "Outputs" : "Inputs"),
                                         tr(state, is_sink ? "Choose speakers, HDMI or headphones" : "Choose and control the microphone"),
                                         is_sink);
    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *list = gtk_list_box_new();

    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scrolled), list);
    gtk_box_pack_start(GTK_BOX(page), header, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), scrolled, TRUE, TRUE, 0);

    if (is_sink)
        state->output_list = list;
    else
        state->input_list = list;
    return page;
}

static GtkWidget *create_diagnostic_page(AppState *state)
{
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *header = make_page_header(state,
                                         tr(state, "Diagnostics"),
                                         tr(state, "Useful information when audio does not work"),
                                         FALSE);
    GtkWidget *runtime = gtk_label_new("");
    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *view = gtk_text_view_new();
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *copy = gtk_button_new_with_label(tr(state, "Copy report"));
    GtkWidget *about = gtk_button_new_with_label(tr(state, "About"));

    gtk_widget_set_margin_start(runtime, 18);
    gtk_widget_set_margin_end(runtime, 18);
    gtk_label_set_xalign(GTK_LABEL(runtime), 0.0f);
    state->runtime_label = runtime;

    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scrolled), view);
    state->diagnostic_view = view;

    gtk_widget_set_margin_start(scrolled, 18);
    gtk_widget_set_margin_end(scrolled, 18);
    gtk_widget_set_margin_bottom(scrolled, 8);

    gtk_widget_set_margin_start(buttons, 18);
    gtk_widget_set_margin_end(buttons, 18);
    gtk_widget_set_margin_bottom(buttons, 15);
    gtk_box_pack_end(GTK_BOX(buttons), about, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(buttons), copy, FALSE, FALSE, 0);

    g_signal_connect(copy, "clicked", G_CALLBACK(on_copy_report_clicked), state);
    g_signal_connect(about, "clicked", G_CALLBACK(on_about_clicked), state);

    gtk_box_pack_start(GTK_BOX(page), header, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), runtime, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), scrolled, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(page), buttons, FALSE, FALSE, 0);
    return page;
}

static GtkWidget *create_topbar(AppState *state)
{
    GtkWidget *container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *icon = gtk_image_new_from_icon_name("essora-audio", GTK_ICON_SIZE_DIALOG);
    GtkWidget *title = gtk_label_new(APP_NAME);
    GtkWidget *status = gtk_label_new(tr(state, "Checking PipeWire"));

    gtk_widget_set_margin_start(bar, 14);
    gtk_widget_set_margin_end(bar, 14);
    gtk_widget_set_margin_top(bar, 10);
    gtk_widget_set_margin_bottom(bar, 10);

    set_label_weight(title, PANGO_WEIGHT_BOLD, 1.20);
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_widget_set_hexpand(title, TRUE);

    state->status_label = status;
    gtk_label_set_xalign(GTK_LABEL(status), 1.0f);

    gtk_box_pack_start(GTK_BOX(bar), icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), title, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(bar), status, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(container), bar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(container), separator, FALSE, FALSE, 0);
    return container;
}

static void activate(GtkApplication *application, gpointer user_data)
{
    AppState *state = user_data;
    GtkWidget *main_box;
    GtkWidget *content;
    GtkWidget *sidebar;
    GtkWidget *outputs;
    GtkWidget *inputs;
    GtkWidget *diagnostics;
    GError *icon_error = NULL;
    gboolean hide_initially;

    state->application = application;
    if (state->window) {
        hide_tray_popup(state);
        show_main_window(state);
        return;
    }

    hide_initially = state->start_hidden;
    state->start_hidden = FALSE;

    apply_configured_gtk3_theme(state);
    watch_gtk3_settings(state);
    state->window = gtk_application_window_new(application);
    gtk_window_set_title(GTK_WINDOW(state->window), APP_NAME);
    gtk_window_set_default_size(GTK_WINDOW(state->window), 780, 540);
    gtk_window_set_position(GTK_WINDOW(state->window), GTK_WIN_POS_CENTER);
    g_signal_connect(state->window, "delete-event", G_CALLBACK(on_window_delete_event), state);

    if (g_file_test(ICON_FILE, G_FILE_TEST_IS_REGULAR))
        gtk_window_set_icon_from_file(GTK_WINDOW(state->window), ICON_FILE, &icon_error);
    g_clear_error(&icon_error);

    main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    state->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(state->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(state->stack), 130);
    sidebar = gtk_stack_sidebar_new();
    gtk_stack_sidebar_set_stack(GTK_STACK_SIDEBAR(sidebar), GTK_STACK(state->stack));
    gtk_widget_set_size_request(sidebar, 155, -1);

    outputs = create_device_page(state, TRUE);
    inputs = create_device_page(state, FALSE);
    diagnostics = create_diagnostic_page(state);
    gtk_stack_add_titled(GTK_STACK(state->stack), outputs, "outputs", tr(state, "Outputs"));
    gtk_stack_add_titled(GTK_STACK(state->stack), inputs, "inputs", tr(state, "Inputs"));
    gtk_stack_add_titled(GTK_STACK(state->stack), diagnostics, "diagnostics", tr(state, "Diagnostics"));

    gtk_box_pack_start(GTK_BOX(content), sidebar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), state->stack, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(main_box), create_topbar(state), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(main_box), content, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(state->window), main_box);

    create_tray_icon(state);
    g_application_hold(G_APPLICATION(application));

    refresh_devices(state);
    state->refresh_timer = g_timeout_add_seconds(2, periodic_refresh_cb, state);

    if (!hide_initially)
        show_main_window(state);
}

static void app_state_clear(AppState *state)
{
    if (!state)
        return;
    if (state->refresh_timer)
        g_source_remove(state->refresh_timer);
    if (state->gtk_theme_reload_timer)
        g_source_remove(state->gtk_theme_reload_timer);
    if (state->gtk_settings_monitor) {
        g_file_monitor_cancel(state->gtk_settings_monitor);
        g_object_unref(state->gtk_settings_monitor);
        state->gtk_settings_monitor = NULL;
    }
    if (state->tray_popup_volume_timer)
        g_source_remove(state->tray_popup_volume_timer);
    if (state->tray_popup_hide_timer)
        g_source_remove(state->tray_popup_hide_timer);
    if (state->tray_popup) {
        gtk_widget_destroy(state->tray_popup);
        state->tray_popup = NULL;
    }
    if (state->tray_icon) {
        gtk_status_icon_set_visible(state->tray_icon, FALSE);
        g_object_unref(state->tray_icon);
        state->tray_icon = NULL;
    }
    if (state->translations)
        g_hash_table_destroy(state->translations);
    g_free(state->language);
    g_free(state->runtime_dir);
    g_free(state->gtk_settings_path);
    g_free(state->gtk_theme_name);
    g_free(state->gtk_icon_theme_name);
    g_free(state->gtk_font_name);
    g_free(state->last_status_output);
    g_free(state->last_error);
}

int main(int argc, char **argv)
{
    AppState state = { 0 };
    GtkApplication *application;
    gint status;

    gint i;

    setlocale(LC_ALL, "");
    load_translations(&state);
    state.runtime_dir = detect_runtime_dir(&state.override_runtime);

    for (i = 1; i < argc; ++i) {
        if (g_strcmp0(argv[i], "--tray") == 0)
            state.start_hidden = TRUE;
    }

    application = gtk_application_new(APP_ID, G_APPLICATION_FLAGS_NONE);
    g_application_add_main_option(G_APPLICATION(application),
                                  "tray", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                  "Start hidden in the system tray", NULL);
    g_signal_connect(application, "activate", G_CALLBACK(activate), &state);
    status = g_application_run(G_APPLICATION(application), argc, argv);
    g_object_unref(application);
    app_state_clear(&state);
    return status;
}
