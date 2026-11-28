#ifndef PLAYLISTDIALOG_HPP
#define PLAYLISTDIALOG_HPP

// Custom playlist storage and Kindle-friendly touch dialogs for creating,
// editing, renaming, and deleting playlists.

#include <gtk/gtk.h>
#include <algorithm>
#include <dirent.h>
#include <fstream>
#include <libgen.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "keyboarddialog.hpp"
#include "kindledialog.hpp"
#include "tags.h"

struct SavedPlaylist {
    std::string name;
    std::string path;
    size_t track_count;
};

struct PlaylistPathLabel {
    std::string path;
    std::string label;
};

// ------------------------------------------------------------ shared helpers

static const char *PLAYLISTS_DIR = "playlists";

static const char *SUPPORTED_AUDIO_EXTENSIONS[] = {
    ".mp3", ".flac", ".wav", ".ogg", ".m4a", ".m4b", ".mp4"
};

static bool playlist_has_supported_ext(const char *filename) {
    if (!filename) return false;
    const char *ext = strrchr(filename, '.');
    if (!ext) return false;
    for (size_t i = 0; i < G_N_ELEMENTS(SUPPORTED_AUDIO_EXTENSIONS); ++i) {
        if (strcasecmp(ext, SUPPORTED_AUDIO_EXTENSIONS[i]) == 0) {
            return true;
        }
    }
    return false;
}

static std::string playlist_file_name_of(const char *full_path) {
    if (!full_path) return "";
    char *copy = g_strdup(full_path);
    std::string name = basename(copy);
    g_free(copy);
    return name;
}

// How a track reads once its tags are known: "Title - Artist", so the song
// title leads and stays aligned with alphabetical order. Empty when there's no
// title to build on - the caller's cue to fall back to the file name.
static std::string playlist_format_track_label(const std::string &artist, const std::string &title) {
    if (title.empty()) return "";
    return artist.empty() ? title : title + " - " + artist;
}

static std::string playlist_format_duration(int seconds) {
    if (seconds <= 0) return "";
    char buf[32];
    int hours = seconds / 3600;
    int minutes = (seconds % 3600) / 60;
    if (hours > 0) {
        snprintf(buf, sizeof(buf), "%d:%02d:%02d", hours, minutes, seconds % 60);
    } else {
        snprintf(buf, sizeof(buf), "%d:%02d", minutes, seconds % 60);
    }
    return buf;
}

static std::string playlist_build_display_label(const char *path) {
    AudioTags tags;
    read_audio_tags(path, &tags);
    std::string label = playlist_format_track_label(tags.artist, tags.title);
    if (label.empty()) label = playlist_file_name_of(path);
    std::string length = playlist_format_duration(tags.duration_seconds);
    if (!length.empty()) label += " (" + length + ")";
    return label;
}

static bool playlist_compare_nocase(const std::string &a, const std::string &b) {
    return g_ascii_strcasecmp(a.c_str(), b.c_str()) < 0;
}

static std::string playlist_trim(const std::string &s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

static void playlist_set_widget_font(GtkWidget *w, const char *font_desc_str) {
    if (!w) return;
    PangoFontDescription *desc = pango_font_description_from_string(font_desc_str);
    gtk_widget_modify_font(w, desc);
    pango_font_description_free(desc);
}

static void playlist_widen_scrollbar(GtkWidget *scrolled, bool is_hires) {
    GtkWidget *vbar = gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scrolled));
    if (vbar) {
        gtk_widget_set_size_request(vbar, is_hires ? 44 : 24, -1);
    }
}

static void playlist_set_toggle_size(GtkCellRenderer *toggle, bool is_hires) {
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(toggle), "indicator-size")) {
        g_object_set(toggle, "indicator-size", is_hires ? 34 : 20, NULL);
    }
}

static void playlist_notice(GtkWindow *parent, bool is_hires, const std::string &msg) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        KINAMP_DIALOG_TITLE, parent, GTK_DIALOG_MODAL, NULL);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), is_hires ? 16 : 8);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, is_hires ? 12 : 6);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), is_hires ? 20 : 10);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *label = gtk_label_new(msg.c_str());
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
    playlist_set_widget_font(label, is_hires ? "Sans 14" : "Sans 10");
    gtk_box_pack_start(GTK_BOX(vbox), label, TRUE, TRUE, 8);

    GtkWidget *ok_button = gtk_dialog_add_button(GTK_DIALOG(dialog), "OK", GTK_RESPONSE_ACCEPT);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(ok_button)), is_hires ? "Sans 13" : "Sans 9");
    gtk_widget_set_size_request(ok_button, is_hires ? 140 : 80, is_hires ? 56 : 32);

    kindle_dialog_show(dialog);
    kindle_dialog_run(dialog);
    kindle_dialog_destroy(dialog);
}

static bool playlist_confirm(GtkWindow *parent, bool is_hires, const std::string &msg) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        KINAMP_DIALOG_TITLE, parent, GTK_DIALOG_MODAL, NULL);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), is_hires ? 16 : 8);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, is_hires ? 12 : 6);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), is_hires ? 20 : 10);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *label = gtk_label_new(msg.c_str());
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
    playlist_set_widget_font(label, is_hires ? "Sans 14" : "Sans 10");
    gtk_box_pack_start(GTK_BOX(vbox), label, TRUE, TRUE, 8);

    GtkWidget *no_button = gtk_dialog_add_button(GTK_DIALOG(dialog), "No", GTK_RESPONSE_NO);
    GtkWidget *yes_button = gtk_dialog_add_button(GTK_DIALOG(dialog), "Yes", GTK_RESPONSE_YES);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(no_button)), is_hires ? "Sans 13" : "Sans 9");
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(yes_button)), is_hires ? "Sans 13" : "Sans 9");
    gtk_widget_set_size_request(no_button, is_hires ? 140 : 80, is_hires ? 56 : 32);
    gtk_widget_set_size_request(yes_button, is_hires ? 140 : 80, is_hires ? 56 : 32);

    kindle_dialog_show(dialog);
    gint resp = kindle_dialog_run(dialog);
    kindle_dialog_destroy(dialog);
    return resp == GTK_RESPONSE_YES;
}

// ------------------------------------------------------------ disk storage

static std::string playlist_sanitize_filename(const std::string &name) {
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 32 || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            out.push_back('_');
        } else {
            out.push_back((char)c);
        }
    }
    while (!out.empty() && (out[out.size() - 1] == '.' || out[out.size() - 1] == ' ')) {
        out.erase(out.size() - 1);
    }
    while (!out.empty() && out[0] == '.') {
        out.erase(0, 1);
    }
    if (out.empty()) out = "playlist";
    return out;
}

static bool playlist_ends_with_m3u(const char *name) {
    if (!name) return false;
    size_t len = strlen(name);
    return len > 4 && strcasecmp(name + len - 4, ".m3u") == 0;
}

static bool playlist_read_file(const std::string &file_path,
                               std::string *out_name,
                               std::vector<std::string> *out_tracks) {
    std::ifstream infile(file_path.c_str());
    if (!infile.is_open()) return false;

    std::string fallback_name = playlist_file_name_of(file_path.c_str());
    if (fallback_name.size() > 4 &&
        strcasecmp(fallback_name.c_str() + fallback_name.size() - 4, ".m3u") == 0) {
        fallback_name = fallback_name.substr(0, fallback_name.size() - 4);
    }

    std::string display_name;
    if (out_tracks) out_tracks->clear();

    std::string line;
    const char *prefix = "#PLAYLIST:";
    const size_t prefix_len = strlen(prefix);

    while (std::getline(infile, line)) {
        while (!line.empty() && (line[line.size() - 1] == '\r' || line[line.size() - 1] == '\n')) {
            line.erase(line.size() - 1);
        }
        if (line.empty()) continue;
        if (line.compare(0, prefix_len, prefix) == 0) {
            if (display_name.empty()) {
                display_name = playlist_trim(line.substr(prefix_len));
            }
            continue;
        }
        if (line[0] == '#') continue;
        if (out_tracks) out_tracks->push_back(line);
    }

    if (out_name) {
        *out_name = display_name.empty() ? fallback_name : display_name;
    }
    return true;
}

static bool playlist_write_file(const std::string &file_path,
                                const std::string &display_name,
                                const std::vector<std::string> &tracks) {
    g_mkdir_with_parents(PLAYLISTS_DIR, 0755);
    std::ofstream outfile(file_path.c_str());
    if (!outfile.is_open()) return false;
    outfile << "#PLAYLIST:" << display_name << "\n";
    for (size_t i = 0; i < tracks.size(); ++i) {
        outfile << tracks[i] << "\n";
    }
    outfile.close();
    return true;
}

static bool saved_playlist_less(const SavedPlaylist &a, const SavedPlaylist &b) {
    return g_ascii_strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
}

static void playlist_list_all(std::vector<SavedPlaylist> *out) {
    out->clear();
    DIR *dir = opendir(PLAYLISTS_DIR);
    if (!dir) return;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        if (!playlist_ends_with_m3u(entry->d_name)) continue;

        SavedPlaylist sp;
        sp.path = std::string(PLAYLISTS_DIR) + "/" + entry->d_name;
        std::vector<std::string> tracks;
        if (playlist_read_file(sp.path, &sp.name, &tracks)) {
            sp.track_count = tracks.size();
            out->push_back(sp);
        }
    }
    closedir(dir);

    std::sort(out->begin(), out->end(), saved_playlist_less);
}

static bool playlist_find_by_name(const std::string &name, SavedPlaylist *out) {
    std::vector<SavedPlaylist> all;
    playlist_list_all(&all);
    for (size_t i = 0; i < all.size(); ++i) {
        if (g_ascii_strcasecmp(all[i].name.c_str(), name.c_str()) == 0) {
            if (out) *out = all[i];
            return true;
        }
    }
    return false;
}

static std::string playlist_unique_path_for_name(const std::string &name) {
    std::string stem = playlist_sanitize_filename(name);
    for (int n = 1; n < 1000; ++n) {
        std::string candidate;
        if (n == 1) {
            candidate = std::string(PLAYLISTS_DIR) + "/" + stem + ".m3u";
        } else {
            char buf[32];
            snprintf(buf, sizeof(buf), "_%d.m3u", n);
            candidate = std::string(PLAYLISTS_DIR) + "/" + stem + buf;
        }
        if (access(candidate.c_str(), F_OK) != 0) {
            return candidate;
        }
        std::string existing_name;
        if (playlist_read_file(candidate, &existing_name, NULL) &&
            g_ascii_strcasecmp(existing_name.c_str(), name.c_str()) == 0) {
            return candidate;
        }
    }
    return std::string(PLAYLISTS_DIR) + "/" + stem + ".m3u";
}

// ------------------------------------------------------------ library scan

static void playlist_collect_dir_tracks(const char *dir_path, std::vector<std::string> *out) {
    DIR *dir = opendir(dir_path);
    if (!dir) return;

    std::vector<std::string> subdirs;
    std::vector<std::string> files;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        bool is_dir = (entry->d_type == DT_DIR);
        if (entry->d_type == DT_UNKNOWN || entry->d_type == DT_LNK) {
            struct stat st;
            std::string full = std::string(dir_path) + "/" + entry->d_name;
            if (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                is_dir = true;
            }
        }
        if (is_dir) {
            subdirs.push_back(std::string(dir_path) + "/" + entry->d_name);
        } else if (playlist_has_supported_ext(entry->d_name)) {
            files.push_back(std::string(dir_path) + "/" + entry->d_name);
        }
    }
    closedir(dir);

    std::sort(subdirs.begin(), subdirs.end(), playlist_compare_nocase);
    std::sort(files.begin(), files.end(), playlist_compare_nocase);

    for (size_t i = 0; i < subdirs.size(); ++i) {
        playlist_collect_dir_tracks(subdirs[i].c_str(), out);
    }
    for (size_t i = 0; i < files.size(); ++i) {
        out->push_back(files[i]);
    }
}

static bool playlist_contains_path(const std::vector<std::string> &paths, const std::string &target) {
    for (size_t i = 0; i < paths.size(); ++i) {
        if (paths[i] == target) return true;
    }
    return false;
}

static void playlist_collect_library_tracks(
    const char *music_dir,
    const std::vector<std::string> &extra_tracks,
    std::vector<std::string> *out) {
    out->clear();
    if (music_dir && *music_dir) {
        playlist_collect_dir_tracks(music_dir, out);
    }
    for (size_t i = 0; i < extra_tracks.size(); ++i) {
        if (!extra_tracks[i].empty() && !playlist_contains_path(*out, extra_tracks[i])) {
            out->push_back(extra_tracks[i]);
        }
    }
}

static std::string playlist_lookup_known_label(const std::vector<PlaylistPathLabel> &known,
                                               const std::string &path) {
    for (size_t i = 0; i < known.size(); ++i) {
        if (known[i].path == path) return known[i].label;
    }
    return "";
}

// ------------------------------------------------------------ song checklist editor

enum {
    PICKER_COL_CHECKED = 0,
    PICKER_COL_DISPLAY,
    PICKER_COL_PATH,
    PICKER_COL_SCANNED,
    PICKER_N_COLUMNS
};

struct PlaylistEditorState {
    GtkWidget *dialog;
    GtkListStore *store;
    GtkTreeView *view;
    GtkWidget *count_label;
    GtkAdjustment *vadj;
    guint scan_idle_id;
    int scan_index;
    size_t selected_count;
};

static void playlist_editor_update_count(PlaylistEditorState *st) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%zu %s selected",
             st->selected_count, st->selected_count == 1 ? "song" : "songs");
    gtk_label_set_text(GTK_LABEL(st->count_label), buf);
}

static gboolean on_picker_scan_idle(gpointer data) {
    PlaylistEditorState *st = (PlaylistEditorState*)data;
    GtkTreeModel *model = GTK_TREE_MODEL(st->store);
    GtkTreeIter iter;
    if (!gtk_tree_model_iter_nth_child(model, &iter, NULL, st->scan_index)) {
        st->scan_idle_id = 0;
        return FALSE;
    }

    int scanned = 0;
    int visited = 0;
    gboolean valid = TRUE;
    while (valid && scanned < 12 && visited < 64) {
        st->scan_index++;
        visited++;

        gchar *path = NULL;
        gboolean done = FALSE;
        gtk_tree_model_get(model, &iter,
                           PICKER_COL_PATH, &path,
                           PICKER_COL_SCANNED, &done, -1);
        if (path && !done) {
            std::string label = playlist_build_display_label(path);
            gtk_list_store_set(st->store, &iter,
                               PICKER_COL_DISPLAY, label.c_str(),
                               PICKER_COL_SCANNED, TRUE, -1);
            scanned++;
        }
        g_free(path);
        valid = gtk_tree_model_iter_next(model, &iter);
    }
    if (!valid) {
        st->scan_idle_id = 0;
        return FALSE;
    }
    return TRUE;
}

static gboolean on_picker_button_press(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    PlaylistEditorState *st = (PlaylistEditorState*)data;
    if (event->type == GDK_BUTTON_PRESS && event->button == 1 &&
        event->window == gtk_tree_view_get_bin_window(GTK_TREE_VIEW(widget))) {
        GtkTreePath *path = NULL;
        if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget),
                                          (gint)event->x, (gint)event->y,
                                          &path, NULL, NULL, NULL)) {
            GtkTreeIter iter;
            if (gtk_tree_model_get_iter(GTK_TREE_MODEL(st->store), &iter, path)) {
                gboolean checked = FALSE;
                gtk_tree_model_get(GTK_TREE_MODEL(st->store), &iter,
                                   PICKER_COL_CHECKED, &checked, -1);
                gboolean next = !checked;
                gtk_list_store_set(st->store, &iter, PICKER_COL_CHECKED, next, -1);
                if (next) st->selected_count++;
                else if (st->selected_count > 0) st->selected_count--;
                playlist_editor_update_count(st);
            }
            gtk_tree_path_free(path);
        }
    }
    return FALSE;
}

static void on_picker_set_all(PlaylistEditorState *st, gboolean value) {
    GtkTreeModel *model = GTK_TREE_MODEL(st->store);
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(model, &iter);
    size_t count = 0;
    while (valid) {
        gtk_list_store_set(st->store, &iter, PICKER_COL_CHECKED, value, -1);
        if (value) count++;
        valid = gtk_tree_model_iter_next(model, &iter);
    }
    st->selected_count = count;
    playlist_editor_update_count(st);
}

static void on_picker_select_all_clicked(GtkWidget *, gpointer data) {
    on_picker_set_all((PlaylistEditorState*)data, TRUE);
}

static void on_picker_clear_all_clicked(GtkWidget *, gpointer data) {
    on_picker_set_all((PlaylistEditorState*)data, FALSE);
}

static void on_picker_page_clicked(GtkWidget *widget, gpointer data) {
    PlaylistEditorState *st = (PlaylistEditorState*)data;
    int delta = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "page_delta"));
    double lower = gtk_adjustment_get_lower(st->vadj);
    double upper = gtk_adjustment_get_upper(st->vadj);
    double page = gtk_adjustment_get_page_size(st->vadj);
    double max_val = (upper > page) ? (upper - page) : lower;
    double step = (page > 40.0) ? (page * 0.85) : page;
    if (step <= 0.0) return;
    double target = gtk_adjustment_get_value(st->vadj) + delta * step;
    if (target < lower) target = lower;
    if (target > max_val) target = max_val;
    gtk_adjustment_set_value(st->vadj, target);
}

static void on_picker_save_clicked(GtkWidget *, gpointer data) {
    gtk_dialog_response(GTK_DIALOG(((PlaylistEditorState*)data)->dialog), GTK_RESPONSE_OK);
}

static void on_picker_cancel_clicked(GtkWidget *, gpointer data) {
    gtk_dialog_response(GTK_DIALOG(((PlaylistEditorState*)data)->dialog), GTK_RESPONSE_CANCEL);
}

static bool show_playlist_editor_dialog(
    GtkWindow *parent,
    bool is_hires,
    const std::string &playlist_name,
    const std::vector<std::string> &library_tracks,
    const std::vector<PlaylistPathLabel> &known_labels,
    const std::vector<std::string> &initial_selected,
    std::vector<std::string> *out_selected) {
    GdkScreen *screen = gdk_screen_get_default();
    gint sw = gdk_screen_get_width(screen);
    gint sh = gdk_screen_get_height(screen);

    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        KINAMP_DIALOG_TITLE, parent, GTK_DIALOG_MODAL, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog), sw - 40, sh - 100);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), is_hires ? 16 : 8);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, is_hires ? 8 : 4);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *header_hbox = gtk_hbox_new(FALSE, 8);
    gtk_box_pack_start(GTK_BOX(vbox), header_hbox, FALSE, FALSE, 2);

    gchar *title_markup = g_markup_printf_escaped("<b>Playlist: %s</b>", playlist_name.c_str());
    GtkWidget *title_label = gtk_label_new(title_markup);
    g_free(title_markup);
    gtk_label_set_use_markup(GTK_LABEL(title_label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(title_label), PANGO_ELLIPSIZE_END);
    gtk_misc_set_alignment(GTK_MISC(title_label), 0.0, 0.5);
    playlist_set_widget_font(title_label, is_hires ? "Sans 14" : "Sans 10");
    gtk_box_pack_start(GTK_BOX(header_hbox), title_label, TRUE, TRUE, 0);

    GtkWidget *count_label = gtk_label_new("0 songs selected");
    gtk_misc_set_alignment(GTK_MISC(count_label), 1.0, 0.5);
    playlist_set_widget_font(count_label, is_hires ? "Sans 12" : "Sans 9");
    gtk_box_pack_start(GTK_BOX(header_hbox), count_label, FALSE, FALSE, 0);

    int btn_h = is_hires ? 52 : 30;
    const char *btn_font = is_hires ? "Sans 12" : "Sans 9";

    GtkWidget *top_hbox = gtk_hbox_new(FALSE, is_hires ? 10 : 5);
    gtk_box_pack_start(GTK_BOX(vbox), top_hbox, FALSE, FALSE, 2);
    GtkWidget *select_all_btn = gtk_button_new_with_label("Select All");
    GtkWidget *clear_all_btn = gtk_button_new_with_label("Clear Selection");
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(select_all_btn)), btn_font);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(clear_all_btn)), btn_font);
    gtk_widget_set_size_request(select_all_btn, is_hires ? 170 : 100, btn_h);
    gtk_widget_set_size_request(clear_all_btn, is_hires ? 210 : 120, btn_h);
    gtk_box_pack_start(GTK_BOX(top_hbox), select_all_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top_hbox), clear_all_btn, FALSE, FALSE, 0);

    GtkListStore *store = gtk_list_store_new(PICKER_N_COLUMNS,
                                             G_TYPE_BOOLEAN,
                                             G_TYPE_STRING,
                                             G_TYPE_STRING,
                                             G_TYPE_BOOLEAN);

    PlaylistEditorState st;
    st.dialog = dialog;
    st.store = store;
    st.count_label = count_label;
    st.scan_idle_id = 0;
    st.scan_index = 0;
    st.selected_count = 0;

    for (size_t i = 0; i < library_tracks.size(); ++i) {
        const std::string &path = library_tracks[i];
        bool checked = playlist_contains_path(initial_selected, path);
        if (checked) st.selected_count++;

        std::string label = playlist_lookup_known_label(known_labels, path);
        gboolean scanned = !label.empty();
        if (!scanned) label = playlist_file_name_of(path.c_str());

        GtkTreeIter iter;
        gtk_list_store_append(store, &iter);
        gtk_list_store_set(store, &iter,
                           PICKER_COL_CHECKED, checked ? TRUE : FALSE,
                           PICKER_COL_DISPLAY, label.c_str(),
                           PICKER_COL_PATH, path.c_str(),
                           PICKER_COL_SCANNED, scanned, -1);
    }

    GtkWidget *treeview = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    g_object_unref(store);
    st.view = GTK_TREE_VIEW(treeview);
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(treeview), FALSE);

    GtkCellRenderer *toggle_renderer = gtk_cell_renderer_toggle_new();
    playlist_set_toggle_size(toggle_renderer, is_hires);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(treeview), -1, "",
                                                toggle_renderer, "active", PICKER_COL_CHECKED, NULL);

    GtkCellRenderer *text_renderer = gtk_cell_renderer_text_new();
    g_object_set(text_renderer,
                 "ellipsize", PANGO_ELLIPSIZE_END,
                 "font", is_hires ? "Sans 13" : "Sans 9",
                 NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(treeview), -1, "Track",
                                                text_renderer, "text", PICKER_COL_DISPLAY, NULL);

    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    playlist_widen_scrollbar(scrolled, is_hires);
    gtk_container_add(GTK_CONTAINER(scrolled), treeview);
    gtk_box_pack_start(GTK_BOX(vbox), scrolled, TRUE, TRUE, 0);
    st.vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrolled));

    GtkWidget *bottom_hbox = gtk_hbox_new(FALSE, is_hires ? 10 : 5);
    gtk_box_pack_start(GTK_BOX(vbox), bottom_hbox, FALSE, FALSE, 2);

    GtkWidget *prev_btn = gtk_button_new_with_label("▲");
    GtkWidget *next_btn = gtk_button_new_with_label("▼");
    GtkWidget *cancel_btn = gtk_button_new_with_label("Cancel");
    GtkWidget *save_btn = gtk_button_new_with_label("Save");
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(prev_btn)), btn_font);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(next_btn)), btn_font);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(cancel_btn)), btn_font);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(save_btn)), btn_font);

    gtk_widget_set_size_request(prev_btn, is_hires ? 90 : 50, btn_h);
    gtk_widget_set_size_request(next_btn, is_hires ? 90 : 50, btn_h);
    gtk_widget_set_size_request(cancel_btn, is_hires ? 140 : 80, btn_h);
    gtk_widget_set_size_request(save_btn, is_hires ? 140 : 80, btn_h);

    g_object_set_data(G_OBJECT(prev_btn), "page_delta", GINT_TO_POINTER(-1));
    g_object_set_data(G_OBJECT(next_btn), "page_delta", GINT_TO_POINTER(1));

    gtk_box_pack_start(GTK_BOX(bottom_hbox), prev_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bottom_hbox), next_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bottom_hbox), gtk_label_new(""), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(bottom_hbox), cancel_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bottom_hbox), save_btn, FALSE, FALSE, 0);

    g_signal_connect(treeview, "button-press-event", G_CALLBACK(on_picker_button_press), &st);
    g_signal_connect(select_all_btn, "clicked", G_CALLBACK(on_picker_select_all_clicked), &st);
    g_signal_connect(clear_all_btn, "clicked", G_CALLBACK(on_picker_clear_all_clicked), &st);
    g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_picker_page_clicked), &st);
    g_signal_connect(next_btn, "clicked", G_CALLBACK(on_picker_page_clicked), &st);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_picker_cancel_clicked), &st);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_picker_save_clicked), &st);

    playlist_editor_update_count(&st);
    st.scan_idle_id = g_idle_add(on_picker_scan_idle, &st);

    kindle_dialog_show(dialog);

    bool saved = false;
    while (true) {
        gint resp = kindle_dialog_run(dialog);
        if (resp != GTK_RESPONSE_OK) break;

        if (st.selected_count == 0) {
            playlist_notice(GTK_WINDOW(dialog), is_hires, "Please select at least one song.");
            continue;
        }

        if (out_selected) {
            out_selected->clear();
            GtkTreeIter iter;
            gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(store), &iter);
            while (valid) {
                gboolean checked = FALSE;
                gchar *path = NULL;
                gtk_tree_model_get(GTK_TREE_MODEL(store), &iter,
                                   PICKER_COL_CHECKED, &checked,
                                   PICKER_COL_PATH, &path, -1);
                if (checked && path) {
                    out_selected->push_back(path);
                }
                g_free(path);
                valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(store), &iter);
            }
        }
        saved = true;
        break;
    }

    if (st.scan_idle_id > 0) {
        g_source_remove(st.scan_idle_id);
        st.scan_idle_id = 0;
    }
    kindle_dialog_destroy(dialog);
    return saved;
}

// ------------------------------------------------------------ manage playlists dialog

struct PlaylistManagerState {
    GtkWidget *dialog;
    GtkListStore *store;
    GtkTreeView *view;
    bool is_hires;
    const std::vector<std::string> *library_tracks;
    const std::vector<PlaylistPathLabel> *known_labels;
    std::string *active_name;
    bool *active_tracks_changed;
    bool *active_renamed;
    std::vector<SavedPlaylist> items;
};

static void manager_reload_list(PlaylistManagerState *ms) {
    playlist_list_all(&ms->items);
    gtk_list_store_clear(ms->store);
    for (size_t i = 0; i < ms->items.size(); ++i) {
        char count_str[32];
        snprintf(count_str, sizeof(count_str), "%zu %s",
                 ms->items[i].track_count,
                 ms->items[i].track_count == 1 ? "song" : "songs");
        GtkTreeIter iter;
        gtk_list_store_append(ms->store, &iter);
        gtk_list_store_set(ms->store, &iter,
                           0, ms->items[i].name.c_str(),
                           1, count_str, -1);
    }
    if (!ms->items.empty()) {
        GtkTreePath *first = gtk_tree_path_new_from_indices(0, -1);
        if (first) {
            gtk_tree_view_set_cursor(ms->view, first, NULL, FALSE);
            gtk_tree_path_free(first);
        }
    }
}

static int manager_selected_index(PlaylistManagerState *ms) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(ms->view);
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, &model, &iter)) return -1;
    GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
    gint *indices = gtk_tree_path_get_indices(path);
    int idx = indices ? indices[0] : -1;
    gtk_tree_path_free(path);
    return idx;
}

static void on_manager_edit_clicked(GtkWidget *, gpointer data) {
    PlaylistManagerState *ms = (PlaylistManagerState*)data;
    int idx = manager_selected_index(ms);
    if (idx < 0 || (size_t)idx >= ms->items.size()) {
        playlist_notice(GTK_WINDOW(ms->dialog), ms->is_hires, "Please select a playlist first.");
        return;
    }

    SavedPlaylist sp = ms->items[(size_t)idx];
    std::vector<std::string> current_tracks;
    playlist_read_file(sp.path, NULL, &current_tracks);

    std::vector<std::string> all_tracks;
    playlist_collect_library_tracks(NULL, *ms->library_tracks, &all_tracks);
    for (size_t i = 0; i < current_tracks.size(); ++i) {
        if (!playlist_contains_path(all_tracks, current_tracks[i])) {
            all_tracks.push_back(current_tracks[i]);
        }
    }
    if (all_tracks.empty()) {
        playlist_notice(GTK_WINDOW(ms->dialog), ms->is_hires,
                        "No music files found in your music folder or this playlist.");
        return;
    }

    std::vector<std::string> updated_tracks;
    if (show_playlist_editor_dialog(GTK_WINDOW(ms->dialog), ms->is_hires,
                                    sp.name, all_tracks, *ms->known_labels,
                                    current_tracks, &updated_tracks)) {
        if (playlist_write_file(sp.path, sp.name, updated_tracks)) {
            if (ms->active_name && g_ascii_strcasecmp(ms->active_name->c_str(), sp.name.c_str()) == 0) {
                if (ms->active_tracks_changed) *ms->active_tracks_changed = true;
            }
            manager_reload_list(ms);
        }
    }
}

static void on_manager_rename_clicked(GtkWidget *, gpointer data) {
    PlaylistManagerState *ms = (PlaylistManagerState*)data;
    int idx = manager_selected_index(ms);
    if (idx < 0 || (size_t)idx >= ms->items.size()) {
        playlist_notice(GTK_WINDOW(ms->dialog), ms->is_hires, "Please select a playlist first.");
        return;
    }

    SavedPlaylist sp = ms->items[(size_t)idx];
    std::string new_name = sp.name;
    if (!show_keyboard_dialog(GTK_WINDOW(ms->dialog), "Rename playlist", "New name:", new_name, 50)) {
        return;
    }
    new_name = playlist_trim(new_name);
    if (new_name.empty() || new_name == sp.name) return;

    SavedPlaylist existing;
    if (playlist_find_by_name(new_name, &existing) &&
        g_ascii_strcasecmp(existing.path.c_str(), sp.path.c_str()) != 0) {
        playlist_notice(GTK_WINDOW(ms->dialog), ms->is_hires,
                        "A playlist with that name already exists.");
        return;
    }

    std::vector<std::string> tracks;
    playlist_read_file(sp.path, NULL, &tracks);

    // Case-only rename on FAT32 (/mnt/us) must reuse the exact path without
    // unlinking the old name (otherwise unlink removes the file we just wrote).
    bool same_ci_name = (g_ascii_strcasecmp(new_name.c_str(), sp.name.c_str()) == 0);
    std::string new_path = same_ci_name ? sp.path : playlist_unique_path_for_name(new_name);

    if (playlist_write_file(new_path, new_name, tracks)) {
        if (!same_ci_name && g_ascii_strcasecmp(new_path.c_str(), sp.path.c_str()) != 0) {
            unlink(sp.path.c_str());
        }
        if (ms->active_name && g_ascii_strcasecmp(ms->active_name->c_str(), sp.name.c_str()) == 0) {
            *ms->active_name = new_name;
            if (ms->active_renamed) *ms->active_renamed = true;
        }
        manager_reload_list(ms);
    }
}

static void on_manager_delete_clicked(GtkWidget *, gpointer data) {
    PlaylistManagerState *ms = (PlaylistManagerState*)data;
    int idx = manager_selected_index(ms);
    if (idx < 0 || (size_t)idx >= ms->items.size()) {
        playlist_notice(GTK_WINDOW(ms->dialog), ms->is_hires, "Please select a playlist first.");
        return;
    }

    SavedPlaylist sp = ms->items[(size_t)idx];
    std::string prompt = "Delete playlist \"" + sp.name + "\"?\n(Your music files will not be deleted.)";
    if (!playlist_confirm(GTK_WINDOW(ms->dialog), ms->is_hires, prompt)) return;

    unlink(sp.path.c_str());
    if (ms->active_name && g_ascii_strcasecmp(ms->active_name->c_str(), sp.name.c_str()) == 0) {
        ms->active_name->clear();
        if (ms->active_renamed) *ms->active_renamed = true;
    }
    manager_reload_list(ms);
}

static void on_manager_close_clicked(GtkWidget *, gpointer data) {
    gtk_dialog_response(GTK_DIALOG(((PlaylistManagerState*)data)->dialog), GTK_RESPONSE_CLOSE);
}

static void show_playlist_manager_dialog(
    GtkWindow *parent,
    bool is_hires,
    const std::vector<std::string> &library_tracks,
    const std::vector<PlaylistPathLabel> &known_labels,
    std::string *active_name,
    bool *active_tracks_changed,
    bool *active_renamed) {
    GdkScreen *screen = gdk_screen_get_default();
    gint sw = gdk_screen_get_width(screen);
    gint sh = gdk_screen_get_height(screen);

    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        KINAMP_DIALOG_TITLE, parent, GTK_DIALOG_MODAL, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog), sw - 40, sh - 120);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), is_hires ? 16 : 8);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, is_hires ? 10 : 5);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *title_label = gtk_label_new("<b>Manage playlists</b>");
    gtk_label_set_use_markup(GTK_LABEL(title_label), TRUE);
    playlist_set_widget_font(title_label, is_hires ? "Sans 15" : "Sans 10");
    gtk_box_pack_start(GTK_BOX(vbox), title_label, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(vbox), gtk_hseparator_new(), FALSE, FALSE, 0);

    GtkListStore *store = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget *treeview = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    g_object_unref(store);

    GtkCellRenderer *name_renderer = gtk_cell_renderer_text_new();
    g_object_set(name_renderer,
                 "ellipsize", PANGO_ELLIPSIZE_END,
                 "font", is_hires ? "Sans 13" : "Sans 9",
                 NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(treeview), -1, "Playlist",
                                                name_renderer, "text", 0, NULL);
    GtkTreeViewColumn *name_col = gtk_tree_view_get_column(GTK_TREE_VIEW(treeview), 0);
    gtk_tree_view_column_set_expand(name_col, TRUE);

    GtkCellRenderer *count_renderer = gtk_cell_renderer_text_new();
    g_object_set(count_renderer,
                 "font", is_hires ? "Sans 12" : "Sans 9",
                 NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(treeview), -1, "Size",
                                                count_renderer, "text", 1, NULL);

    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    playlist_widen_scrollbar(scrolled, is_hires);
    gtk_container_add(GTK_CONTAINER(scrolled), treeview);
    gtk_box_pack_start(GTK_BOX(vbox), scrolled, TRUE, TRUE, 0);

    int btn_h = is_hires ? 56 : 32;
    const char *btn_font = is_hires ? "Sans 12" : "Sans 9";

    GtkWidget *action_hbox = gtk_hbox_new(TRUE, is_hires ? 8 : 4);
    gtk_box_pack_start(GTK_BOX(vbox), action_hbox, FALSE, FALSE, 2);

    GtkWidget *edit_btn = gtk_button_new_with_label("Edit songs");
    GtkWidget *rename_btn = gtk_button_new_with_label("Rename");
    GtkWidget *delete_btn = gtk_button_new_with_label("Delete");
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(edit_btn)), btn_font);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(rename_btn)), btn_font);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(delete_btn)), btn_font);
    gtk_widget_set_size_request(edit_btn, -1, btn_h);
    gtk_widget_set_size_request(rename_btn, -1, btn_h);
    gtk_widget_set_size_request(delete_btn, -1, btn_h);
    gtk_box_pack_start(GTK_BOX(action_hbox), edit_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(action_hbox), rename_btn, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(action_hbox), delete_btn, TRUE, TRUE, 0);

    GtkWidget *close_btn = gtk_dialog_add_button(GTK_DIALOG(dialog), "Close", GTK_RESPONSE_CLOSE);
    playlist_set_widget_font(gtk_bin_get_child(GTK_BIN(close_btn)), btn_font);
    gtk_widget_set_size_request(close_btn, is_hires ? 140 : 80, btn_h);

    PlaylistManagerState ms;
    ms.dialog = dialog;
    ms.store = store;
    ms.view = GTK_TREE_VIEW(treeview);
    ms.is_hires = is_hires;
    ms.library_tracks = &library_tracks;
    ms.known_labels = &known_labels;
    ms.active_name = active_name;
    ms.active_tracks_changed = active_tracks_changed;
    ms.active_renamed = active_renamed;
    manager_reload_list(&ms);

    g_signal_connect(edit_btn, "clicked", G_CALLBACK(on_manager_edit_clicked), &ms);
    g_signal_connect(rename_btn, "clicked", G_CALLBACK(on_manager_rename_clicked), &ms);
    g_signal_connect(delete_btn, "clicked", G_CALLBACK(on_manager_delete_clicked), &ms);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_manager_close_clicked), &ms);

    kindle_dialog_show(dialog);
    kindle_dialog_run(dialog);
    kindle_dialog_destroy(dialog);
}

#endif // PLAYLISTDIALOG_HPP
