#include <gtk/gtk.h>
#include <cstring>
#include <strings.h>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include <stdlib.h>
#include <libgen.h>
#include <random>
#include <sstream>
#include <locale>
#include <ctime>
#include <cctype>
#include <cmath>

#include "openlipc/openlipc.h"

#include "music_backend.h"
#include "tags.h"
#include "icons.h"
#include "radiodialog.hpp"
#include "playlistdialog.hpp"
#include "lyrics.h"

// KINAMP_VERSION comes from project() in CMakeLists.txt. No fallback: a guessed
// version makes the update check offer bogus updates.
#ifndef KINAMP_VERSION
#error "KINAMP_VERSION is not defined - build with CMake."
#endif

#define KINAMP_GITHUB_URL "https://www.github.com/kbarni/KinAMP"
#define KINAMP_RELEASE_API "https://api.github.com/repos/kbarni/KinAMP/releases/latest"

enum PlaybackStrategy {
    NORMAL,
    REPEAT,
    RANDOM
};

enum SleepMode {
    SLEEP_OFF,
    SLEEP_TIMER,
    SLEEP_END_OF_PLAYLIST
};

// Playlist model columns. The path stays in column 0 - saving, reloading and
// playing all read the model directly, and keep working now that a separate
// column holds what the user sees.
enum {
    PLAYLIST_COL_PATH = 0,
    PLAYLIST_COL_DISPLAY,
    PLAYLIST_COL_SCANNED,
    PLAYLIST_N_COLUMNS
};

// The radio store predates this and keeps its own layout: name, then URL.
#define RADIO_COL_NAME 0

struct AppData {
    MusicBackend *backend;
    GtkListStore *playlist_store;
    GtkListStore *radio_store;
    GtkTreeView *playlist_treeview;
    GtkTreeViewColumn *list_column;
    GtkCellRenderer *list_renderer;

    guint tag_scan_idle_id;  // 0 when no tag scan is queued
    int tag_scan_index;      // next playlist row the scan should look at
    GtkLabel *song_title_label;
    GtkLabel *time_label;

    bool is_hires;
    bool is_radio_mode;

    PlaybackStrategy current_strategy;
    int flIntensity;
    bool next_song_pending;
    bool dispUpdate;

    SleepMode sleep_mode;
    int sleep_minutes;      // duration last chosen in the sleep dialog
    time_t sleep_deadline;  // absolute time the timer fires (SLEEP_TIMER only)
    bool sleep_quit_pending;

    std::string next_song_path;
    std::string last_title;
    std::string active_playlist_name;
    int current_index;
    GtkWidget *shuffle_button;
    GtkWidget *repeat_button;
    GtkWidget *volume_slider;
    double volume;
    
    GtkWidget *music_action_hbox;
    GtkWidget *radio_action_hbox;
    GtkWidget *switch_mode_button;
    GtkWidget *lyrics_button;
    GtkWidget *playlist_heading_label;
    GtkWidget *playlist_menu;
    guint playlist_action_idle_id;
    
    GtkWidget *window;
};

// Defined below save_state(), but needed by the sleep timer in update_progress_cb().
void quit_app(AppData *app_data);

// Where the "Add file" and "Add folder" dialogs start browsing. Otherwise they
// open in the working directory, i.e. the install dir, never where the music is.
// KINAMP_MUSIC_FOLDER overrides it; the KOReader plugin reads the same variable.
static const char *music_folder() {
    const char *env = g_getenv("KINAMP_MUSIC_FOLDER");
    if (env && *env) return env;
    return "/mnt/us/music";
}

// Left alone if the folder doesn't exist, so GTK keeps its own default instead
// of landing on something unlistable.
static void set_start_folder(GtkFileChooser *chooser) {
    const char *folder = music_folder();
    if (g_file_test(folder, G_FILE_TEST_IS_DIR)) {
        gtk_file_chooser_set_current_folder(chooser, folder);
    }
}

static LIPC * lipcInstance = 0;

void openLipcInstance() {
	if (lipcInstance == 0) {
		lipcInstance = LipcOpen("com.kbarni.kinamp");
	}
}

void closeLipcInstance() {
	if (lipcInstance != 0) {
		LipcClose(lipcInstance);
	}
}

void enableSleep() {
    LipcSetIntProperty(lipcInstance,"com.lab126.powerd","preventScreenSaver",0);
}

void disableSleep() {
    LipcSetIntProperty(lipcInstance,"com.lab126.powerd","preventScreenSaver",1);
}

void toggleFrontLight(AppData *ad){
    int intensity = 0;
    LipcGetIntProperty(lipcInstance,"com.lab126.powerd","flIntensity",&intensity);
    if(intensity == 0) {
        LipcSetIntProperty(lipcInstance,"com.lab126.powerd","flIntensity",ad->flIntensity);
    } else {
        ad->flIntensity=intensity;
        LipcSetIntProperty(lipcInstance,"com.lab126.powerd","flIntensity",0);
    }
}

void showLipcDialog(const char *dialogtitle, const char *dialogtext)
{
    char json[512];
    sprintf(json,"{ \"clientParams\":{ \"alertId\":\"appAlert1\", \"show\":true, \"customStrings\":[ { \"matchStr\":\"alertTitle\", \"replaceStr\":\"%s\" }, { \"matchStr\":\"alertText\", \"replaceStr\":\"%s\" } ] } }",dialogtitle,dialogtext);
    LipcSetStringProperty(lipcInstance,"com.lab126.pillow","pillowAlert",json);
}

GtkWidget* create_button_from_icon(const guint8* icon_data, int padding) {
    GdkPixbuf *pixbuf = gdk_pixbuf_new_from_inline(-1, icon_data, FALSE, NULL);
    GtkWidget *image = gtk_image_new_from_pixbuf(pixbuf);
    
    GtkWidget *button = gtk_button_new();
    gtk_button_set_image(GTK_BUTTON(button), image);
    gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
    gtk_misc_set_padding(GTK_MISC(image), padding, padding);

    g_object_unref(pixbuf);
    return button;
}

void set_button_icon(GtkWidget *button, const unsigned char *icon_data) {
    GdkPixbuf *pixbuf = gdk_pixbuf_new_from_inline(-1, icon_data, FALSE, NULL);
    GtkWidget *image = gtk_image_new_from_pixbuf(pixbuf);
    g_object_unref(pixbuf);
    gtk_button_set_image(GTK_BUTTON(button), image);
    gtk_widget_show(image);
}

struct ErrorPayload {
    char* msg;
    AppData* app_data;
};

gboolean show_error_dialog(gpointer data) {
    ErrorPayload* payload = (ErrorPayload*)data;
    showLipcDialog("KinAMP Error", payload->msg);  
    g_free(payload->msg);
    delete payload;
    return FALSE; // Remove from idle sources
}

void on_error_cb(const char* msg, void* user_data) {
    AppData *app_data = (AppData*)user_data;
    ErrorPayload* payload = new ErrorPayload();
    payload->msg = g_strdup(msg);
    payload->app_data = app_data;
    
    g_idle_add(show_error_dialog, payload);
}

struct StreamTitlePayload {
    char* title;
    AppData* app_data;
};

gboolean apply_stream_title(gpointer data) {
    StreamTitlePayload* payload = (StreamTitlePayload*)data;
    AppData* app_data = payload->app_data;

    // Playback may have moved on to a local file by the time this runs.
    if (app_data->is_radio_mode) {
        gtk_label_set_text(app_data->song_title_label, payload->title);
        app_data->last_title = payload->title;
    }

    g_free(payload->title);
    delete payload;
    return FALSE; // Remove from idle sources
}

// Called on the decoder thread - hand off to the main loop before touching GTK.
void on_stream_metadata_cb(const char* title, void* user_data) {
    AppData *app_data = (AppData*)user_data;
    StreamTitlePayload* payload = new StreamTitlePayload();
    payload->title = g_strdup(title);
    payload->app_data = app_data;

    g_idle_add(apply_stream_title, payload);
}

void on_eos_cb(void* user_data) {
    AppData *app_data = (AppData*)user_data;

    // EOS not relevant for Radio usually, or maybe handle reconnection?
    if (app_data->is_radio_mode) {
        g_print("UI: End-of-Stream in Radio mode. Stopping.\n");
        return; 
    }

    g_print("UI: End-of-Stream reached. Planning next song.\n");

    // Shuffle and repeat never reach a real end of playlist, so there the sleep
    // request means "stop once the song that was playing is over".
    if (app_data->sleep_mode == SLEEP_END_OF_PLAYLIST && app_data->current_strategy != NORMAL) {
        g_print("UI: Sleep at end of playlist - stopping after the current song.\n");
        app_data->sleep_quit_pending = true;
        return;
    }

    GtkTreeModel *model = GTK_TREE_MODEL(app_data->playlist_store);
    GtkTreeSelection *selection = gtk_tree_view_get_selection(app_data->playlist_treeview);
    GtkTreeIter iter;

    if (!gtk_tree_selection_get_selected(selection, &model, &iter)) {
        if (app_data->sleep_mode == SLEEP_END_OF_PLAYLIST) {
            app_data->sleep_quit_pending = true;
        }
        return;
    }

    GtkTreePath *current_path = gtk_tree_model_get_path(model, &iter);
    bool play_next = false;

    switch (app_data->current_strategy) {
        case NORMAL:
            gtk_tree_path_next(current_path);
            if (gtk_tree_model_get_iter(model, &iter, current_path)) {
                play_next = true;
            }
            break;
        case REPEAT:
            gtk_tree_path_next(current_path);
            if (!gtk_tree_model_get_iter(model, &iter, current_path)) {
                gtk_tree_path_free(current_path);
                current_path = gtk_tree_path_new_from_indices(0, -1);
                if (gtk_tree_model_get_iter(model, &iter, current_path)) {
                     play_next = true;
                }
            } else {
                play_next = true;
            }
            break;
        case RANDOM: {
            int count = gtk_tree_model_iter_n_children(model, NULL);
            if (count > 0) {
                std::random_device rd;
                std::mt19937 gen(rd());
                std::uniform_int_distribution<> distrib(0, count - 1);
                int random_index = distrib(gen);
                
                gtk_tree_path_free(current_path);
                current_path = gtk_tree_path_new_from_indices(random_index, -1);
                if (gtk_tree_model_get_iter(model, &iter, current_path)) {
                    play_next = true;
                }
            }
            break;
        }
    }

    if (play_next) {
        gchar *file_path = NULL;
        gtk_tree_model_get(model, &iter, 0, &file_path, -1);
        if (file_path) {
            app_data->next_song_path = file_path;
            app_data->next_song_pending = true;
            g_free(file_path);
        }
    } else if (app_data->sleep_mode == SLEEP_END_OF_PLAYLIST) {
        g_print("UI: Sleep at end of playlist - last song finished.\n");
        app_data->sleep_quit_pending = true;
    }

    gtk_tree_path_free(current_path);
}


// Now playing label: tags when the file carries them, otherwise the file name.
// The backend fills meta_* in play_file(), so this only means anything for the
// track currently loaded.
static std::string now_playing_label(MusicBackend *backend, const char *full_path) {
    std::string label = playlist_format_track_label(backend->meta_artist, backend->meta_title);
    return label.empty() ? playlist_file_name_of(full_path) : label;
}

// Reading tags opens every file, which on Kindle storage stalls the UI for
// seconds when a folder is added. So rows go in with their file name and an idle
// handler swaps in the tags a few rows at a time. Runs on the main loop, so no
// locking against the store.
static const int TAG_SCAN_BATCH = 8;

static gboolean scan_playlist_tags_cb(gpointer data) {
    AppData *app_data = (AppData*)data;
    GtkTreeModel *model = GTK_TREE_MODEL(app_data->playlist_store);
    GtkTreeIter iter;
    int scanned = 0;

    // Already-scanned rows are free to skip, so they don't use up the batch and
    // a scan re-queued after an append reaches the new rows fast.
    while (scanned < TAG_SCAN_BATCH) {
        if (!gtk_tree_model_iter_nth_child(model, &iter, NULL, app_data->tag_scan_index)) {
            app_data->tag_scan_idle_id = 0;
            return FALSE;
        }
        app_data->tag_scan_index++;

        gchar *path = NULL;
        gboolean done = FALSE;
        gtk_tree_model_get(model, &iter, PLAYLIST_COL_PATH, &path,
                           PLAYLIST_COL_SCANNED, &done, -1);

        if (path != NULL && !done) {
            // The return value only covers the text tags; a file with none can
            // still have had its length read, so take both from the struct.
            AudioTags tags;
            read_audio_tags(path, &tags);

            // Untagged files keep the file name they went in with.
            std::string label = playlist_format_track_label(tags.artist, tags.title);
            if (label.empty()) label = playlist_file_name_of(path);

            std::string length = playlist_format_duration(tags.duration_seconds);
            if (!length.empty()) label += " (" + length + ")";

            gtk_list_store_set(app_data->playlist_store, &iter,
                               PLAYLIST_COL_DISPLAY, label.c_str(),
                               PLAYLIST_COL_SCANNED, TRUE, -1);
            scanned++;
        }
        g_free(path);
    }
    return TRUE;
}

// Pass restart when rows may have gone away (cleared or reloaded playlist).
// A plain append just needs the handler woken up again.
static void queue_tag_scan(AppData *app_data, bool restart) {
    if (restart) app_data->tag_scan_index = 0;
    if (app_data->tag_scan_idle_id == 0) {
        app_data->tag_scan_idle_id = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,
                                                     scan_playlist_tags_cb,
                                                     app_data, NULL);
    }
}

// True if the line names a track; trims it in place. #EXTM3U/#EXTINF directives
// are not paths, and a CRLF line ending leaves a trailing CR that becomes part
// of the file name and makes the entry unopenable.
static bool m3u_entry(std::string *line) {
    while (!line->empty() && (*line->rbegin() == '\r' || *line->rbegin() == '\n')) {
        line->erase(line->size() - 1);
    }
    return !line->empty() && (*line)[0] != '#';
}

// Adds a row showing the file name; the tag scan replaces it later. Every
// playlist insertion goes through here.
static void playlist_append(GtkListStore *store, const char *file_path) {
    std::string name = playlist_file_name_of(file_path);

    GtkTreeIter iter;
    gtk_list_store_append(store, &iter);
    gtk_list_store_set(store, &iter,
                       PLAYLIST_COL_PATH, file_path,
                       PLAYLIST_COL_DISPLAY, name.c_str(),
                       PLAYLIST_COL_SCANNED, FALSE, -1);
}

// The two stores keep their display text in different columns, so rebind the
// shared view column whenever the model is swapped.
static void bind_list_column(AppData *app_data, int text_column, const char *title) {
    gtk_tree_view_column_clear_attributes(app_data->list_column, app_data->list_renderer);
    gtk_tree_view_column_add_attribute(app_data->list_column, app_data->list_renderer,
                                       "text", text_column);
    gtk_tree_view_column_set_title(app_data->list_column, title);
}

gboolean update_progress_cb(gpointer data) {
    AppData *app_data = (AppData*)data;

    if (app_data->sleep_mode == SLEEP_TIMER && time(NULL) >= app_data->sleep_deadline) {
        g_print("UI: Sleep timer elapsed. Closing KinAMP.\n");
        app_data->sleep_quit_pending = true;
    }

    if (app_data->sleep_quit_pending) {
        app_data->sleep_quit_pending = false;
        app_data->sleep_mode = SLEEP_OFF;
        quit_app(app_data);
        return FALSE;
    }

    if (app_data->next_song_pending && !app_data->backend->is_playing && !app_data->backend->is_shutting_down()) {
        app_data->next_song_pending = false;
        
        GtkTreeIter iter;
        gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app_data->playlist_store), &iter);
        while (valid) {
            gchar *path = NULL;
            gtk_tree_model_get(GTK_TREE_MODEL(app_data->playlist_store), &iter, 0, &path, -1);
            if (path && app_data->next_song_path == path) {
                GtkTreePath* tree_path = gtk_tree_model_get_path(GTK_TREE_MODEL(app_data->playlist_store), &iter);
                gtk_tree_view_set_cursor(app_data->playlist_treeview, tree_path, NULL, FALSE);
                gtk_tree_path_free(tree_path);
                g_free(path);
                break;
            }
            g_free(path);
            valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(app_data->playlist_store), &iter);
        }
        app_data->backend->play_file(app_data->next_song_path.c_str());
        return TRUE;
    }


    if (app_data->backend->is_playing || app_data->backend->is_paused) {
        gint64 position = app_data->backend->get_position();

        char time_str[32];
        int pos_seconds = position / GST_SECOND;

        if (app_data->sleep_mode != SLEEP_OFF) {
            // While a sleep is armed the time display shows the countdown instead.
            if (app_data->sleep_mode == SLEEP_TIMER) {
                long remaining = (long)(app_data->sleep_deadline - time(NULL));
                if (remaining < 0) remaining = 0;
                snprintf(time_str, sizeof(time_str), (app_data->dispUpdate?"☾%02ld:%02ld":"  ☾  "), remaining / 60, remaining % 60);
            } else {
                snprintf(time_str, sizeof(time_str), "☾ end");
            }
        } else if (app_data->is_radio_mode) {
             snprintf(time_str, sizeof(time_str), (app_data->dispUpdate?" ● LIVE ":"   ●   "));
        } else {
            if (app_data->backend->is_paused) {
                snprintf(time_str, sizeof(time_str), (app_data->dispUpdate?"◫%02d:%02d":"  ◫  "), pos_seconds / 60, pos_seconds % 60);
            } else {
                snprintf(time_str, sizeof(time_str), (app_data->dispUpdate?"▷%02d:%02d":"  ▷  "), pos_seconds / 60, pos_seconds % 60);
            }
        }
        gtk_label_set_text(app_data->time_label, time_str);

        if (!app_data->is_radio_mode) {
            const char* full_path = app_data->backend->get_current_filepath();
            if (full_path && strlen(full_path) > 0) {
                std::string title = now_playing_label(app_data->backend, full_path);

                if (app_data->last_title != title) {
                    gtk_label_set_text(app_data->song_title_label, title.c_str());
                    app_data->last_title = title;
                }
            }
        }

    } else {
        if (app_data->sleep_mode == SLEEP_TIMER) {
            char time_str[32];
            long remaining = (long)(app_data->sleep_deadline - time(NULL));
            if (remaining < 0) remaining = 0;
            snprintf(time_str, sizeof(time_str), (app_data->dispUpdate?"☾%02ld:%02ld":"  ☾  "), remaining / 60, remaining % 60);
            gtk_label_set_text(app_data->time_label, time_str);
        } else if (app_data->sleep_mode == SLEEP_END_OF_PLAYLIST) {
            gtk_label_set_text(app_data->time_label, "☾ end");
        } else {
            gtk_label_set_text(app_data->time_label, "▢--:--");
        }
        if (app_data->last_title != "No song playing") {
            gtk_label_set_text(app_data->song_title_label, "No song playing");
            app_data->last_title = "No song playing";
        }
    }

    return TRUE;
}

std::string get_config_path(const char* filename) {
    return std::string(filename);
}

// Width of the volume handle. Shared by the drawing and the hit testing, so the
// handle sits under the point that was touched.
static double volume_handle_width(double w, double h) {
    double handle_w = h * 0.30;
    if (handle_w > w * 0.25) handle_w = w * 0.25;
    if (handle_w < 6.0) handle_w = 6.0;
    return handle_w;
}

// One entry point for volume changes: clamps, snaps to the same 0.05 steps the
// GtkScale used, repaints only when the value actually moved.
void volume_apply(AppData *app_data, double volume) {
    if (volume < 0.0) volume = 0.0;
    if (volume > 1.0) volume = 1.0;
    volume = (int)(volume * 20.0 + 0.5) / 20.0;

    if (volume == app_data->volume) return;
    app_data->volume = volume;
    app_data->backend->set_volume(volume);
    if (app_data->volume_slider) gtk_widget_queue_draw(app_data->volume_slider);
}

static void update_playlist_heading(AppData *app_data) {
    if (!app_data->playlist_heading_label) return;
    if (app_data->is_radio_mode) {
        gtk_label_set_markup(GTK_LABEL(app_data->playlist_heading_label), "<b>Radio</b>");
        return;
    }
    if (app_data->active_playlist_name.empty()) {
        gtk_label_set_markup(GTK_LABEL(app_data->playlist_heading_label), "<b>Playlist</b>");
    } else {
        gchar *markup = g_markup_printf_escaped("<b>Playlist: %s</b>",
                                                app_data->active_playlist_name.c_str());
        gtk_label_set_markup(GTK_LABEL(app_data->playlist_heading_label), markup);
        g_free(markup);
    }
}

static void current_playlist_paths(AppData *app_data, std::vector<std::string> *paths) {
    paths->clear();
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app_data->playlist_store), &iter);
    while (valid) {
        gchar *path = NULL;
        gtk_tree_model_get(GTK_TREE_MODEL(app_data->playlist_store), &iter,
                           PLAYLIST_COL_PATH, &path, -1);
        if (path) {
            paths->push_back(path);
            g_free(path);
        }
        valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(app_data->playlist_store), &iter);
    }
}

static void current_known_labels(AppData *app_data, std::vector<PlaylistPathLabel> *labels) {
    labels->clear();
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app_data->playlist_store), &iter);
    while (valid) {
        gchar *path = NULL;
        gchar *disp = NULL;
        gboolean scanned = FALSE;
        gtk_tree_model_get(GTK_TREE_MODEL(app_data->playlist_store), &iter,
                           PLAYLIST_COL_PATH, &path,
                           PLAYLIST_COL_DISPLAY, &disp,
                           PLAYLIST_COL_SCANNED, &scanned, -1);
        if (path && disp && scanned) {
            PlaylistPathLabel item;
            item.path = path;
            item.label = disp;
            labels->push_back(item);
        }
        g_free(path);
        g_free(disp);
        valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(app_data->playlist_store), &iter);
    }
}

static void save_active_custom_playlist(AppData *app_data) {
    if (app_data->active_playlist_name.empty()) return;
    SavedPlaylist sp;
    std::string path = playlist_find_by_name(app_data->active_playlist_name, &sp)
        ? sp.path
        : playlist_unique_path_for_name(app_data->active_playlist_name);
    std::vector<std::string> paths;
    current_playlist_paths(app_data, &paths);
    playlist_write_file(path, app_data->active_playlist_name, paths);
}

void save_state(AppData *app_data) {
    // Only save music playlist if we are in music mode (or we should preserve it regardless)
    // Actually, playlist is always in playlist_store, even if hidden.
    std::string playlist_path = get_config_path(".kinamp_playlist.m3u");
    std::ofstream outfile(playlist_path.c_str());
    if (outfile.is_open()) {
        GtkTreeIter iter;
        gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app_data->playlist_store), &iter);
        while (valid) {
            gchar *path = NULL;
            gtk_tree_model_get(GTK_TREE_MODEL(app_data->playlist_store), &iter, 0, &path, -1);
            if (path) {
                outfile << path << std::endl;
                g_free(path);
            }
            valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(app_data->playlist_store), &iter);
        }
        outfile.close();
    }

    int current_index = -1;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(app_data->playlist_treeview);
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
        if (path) {
            int *indices = gtk_tree_path_get_indices(path);
            if (indices) {
                current_index = indices[0];
            }
            gtk_tree_path_free(path);
        }
    }

    std::string config_path = get_config_path(".kinamp.conf");
    std::ofstream conffile(config_path.c_str());
    if (conffile.is_open()) {
        conffile.imbue(std::locale::classic());
        conffile << "current_index=" << current_index << std::endl;
        conffile << "playback_strategy=" << app_data->current_strategy << std::endl;
        conffile << "is_radio_mode=" << (app_data->is_radio_mode ? 1 : 0) << std::endl;
        conffile << "volume=" << app_data->backend->get_volume() << std::endl;
        conffile << "active_playlist=" << app_data->active_playlist_name << std::endl;
        conffile.close();
    }
}

// Normal exit: restore the device power/BT settings, save the state and leave
// gtk_main() so the device can suspend again.
void quit_app(AppData *app_data) {
    save_state(app_data);
    if (app_data->playlist_action_idle_id > 0) {
        g_source_remove(app_data->playlist_action_idle_id);
        app_data->playlist_action_idle_id = 0;
    }
    if (app_data->playlist_menu) {
        gtk_widget_destroy(app_data->playlist_menu);
        app_data->playlist_menu = NULL;
    }
    app_data->backend->stop();
    LipcSetIntProperty(lipcInstance,"com.lab126.powerd","flIntensity",app_data->flIntensity);
    LipcSetIntProperty(lipcInstance,"com.lab126.btfd","ensureBTconnection",0);
    enableSleep();
    closeLipcInstance();
    gtk_main_quit();
    exit(0);
}

// If the line is "key=value", returns the value, otherwise NULL.
static const char* config_value(const std::string &line, const char *key) {
    size_t key_len = strlen(key);
    if (line.compare(0, key_len, key) != 0) return NULL;
    return line.c_str() + key_len;
}

// Reads a number the way save_state() wrote it. atof() follows the current
// locale and returns 0 for "0.75" where the decimal separator is a comma.
static double parse_double(const char *text, double fallback) {
    std::istringstream stream(text);
    stream.imbue(std::locale::classic());
    double value;
    if (!(stream >> value)) return fallback;
    return value;
}

void load_state(AppData *app_data) {
    std::string playlist_path = get_config_path(".kinamp_playlist.m3u");
    std::ifstream infile(playlist_path.c_str());
    bool had_playlist = infile.is_open();
    if (infile.is_open()) {
        gtk_list_store_clear(app_data->playlist_store);
        std::string line;
        while (std::getline(infile, line)) {
            if (m3u_entry(&line)) {
                playlist_append(app_data->playlist_store, line.c_str());
            }
        }
        infile.close();
        queue_tag_scan(app_data, true);
    }

    std::string config_path = get_config_path(".kinamp.conf");
    std::ifstream conffile(config_path.c_str());
    bool had_config = conffile.is_open();
    int current_index = -1;
    if (conffile.is_open()) {
        std::string line;
        while (std::getline(conffile, line)) {
            if (const char *value = config_value(line, "current_index=")) {
                current_index = atoi(value);
            }
            if (const char *value = config_value(line, "playback_strategy=")) {
                int strategy = atoi(value);
                if (strategy < NORMAL || strategy > RANDOM) strategy = NORMAL;
                app_data->current_strategy = (PlaybackStrategy)strategy;
                if (app_data->current_strategy == RANDOM) {
                    set_button_icon(app_data->shuffle_button, app_data->is_hires ? shuffle_on_icon : shuffle_on_icon_lr);
                    set_button_icon(app_data->repeat_button, app_data->is_hires ? repeat_icon : repeat_icon_lr);
                } else if (app_data->current_strategy == REPEAT) {
                    set_button_icon(app_data->shuffle_button, app_data->is_hires ? shuffle_icon : shuffle_icon_lr);
                    set_button_icon(app_data->repeat_button, app_data->is_hires ? repeat_on_icon : repeat_on_icon_lr);
                } else {
                    set_button_icon(app_data->shuffle_button, app_data->is_hires ? shuffle_icon : shuffle_icon_lr);
                    set_button_icon(app_data->repeat_button, app_data->is_hires ? repeat_icon : repeat_icon_lr);
                }
            }
            if (const char *value = config_value(line, "is_radio_mode=")) {
                app_data->is_radio_mode = (atoi(value) != 0);
            }
            if (const char *value = config_value(line, "volume=")) {
                volume_apply(app_data, parse_double(value, 1.0));
            }
            if (const char *value = config_value(line, "active_playlist=")) {
                std::string candidate = playlist_trim(value);
                if (!candidate.empty() && playlist_find_by_name(candidate, NULL)) {
                    app_data->active_playlist_name = candidate;
                }
            }
        }
        conffile.close();
    }
    if (!app_data->active_playlist_name.empty()) {
        SavedPlaylist active_sp;
        if (playlist_find_by_name(app_data->active_playlist_name, &active_sp)) {
            std::vector<std::string> active_tracks;
            if (playlist_read_file(active_sp.path, NULL, &active_tracks)) {
                gtk_list_store_clear(app_data->playlist_store);
                for (size_t i = 0; i < active_tracks.size(); ++i) {
                    playlist_append(app_data->playlist_store, active_tracks[i].c_str());
                }
                queue_tag_scan(app_data, true);
            }
        }
    }
    update_playlist_heading(app_data);

    // First run: neither state file exists yet, so the playlist is empty and
    // there is nothing to show. Seed it with the demo track shipped next to the
    // binary so the player has something to play out of the box.
    if (!had_playlist && !had_config) {
        std::string demo_path = get_config_path("DEMO.mp3");
        if (g_file_test(demo_path.c_str(), G_FILE_TEST_IS_REGULAR)) {
            playlist_append(app_data->playlist_store, demo_path.c_str());
            queue_tag_scan(app_data, true);
            current_index = 0;
        }
    }

    if (app_data->is_radio_mode) {
        set_button_icon(app_data->switch_mode_button, app_data->is_hires ? musiclibrary_icon : musiclibrary_icon_lr);
        gtk_widget_hide(app_data->music_action_hbox);
        gtk_widget_show(app_data->radio_action_hbox);
        gtk_tree_view_set_model(app_data->playlist_treeview, GTK_TREE_MODEL(app_data->radio_store));
        bind_list_column(app_data, RADIO_COL_NAME, "Station");
    }
    if (current_index != -1) {
        GtkTreePath *path = gtk_tree_path_new_from_indices(current_index, -1);
        if (path) {
            gtk_tree_view_set_cursor(app_data->playlist_treeview, path, NULL, FALSE);
            gtk_tree_path_free(path);
        }
    }
}

void load_radio_stations(AppData *app_data) {
    std::string path = get_config_path(".kinamp_radio.txt");
    std::ifstream infile(path.c_str());
    gtk_list_store_clear(app_data->radio_store);
    if (infile.is_open()) {
        std::string line;
        while (std::getline(infile, line)) {
             size_t pos = line.find('|');
             if (pos != std::string::npos) {
                 std::string name = line.substr(0, pos);
                 std::string url = line.substr(pos + 1);
                 GtkTreeIter iter;
                 gtk_list_store_append(app_data->radio_store, &iter);
                 gtk_list_store_set(app_data->radio_store, &iter, 0, name.c_str(), 1, url.c_str(), -1);
             }
        }
        infile.close();
    }
}

void save_radio_stations(AppData *app_data) {
    std::string path = get_config_path(".kinamp_radio.txt");
    std::ofstream outfile(path.c_str());
    if (outfile.is_open()) {
        GtkTreeIter iter;
        gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(app_data->radio_store), &iter);
        while (valid) {
            gchar *name, *url;
            gtk_tree_model_get(GTK_TREE_MODEL(app_data->radio_store), &iter, 0, &name, 1, &url, -1);
            if (name && url) {
                outfile << name << "|" << url << std::endl;
            }
            g_free(name);
            g_free(url);
            valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(app_data->radio_store), &iter);
        }
        outfile.close();
    }
}


void set_label_font(GtkWidget *label, const char *font_desc_str) {
    PangoFontDescription *font_desc = pango_font_description_from_string(font_desc_str);
    gtk_widget_modify_font(label, font_desc);
    pango_font_description_free(font_desc);
}

// Enlarges a label relative to the theme font, so dialogs stay readable at both
// resolutions without a hardcoded point size. Unlike markup, the attribute
// survives a later gtk_label_set_text().
void scale_label_font(GtkWidget *label, double scale) {
    PangoAttrList *attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_scale_new(scale));
    gtk_label_set_attributes(GTK_LABEL(label), attrs);
    pango_attr_list_unref(attrs);
}

// GTK2's pattern filters are case-sensitive glob, so a custom matcher is the
// only way to get .MP3 listed alongside .mp3 in the file chooser.
static gboolean music_file_filter(const GtkFileFilterInfo *info, gpointer data) {
    (void)data;
    return (info->filename != NULL && playlist_has_supported_ext(info->filename)) ? TRUE : FALSE;
}

void add_directory_to_playlist(const char *dir_path, GtkListStore *playlist_store) {
    std::vector<std::string> files;
    playlist_collect_dir_tracks(dir_path, &files);
    for (const auto& file_path : files) {
        playlist_append(playlist_store, file_path.c_str());
    }
}

void play_selected_song(AppData* app_data) {
    GtkTreeSelection *selection = gtk_tree_view_get_selection(app_data->playlist_treeview);
    GtkTreeIter iter;
    GtkTreeModel *model;

    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        if (app_data->is_radio_mode) {
             gchar *name = NULL;
             gchar *url = NULL;
             gtk_tree_model_get(model, &iter, 0, &name, 1, &url, -1);
             if (url) {
                 app_data->backend->play_file(url);
                 if (name) {
                     gtk_label_set_text(app_data->song_title_label, name);
                     app_data->last_title = name;
                 }
                 g_free(name);
                 g_free(url);
             }
        } else {
            gchar *file_path = NULL;
            gtk_tree_model_get(model, &iter, 0, &file_path, -1);
            if (file_path) {
                app_data->backend->play_file(file_path);
                std::string title = now_playing_label(app_data->backend, file_path);
                gtk_label_set_text(app_data->song_title_label, title.c_str());
                app_data->last_title = title;

                g_free(file_path);
            }
        }
    }
}

// Double-click (or Enter) on a row plays it. GTK selects the row before emitting
// this, but set the cursor explicitly rather than rely on that ordering. Works
// in radio mode too - play_selected_song() reads whichever model is bound.
static void on_playlist_row_activated(GtkTreeView *tree_view, GtkTreePath *path,
                                      GtkTreeViewColumn *column, gpointer data) {
    (void)column;
    AppData *app_data = (AppData*)data;

    // Same guard as the play/pause button: starting a track while the backend
    // tears the previous one down races with it.
    if (app_data->backend->is_shutting_down()) {
        g_print("UI: Backend is stopping, ignoring row activation.\n");
        return;
    }

    gtk_tree_view_set_cursor(tree_view, path, NULL, FALSE);
    play_selected_song(app_data);
}

void on_previous_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(app_data->playlist_treeview);
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
        if (gtk_tree_path_prev(path)) {
            gtk_tree_view_set_cursor(GTK_TREE_VIEW(app_data->playlist_treeview), path, NULL, FALSE);
            play_selected_song(app_data);
        }
        gtk_tree_path_free(path);
    }
}

void on_play_pause_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;

    if (app_data->backend->is_shutting_down()) {
        g_print("UI: Backend is stopping, ignoring play/pause click.\n");
        return;
    }

    if (app_data->backend->is_playing || app_data->backend->is_paused) {
        app_data->backend->pause();
        return;
    }
    
    play_selected_song(app_data);
}

void on_stop_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    app_data->next_song_pending = false;
    app_data->next_song_path.clear();
    app_data->backend->stop();
}

void on_next_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(app_data->playlist_treeview);
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
        gtk_tree_path_next(path);
        
        if (gtk_tree_model_get_iter(model, &iter, path)) {
            gtk_tree_view_set_cursor(GTK_TREE_VIEW(app_data->playlist_treeview), path, NULL, FALSE);
            play_selected_song(app_data);
        }
        gtk_tree_path_free(path);
    }
}

void on_background_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    LipcSetIntProperty(lipcInstance,"com.lab126.powerd","flIntensity",app_data->flIntensity);
    enableSleep();
    closeLipcInstance();
    save_state(app_data);
    app_data->backend->stop();
    gtk_main_quit();
    if(app_data->is_radio_mode) {
        exit(11);
    } else {
        exit(10);
    }
    
}

void on_close_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    quit_app((AppData*)data);
}

void on_shuffle_clicked(GtkWidget *widget, gpointer data) {
    AppData *app_data = (AppData*)data;
    if (app_data->current_strategy == RANDOM) {
        app_data->current_strategy = NORMAL;
        set_button_icon(widget, app_data->is_hires ? shuffle_icon : shuffle_icon_lr);
    } else {
        app_data->current_strategy = RANDOM;
        set_button_icon(widget, app_data->is_hires ? shuffle_on_icon : shuffle_on_icon_lr);
        set_button_icon(app_data->repeat_button, app_data->is_hires ? repeat_icon : repeat_icon_lr);
    }
    g_print("Shuffle mode toggled. New strategy: %d\n", app_data->current_strategy);
}

void on_repeat_clicked(GtkWidget *widget, gpointer data) {
    AppData *app_data = (AppData*)data;
    if (app_data->current_strategy == REPEAT) {
        app_data->current_strategy = NORMAL;
        set_button_icon(widget, app_data->is_hires ? repeat_icon : repeat_icon_lr);
    } else {
        app_data->current_strategy = REPEAT;
        set_button_icon(widget, app_data->is_hires ? repeat_on_icon : repeat_on_icon_lr);
        set_button_icon(app_data->shuffle_button, app_data->is_hires ? shuffle_icon : shuffle_icon_lr);
    }
    g_print("Repeat mode toggled. New strategy: %d\n", app_data->current_strategy);
}

void on_fl_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    toggleFrontLight(app_data);
}

void on_bluetooth_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    (void)data;
    LipcSetStringProperty(lipcInstance,"com.lab126.btfd","BTenable","1:1");
    LipcSetStringProperty(lipcInstance,"com.lab126.pillow","customDialog","{\"name\":\"bt_wizard_dialog\", \"clientParams\": {\"show\":true, \"winmgrModal\":true, \"replySrc\":\"\"}}");
}

void on_displayUpdate_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    app_data->dispUpdate = !(app_data->dispUpdate);
}


// The volume control: a wedge filling up to the handle, for a value between 0
// and 1. Everything comes from the allocation, so the drawing can't disagree
// with the coordinate space it's clipped to. Separate from the expose handler
// so it can be rendered without a live widget.
static void draw_volume_wedge(cairo_t *cr, const GdkRectangle *alloc, double fraction) {
    double x = alloc->x;
    double y = alloc->y;
    double w = alloc->width;
    double h = alloc->height;
    if (w < 4 || h < 4) return;

    // Paint our own background: the theme's grey would show through otherwise.
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);

    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;

    double baseline = y + h * 0.85;        // bottom edge of the wedge
    double apex     = y + h * 0.25;        // top of the wedge, at its right end
    double x0 = x;
    double x1 = x + w;

    double line = h * 0.03;
    if (line < 1.0) line = 1.0;

    // The handle travels so that it stays inside the allocation at both ends.
    double handle_w = volume_handle_width(w, h);
    double cx = (x0 + handle_w / 2.0) + fraction * (w - handle_w);
    double handle_y = y + h * 0.05;
    double handle_h = h * 0.90;

    cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    cairo_set_line_width(cr, line);

    // The wedge, empty.
    cairo_move_to(cr, x0, baseline);
    cairo_line_to(cr, x1, baseline);
    cairo_line_to(cr, x1, apex);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.82, 0.82, 0.82);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    cairo_stroke(cr);

    // The same wedge again, clipped to the left of the handle: the current level.
    cairo_save(cr);
    cairo_rectangle(cr, x0, apex - line, cx - x0, baseline - apex + 2 * line);
    cairo_clip(cr);
    cairo_move_to(cr, x0, baseline);
    cairo_line_to(cr, x1, baseline);
    cairo_line_to(cr, x1, apex);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
    cairo_fill(cr);
    cairo_restore(cr);

    // The handle, as a rounded rectangle standing proud of the wedge.
    double hx = cx - handle_w / 2.0;
    double r = (handle_w < handle_h ? handle_w : handle_h) * 0.25;
    cairo_new_sub_path(cr);
    cairo_arc(cr, hx + handle_w - r, handle_y + r,            r, -G_PI_2, 0);
    cairo_arc(cr, hx + handle_w - r, handle_y + handle_h - r, r, 0,        G_PI_2);
    cairo_arc(cr, hx + r,            handle_y + handle_h - r, r, G_PI_2,   G_PI);
    cairo_arc(cr, hx + r,            handle_y + r,            r, G_PI,     3 * G_PI_2);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    cairo_stroke(cr);
}

// A GtkScale only takes input inside its trough, a band the theme fixes at about
// 18 pixels whatever the widget height, so a tall one is mostly dead to the
// touchscreen. A drawing area owns its window: events over the whole area, and
// drawing in plain widget-local coordinates.
static gboolean on_volume_slider_expose(GtkWidget *widget, GdkEventExpose *event, gpointer data) {
    (void)event;
    AppData *app_data = (AppData*)data;

    GtkAllocation alloc;
    gtk_widget_get_allocation(widget, &alloc);
    GdkRectangle local = { 0, 0, alloc.width, alloc.height };

    cairo_t *cr = gdk_cairo_create(gtk_widget_get_window(widget));
    draw_volume_wedge(cr, &local, app_data->volume);
    cairo_destroy(cr);

    return TRUE;
}

static void volume_set_from_x(AppData *app_data, double x) {
    GtkAllocation alloc;
    gtk_widget_get_allocation(app_data->volume_slider, &alloc);

    double handle_w = volume_handle_width(alloc.width, alloc.height);
    double travel = alloc.width - handle_w;
    volume_apply(app_data, (travel > 0.0) ? (x - handle_w / 2.0) / travel : 0.0);
}

static gboolean on_volume_button_press(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    (void)widget;
    volume_set_from_x((AppData*)data, event->x);
    return TRUE;
}

static gboolean on_volume_motion(GtkWidget *widget, GdkEventMotion *event, gpointer data) {
    (void)widget;
    volume_set_from_x((AppData*)data, event->x);
    return TRUE;
}

void on_add_file_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkListStore *playlist_store = app_data->playlist_store;
    GtkWidget *dialog = gtk_file_chooser_dialog_new("L:A_N:application_PC:TS_ID:com.kbarni.kinamp",
                                                  NULL,
                                                  GTK_FILE_CHOOSER_ACTION_OPEN,
                                                  GTK_STOCK_CANCEL, GTK_RESPONSE_CANCEL,
                                                  GTK_STOCK_OPEN, GTK_RESPONSE_ACCEPT,
                                                  NULL);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);
    set_start_folder(GTK_FILE_CHOOSER(dialog));

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Music files");
    gtk_file_filter_add_custom(filter, GTK_FILE_FILTER_FILENAME, music_file_filter, NULL, NULL);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        GSList *filenames = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dialog));
        std::vector<std::string> added;
        for (GSList *l = filenames; l != NULL; l = l->next) {
            char *file_path = (char*)l->data;
            added.push_back(file_path);
            g_free(file_path);
        }
        g_slist_free(filenames);
        std::sort(added.begin(), added.end(), playlist_compare_nocase);
        for (size_t i = 0; i < added.size(); ++i) {
            playlist_append(playlist_store, added[i].c_str());
        }
        queue_tag_scan(app_data, false);
        save_active_custom_playlist(app_data);
        save_state(app_data);
    }

    gtk_widget_destroy(dialog);
}
void on_add_folder_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkListStore *playlist_store = app_data->playlist_store;
    GtkWidget *dialog = gtk_file_chooser_dialog_new("L:A_N:application_PC:TS_ID:com.kbarni.kinamp",
                                                  NULL,
                                                  GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
                                                  GTK_STOCK_CANCEL, GTK_RESPONSE_CANCEL,
                                                  GTK_STOCK_OPEN, GTK_RESPONSE_ACCEPT,
                                                  NULL);
    set_start_folder(GTK_FILE_CHOOSER(dialog));

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        char *folder_path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (folder_path) {
            add_directory_to_playlist(folder_path, playlist_store);
            queue_tag_scan(app_data, false);
            save_active_custom_playlist(app_data);
            save_state(app_data);
            g_free(folder_path);
        }
    }

    gtk_widget_destroy(dialog);
}
void on_clear_playlist_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkListStore *playlist_store = app_data->playlist_store;

    // Stop first: the selected row is this player's only notion of a current
    // track, so clearing the list leaves whatever is playing unreachable -
    // audible, out of the list, and with next/prev and the play button no
    // longer able to touch it. The queue it came from is gone; so is it.
    app_data->next_song_pending = false;
    app_data->next_song_path.clear();
    app_data->backend->stop();

    gtk_list_store_clear(playlist_store);
    app_data->tag_scan_index = 0;  // the rows the scan was walking are gone
    app_data->active_playlist_name.clear();
    update_playlist_heading(app_data);
    save_state(app_data);
}

static void load_tracks_into_main_playlist(AppData *app_data,
                                           const std::vector<std::string> &tracks,
                                           const std::string &playlist_name) {
    app_data->next_song_pending = false;
    app_data->next_song_path.clear();
    app_data->backend->stop();
    gtk_list_store_clear(app_data->playlist_store);
    app_data->tag_scan_index = 0;

    for (size_t i = 0; i < tracks.size(); ++i) {
        playlist_append(app_data->playlist_store, tracks[i].c_str());
    }
    app_data->active_playlist_name = playlist_name;
    update_playlist_heading(app_data);

    if (!tracks.empty()) {
        GtkTreePath *path = gtk_tree_path_new_from_indices(0, -1);
        if (path) {
            gtk_tree_view_set_cursor(app_data->playlist_treeview, path, NULL, FALSE);
            gtk_tree_path_free(path);
        }
    }
    queue_tag_scan(app_data, true);
    save_state(app_data);
}

static void create_new_playlist_flow(AppData *app_data) {
    std::string name;
    if (!show_keyboard_dialog(GTK_WINDOW(app_data->window),
                              "New playlist", "Playlist name:", name, 50)) {
        return;
    }
    name = playlist_trim(name);
    if (name.empty()) {
        playlist_notice(GTK_WINDOW(app_data->window), app_data->is_hires,
                        "Playlist name cannot be empty.");
        return;
    }

    std::vector<std::string> initial_selected;
    SavedPlaylist existing;
    std::string target_path;
    if (playlist_find_by_name(name, &existing)) {
        std::string msg = "A playlist named \"" + existing.name +
                          "\" already exists.\nEdit its songs instead?";
        if (!playlist_confirm(GTK_WINDOW(app_data->window), app_data->is_hires, msg)) {
            return;
        }
        name = existing.name;
        target_path = existing.path;
        playlist_read_file(existing.path, NULL, &initial_selected);
    } else {
        target_path = playlist_unique_path_for_name(name);
    }

    std::vector<std::string> extra_tracks;
    current_playlist_paths(app_data, &extra_tracks);
    std::vector<std::string> library_tracks;
    playlist_collect_library_tracks(music_folder(), extra_tracks, &library_tracks);
    for (size_t i = 0; i < initial_selected.size(); ++i) {
        if (!playlist_contains_path(library_tracks, initial_selected[i])) {
            library_tracks.push_back(initial_selected[i]);
        }
    }
    if (library_tracks.empty()) {
        playlist_notice(GTK_WINDOW(app_data->window), app_data->is_hires,
                        "No music files found in your music folder or current playlist.");
        return;
    }

    std::vector<PlaylistPathLabel> known;
    current_known_labels(app_data, &known);
    std::vector<std::string> chosen;
    if (show_playlist_editor_dialog(GTK_WINDOW(app_data->window), app_data->is_hires,
                                    name, library_tracks, known, initial_selected, &chosen)) {
        if (playlist_write_file(target_path, name, chosen)) {
            load_tracks_into_main_playlist(app_data, chosen, name);
        }
    }
}

static void manage_playlists_flow(AppData *app_data) {
    std::vector<std::string> extra_tracks;
    current_playlist_paths(app_data, &extra_tracks);
    std::vector<std::string> library_tracks;
    playlist_collect_library_tracks(music_folder(), extra_tracks, &library_tracks);
    std::vector<PlaylistPathLabel> known;
    current_known_labels(app_data, &known);
    bool active_tracks_changed = false;
    bool active_renamed = false;

    show_playlist_manager_dialog(GTK_WINDOW(app_data->window), app_data->is_hires,
                                 library_tracks, known,
                                 &app_data->active_playlist_name,
                                 &active_tracks_changed, &active_renamed);

    if (active_tracks_changed) {
        if (app_data->active_playlist_name.empty()) {
            update_playlist_heading(app_data);
            save_state(app_data);
        } else {
            SavedPlaylist sp;
            if (playlist_find_by_name(app_data->active_playlist_name, &sp)) {
                std::vector<std::string> tracks;
                playlist_read_file(sp.path, NULL, &tracks);
                load_tracks_into_main_playlist(app_data, tracks, sp.name);
            }
        }
    } else if (active_renamed) {
        update_playlist_heading(app_data);
        save_state(app_data);
    }
}

enum PlaylistMenuCommand {
    PMENU_CREATE = 0,
    PMENU_SELECT,
    PMENU_ALL_MUSIC,
    PMENU_MANAGE,
    PMENU_CLEAR
};

struct PlaylistMenuAction {
    AppData *app_data;
    PlaylistMenuCommand cmd;
    std::string playlist_name;
};

static void free_playlist_menu_action(gpointer data) {
    delete (PlaylistMenuAction*)data;
}

static gboolean run_playlist_menu_action_idle(gpointer data) {
    PlaylistMenuAction *act = (PlaylistMenuAction*)data;
    AppData *app_data = act->app_data;
    app_data->playlist_action_idle_id = 0;

    if (app_data->is_radio_mode || !kindle_dialog_stack.empty()) {
        return FALSE;
    }

    switch (act->cmd) {
        case PMENU_CREATE:
            create_new_playlist_flow(app_data);
            break;
        case PMENU_SELECT: {
            SavedPlaylist sp;
            if (playlist_find_by_name(act->playlist_name, &sp)) {
                std::vector<std::string> tracks;
                playlist_read_file(sp.path, NULL, &tracks);
                load_tracks_into_main_playlist(app_data, tracks, sp.name);
            }
            break;
        }
        case PMENU_ALL_MUSIC: {
            std::vector<std::string> tracks;
            playlist_collect_dir_tracks(music_folder(), &tracks);
            load_tracks_into_main_playlist(app_data, tracks, "");
            break;
        }
        case PMENU_MANAGE:
            manage_playlists_flow(app_data);
            break;
        case PMENU_CLEAR:
            on_clear_playlist_clicked(NULL, app_data);
            break;
    }

    return FALSE;
}

static void on_playlist_menu_item_activate(GtkMenuItem *, gpointer data) {
    PlaylistMenuAction *src = (PlaylistMenuAction*)data;
    AppData *app_data = src->app_data;
    if (app_data->playlist_menu) {
        gtk_menu_popdown(GTK_MENU(app_data->playlist_menu));
    }
    if (app_data->is_radio_mode || app_data->playlist_action_idle_id > 0 ||
        !kindle_dialog_stack.empty()) {
        return;
    }
    // Run modal dialogs only after GtkMenu finishes releasing its pointer grab.
    PlaylistMenuAction *copy = new PlaylistMenuAction(*src);
    app_data->playlist_action_idle_id =
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, run_playlist_menu_action_idle,
                        copy, free_playlist_menu_action);
}

static void on_playlist_menu_action_destroy(GtkWidget *, gpointer data) {
    delete (PlaylistMenuAction*)data;
}

static void apply_playlist_menu_style(bool is_hires) {
    static bool applied = false;
    if (applied) return;
    applied = true;

    char rc[512];
    snprintf(rc, sizeof(rc),
             "style \"kinamp-menu\" {\n"
             "  font_name = \"%s\"\n"
             "  GtkMenu::vertical-padding = %d\n"
             "  GtkMenuItem::horizontal-padding = %d\n"
             "}\n"
             "widget \"*kinamp-playlist-menu*\" style \"kinamp-menu\"\n",
             is_hires ? "Sans 14" : "Sans 10",
             is_hires ? 8 : 4,
             is_hires ? 18 : 10);
    gtk_rc_parse_string(rc);
}

static void position_playlist_menu(GtkMenu *menu, gint *x, gint *y, gboolean *push_in, gpointer data) {
    GtkWidget *button = GTK_WIDGET(data);
    GdkWindow *win = gtk_widget_get_window(button);
    if (!win) {
        *push_in = TRUE;
        return;
    }
    gint wx = 0, wy = 0;
    gdk_window_get_origin(win, &wx, &wy);
    GtkAllocation alloc;
    gtk_widget_get_allocation(button, &alloc);
    GtkRequisition req;
    gtk_widget_size_request(GTK_WIDGET(menu), &req);

    GdkScreen *screen = gtk_widget_get_screen(button);
    gint sw = gdk_screen_get_width(screen);
    gint sh = gdk_screen_get_height(screen);

    *x = wx + alloc.x;
    *y = wy + alloc.y - req.height;
    if (*x + req.width > sw) *x = sw - req.width;
    if (*x < 0) *x = 0;
    if (*y + req.height > sh) *y = sh - req.height;
    if (*y < 0) *y = 0;
    *push_in = TRUE;
}

static void add_playlist_menu_item(GtkWidget *menu, AppData *app_data,
                                   const std::string &label,
                                   PlaylistMenuCommand cmd,
                                   const std::string &playlist_name) {
    GtkWidget *item = gtk_menu_item_new_with_label(label.c_str());
    GtkWidget *lbl = gtk_bin_get_child(GTK_BIN(item));
    if (lbl) {
        set_label_font(lbl, app_data->is_hires ? "Sans 14" : "Sans 10");
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), 34);
        gtk_misc_set_alignment(GTK_MISC(lbl), 0.0, 0.5);
    }
    gtk_widget_set_size_request(item, -1, app_data->is_hires ? 56 : 34);

    PlaylistMenuAction *act = new PlaylistMenuAction();
    act->app_data = app_data;
    act->cmd = cmd;
    act->playlist_name = playlist_name;

    g_signal_connect(item, "activate", G_CALLBACK(on_playlist_menu_item_activate), act);
    g_signal_connect(item, "destroy", G_CALLBACK(on_playlist_menu_action_destroy), act);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

void on_playlist_menu_clicked(GtkWidget *widget, gpointer data) {
    AppData *app_data = (AppData*)data;
    if (app_data->is_radio_mode || app_data->playlist_action_idle_id > 0 ||
        !kindle_dialog_stack.empty()) {
        return;
    }
    apply_playlist_menu_style(app_data->is_hires);

    if (app_data->playlist_menu) {
        gtk_widget_destroy(app_data->playlist_menu);
        app_data->playlist_menu = NULL;
    }

    GtkWidget *menu = gtk_menu_new();
    gtk_widget_set_name(menu, "kinamp-playlist-menu");
    app_data->playlist_menu = menu;

    add_playlist_menu_item(menu, app_data, "+ Create new playlist...", PMENU_CREATE, "");

    std::vector<SavedPlaylist> saved;
    playlist_list_all(&saved);
    if (!saved.empty()) {
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
        for (size_t i = 0; i < saved.size(); ++i) {
            bool is_active = (!app_data->active_playlist_name.empty() &&
                              g_ascii_strcasecmp(app_data->active_playlist_name.c_str(),
                                                 saved[i].name.c_str()) == 0);
            char buf[64];
            snprintf(buf, sizeof(buf), " (%zu)", saved[i].track_count);
            std::string label = (is_active ? "✓ " : "") + saved[i].name + buf;
            add_playlist_menu_item(menu, app_data, label, PMENU_SELECT, saved[i].name);
        }
    }

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    add_playlist_menu_item(menu, app_data, "All Music", PMENU_ALL_MUSIC, "");
    if (!saved.empty()) {
        add_playlist_menu_item(menu, app_data, "Manage playlists...", PMENU_MANAGE, "");
    }
    add_playlist_menu_item(menu, app_data, "Clear current list", PMENU_CLEAR, "");

    gtk_widget_show_all(menu);
    gtk_menu_popup(GTK_MENU(menu), NULL, NULL, position_playlist_menu, widget,
                   0, gtk_get_current_event_time());
}
void on_save_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkListStore *playlist_store = app_data->playlist_store;
    GtkWidget *dialog = gtk_file_chooser_dialog_new("L:A_N:application_PC:TS_ID:com.kbarni.kinamp",
                                                  NULL,
                                                  GTK_FILE_CHOOSER_ACTION_SAVE,
                                                  GTK_STOCK_CANCEL, GTK_RESPONSE_CANCEL,
                                                  GTK_STOCK_SAVE, GTK_RESPONSE_ACCEPT,
                                                  NULL);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), "playlist.m3u");

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "M3U playlist");
    gtk_file_filter_add_pattern(filter, "*.m3u");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        char *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        std::ofstream outfile(filename);
        if (outfile.is_open()) {
            GtkTreeIter iter;
            gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(playlist_store), &iter);
            while (valid) {
                gchar *path = NULL;
                gtk_tree_model_get(GTK_TREE_MODEL(playlist_store), &iter, 0, &path, -1);
                if (path) {
                    outfile << path << std::endl;
                    g_free(path);
                }
                valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(playlist_store), &iter);
            }
            outfile.close();
        }
        g_free(filename);
    }

    gtk_widget_destroy(dialog);
}
void on_load_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    GtkListStore *playlist_store = app_data->playlist_store;
    GtkWidget *dialog = gtk_file_chooser_dialog_new("L:A_N:application_PC:TS_ID:com.kbarni.kinamp",
                                                  NULL,
                                                  GTK_FILE_CHOOSER_ACTION_OPEN,
                                                  GTK_STOCK_CANCEL, GTK_RESPONSE_CANCEL,
                                                  GTK_STOCK_OPEN, GTK_RESPONSE_ACCEPT,
                                                  NULL);

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "M3U playlist");
    gtk_file_filter_add_pattern(filter, "*.m3u");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        char *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        std::ifstream infile(filename);
        if (infile.is_open()) {
            gtk_list_store_clear(playlist_store);
            std::string line;
            while (std::getline(infile, line)) {
                if (m3u_entry(&line)) {
                    playlist_append(playlist_store, line.c_str());
                }
            }
            infile.close();
            queue_tag_scan(app_data, true);
        }
        g_free(filename);
    }

    gtk_widget_destroy(dialog);
}

// The station manager edits app_data->radio_store in place; this puts the
// result on disk, the way radio_cli saves after every change.
static void on_stations_changed(void *user_data) {
    save_radio_stations((AppData*)user_data);
}

void on_manage_stations_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    show_station_manager(GTK_WINDOW(app_data->window), app_data->radio_store,
                         on_stations_changed, app_data);
}

void on_switch_mode_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AppData *app_data = (AppData*)data;
    app_data->next_song_pending = false;
    app_data->next_song_path.clear();
    if (app_data->playlist_action_idle_id > 0) {
        g_source_remove(app_data->playlist_action_idle_id);
        app_data->playlist_action_idle_id = 0;
    }
    app_data->backend->stop(); 

    if (app_data->is_radio_mode) {
        // Switch to Music
        app_data->is_radio_mode = false;
        set_button_icon(app_data->switch_mode_button, app_data->is_hires ? radio_icon : radio_icon_lr);
        gtk_widget_show(app_data->music_action_hbox);
        gtk_widget_hide(app_data->radio_action_hbox);
        gtk_widget_show(app_data->lyrics_button);
        gtk_tree_view_set_model(app_data->playlist_treeview, GTK_TREE_MODEL(app_data->playlist_store));
        bind_list_column(app_data, PLAYLIST_COL_DISPLAY, "Track");
        update_playlist_heading(app_data);

        save_radio_stations(app_data);
        // We could restore selection here if we saved it in AppData
    } else {
        // Switch to Radio
        save_state(app_data); 
        app_data->is_radio_mode = true;
        if (app_data->playlist_menu) {
            gtk_menu_popdown(GTK_MENU(app_data->playlist_menu));
        }
        set_button_icon(app_data->switch_mode_button, app_data->is_hires ? musiclibrary_icon : musiclibrary_icon_lr);
        gtk_widget_hide(app_data->music_action_hbox);
        gtk_widget_show(app_data->radio_action_hbox);
        gtk_widget_hide(app_data->lyrics_button);
        gtk_tree_view_set_model(app_data->playlist_treeview, GTK_TREE_MODEL(app_data->radio_store));
        bind_list_column(app_data, RADIO_COL_NAME, "Station");
        update_playlist_heading(app_data);
    }
}


// ---------------------------------------------------------------- Sleep mode

struct SleepDialogData {
    AppData *app_data;
    GtkWidget *radio_timer;
    GtkWidget *minutes_label;
    int minutes;
};

// GTK draws the radio indicator at 13 pixels, which is hard to make out on eink.
// GtkCheckButton exposes the size as a style property, so we can ask for a
// bigger one by name instead of drawing the indicators by hand.
static void apply_big_radio_style(bool is_hires) {
    static bool applied = false;
    if (applied) return;
    applied = true;

    char rc[512];
    snprintf(rc, sizeof(rc),
             "style \"kinamp-radio\" {\n"
             "  GtkCheckButton::indicator-size = %d\n"
             "  GtkCheckButton::indicator-spacing = %d\n"
             "  font_name = \"%s\"\n"
             "}\n"
             "widget \"*kinamp-radio*\" style \"kinamp-radio\"\n",
             is_hires ? 40 : 22,
             is_hires ? 8 : 4,
             is_hires ? "Sans 14" : "Sans 10");
    gtk_rc_parse_string(rc);
}

static void sleep_refresh_minutes(SleepDialogData *sd) {
    char markup[64];
    snprintf(markup, sizeof(markup), "<b>%d min</b>", sd->minutes);
    gtk_label_set_markup(GTK_LABEL(sd->minutes_label), markup);
}

static void on_sleep_delta_clicked(GtkWidget *widget, gpointer data) {
    SleepDialogData *sd = (SleepDialogData*)data;
    int delta = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "delta"));

    sd->minutes += delta;
    if (sd->minutes < 1) sd->minutes = 1;
    if (sd->minutes > 300) sd->minutes = 300;
    sleep_refresh_minutes(sd);

    // Touching the duration implies the user wants the timer.
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sd->radio_timer), TRUE);
}

static GtkWidget* create_sleep_delta_button(SleepDialogData *sd, const char *label, int delta) {
    GtkWidget *button = gtk_button_new_with_label(label);
    gtk_container_set_border_width(GTK_CONTAINER(button), 2);
    g_object_set_data(G_OBJECT(button), "delta", GINT_TO_POINTER(delta));
    g_signal_connect(button, "clicked", G_CALLBACK(on_sleep_delta_clicked), sd);
    return button;
}

void on_sleep_clicked(GtkWidget *widget, gpointer data) {
    AppData *app_data = (AppData*)data;
    if (!kindle_dialog_stack.empty() || app_data->playlist_action_idle_id > 0) return;

    apply_big_radio_style(app_data->is_hires);

    GtkWidget *dialog = gtk_dialog_new_with_buttons("L:D_N:dialog_ID:com.kbarni.kinamp",
                                                    GTK_WINDOW(gtk_widget_get_toplevel(widget)),
                                                    GTK_DIALOG_MODAL,
                                                    GTK_STOCK_OK, GTK_RESPONSE_ACCEPT,
                                                    NULL);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, 5);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 10);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *heading = gtk_label_new("<b>Sleep mode</b>");
    gtk_label_set_use_markup(GTK_LABEL(heading), TRUE);
    scale_label_font(heading, PANGO_SCALE_X_LARGE);
    gtk_box_pack_start(GTK_BOX(vbox), heading, FALSE, FALSE, 5);

    SleepDialogData sd;
    sd.app_data = app_data;
    sd.minutes = app_data->sleep_minutes;

    GtkWidget *radio_off = gtk_radio_button_new_with_label(NULL, "Deactivate");
    GSList *group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(radio_off));
    GtkWidget *radio_timer = gtk_radio_button_new_with_label(group, "Stop after");
    group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(radio_timer));
    GtkWidget *radio_eop = gtk_radio_button_new_with_label(group, "Stop at the end of the playlist");
    sd.radio_timer = radio_timer;

    // Matches the "kinamp-radio" rc style set up above.
    gtk_widget_set_name(radio_off, "kinamp-radio");
    gtk_widget_set_name(radio_timer, "kinamp-radio");
    gtk_widget_set_name(radio_eop, "kinamp-radio");

    gtk_box_pack_start(GTK_BOX(vbox), radio_off, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), radio_timer, FALSE, FALSE, 0);

    sd.minutes_label = gtk_label_new(NULL);
    sleep_refresh_minutes(&sd);
    GtkWidget *minutes_frame = gtk_frame_new(NULL);
    gtk_frame_set_shadow_type(GTK_FRAME(minutes_frame), GTK_SHADOW_IN);
    GtkWidget *minutes_padding = gtk_alignment_new(0.5, 0.5, 0, 0);
    gtk_alignment_set_padding(GTK_ALIGNMENT(minutes_padding), 4, 4, 10, 10);
    gtk_container_add(GTK_CONTAINER(minutes_padding), sd.minutes_label);
    gtk_container_add(GTK_CONTAINER(minutes_frame), minutes_padding);

    GtkWidget *delta_hbox = gtk_hbox_new(FALSE, 2);
    gtk_box_pack_start(GTK_BOX(delta_hbox), create_sleep_delta_button(&sd, "-10", -10), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(delta_hbox), create_sleep_delta_button(&sd, "-1", -1), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(delta_hbox), minutes_frame, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(delta_hbox), create_sleep_delta_button(&sd, "+1", 1), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(delta_hbox), create_sleep_delta_button(&sd, "+10", 10), FALSE, FALSE, 0);

    // Indent the duration row so it reads as belonging to "Stop after".
    GtkWidget *delta_indent = gtk_alignment_new(0, 0.5, 0, 0);
    gtk_alignment_set_padding(GTK_ALIGNMENT(delta_indent), 0, 5, 25, 0);
    gtk_container_add(GTK_CONTAINER(delta_indent), delta_hbox);
    gtk_box_pack_start(GTK_BOX(vbox), delta_indent, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(vbox), radio_eop, FALSE, FALSE, 0);
    // A radio stream has no end of playlist to wait for.
    gtk_widget_set_sensitive(radio_eop, !app_data->is_radio_mode);

    switch (app_data->sleep_mode) {
        case SLEEP_TIMER:
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(radio_timer), TRUE);
            break;
        case SLEEP_END_OF_PLAYLIST:
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(radio_eop), TRUE);
            break;
        default:
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(radio_off), TRUE);
            break;
    }

    kindle_dialog_show(dialog);

    if (kindle_dialog_run(dialog) == GTK_RESPONSE_ACCEPT) {
        app_data->sleep_minutes = sd.minutes;
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(radio_timer))) {
            app_data->sleep_mode = SLEEP_TIMER;
            app_data->sleep_deadline = time(NULL) + (time_t)sd.minutes * 60;
            g_print("Sleep: closing KinAMP in %d minutes.\n", sd.minutes);
        } else if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(radio_eop))) {
            app_data->sleep_mode = SLEEP_END_OF_PLAYLIST;
            g_print("Sleep: closing KinAMP at the end of the playlist.\n");
        } else {
            app_data->sleep_mode = SLEEP_OFF;
            g_print("Sleep: deactivated.\n");
        }
    }

    kindle_dialog_destroy(dialog);
}

// --------------------------------------------------------- About / update check

// Runs a command and returns everything it wrote to stdout.
static std::string run_command(const std::string &cmd) {
    std::string output;
    FILE *pipe = popen(cmd.c_str(), "r");
    if (!pipe) return output;

    char buffer[1024];
    while (fgets(buffer, sizeof(buffer), pipe)) {
        output += buffer;
    }
    pclose(pipe);
    return output;
}

// Minimal extraction of a "key": "value" pair - enough for the release metadata.
static std::string json_string_value(const std::string &json, const std::string &key, size_t from = 0) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, from);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return "";
    size_t start = json.find('"', pos);
    if (start == std::string::npos) return "";
    size_t end = json.find('"', start + 1);
    if (end == std::string::npos) return "";
    return json.substr(start + 1, end - start - 1);
}

// "2.2" -> {2,2}. Stops at the first part that isn't a number, so "2.1-beta" -> {2,1}.
static std::vector<int> parse_version(const std::string &version) {
    std::vector<int> parts;
    size_t i = 0;
    while (i < version.size() && !isdigit((unsigned char)version[i])) i++; // skip a leading "v"
    while (i < version.size()) {
        if (isdigit((unsigned char)version[i])) {
            int value = 0;
            while (i < version.size() && isdigit((unsigned char)version[i])) {
                value = value * 10 + (version[i++] - '0');
            }
            parts.push_back(value);
        } else if (version[i] == '.') {
            i++;
        } else {
            break;
        }
    }
    return parts;
}

// Returns true if "candidate" is a newer version than "current".
static bool version_is_newer(const std::string &candidate, const std::string &current) {
    std::vector<int> a = parse_version(candidate);
    std::vector<int> b = parse_version(current);
    if (a.empty()) return false;

    for (size_t i = 0; i < a.size() || i < b.size(); ++i) {
        int va = (i < a.size()) ? a[i] : 0;
        int vb = (i < b.size()) ? b[i] : 0;
        if (va != vb) return va > vb;
    }
    return false;
}

// Writes a helper script that downloads and unpacks the release once KinAMP is
// gone, then restarts the player. Can't be done in-process: the update replaces
// both the running binary and the launcher script.
static bool launch_updater(const std::string &url, const std::string &new_version) {
    const char *script_path = "/mnt/us/kinamp_update.sh";

    gchar *quoted_url = g_shell_quote(url.c_str());
    gchar *quoted_version = g_shell_quote(new_version.c_str());

    std::ofstream script(script_path);
    if (!script.is_open()) {
        g_free(quoted_url);
        g_free(quoted_version);
        return false;
    }

    script <<
        "#!/bin/sh\n"
        "# Generated by KinAMP - installs an update and restarts the player.\n"
        "URL=" << quoted_url << "\n"
        "NEWVERSION=" << quoted_version << "\n"
        "ZIP=/mnt/us/kinamp_update.zip\n"
        "\n"
        "alert() {\n"
        "    TEXT=$(printf '%s' \"$1\" | sed 's/\"/\\\\\"/g')\n"
        "    JSON='{ \"clientParams\":{ \"alertId\":\"appAlert1\", \"show\":true, \"customStrings\":[ "
        "{ \"matchStr\":\"alertTitle\", \"replaceStr\":\"KinAMP\" }, "
        "{ \"matchStr\":\"alertText\", \"replaceStr\":\"'\"$TEXT\"'\" } ] } }'\n"
        "    lipc-set-prop com.lab126.pillow pillowAlert \"$JSON\"\n"
        "}\n"
        "\n"
        "# Wait for KinAMP and its launcher script to exit - both get overwritten.\n"
        "sleep 5\n"
        "\n"
        "wget -q -T 30 --no-check-certificate -O \"$ZIP\" \"$URL\"\n"
        "if [ ! -s \"$ZIP\" ]; then\n"
        "    rm -f \"$ZIP\"\n"
        "    alert \"Update download failed. Please check your Wi-Fi connection.\"\n"
        "    exit 1\n"
        "fi\n"
        "\n"
        "if unzip -o -q \"$ZIP\" -d /mnt/us; then\n"
        "    rm -f \"$ZIP\"\n"
        "    alert \"KinAMP was updated to version $NEWVERSION. Restarting...\"\n"
        "    cd /mnt/us/KinAMP && exec ./startkinamp.sh\n"
        "else\n"
        "    alert \"Could not unpack the update. Extract $ZIP to the root of the Kindle manually.\"\n"
        "    exit 1\n"
        "fi\n";
    script.close();

    g_free(quoted_url);
    g_free(quoted_version);

    std::string cmd = std::string("/bin/sh ") + script_path + " >/dev/null 2>&1 &";
    return system(cmd.c_str()) == 0;
}

struct AboutDialogData {
    AppData *app_data;
    GtkWidget *dialog;
    GtkWidget *status_label;
    std::string download_url;
    std::string new_version;
    bool install_requested;
};

static void about_set_status(AboutDialogData *ad, const char *text) {
    gtk_label_set_text(GTK_LABEL(ad->status_label), text);
    gtk_widget_show(ad->status_label);
    // Repaint before the blocking download below.
    while (gtk_events_pending()) gtk_main_iteration();
}

static void on_check_updates_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    AboutDialogData *ad = (AboutDialogData*)data;

    about_set_status(ad, "Checking for updates...");

    std::string json = run_command("wget -q -T 15 --no-check-certificate -O - \"" KINAMP_RELEASE_API "\" 2>/dev/null");
    if (json.empty()) {
        about_set_status(ad, "Could not reach GitHub.\nPlease check your Wi-Fi connection.");
        return;
    }

    std::string tag = json_string_value(json, "tag_name");
    if (tag.empty()) {
        about_set_status(ad, "Could not read the release information.");
        return;
    }

    if (!version_is_newer(tag, KINAMP_VERSION)) {
        about_set_status(ad, "KinAMP " KINAMP_VERSION " is up to date.");
        return;
    }

    // Find the release archive among the assets.
    std::string url;
    size_t from = 0;
    while (true) {
        std::string candidate = json_string_value(json, "browser_download_url", from);
        if (candidate.empty()) break;
        if (candidate.size() > 4 && candidate.compare(candidate.size() - 4, 4, ".zip") == 0) {
            url = candidate;
            break;
        }
        from = json.find(candidate, from);
        from = (from == std::string::npos) ? json.size() : from + candidate.size();
    }

    if (url.empty()) {
        std::string msg = "Version " + tag + " is available.\nPlease download it from GitHub.";
        about_set_status(ad, msg.c_str());
        return;
    }

    std::string question = "KinAMP " + tag + " is available (you have " KINAMP_VERSION ").\n\n"
                           "KinAMP will close, install the update and restart.\n"
                           "Install it now?";
    GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(ad->dialog),
                                                GTK_DIALOG_MODAL,
                                                GTK_MESSAGE_QUESTION,
                                                GTK_BUTTONS_YES_NO,
                                                "%s", question.c_str());
    gtk_window_set_title(GTK_WINDOW(confirm), "L:D_N:dialog_ID:com.kbarni.kinamp");
    kindle_dialog_show(confirm);
    gint answer = kindle_dialog_run(confirm);
    kindle_dialog_destroy(confirm);

    if (answer == GTK_RESPONSE_YES) {
        ad->download_url = url;
        ad->new_version = tag;
        ad->install_requested = true;
        // Leave the About dialog; the update is started once it is destroyed.
        gtk_dialog_response(GTK_DIALOG(ad->dialog), GTK_RESPONSE_ACCEPT);
    } else {
        about_set_status(ad, "");
    }
}

void on_info_clicked(GtkWidget *widget, gpointer data) {
    AppData *app_data = (AppData*)data;
    if (!kindle_dialog_stack.empty() || app_data->playlist_action_idle_id > 0) return;

    GtkWidget *dialog = gtk_dialog_new_with_buttons("L:D_N:dialog_ID:com.kbarni.kinamp",
                                                    GTK_WINDOW(gtk_widget_get_toplevel(widget)),
                                                    GTK_DIALOG_MODAL,
                                                    GTK_STOCK_OK, GTK_RESPONSE_ACCEPT,
                                                    NULL);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, 5);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 10);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *name_label = gtk_label_new("<big><b>KinAMP</b></big>");
    gtk_label_set_use_markup(GTK_LABEL(name_label), TRUE);
    scale_label_font(name_label, PANGO_SCALE_LARGE);
    gtk_box_pack_start(GTK_BOX(vbox), name_label, FALSE, FALSE, 5);

    GtkWidget *desc_label = gtk_label_new("Kindle media player\nVersion " KINAMP_VERSION "\n(c) 2026 kbarni");
    gtk_label_set_justify(GTK_LABEL(desc_label), GTK_JUSTIFY_CENTER);
    scale_label_font(desc_label, PANGO_SCALE_LARGE);
    gtk_box_pack_start(GTK_BOX(vbox), desc_label, FALSE, FALSE, 5);

    GtkWidget *separator = gtk_hseparator_new();
    gtk_box_pack_start(GTK_BOX(vbox), separator, FALSE, FALSE, 5);

    GtkWidget *link_label = gtk_label_new(KINAMP_GITHUB_URL);
    gtk_label_set_selectable(GTK_LABEL(link_label), TRUE);
    scale_label_font(link_label, PANGO_SCALE_LARGE);
    gtk_box_pack_start(GTK_BOX(vbox), link_label, FALSE, FALSE, 0);

    AboutDialogData ad;
    ad.app_data = app_data;
    ad.dialog = dialog;
    ad.install_requested = false;

    GtkWidget *update_button = gtk_button_new_with_label("Check for updates");
    gtk_container_set_border_width(GTK_CONTAINER(update_button), 5);
    scale_label_font(gtk_bin_get_child(GTK_BIN(update_button)), PANGO_SCALE_LARGE);
    GtkWidget *update_align = gtk_alignment_new(0.5, 0.5, 0, 0);
    gtk_container_add(GTK_CONTAINER(update_align), update_button);
    gtk_box_pack_start(GTK_BOX(vbox), update_align, FALSE, FALSE, 5);

    ad.status_label = gtk_label_new("");
    gtk_label_set_justify(GTK_LABEL(ad.status_label), GTK_JUSTIFY_CENTER);
    scale_label_font(ad.status_label, PANGO_SCALE_LARGE);
    gtk_box_pack_start(GTK_BOX(vbox), ad.status_label, FALSE, FALSE, 0);

    g_signal_connect(update_button, "clicked", G_CALLBACK(on_check_updates_clicked), &ad);

    kindle_dialog_show(dialog);
    kindle_dialog_run(dialog);
    kindle_dialog_destroy(dialog);

    if (ad.install_requested) {
        if (launch_updater(ad.download_url, ad.new_version)) {
            showLipcDialog("KinAMP", "Downloading the update. KinAMP will restart when it is installed.");
            quit_app(app_data);
        } else {
            showLipcDialog("KinAMP", "Could not start the update.");
        }
    }
}

// ---------------------------------------------------------------- Lyrics view

struct LyricsDialogData {
    GtkWidget *dialog;
    GtkAdjustment *vadj;
    GtkWidget *prev_button;
    GtkWidget *next_button;
    GtkWidget *page_label;
};

static std::string current_music_track_path(AppData *app_data) {
    if (app_data->is_radio_mode) return "";

    if (app_data->backend->is_playing || app_data->backend->is_paused) {
        const char *cur = app_data->backend->get_current_filepath();
        if (cur && cur[0] != '\0') return std::string(cur);
    }

    GtkTreeSelection *selection = gtk_tree_view_get_selection(app_data->playlist_treeview);
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gchar *path = NULL;
        gtk_tree_model_get(model, &iter, PLAYLIST_COL_PATH, &path, -1);
        if (path) {
            std::string result(path);
            g_free(path);
            return result;
        }
    }
    return "";
}

static std::string expected_lrc_filename(const std::string &audio_path) {
    std::string name = playlist_file_name_of(audio_path.c_str());
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    return name + ".lrc";
}

static std::string ensure_valid_utf8(const std::string &text) {
    if (g_utf8_validate(text.c_str(), (gssize)text.size(), NULL)) {
        return text;
    }
    gchar *converted = g_convert(text.c_str(), (gssize)text.size(),
                                 "UTF-8", "ISO-8859-1", NULL, NULL, NULL);
    if (!converted) return "";
    std::string out(converted);
    g_free(converted);
    return out;
}

static void show_lyrics_notice(GtkWidget *parent, bool is_hires, const std::string &msg) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        KINAMP_DIALOG_TITLE,
        GTK_WINDOW(gtk_widget_get_toplevel(parent)),
        GTK_DIALOG_MODAL,
        NULL);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), is_hires ? 16 : 8);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, is_hires ? 12 : 6);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), is_hires ? 20 : 10);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    GtkWidget *label = gtk_label_new(msg.c_str());
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
    set_label_font(label, is_hires ? "Sans 14" : "Sans 10");
    gtk_box_pack_start(GTK_BOX(vbox), label, TRUE, TRUE, 8);

    GtkWidget *ok_button = gtk_dialog_add_button(GTK_DIALOG(dialog), "OK", GTK_RESPONSE_ACCEPT);
    set_label_font(gtk_bin_get_child(GTK_BIN(ok_button)), is_hires ? "Sans 13" : "Sans 9");
    gtk_widget_set_size_request(ok_button, is_hires ? 140 : 80, is_hires ? 56 : 32);

    kindle_dialog_show(dialog);
    kindle_dialog_run(dialog);
    kindle_dialog_destroy(dialog);
}

static double lyrics_page_step(GtkAdjustment *vadj) {
    double page = gtk_adjustment_get_page_size(vadj);
    return (page > 40.0) ? (page * 0.85) : page;
}

static void lyrics_update_paging(LyricsDialogData *ld) {
    double lower = gtk_adjustment_get_lower(ld->vadj);
    double upper = gtk_adjustment_get_upper(ld->vadj);
    double page = gtk_adjustment_get_page_size(ld->vadj);
    double val = gtk_adjustment_get_value(ld->vadj);
    double max_val = (upper > page) ? (upper - page) : lower;
    double step = lyrics_page_step(ld->vadj);

    bool can_prev = (val > lower + 1.0);
    bool can_next = (val < max_val - 1.0);
    gtk_widget_set_sensitive(ld->prev_button, can_prev ? TRUE : FALSE);
    gtk_widget_set_sensitive(ld->next_button, can_next ? TRUE : FALSE);

    int total_pages = 1;
    int cur_page = 1;
    if (step > 1.0 && max_val > lower + 1.0) {
        total_pages = (int)std::ceil((max_val - lower) / step) + 1;
        if (!can_next) {
            cur_page = total_pages;
        } else {
            cur_page = (int)((val - lower) / step + 0.5) + 1;
            if (cur_page < 1) cur_page = 1;
            if (cur_page > total_pages) cur_page = total_pages;
        }
    }

    char buf[32];
    snprintf(buf, sizeof(buf), "Page %d / %d", cur_page, total_pages);
    gtk_label_set_text(GTK_LABEL(ld->page_label), buf);
}

static void on_lyrics_adj_changed(GtkAdjustment *adj, gpointer data) {
    (void)adj;
    lyrics_update_paging((LyricsDialogData*)data);
}

static void on_lyrics_page_clicked(GtkWidget *widget, gpointer data) {
    LyricsDialogData *ld = (LyricsDialogData*)data;
    int delta = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "page_delta"));

    double lower = gtk_adjustment_get_lower(ld->vadj);
    double upper = gtk_adjustment_get_upper(ld->vadj);
    double page = gtk_adjustment_get_page_size(ld->vadj);
    double max_val = (upper > page) ? (upper - page) : lower;
    double step = lyrics_page_step(ld->vadj);
    if (step <= 0.0) return;

    double target = gtk_adjustment_get_value(ld->vadj) + delta * step;
    if (target < lower) target = lower;
    if (target > max_val) target = max_val;
    gtk_adjustment_set_value(ld->vadj, target);
}

static void on_lyrics_close_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    gtk_dialog_response(GTK_DIALOG(data), GTK_RESPONSE_ACCEPT);
}

void on_lyrics_clicked(GtkWidget *widget, gpointer data) {
    AppData *app_data = (AppData*)data;
    if (app_data->is_radio_mode || !kindle_dialog_stack.empty() ||
        app_data->playlist_action_idle_id > 0) {
        return;
    }

    std::string track_path = current_music_track_path(app_data);
    if (track_path.empty()) {
        show_lyrics_notice(widget, app_data->is_hires,
                           "No song is currently playing or selected.");
        return;
    }

    std::string raw_lyrics;
    std::string lrc_path;
    if (!load_lrc_lyrics(track_path, &raw_lyrics, &lrc_path)) {
        std::string msg = "No lyrics file (.lrc) found.\n\nExpected:\n" +
                          expected_lrc_filename(track_path);
        show_lyrics_notice(widget, app_data->is_hires, msg);
        return;
    }

    std::string utf8_lyrics = ensure_valid_utf8(raw_lyrics);
    if (utf8_lyrics.empty()) {
        std::string msg = "The lyrics file is empty or unreadable:\n" +
                          playlist_file_name_of(lrc_path.c_str());
        show_lyrics_notice(widget, app_data->is_hires, msg);
        return;
    }

    GdkScreen *screen = gdk_screen_get_default();
    gint sw = gdk_screen_get_width(screen);
    gint sh = gdk_screen_get_height(screen);

    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        KINAMP_DIALOG_TITLE,
        GTK_WINDOW(gtk_widget_get_toplevel(widget)),
        GTK_DIALOG_MODAL,
        NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog), sw - 40, sh - 100);
    gtk_container_set_border_width(GTK_CONTAINER(dialog), app_data->is_hires ? 16 : 8);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *vbox = gtk_vbox_new(FALSE, app_data->is_hires ? 10 : 5);
    gtk_container_add(GTK_CONTAINER(content_area), vbox);

    std::string heading_text =
        (app_data->backend->is_playing || app_data->backend->is_paused)
            ? now_playing_label(app_data->backend, track_path.c_str())
            : playlist_file_name_of(track_path.c_str());
    GtkWidget *heading = gtk_label_new(heading_text.c_str());
    gtk_label_set_ellipsize(GTK_LABEL(heading), PANGO_ELLIPSIZE_END);
    set_label_font(heading, app_data->is_hires ? "Sans Bold 15" : "Sans Bold 10");
    gtk_box_pack_start(GTK_BOX(vbox), heading, FALSE, FALSE, 2);

    GtkWidget *frame = gtk_frame_new(NULL);
    gtk_frame_set_shadow_type(GTK_FRAME(frame), GTK_SHADOW_IN);
    gtk_box_pack_start(GTK_BOX(vbox), frame, TRUE, TRUE, 0);

    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    playlist_widen_scrollbar(scrolled, app_data->is_hires);
    gtk_container_add(GTK_CONTAINER(frame), scrolled);

    GtkWidget *text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(text_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(text_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text_view), app_data->is_hires ? 16 : 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(text_view), app_data->is_hires ? 16 : 8);
    gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(text_view), app_data->is_hires ? 6 : 3);
    set_label_font(text_view, app_data->is_hires ? "Sans 15" : "Sans 10");

    GdkColor white = {0, 0xFFFF, 0xFFFF, 0xFFFF};
    GdkColor black = {0, 0, 0, 0};
    gtk_widget_modify_base(text_view, GTK_STATE_NORMAL, &white);
    gtk_widget_modify_text(text_view, GTK_STATE_NORMAL, &black);

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view));
    gtk_text_buffer_set_text(buffer, utf8_lyrics.c_str(), (gint)utf8_lyrics.size());
    gtk_container_add(GTK_CONTAINER(scrolled), text_view);

    GtkWidget *nav_hbox = gtk_hbox_new(FALSE, app_data->is_hires ? 10 : 5);
    gtk_box_pack_start(GTK_BOX(vbox), nav_hbox, FALSE, FALSE, 2);

    GtkWidget *prev_button = gtk_button_new_with_label("▲ Prev");
    GtkWidget *next_button = gtk_button_new_with_label("▼ Next");
    GtkWidget *page_label = gtk_label_new("Page 1 / 1");
    GtkWidget *close_button = gtk_button_new_with_label("Close");

    const char *btn_font = app_data->is_hires ? "Sans 13" : "Sans 9";
    set_label_font(gtk_bin_get_child(GTK_BIN(prev_button)), btn_font);
    set_label_font(gtk_bin_get_child(GTK_BIN(next_button)), btn_font);
    set_label_font(page_label, btn_font);
    set_label_font(gtk_bin_get_child(GTK_BIN(close_button)), btn_font);

    int btn_h = app_data->is_hires ? 56 : 32;
    gtk_widget_set_size_request(prev_button, app_data->is_hires ? 140 : 80, btn_h);
    gtk_widget_set_size_request(next_button, app_data->is_hires ? 140 : 80, btn_h);
    gtk_widget_set_size_request(close_button, app_data->is_hires ? 140 : 80, btn_h);

    gtk_box_pack_start(GTK_BOX(nav_hbox), prev_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(nav_hbox), page_label, FALSE, FALSE, 10);
    gtk_box_pack_start(GTK_BOX(nav_hbox), next_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(nav_hbox), gtk_label_new(""), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(nav_hbox), close_button, FALSE, FALSE, 0);

    LyricsDialogData ld;
    ld.dialog = dialog;
    ld.vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrolled));
    ld.prev_button = prev_button;
    ld.next_button = next_button;
    ld.page_label = page_label;

    g_object_set_data(G_OBJECT(prev_button), "page_delta", GINT_TO_POINTER(-1));
    g_object_set_data(G_OBJECT(next_button), "page_delta", GINT_TO_POINTER(1));
    g_signal_connect(prev_button, "clicked", G_CALLBACK(on_lyrics_page_clicked), &ld);
    g_signal_connect(next_button, "clicked", G_CALLBACK(on_lyrics_page_clicked), &ld);
    g_signal_connect(close_button, "clicked", G_CALLBACK(on_lyrics_close_clicked), dialog);
    g_signal_connect(ld.vadj, "changed", G_CALLBACK(on_lyrics_adj_changed), &ld);
    g_signal_connect(ld.vadj, "value-changed", G_CALLBACK(on_lyrics_adj_changed), &ld);

    kindle_dialog_show(dialog);
    lyrics_update_paging(&ld);
    kindle_dialog_run(dialog);
    g_signal_handlers_disconnect_by_data(ld.vadj, &ld);
    kindle_dialog_destroy(dialog);
}

static void apply_wide_scrollbar_style(bool is_hires) {
    static bool applied = false;
    if (applied) return;
    applied = true;

    char rc[512];
    snprintf(rc, sizeof(rc),
             "style \"kinamp-vscrollbar\" {\n"
             "  GtkRange::slider-width = %d\n"
             "  GtkRange::stepper-size = %d\n"
             "  GtkScrollbar::min-slider-length = %d\n"
             "}\n"
             "class \"GtkVScrollbar\" style \"kinamp-vscrollbar\"\n"
             "style \"kinamp-scrolled\" {\n"
             "  GtkScrolledWindow::scrollbar-spacing = %d\n"
             "}\n"
             "class \"GtkScrolledWindow\" style \"kinamp-scrolled\"\n",
             is_hires ? 44 : 24,
             is_hires ? 44 : 24,
             is_hires ? 64 : 36,
             is_hires ? 6 : 3);
    gtk_rc_parse_string(rc);
}

int main(int argc, char* argv[]) {
    gtk_init(&argc, &argv);

    MusicBackend backend;
    AppData app_data;

    GdkScreen *screen = gdk_screen_get_default();
    gint width = gdk_screen_get_width(screen);
    gint height = gdk_screen_get_height(screen);
    app_data.is_hires = (width >= 1000);
    g_print("Detected resolution: %dx%d, using %s mode\n", width, height, (app_data.is_hires?"High res":"Low res"));
    apply_wide_scrollbar_style(app_data.is_hires);

    app_data.backend = &backend;
    app_data.current_strategy = NORMAL;
    app_data.next_song_pending = false;
    app_data.flIntensity = 0;
    app_data.dispUpdate=true;
    app_data.is_radio_mode = false;
    app_data.volume_slider = NULL;
    app_data.volume = 1.0;
    app_data.sleep_mode = SLEEP_OFF;
    app_data.sleep_minutes = 30;
    app_data.sleep_deadline = 0;
    app_data.sleep_quit_pending = false;
    app_data.tag_scan_idle_id = 0;
    app_data.tag_scan_index = 0;
    app_data.lyrics_button = NULL;
    app_data.playlist_heading_label = NULL;
    app_data.playlist_menu = NULL;
    app_data.playlist_action_idle_id = 0;

    backend.set_eos_callback(on_eos_cb, &app_data);
    backend.set_error_callback(on_error_cb, &app_data);
    backend.set_metadata_callback(on_stream_metadata_cb, &app_data);

    openLipcInstance();
    disableSleep();
    LipcGetIntProperty(lipcInstance,"com.lab126.powerd","flIntensity",&app_data.flIntensity);

    LipcSetIntProperty(lipcInstance,"com.lab126.btfd","ensureBTconnection",1);
    LipcSetStringProperty(lipcInstance,"com.lab126.btfd","BTenable","1:1");

    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    app_data.window = window;
    gtk_window_set_default_size(GTK_WINDOW(window), 600, 400);
    gtk_window_set_title(GTK_WINDOW(window), "L:A_N:application_PC:T_ID:com.kbarni.kinamp");
    g_signal_connect(window, "destroy", G_CALLBACK(on_close_clicked), &app_data);

    GtkWidget *main_vbox = gtk_vbox_new(FALSE, 10);
    gtk_container_set_border_width(GTK_CONTAINER(main_vbox), 20);
    gtk_container_add(GTK_CONTAINER(window), main_vbox);

    GtkWidget *player_vbox = gtk_vbox_new(FALSE, 5);
    gtk_box_pack_start(GTK_BOX(main_vbox), player_vbox, FALSE, FALSE, 0);

    GdkPixbuf *title_pixbuf = gdk_pixbuf_new_from_inline(-1, app_data.is_hires ? title_image : title_image_lr, FALSE, NULL);
    GtkWidget *title_image_widget = gtk_image_new_from_pixbuf(title_pixbuf);
    g_object_unref(title_pixbuf);

    GtkWidget *title_alignment = gtk_alignment_new(0.5, 0.5, 0, 0);
    gtk_container_add(GTK_CONTAINER(title_alignment), title_image_widget);
    gtk_box_pack_start(GTK_BOX(player_vbox), title_alignment, FALSE, FALSE, 0);

    GtkWidget *info_hbox = gtk_hbox_new(FALSE, 5);
    gtk_box_pack_start(GTK_BOX(player_vbox), info_hbox, FALSE, FALSE, 0);

    GtkWidget *time_label = gtk_label_new("▢--:--");
    app_data.time_label = GTK_LABEL(time_label);
    set_label_font(time_label, app_data.is_hires ? "Mono Bold 20" : "Mono Bold 10");
    GtkWidget *time_frame = gtk_frame_new(NULL);
    gtk_container_add(GTK_CONTAINER(time_frame), time_label);
    gtk_box_pack_start(GTK_BOX(info_hbox), time_frame, FALSE, FALSE, 0);

    GtkWidget *song_title_label = gtk_label_new("No song playing");
    app_data.song_title_label = GTK_LABEL(song_title_label);
    gtk_label_set_ellipsize(app_data.song_title_label, PANGO_ELLIPSIZE_END);
    set_label_font(song_title_label, app_data.is_hires ? "Sans 14" : "Sans 10");
    gtk_box_pack_start(GTK_BOX(info_hbox), song_title_label, TRUE, TRUE, 0);

    GtkWidget *lyrics_button = gtk_button_new_with_label("Lyrics");
    app_data.lyrics_button = lyrics_button;
    set_label_font(gtk_bin_get_child(GTK_BIN(lyrics_button)), app_data.is_hires ? "Sans 12" : "Sans 9");
    g_signal_connect(lyrics_button, "clicked", G_CALLBACK(on_lyrics_clicked), &app_data);
    gtk_box_pack_start(GTK_BOX(info_hbox), lyrics_button, FALSE, FALSE, 0);

    GtkWidget *separator = gtk_hseparator_new();
    gtk_widget_set_size_request(separator, -1, app_data.is_hires ? 10 : 5);
    gtk_box_pack_start(GTK_BOX(player_vbox), separator, FALSE, FALSE, 5);

    GtkWidget *controls_hbox = gtk_hbox_new(FALSE, 2); 
    gtk_box_pack_start(GTK_BOX(player_vbox), controls_hbox, FALSE, FALSE, 0);

    int btn_padding = app_data.is_hires ? 5 : 2;

    GtkWidget *prev_button = create_button_from_icon(app_data.is_hires ? skip_previous_icon : skip_previous_icon_lr, btn_padding);
    GtkWidget *play_button = create_button_from_icon(app_data.is_hires ? play_pause_icon : play_pause_icon_lr, btn_padding);
    GtkWidget *stop_button = create_button_from_icon(app_data.is_hires ? stop_icon : stop_icon_lr, btn_padding);
    GtkWidget *next_button = create_button_from_icon(app_data.is_hires ? skip_next_icon : skip_next_icon_lr, btn_padding);
    
    GtkWidget *shuffle_button = create_button_from_icon(app_data.is_hires ? shuffle_icon : shuffle_icon_lr, btn_padding);
    app_data.shuffle_button = shuffle_button;
    GtkWidget *repeat_button = create_button_from_icon(app_data.is_hires ? repeat_icon : repeat_icon_lr, btn_padding);
    app_data.repeat_button = repeat_button;

    GtkWidget *sleep_button = create_button_from_icon(app_data.is_hires ? sleep_icon : sleep_icon_lr, btn_padding);
    GtkWidget *dispupdate_button = create_button_from_icon(app_data.is_hires ? display_icon : display_icon_lr, btn_padding);
    GtkWidget *frontlight_button = create_button_from_icon(app_data.is_hires ? sunny_icon : sunny_icon_lr, btn_padding);
    GtkWidget *bluetooth_button = create_button_from_icon(app_data.is_hires ? bluetooth_icon : bluetooth_icon_lr, btn_padding);
    GtkWidget *info_button = create_button_from_icon(app_data.is_hires ? info_icon : info_icon_lr, btn_padding);
    GtkWidget *background_button = create_button_from_icon(app_data.is_hires ? standby_icon : standby_icon_lr, btn_padding);
    GtkWidget *close_button = create_button_from_icon(app_data.is_hires ? close_icon : close_icon_lr, btn_padding);

    g_signal_connect(prev_button, "clicked", G_CALLBACK(on_previous_clicked), &app_data);
    g_signal_connect(play_button, "clicked", G_CALLBACK(on_play_pause_clicked), &app_data);
    g_signal_connect(stop_button, "clicked", G_CALLBACK(on_stop_clicked), &app_data);
    g_signal_connect(next_button, "clicked", G_CALLBACK(on_next_clicked), &app_data);
    
    g_signal_connect(shuffle_button, "clicked", G_CALLBACK(on_shuffle_clicked), &app_data);
    g_signal_connect(repeat_button, "clicked", G_CALLBACK(on_repeat_clicked), &app_data);
 
    g_signal_connect(sleep_button, "clicked", G_CALLBACK(on_sleep_clicked), &app_data);
    g_signal_connect(dispupdate_button, "clicked", G_CALLBACK(on_displayUpdate_clicked), &app_data);
    g_signal_connect(frontlight_button, "clicked", G_CALLBACK(on_fl_clicked), &app_data);
    g_signal_connect(bluetooth_button, "clicked", G_CALLBACK(on_bluetooth_clicked), &app_data);
    g_signal_connect(info_button, "clicked", G_CALLBACK(on_info_clicked), &app_data);
    g_signal_connect(background_button, "clicked", G_CALLBACK(on_background_clicked), &app_data);
    g_signal_connect(close_button, "clicked", G_CALLBACK(on_close_clicked), &app_data);

    gtk_box_pack_start(GTK_BOX(controls_hbox), prev_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls_hbox), play_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls_hbox), stop_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls_hbox), next_button, FALSE, FALSE, 0);
    
    GtkWidget *spacer1 = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(controls_hbox), spacer1, TRUE, TRUE, 0);
    
    GtkWidget *center_hbox = gtk_hbox_new(FALSE, 2);
    gtk_box_pack_start(GTK_BOX(center_hbox), shuffle_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(center_hbox), repeat_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls_hbox), center_hbox, FALSE, FALSE, 0);
    
    GtkWidget *spacer2 = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(controls_hbox), spacer2, TRUE, TRUE, 0);

    // Volume Slider
    GdkPixbuf *vol_pixbuf = gdk_pixbuf_new_from_inline(-1, app_data.is_hires ? volume_slider_icon : volume_slider_icon_lr, FALSE, NULL);
    GtkWidget *vol_icon = gtk_image_new_from_pixbuf(vol_pixbuf);
    g_object_unref(vol_pixbuf);
    gtk_box_pack_start(GTK_BOX(controls_hbox), vol_icon, FALSE, FALSE, 5);

    app_data.volume_slider = gtk_drawing_area_new();
    gtk_widget_set_size_request(app_data.volume_slider, app_data.is_hires ? 200 : 100, app_data.is_hires ? 70 : 21);
    gtk_widget_add_events(app_data.volume_slider, GDK_BUTTON_PRESS_MASK | GDK_BUTTON1_MOTION_MASK);
    g_signal_connect(app_data.volume_slider, "expose-event", G_CALLBACK(on_volume_slider_expose), &app_data);
    g_signal_connect(app_data.volume_slider, "button-press-event", G_CALLBACK(on_volume_button_press), &app_data);
    g_signal_connect(app_data.volume_slider, "motion-notify-event", G_CALLBACK(on_volume_motion), &app_data);
    gtk_box_pack_start(GTK_BOX(controls_hbox), app_data.volume_slider, FALSE, FALSE, 5);


    GtkWidget *playlist_label = gtk_label_new("<b>Playlist</b>");
    app_data.playlist_heading_label = playlist_label;
    gtk_label_set_use_markup(GTK_LABEL(playlist_label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(playlist_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(main_vbox), playlist_label, FALSE, FALSE, 5); 

    GtkWidget *playlist_frame = gtk_frame_new(NULL);
    gtk_frame_set_shadow_type(GTK_FRAME(playlist_frame), GTK_SHADOW_IN);
    gtk_box_pack_start(GTK_BOX(main_vbox), playlist_frame, TRUE, TRUE, 0);

    GtkWidget *scrolled_window = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled_window), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    playlist_widen_scrollbar(scrolled_window, app_data.is_hires);
    gtk_container_add(GTK_CONTAINER(playlist_frame), scrolled_window);

    // Initialize stores
    app_data.playlist_store = gtk_list_store_new(PLAYLIST_N_COLUMNS,
                                                 G_TYPE_STRING,   // file path
                                                 G_TYPE_STRING,   // what is shown
                                                 G_TYPE_BOOLEAN); // tags read yet
    app_data.radio_store = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);

    GtkWidget *playlist_treeview = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app_data.playlist_store));
    app_data.playlist_treeview = GTK_TREE_VIEW(playlist_treeview);
    gtk_container_add(GTK_CONTAINER(scrolled_window), playlist_treeview);
    g_signal_connect(playlist_treeview, "row-activated",
                     G_CALLBACK(on_playlist_row_activated), &app_data);

    GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
    g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *column = gtk_tree_view_column_new();
    gtk_tree_view_column_pack_start(column, renderer, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(playlist_treeview), column);
    app_data.list_column = column;
    app_data.list_renderer = renderer;
    bind_list_column(&app_data, PLAYLIST_COL_DISPLAY, "Track");

    // Container for all bottom actions
    GtkWidget *bottom_action_hbox = gtk_hbox_new(FALSE, 5);
    gtk_box_pack_start(GTK_BOX(main_vbox), bottom_action_hbox, FALSE, FALSE, 5);

    // --- Switch Mode Button ---
    app_data.switch_mode_button = create_button_from_icon(app_data.is_hires ? radio_icon : radio_icon_lr, btn_padding);
    g_signal_connect(app_data.switch_mode_button, "clicked", G_CALLBACK(on_switch_mode_clicked), &app_data);
    gtk_box_pack_start(GTK_BOX(bottom_action_hbox), app_data.switch_mode_button, FALSE, FALSE, 0);

    GtkWidget *mode_separator = gtk_vseparator_new();
    gtk_box_pack_start(GTK_BOX(bottom_action_hbox), mode_separator, FALSE, FALSE, 5);

    // --- Music Action HBox ---
    app_data.music_action_hbox = gtk_hbox_new(FALSE, 10);
    gtk_box_pack_start(GTK_BOX(bottom_action_hbox), app_data.music_action_hbox, FALSE, FALSE, 0);

    GtkWidget *add_file_button = create_button_from_icon(app_data.is_hires ? song_add_icon : song_add_icon_lr, btn_padding);
    GtkWidget *add_folder_button = create_button_from_icon(app_data.is_hires ? folder_add_icon : folder_add_icon_lr, btn_padding);
    GtkWidget *playlist_button = create_button_from_icon(app_data.is_hires ? playlist_icon : playlist_icon_lr, btn_padding);
/*    GtkWidget *save_button = gtk_button_new_with_label("Save");
    gtk_container_set_border_width(GTK_CONTAINER(save_button), 5);
    GtkWidget *load_button = gtk_button_new_with_label("Load");
    gtk_container_set_border_width(GTK_CONTAINER(load_button), 5);*/

    g_signal_connect(add_file_button, "clicked", G_CALLBACK(on_add_file_clicked), &app_data);
    g_signal_connect(add_folder_button, "clicked", G_CALLBACK(on_add_folder_clicked), &app_data);
    g_signal_connect(playlist_button, "clicked", G_CALLBACK(on_playlist_menu_clicked), &app_data);
/*    g_signal_connect(save_button, "clicked", G_CALLBACK(on_save_clicked), &app_data);
    g_signal_connect(load_button, "clicked", G_CALLBACK(on_load_clicked), &app_data);*/

    gtk_box_pack_start(GTK_BOX(app_data.music_action_hbox), add_file_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app_data.music_action_hbox), add_folder_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app_data.music_action_hbox), playlist_button, FALSE, FALSE, 0);

/*    GtkWidget *align_save_load = gtk_alignment_new(1, 0.5, 0, 0);
    GtkWidget *save_load_hbox = gtk_hbox_new(FALSE, 5);
    gtk_box_pack_start(GTK_BOX(save_load_hbox), save_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(save_load_hbox), load_button, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(align_save_load), save_load_hbox);
    gtk_box_pack_start(GTK_BOX(app_data.music_action_hbox), align_save_load, TRUE, TRUE, 0);*/

    // --- Radio Action HBox (Initially Hidden) ---
    app_data.radio_action_hbox = gtk_hbox_new(FALSE, 10);
    gtk_box_pack_start(GTK_BOX(bottom_action_hbox), app_data.radio_action_hbox, FALSE, FALSE, 0);

    GtkWidget *manage_stations_button = create_button_from_icon(
        app_data.is_hires ? radio_editor : radio_editor_lr, btn_padding);
    g_signal_connect(manage_stations_button, "clicked",
                     G_CALLBACK(on_manage_stations_clicked), &app_data);
    gtk_box_pack_start(GTK_BOX(app_data.radio_action_hbox), manage_stations_button, FALSE, FALSE, 0);

    // --- Right controls (Common to both modes) ---
    GtkWidget *right_controls_hbox = gtk_hbox_new(FALSE, 2);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), sleep_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), dispupdate_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), frontlight_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), bluetooth_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), info_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), background_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(right_controls_hbox), close_button, FALSE, FALSE, 0);

    GtkWidget *align_right_controls = gtk_alignment_new(1, 0.5, 0, 0);
    gtk_container_add(GTK_CONTAINER(align_right_controls), right_controls_hbox);
    gtk_box_pack_start(GTK_BOX(bottom_action_hbox), align_right_controls, TRUE, TRUE, 0);

    load_radio_stations(&app_data);
    load_state(&app_data);
    
    gtk_widget_show_all(window);
    
    // Ensure the correct mode UI is shown after show_all
    if (app_data.is_radio_mode) {
        gtk_widget_hide(app_data.music_action_hbox);
        gtk_widget_show(app_data.radio_action_hbox);
        gtk_widget_hide(app_data.lyrics_button);
    } else {
        gtk_widget_show(app_data.music_action_hbox);
        gtk_widget_hide(app_data.radio_action_hbox);
        gtk_widget_show(app_data.lyrics_button);
    }

    g_timeout_add(500, update_progress_cb, &app_data);
    
    gtk_main();

    return 0;
}
