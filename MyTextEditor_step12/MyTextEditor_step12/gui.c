
#include "gui.h"
#include "editor.h"
#include "file.h"

#include <gtk/gtk.h>
#include <string.h>
#include <glib/gstdio.h>

/* =========================================
   GLOBAL VARIABLES
   ========================================= */

static GtkWidget *text_view;
static GtkWidget *main_window;
static GFile *current_file = NULL;

static GPtrArray *menu_popovers = NULL;
static GPtrArray *menu_item_buttons = NULL;
static GPtrArray *menu_item_labels = NULL;

static gboolean syncing_buffer = FALSE;
static GtkWidget *toolbar = NULL;
static GtkWidget *status_label = NULL;
static GtkWidget *line_gutter = NULL;
static GtkAdjustment *vertical_adjustment = NULL;
static char *recovery_path = NULL;
static guint autosave_source = 0;
static gboolean allow_window_close = FALSE;
static gboolean search_case_sensitive = FALSE;

/* Keep fast consecutive keystrokes in one shared undo step. */
static gboolean history_group_open = FALSE;
static guint history_group_timeout = 0;
#define HISTORY_GROUP_DELAY 700

static void confirm_unsaved(GtkWindow *parent, const char *question,
                            void (*action)(gpointer), gpointer data);
static void perform_new_document(gpointer data);
static void perform_close_document(gpointer data);
static void perform_exit(gpointer data);
static void show_open_dialog(gpointer data);
static void find_text(GtkWidget *widget, gpointer data);
static void replace_text(GtkWidget *widget, gpointer data);

/* =========================================
   HELPER FUNCTIONS
   ========================================= */

static GtkTextBuffer *get_buffer(void)
{
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view));
}

static void update_title(void)
{
    if (current_file != NULL)
    {
        char *name = g_file_get_basename(current_file);
        char *title = g_strdup_printf("MyTextEditor - %s", name);

        gtk_window_set_title(GTK_WINDOW(main_window), title);

        g_free(name);
        g_free(title);
    }
    else
    {
        gtk_window_set_title(GTK_WINDOW(main_window), "MyTextEditor");
    }
}

static void update_status(void)
{
    if (status_label == NULL || text_view == NULL)
        return;

    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(
        get_buffer(), &cursor, gtk_text_buffer_get_insert(get_buffer()));

    int line = gtk_text_iter_get_line(&cursor) + 1;
    int column = gtk_text_iter_get_line_offset(&cursor) + 1;
    const char *filename = current_file ? g_file_get_basename(current_file) : "Untitled";
    char *status_text = g_strdup_printf("Line: %d   Column: %d   |   %s   |   %s",
        line, column, filename, E.dirty ? "Modified" : "Saved");
    gtk_label_set_text(GTK_LABEL(status_label), status_text);
    g_free(status_text);
    if (current_file)
        g_free((gpointer)filename);
}

static void draw_line_numbers(GtkDrawingArea *area, cairo_t *cr,
                              int width, int height, gpointer data)
{
    (void)data;
    if (text_view == NULL)
        return;

    int count = gtk_text_buffer_get_line_count(get_buffer());
    double scroll = vertical_adjustment ? gtk_adjustment_get_value(vertical_adjustment) : 0.0;
    cairo_set_source_rgb(cr, 0.48, 0.50, 0.53);
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 11.0);

    for (int line = 0; line < count; line++)
    {
        GtkTextIter iter;
        int y = 0, line_height = 0;
        gtk_text_buffer_get_iter_at_line(get_buffer(), &iter, line);
        gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(text_view), &iter, &y, &line_height);
        double draw_y = (double)y - scroll + (double)line_height - 3.0;
        if (draw_y < 0 || draw_y > height)
            continue;
        char number[32];
        g_snprintf(number, sizeof number, "%d", line + 1);
        cairo_text_extents_t extents;
        cairo_text_extents(cr, number, &extents);
        cairo_move_to(cr, width - extents.width - 9.0, draw_y);
        cairo_show_text(cr, number);
    }
    (void)area;
}

static void gutter_adjustment_changed(GtkAdjustment *adjustment, gpointer data)
{
    (void)adjustment;
    (void)data;
    if (line_gutter != NULL)
        gtk_widget_queue_draw(line_gutter);
}

static void update_gutter(void)
{
    if (line_gutter == NULL)
        return;
    int lines = gtk_text_buffer_get_line_count(get_buffer());
    int digits = 1;
    while (lines >= 10) { lines /= 10; digits++; }
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(line_gutter), digits * 10 + 18);
    gtk_widget_queue_draw(line_gutter);
}

static void clear_recovery_file(void)
{
    if (recovery_path != NULL)
        g_unlink(recovery_path);
}

static gboolean autosave_recovery(gpointer data)
{
    (void)data;
    if (!E.dirty || text_view == NULL || recovery_path == NULL)
        return G_SOURCE_CONTINUE;

    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(get_buffer(), &start, &end);
    char *contents = gtk_text_buffer_get_text(get_buffer(), &start, &end, TRUE);
    GError *error = NULL;
    if (!g_file_set_contents(recovery_path, contents, -1, &error))
    {
        g_warning("Autosave recovery failed: %s", error->message);
        g_clear_error(&error);
    }
    g_free(contents);
    update_status();
    return G_SOURCE_CONTINUE;
}


/* =========================================
   GTK / SHARED CORE SYNCHRONIZATION
   ========================================= */

/* Synchronize the GTK cursor with the shared editor core. */
static void sync_core_cursor(void)
{
    GtkTextBuffer *buffer = get_buffer();
    GtkTextIter cursor;
    GtkTextIter line_start;

    gtk_text_buffer_get_iter_at_mark(
        buffer,
        &cursor,
        gtk_text_buffer_get_insert(buffer)
    );

    E.y = gtk_text_iter_get_line(&cursor);

    gtk_text_buffer_get_iter_at_line(
        buffer,
        &line_start,
        E.y
    );

    char *before_cursor = gtk_text_buffer_get_text(
        buffer,
        &line_start,
        &cursor,
        TRUE
    );

    /* GTK uses character positions; the core uses byte positions. */
    E.x = (int)strlen(before_cursor);

    g_free(before_cursor);

    clamp();
}

/* Copy the complete GTK text into the shared editor core. */
static gboolean sync_core_from_gtk(gboolean mark_dirty)
{
    GtkTextBuffer *buffer = get_buffer();
    GtkTextIter start, end;

    gtk_text_buffer_get_bounds(buffer, &start, &end);

    char *contents = gtk_text_buffer_get_text(
        buffer,
        &start,
        &end,
        TRUE
    );

    if (contents == NULL)
        return FALSE;

    free_lines(E.line, E.n);

    E.line = NULL;
    E.n = 0;

    char *line_start = contents;
    char *p = contents;

    gboolean success = TRUE;

    while (TRUE)
    {
        if (*p == '\n' || *p == '\0')
        {
            if (!addline(
                    &E,
                    E.n,
                    line_start,
                    (size_t)(p - line_start)))
            {
                success = FALSE;
                break;
            }

            if (*p == '\0')
                break;

            line_start = p + 1;
        }

        if (*p == '\0')
            break;

        p++;
    }

    if (success)
    {
        ensure(&E);
        sync_core_cursor();

        if (mark_dirty)
            E.dirty = 1;
    }

    g_free(contents);

    return success;
}

/* Render the shared core buffer back into GTK after undo/redo. */
static void refresh_gtk_from_core(void)
{
    GString *text = g_string_new(NULL);

    for (int i = 0; i < E.n; i++)
    {
        if (i > 0)
            g_string_append_c(text, '\n');
        g_string_append(text, E.line[i]);
    }

    syncing_buffer = TRUE;
    GtkTextBuffer *buffer = get_buffer();
    gtk_text_buffer_set_text(buffer, text->str, (gint)text->len);

    int y = E.y;
    if (y < 0) y = 0;
    if (y >= E.n) y = E.n - 1;

    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_line(buffer, &cursor, y);

    int byte_x = E.x;
    int line_bytes = (int)strlen(E.line[y]);
    if (byte_x < 0) byte_x = 0;
    if (byte_x > line_bytes) byte_x = line_bytes;

    glong char_x = g_utf8_pointer_to_offset(
        E.line[y], E.line[y] + byte_x);
    gtk_text_iter_forward_chars(&cursor, (gint)char_x);
    gtk_text_buffer_place_cursor(buffer, &cursor);
    syncing_buffer = FALSE;

    g_string_free(text, TRUE);
    update_status();
    update_gutter();
}

/* Close a typing group after a short pause. */
static gboolean close_history_group(gpointer data)
{
    (void)data;
    history_group_timeout = 0;
    history_group_open = FALSE;
    return G_SOURCE_REMOVE;
}

/* GTK may emit one user-action pair per key. Keep quick typing together. */
static void on_begin_user_action(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    (void)data;

    if (syncing_buffer)
        return;

    if (!history_group_open)
    {
        sync_core_cursor();
        saveundo();
        history_group_open = TRUE;
    }
}

/* Start/restart the pause timer after each GTK editing action. */
static void on_end_user_action(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    (void)data;

    if (syncing_buffer || !history_group_open)
        return;

    if (history_group_timeout != 0)
        g_source_remove(history_group_timeout);

    history_group_timeout = g_timeout_add(
        HISTORY_GROUP_DELAY,
        close_history_group,
        NULL);
}

/* Finish the current group before a document is replaced or history is used. */
static void finish_history_group(void)
{
    if (history_group_timeout != 0)
    {
        g_source_remove(history_group_timeout);
        history_group_timeout = 0;
    }

    history_group_open = FALSE;
}

/* GTK text changed: update the shared editor core. */
static void on_buffer_changed(
    GtkTextBuffer *buffer,
    gpointer data)
{
    (void)buffer;
    (void)data;

    if (syncing_buffer)
        return;

    if (!sync_core_from_gtk(TRUE))
        g_warning("Could not synchronize GTK text with the editor core.");
    update_status();
    update_gutter();
}

/* GTK cursor moved: update the shared editor cursor. */
static void on_cursor_mark_set(
    GtkTextBuffer *buffer,
    GtkTextIter *location,
    GtkTextMark *mark,
    gpointer data)
{
    (void)buffer;
    (void)location;
    (void)data;

    if (syncing_buffer)
        return;

    const char *mark_name = gtk_text_mark_get_name(mark);

    if (mark_name != NULL && strcmp(mark_name, "insert") == 0)
    {
        sync_core_cursor();
        update_status();
    }
}

/* Set GTK text and synchronize without marking the document modified. */
static void set_editor_text(const char *contents)
{
    /* A new/opened document must not inherit another document's history. */
    finish_history_group();
    stack_clear(E.undo, &E.nu);
    stack_clear(E.redo, &E.nr);
    selecting = 0;

    syncing_buffer = TRUE;

    gtk_text_buffer_set_text(
        get_buffer(),
        contents != NULL ? contents : "",
        -1
    );

    syncing_buffer = FALSE;

    if (!sync_core_from_gtk(FALSE))
        g_warning("Could not initialize the shared editor buffer.");

    E.dirty = 0;
    update_status();
    update_gutter();
}

/* Update the shared core filename from a GFile. */
static void update_core_filename(GFile *file)
{
    if (file == NULL)
    {
        E.name[0] = '\0';
        return;
    }

    char *path = g_file_get_path(file);

    if (path != NULL)
    {
        g_strlcpy(E.name, path, sizeof(E.name));
        g_free(path);
    }
    else
    {
        char *name = g_file_get_basename(file);

        g_strlcpy(E.name, name, sizeof(E.name));

        g_free(name);
    }
}

/* Convert a GTK text iterator into the shared core's byte coordinates. */
static void iter_to_core_position(const GtkTextIter *iter, int *y, int *x)
{
    GtkTextIter line_start = *iter;
    gtk_text_iter_set_line_offset(&line_start, 0);
    char *prefix = gtk_text_buffer_get_text(
        get_buffer(), &line_start, iter, TRUE);
    *y = gtk_text_iter_get_line(iter);
    *x = (int)strlen(prefix);
    g_free(prefix);
}

/* Transfer the GTK selection into the shared editor selection. */
static gboolean sync_core_selection(void)
{
    GtkTextIter start, end;
    if (!gtk_text_buffer_get_selection_bounds(get_buffer(), &start, &end)) {
        selecting = 0;
        sync_core_cursor();
        return FALSE;
    }

    iter_to_core_position(&start, &ay, &ax);
    iter_to_core_position(&end, &E.y, &E.x);
    selecting = 1;
    clamp();
    return TRUE;
}

/* Reset the current shared buffer before loading another document. */
static void reset_current_buffer(void)
{
    finish_history_group();
    free_lines(E.line, E.n);
    E.line = NULL;
    E.n = 0;
    E.x = E.y = 0;
    E.rowoff = E.coloff = 0;
    E.dirty = 0;
    E.name[0] = '\0';
    stack_clear(E.undo, &E.nu);
    stack_clear(E.redo, &E.nr);
    selecting = 0;
    ensure(&E);
}

/* Replace GTK's visible text from the current shared core buffer. */
static void show_current_core_buffer(void)
{
    refresh_gtk_from_core();
}

/* =========================================
   FILE MENU
   ========================================= */

static void new_document(GtkWidget *widget, gpointer data)
{
    (void)widget;
    confirm_unsaved(GTK_WINDOW(main_window), "Create a new document?",
                    perform_new_document, data);
}

/* OPEN RESPONSE */

static void open_file_response(
    GtkNativeDialog *dialog,
    int response,
    gpointer data)
{
    (void)data;

    if (response == GTK_RESPONSE_ACCEPT)
    {
        GFile *file = gtk_file_chooser_get_file(
            GTK_FILE_CHOOSER(dialog));

        if (file != NULL)
        {
            char *path = g_file_get_path(file);
            GError *error = NULL;
            gboolean loaded = FALSE;

            if (path != NULL)
            {
                Buffer incoming = {0};
                loaded = file_load(&incoming, path);
                if (loaded)
                {
                    GString *raw_text = g_string_new(NULL);
                    for (int i = 0; i < incoming.n; i++)
                    {
                        if (i > 0)
                            g_string_append_c(raw_text, '\n');
                        g_string_append(raw_text, incoming.line[i]);
                    }
                    char *valid_text = g_utf8_make_valid(raw_text->str, (gssize)raw_text->len);
                    reset_current_buffer();
                    set_editor_text(valid_text);
                    g_strlcpy(E.name, path, sizeof(E.name));
                    E.dirty = 0;
                    g_free(valid_text);
                    g_string_free(raw_text, TRUE);
                    free_lines(incoming.line, incoming.n);
                }
                else
                {
                    free_lines(incoming.line, incoming.n);
                }
            }
            else
            {
                char *contents = NULL;
                gsize length = 0;
                loaded = g_file_load_contents(
                    file, NULL, &contents, &length, NULL, &error);
                if (loaded)
                {
                    char *valid_text = g_utf8_make_valid(contents, (gssize)length);
                    set_editor_text(valid_text);
                    g_free(valid_text);
                    g_free(contents);
                }
            }

            if (loaded)
            {
                g_set_object(&current_file, file);
                update_core_filename(file);
                E.dirty = 0;
                update_title();
                update_status();
                update_gutter();
            }
            else
            {
                if (error != NULL)
                {
                    g_warning("Open failed: %s", error->message);
                    g_clear_error(&error);
                }
                else
                {
                    g_warning("Could not open file '%s'.", path ? path : "(remote file)");
                }
            }
            g_free(path);

            g_object_unref(file);
        }
    }

    gtk_native_dialog_destroy(dialog);
    g_object_unref(dialog);
}

/* OPEN */

static void show_open_dialog(gpointer data)
{
    GtkFileChooserNative *dialog =
        gtk_file_chooser_native_new(
            "Open File",
            GTK_WINDOW(data),
            GTK_FILE_CHOOSER_ACTION_OPEN,
            "_Open",
            "_Cancel");

    g_signal_connect(
        dialog,
        "response",
        G_CALLBACK(open_file_response),
        data);

    gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
}

static void open_file(GtkWidget *widget, gpointer data)
{
    (void)widget;
    confirm_unsaved(GTK_WINDOW(main_window), "Open another file?",
                    show_open_dialog, data);
}

/* SAVE TO FILE */

static gboolean save_to_file(GFile *file, GtkWindow *window)
{
    (void)window;

    char *path = g_file_get_path(file);
    gboolean success = FALSE;

    if (!sync_core_from_gtk(FALSE))
    {
        g_warning("Could not synchronize the document before saving.");
        g_free(path);
        return FALSE;
    }

    if (path != NULL)
    {
        g_strlcpy(E.name, path, sizeof(E.name));
        success = file_save(&E);
    }
    else
    {
        /* Keep support for non-local GFile locations. */
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(get_buffer(), &start, &end);
        char *contents = gtk_text_buffer_get_text(
            get_buffer(), &start, &end, TRUE);
        GError *error = NULL;
        success = g_file_replace_contents(
            file, contents, strlen(contents), NULL, FALSE,
            G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, &error);
        if (!success && error != NULL)
        {
            g_warning("Save failed: %s", error->message);
            g_clear_error(&error);
        }
        g_free(contents);
    }

    if (success)
    {
        g_set_object(&current_file, file);
        update_core_filename(file);
        E.dirty = 0;
        clear_recovery_file();
        update_title();
        update_status();
        message("File saved");
    }
    else if (path != NULL)
    {
        g_warning("Could not save file '%s'.", path);
    }

    g_free(path);
    return success;
}

/* SAVE AS RESPONSE */

static void save_as_response(
    GtkNativeDialog *dialog,
    int response,
    gpointer data)
{
    if (response == GTK_RESPONSE_ACCEPT)
    {
        GFile *file = gtk_file_chooser_get_file(
            GTK_FILE_CHOOSER(dialog));

        if (file != NULL)
        {
            save_to_file(file, GTK_WINDOW(data));
            g_object_unref(file);
        }
    }

    gtk_native_dialog_destroy(dialog);
    g_object_unref(dialog);
}

/* SAVE AS */

static void save_as(GtkWindow *window)
{
    GtkFileChooserNative *dialog =
        gtk_file_chooser_native_new(
            "Save As",
            window,
            GTK_FILE_CHOOSER_ACTION_SAVE,
            "_Save",
            "_Cancel");

    if (current_file != NULL)
    {
        char *name = g_file_get_basename(current_file);

        gtk_file_chooser_set_current_name(
            GTK_FILE_CHOOSER(dialog),
            name);

        g_free(name);
    }
    else
    {
        gtk_file_chooser_set_current_name(
            GTK_FILE_CHOOSER(dialog),
            "untitled.txt");
    }

    g_signal_connect(
        dialog,
        "response",
        G_CALLBACK(save_as_response),
        window);

    gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
}

static void save_as_menu(GtkWidget *widget, gpointer data)
{
    (void)widget;
    save_as(GTK_WINDOW(data));
}

/* SAVE */

static void save_file(GtkWidget *widget, gpointer data)
{
    (void)widget;

    if (current_file != NULL)
        save_to_file(current_file, GTK_WINDOW(data));
    else
        save_as(GTK_WINDOW(data));
}

/* RENAME RESPONSE */

static void rename_response(
    GtkNativeDialog *dialog,
    int response,
    gpointer data)
{
    if (response == GTK_RESPONSE_ACCEPT)
    {
        GFile *destination = gtk_file_chooser_get_file(
            GTK_FILE_CHOOSER(dialog));

        if (destination != NULL)
        {
            if (current_file == NULL)
            {
                save_to_file(destination, GTK_WINDOW(data));
            }
            else if (!g_file_equal(current_file, destination))
            {
                GError *error = NULL;

                if (g_file_move(
                        current_file,
                        destination,
                        G_FILE_COPY_NONE,
                        NULL,
                        NULL,
                        NULL,
                        &error))
                {
                    g_set_object(&current_file, destination);

                    update_core_filename(destination);
                    update_title();
                    update_status();
                }
                else
                {
                    g_warning("Rename failed: %s", error->message);
                    g_clear_error(&error);
                }
            }

            g_object_unref(destination);
        }
    }

    gtk_native_dialog_destroy(dialog);
    g_object_unref(dialog);
}

/* RENAME */

static void rename_file(GtkWidget *widget, gpointer data)
{
    (void)widget;

    GtkFileChooserNative *dialog =
        gtk_file_chooser_native_new(
            "Rename File",
            GTK_WINDOW(data),
            GTK_FILE_CHOOSER_ACTION_SAVE,
            "_Rename",
            "_Cancel");

    if (current_file != NULL)
    {
        char *name = g_file_get_basename(current_file);

        gtk_file_chooser_set_current_name(
            GTK_FILE_CHOOSER(dialog),
            name);

        g_free(name);
    }
    else
    {
        gtk_file_chooser_set_current_name(
            GTK_FILE_CHOOSER(dialog),
            "untitled.txt");
    }

    g_signal_connect(
        dialog,
        "response",
        G_CALLBACK(rename_response),
        data);

    gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
}

/* CLOSE */

static void close_document(GtkWidget *widget, gpointer data)
{
    (void)widget;
    confirm_unsaved(GTK_WINDOW(main_window), "Close the current document?",
                    perform_close_document, data);
}

/* EXIT */

static void exit_editor(GtkWidget *widget, gpointer data)
{
    (void)widget;
    gtk_window_close(GTK_WINDOW(data));
}

/* =========================================
   EDIT MENU
   ========================================= */

static void cut_text(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    if (!sync_core_selection())
    {
        message("Select text to cut");
        return;
    }

    copycut(1); /* Shared core performs the cut and records one undo step. */
    GdkClipboard *clipboard = gdk_display_get_clipboard(
        gdk_display_get_default());
    gdk_clipboard_set_text(clipboard, clip);
    show_current_core_buffer();
}

static void copy_text(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    if (!sync_core_selection())
    {
        message("Select text to copy");
        return;
    }

    copycut(0); /* Copy is performed by the shared editor core. */
    GdkClipboard *clipboard = gdk_display_get_clipboard(
        gdk_display_get_default());
    gdk_clipboard_set_text(clipboard, clip);
}

static void paste_clipboard_text(GObject *source, GAsyncResult *result,
                                 gpointer data)
{
    (void)data;
    GdkClipboard *clipboard = GDK_CLIPBOARD(source);
    GError *error = NULL;
    char *text = gdk_clipboard_read_text_finish(clipboard, result, &error);

    if (text == NULL)
    {
        if (error != NULL)
        {
            g_warning("Clipboard read failed: %s", error->message);
            g_clear_error(&error);
        }
        return;
    }

    /* GTK returns UTF-8 text; the shared core stores UTF-8 bytes. */
    g_strlcpy(clip, text, sizeof(clip));
    g_free(text);

    if (sync_core_selection())
        paste_over_selection();
    else
    {
        sync_core_cursor();
        paste();
    }
    selecting = 0;
    show_current_core_buffer();
}

static void paste_text(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    GdkClipboard *clipboard = gdk_display_get_clipboard(
        gdk_display_get_default());
    gdk_clipboard_read_text_async(
        clipboard, NULL, paste_clipboard_text, NULL);
}

static void undo_text(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    finish_history_group();
    sync_core_cursor();
    undo();
    refresh_gtk_from_core();
}

static void redo_text(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    finish_history_group();
    sync_core_cursor();
    redo();
    refresh_gtk_from_core();
}

static void select_all(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    GtkTextIter start, end;

    gtk_text_buffer_get_bounds(get_buffer(), &start, &end);

    gtk_text_buffer_select_range(
        get_buffer(),
        &start,
        &end);
    sync_core_selection();
}

/* Route common edit shortcuts through the shared editor operations. */
static gboolean on_editor_key_pressed(
    GtkEventControllerKey *controller,
    guint keyval,
    guint keycode,
    GdkModifierType state,
    gpointer data)
{
    (void)controller;
    (void)keycode;
    (void)data;

    if ((state & GDK_CONTROL_MASK) == 0)
        return FALSE;

    /* Ctrl+Shift+S must be checked before the lowercase Ctrl+S case. */
    if (gdk_keyval_to_lower(keyval) == GDK_KEY_s &&
        (state & GDK_SHIFT_MASK) != 0)
    {
        save_as_menu(NULL, main_window);
        return TRUE;
    }

    switch (gdk_keyval_to_lower(keyval))
    {
        /* File operations */
        case GDK_KEY_n:
            new_document(NULL, NULL);
            return TRUE;
        case GDK_KEY_o:
            open_file(NULL, main_window);
            return TRUE;
        case GDK_KEY_s:
            save_file(NULL, NULL);
            return TRUE;
        case GDK_KEY_w:
            close_document(NULL, NULL);
            return TRUE;
        case GDK_KEY_q:
            exit_editor(NULL, main_window);
            return TRUE;

        /* Editing operations */
        case GDK_KEY_c:
            copy_text(NULL, NULL);
            return TRUE;
        case GDK_KEY_x:
            cut_text(NULL, NULL);
            return TRUE;
        case GDK_KEY_v:
            paste_text(NULL, NULL);
            return TRUE;
        case GDK_KEY_z:
            undo_text(NULL, NULL);
            return TRUE;
        case GDK_KEY_y:
            redo_text(NULL, NULL);
            return TRUE;
        case GDK_KEY_a:
            select_all(NULL, NULL);
            return TRUE;

        /* Search operations */
        case GDK_KEY_f:
            find_text(NULL, main_window);
            return TRUE;
        case GDK_KEY_h:
            replace_text(NULL, main_window);
            return TRUE;
        default:
            return FALSE;
    }
}

/* =========================================
   SEARCH MENU
   ========================================= */

static gboolean find_next(const char *query)
{
    if (query == NULL || *query == '\0')
        return FALSE;

    GtkTextBuffer *buffer = get_buffer();

    GtkTextIter start, match_start, match_end;

    gtk_text_buffer_get_iter_at_mark(
        buffer,
        &start,
        gtk_text_buffer_get_insert(buffer));

    gboolean found = gtk_text_iter_forward_search(
        &start,
        query,
        search_case_sensitive ? 0 : GTK_TEXT_SEARCH_CASE_INSENSITIVE,
        &match_start,
        &match_end,
        NULL);

    if (!found)
    {
        gtk_text_buffer_get_start_iter(buffer, &start);

        found = gtk_text_iter_forward_search(
            &start,
            query,
            search_case_sensitive ? 0 : GTK_TEXT_SEARCH_CASE_INSENSITIVE,
            &match_start,
            &match_end,
            NULL);
    }

    if (found)
    {
        gtk_text_buffer_select_range(
            buffer,
            &match_start,
            &match_end);

        gtk_text_view_scroll_to_iter(
            GTK_TEXT_VIEW(text_view),
            &match_start,
            0.1,
            FALSE,
            0.0,
            0.0);
    }

    return found;
}

static void find_button_clicked(GtkWidget *widget, gpointer data)
{
    (void)widget;

    GtkWidget *dialog = GTK_WIDGET(data);

    GtkWidget *entry = g_object_get_data(
        G_OBJECT(dialog),
        "search-entry");

    const char *query = gtk_editable_get_text(GTK_EDITABLE(entry));
    GtkWidget *case_check = g_object_get_data(G_OBJECT(dialog), "case-check");
    search_case_sensitive = gtk_check_button_get_active(GTK_CHECK_BUTTON(case_check));

    if (!find_next(query))
    {
        GtkWidget *label = gtk_label_new("Text not found.");

        GtkWidget *box = gtk_window_get_child(
            GTK_WINDOW(dialog));

        gtk_box_append(GTK_BOX(box), label);
    }
}

static void find_text(GtkWidget *widget, gpointer data)
{
    (void)widget;

    GtkWidget *dialog = gtk_window_new();

    gtk_window_set_title(GTK_WINDOW(dialog), "Find");

    gtk_window_set_transient_for(
        GTK_WINDOW(dialog),
        GTK_WINDOW(data));

    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);

    gtk_window_set_default_size(
        GTK_WINDOW(dialog),
        380,
        160);

    GtkWidget *box = gtk_box_new(
        GTK_ORIENTATION_VERTICAL,
        8);

    gtk_widget_set_margin_start(box, 10);
    gtk_widget_set_margin_end(box, 10);
    gtk_widget_set_margin_top(box, 10);
    gtk_widget_set_margin_bottom(box, 10);

    GtkWidget *entry = gtk_entry_new();

    gtk_entry_set_placeholder_text(
        GTK_ENTRY(entry),
        "Enter text to find...");

    GtkWidget *case_check = gtk_check_button_new_with_label("Match case");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(case_check), search_case_sensitive);
    GtkWidget *button = gtk_button_new_with_label("Find Next");

    g_object_set_data(G_OBJECT(dialog), "search-entry", entry);
    g_object_set_data(G_OBJECT(dialog), "case-check", case_check);

    g_signal_connect(
        button,
        "clicked",
        G_CALLBACK(find_button_clicked),
        dialog);

    gtk_box_append(GTK_BOX(box), entry);
    gtk_box_append(GTK_BOX(box), case_check);
    gtk_box_append(GTK_BOX(box), button);

    gtk_window_set_child(GTK_WINDOW(dialog), box);
    gtk_window_present(GTK_WINDOW(dialog));
}

static void replace_all(
    const char *search,
    const char *replacement)
{
    if (search == NULL || *search == '\0')
        return;

    GtkTextBuffer *buffer = get_buffer();
    GtkTextIter start, match_start, match_end;
    gboolean replaced = FALSE;

    /* All replacements are one user action and therefore one undo step. */
    gtk_text_buffer_begin_user_action(buffer);

    gtk_text_buffer_get_start_iter(buffer, &start);

    while (gtk_text_iter_forward_search(
        &start,
        search,
        search_case_sensitive ? 0 : GTK_TEXT_SEARCH_CASE_INSENSITIVE,
        &match_start,
        &match_end,
        NULL))
    {
        int offset = gtk_text_iter_get_offset(&match_start);

        gtk_text_buffer_delete(
            buffer,
            &match_start,
            &match_end);

        gtk_text_buffer_get_iter_at_offset(
            buffer,
            &match_start,
            offset);

        gtk_text_buffer_insert(
            buffer,
            &match_start,
            replacement,
            -1);

        gtk_text_buffer_get_iter_at_offset(
            buffer,
            &start,
            offset + (int)g_utf8_strlen(replacement, -1));

        replaced = TRUE;
    }

    gtk_text_buffer_end_user_action(buffer);

    if (replaced)
        message("Replace all completed");
}

static void replace_current(const char *query, const char *replacement)
{
    if (query == NULL || *query == '\0' || replacement == NULL)
        return;

    GtkTextBuffer *buffer = get_buffer();
    GtkTextIter start, match_start, match_end;
    gtk_text_buffer_get_iter_at_mark(buffer, &start,
                                     gtk_text_buffer_get_insert(buffer));
    gboolean found = gtk_text_iter_forward_search(&start, query,
        search_case_sensitive ? 0 : GTK_TEXT_SEARCH_CASE_INSENSITIVE,
        &match_start, &match_end, NULL);
    if (!found)
    {
        gtk_text_buffer_get_start_iter(buffer, &start);
        found = gtk_text_iter_forward_search(&start, query,
            search_case_sensitive ? 0 : GTK_TEXT_SEARCH_CASE_INSENSITIVE,
            &match_start, &match_end, NULL);
    }
    if (!found)
    {
        message("Text not found");
        return;
    }

    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &match_start, &match_end);
    gtk_text_buffer_insert(buffer, &match_start, replacement, -1);
    gtk_text_buffer_end_user_action(buffer);
    gtk_text_buffer_place_cursor(buffer, &match_start);
    message("One occurrence replaced");
}

static void replace_button_clicked(
    GtkWidget *widget,
    gpointer data)
{
    (void)widget;

    GtkWidget *dialog = GTK_WIDGET(data);

    GtkWidget *search_entry = g_object_get_data(
        G_OBJECT(dialog),
        "search-entry");

    GtkWidget *replace_entry = g_object_get_data(
        G_OBJECT(dialog),
        "replace-entry");

    const char *search = gtk_editable_get_text(
        GTK_EDITABLE(search_entry));

    const char *replacement = gtk_editable_get_text(GTK_EDITABLE(replace_entry));
    GtkWidget *case_check = g_object_get_data(G_OBJECT(dialog), "case-check");
    search_case_sensitive = gtk_check_button_get_active(GTK_CHECK_BUTTON(case_check));

    if (g_object_get_data(G_OBJECT(widget), "replace-one") != NULL)
        replace_current(search, replacement);
    else
        replace_all(search, replacement);
}

static void replace_text(GtkWidget *widget, gpointer data)
{
    (void)widget;

    GtkWidget *dialog = gtk_window_new();

    gtk_window_set_title(GTK_WINDOW(dialog), "Replace");

    gtk_window_set_transient_for(
        GTK_WINDOW(dialog),
        GTK_WINDOW(data));

    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);

    gtk_window_set_default_size(
        GTK_WINDOW(dialog),
        380,
        220);

    GtkWidget *box = gtk_box_new(
        GTK_ORIENTATION_VERTICAL,
        8);

    gtk_widget_set_margin_start(box, 10);
    gtk_widget_set_margin_end(box, 10);
    gtk_widget_set_margin_top(box, 10);
    gtk_widget_set_margin_bottom(box, 10);

    GtkWidget *search_entry = gtk_entry_new();

    gtk_entry_set_placeholder_text(
        GTK_ENTRY(search_entry),
        "Find text...");

    GtkWidget *replace_entry = gtk_entry_new();

    gtk_entry_set_placeholder_text(
        GTK_ENTRY(replace_entry),
        "Replace with...");

    GtkWidget *case_check = gtk_check_button_new_with_label("Match case");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(case_check), search_case_sensitive);
    GtkWidget *replace_one_button = gtk_button_new_with_label("Replace Next");
    GtkWidget *button = gtk_button_new_with_label("Replace All");

    g_object_set_data(
        G_OBJECT(dialog),
        "search-entry",
        search_entry);

    g_object_set_data(G_OBJECT(dialog), "replace-entry", replace_entry);
    g_object_set_data(G_OBJECT(dialog), "case-check", case_check);

    g_signal_connect(replace_one_button, "clicked",
        G_CALLBACK(replace_button_clicked), dialog);
    g_object_set_data(G_OBJECT(replace_one_button), "replace-one", GINT_TO_POINTER(1));
    g_signal_connect(button, "clicked", G_CALLBACK(replace_button_clicked), dialog);

    gtk_box_append(GTK_BOX(box), search_entry);
    gtk_box_append(GTK_BOX(box), replace_entry);
    gtk_box_append(GTK_BOX(box), case_check);
    gtk_box_append(GTK_BOX(box), replace_one_button);
    gtk_box_append(GTK_BOX(box), button);

    gtk_window_set_child(GTK_WINDOW(dialog), box);
    gtk_window_present(GTK_WINDOW(dialog));
}

/* =========================================
   DISPLAY MENU
   ========================================= */

static void set_menu_theme(gboolean dark)
{
    if (menu_popovers != NULL)
    {
        for (guint i = 0; i < menu_popovers->len; i++)
        {
            GtkWidget *popover = g_ptr_array_index(
                menu_popovers,
                i);

            if (dark)
            {
                gtk_widget_add_css_class(
                    popover,
                    "editor-dark-popover");

                gtk_widget_remove_css_class(
                    popover,
                    "editor-white-popover");
            }
            else
            {
                gtk_widget_remove_css_class(
                    popover,
                    "editor-dark-popover");

                gtk_widget_add_css_class(
                    popover,
                    "editor-white-popover");
            }
        }
    }

    if (menu_item_buttons != NULL)
    {
        for (guint i = 0; i < menu_item_buttons->len; i++)
        {
            GtkWidget *button = g_ptr_array_index(
                menu_item_buttons,
                i);

            if (dark)
            {
                gtk_widget_add_css_class(
                    button,
                    "editor-menu-item-dark");

                gtk_widget_remove_css_class(
                    button,
                    "editor-menu-item-white");
            }
            else
            {
                gtk_widget_remove_css_class(
                    button,
                    "editor-menu-item-dark");

                gtk_widget_add_css_class(
                    button,
                    "editor-menu-item-white");
            }
        }
    }

    if (menu_item_labels != NULL)
    {
        for (guint i = 0; i < menu_item_labels->len; i++)
        {
            GtkWidget *label = g_ptr_array_index(
                menu_item_labels,
                i);

            if (dark)
            {
                gtk_widget_add_css_class(
                    label,
                    "editor-menu-label-dark");

                gtk_widget_remove_css_class(
                    label,
                    "editor-menu-label-white");
            }
            else
            {
                gtk_widget_remove_css_class(
                    label,
                    "editor-menu-label-dark");

                gtk_widget_add_css_class(
                    label,
                    "editor-menu-label-white");
            }
        }
    }
}

/* Apply the editor's own theme instead of inheriting Ubuntu's theme. */
static void apply_editor_theme(gboolean dark)
{
    if (main_window == NULL)
        return;

    gtk_widget_remove_css_class(main_window, "dark-mode");
    gtk_widget_remove_css_class(main_window, "white-mode");

    if (dark)
        gtk_widget_add_css_class(main_window, "dark-mode");
    else
        gtk_widget_add_css_class(main_window, "white-mode");

    if (text_view != NULL)
    {
        gtk_widget_remove_css_class(
            text_view,
            "editor-text-dark");

        gtk_widget_remove_css_class(
            text_view,
            "editor-text-white");

        if (dark)
            gtk_widget_add_css_class(
                text_view,
                "editor-text-dark");
        else
            gtk_widget_add_css_class(
                text_view,
                "editor-text-white");
    }

    set_menu_theme(dark);
}

/* DARK MODE */

static void dark_mode(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    apply_editor_theme(TRUE);
}

/* WHITE MODE */

static void white_mode(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;

    apply_editor_theme(FALSE);
}

/* =========================================
   CSS THEME
   ========================================= */

static void setup_themes(void)
{
    static gboolean themes_initialized = FALSE;

    if (themes_initialized)
        return;

    GdkDisplay *display = gdk_display_get_default();

    if (display == NULL)
        return;

    const char *css =
        /* WHITE MODE */
        "window.white-mode * {"
        " color: #202124;"
        "}"
        "window.white-mode,"
        "window.white-mode box,"
        "window.white-mode scrolledwindow,"
        "window.white-mode textview,"
        "window.white-mode textview.view,"
        "window.white-mode textview text,"
        "window.white-mode textview.view text {"
        " background-color: #ffffff;"
        " color: #202124;"
        "}"
        "window.white-mode button,"
        "window.white-mode entry {"
        " background-color: #f1f3f4;"
        " color: #202124;"
        "}"
        "window.white-mode menubutton,"
        "window.white-mode menubutton label {"
        " color: #202124;"
        "}"
        ".editor-white-popover,"
        ".editor-white-popover contents,"
        ".editor-white-popover box {"
        " background-color: #ffffff;"
        " color: #202124;"
        "}"
        ".editor-white-popover button,"
        "button.editor-menu-item-white {"
        " background-color: #f1f3f4;"
        " color: #202124;"
        " border: 1px solid #dadce0;"
        "}"
        ".editor-white-popover button label,"
        ".editor-white-popover label,"
        "button.editor-menu-item-white label {"
        " color: #202124;"
        "}"
        ".editor-white-popover button:hover,"
        "button.editor-menu-item-white:hover {"
        " background-color: #e8eaed;"
        " color: #202124;"
        "}"

        /* DARK MODE */
        "window.dark-mode * {"
        " color: #f1f3f4;"
        "}"
        "window.dark-mode,"
        "window.dark-mode box,"
        "window.dark-mode scrolledwindow,"
        "window.dark-mode textview,"
        "window.dark-mode textview.view,"
        "window.dark-mode textview text,"
        "window.dark-mode textview.view text {"
        " background-color: #202124;"
        " color: #f1f3f4;"
        "}"
        "textview.editor-text-dark,"
        "textview.editor-text-dark text,"
        "textview.editor-text-dark.view,"
        "textview.editor-text-dark.view text {"
        " background-color: #202124;"
        " color: #ffffff;"
        " caret-color: #ffffff;"
        "}"
        "textview.editor-text-white,"
        "textview.editor-text-white text,"
        "textview.editor-text-white.view,"
        "textview.editor-text-white.view text {"
        " background-color: #ffffff;"
        " color: #202124;"
        " caret-color: #202124;"
        "}"
        "textview.editor-text-dark selection {"
        " background-color: #5f6368;"
        " color: #ffffff;"
        "}"
        "textview.editor-text-white selection {"
        " background-color: #cfe2ff;"
        " color: #202124;"
        "}"
        "window.dark-mode button,"
        "window.dark-mode entry {"
        " background-color: #303134;"
        " color: #ffffff;"
        "}"
        "window.dark-mode menubutton,"
        "window.dark-mode menubutton label {"
        " color: #ffffff;"
        "}"
        "window.dark-mode menubutton button,"
        "window.dark-mode menubutton button label,"
        "window.dark-mode menubar label {"
        " color: #ffffff;"
        "}"

        /* POPOVERS */
        ".editor-white-popover,"
        ".editor-white-popover contents,"
        ".editor-white-popover > contents {"
        " background-color: #ffffff;"
        " color: #202124;"
        "}"
        ".editor-dark-popover,"
        ".editor-dark-popover contents,"
        ".editor-dark-popover > contents {"
        " background-color: #303134;"
        " color: #ffffff;"
        "}"

        /* MENU BUTTONS */
        "button.editor-menu-item-white,"
        ".editor-white-popover button {"
        " background-color: #f1f3f4;"
        " background-image: none;"
        " color: #202124;"
        " border: 1px solid #dadce0;"
        " box-shadow: none;"
        "}"
        "button.editor-menu-item-dark,"
        ".editor-dark-popover button {"
        " background-color: #303134;"
        " background-image: none;"
        " color: #ffffff;"
        " border: 1px solid #5f6368;"
        " box-shadow: none;"
        "}"

        "window.white-mode drawingarea { background-color: #f1f3f4; }"
        "window.dark-mode drawingarea { background-color: #303134; }"
        "window.white-mode label { color: #202124; }"
        "window.dark-mode label { color: #f1f3f4; }"
        "window.white-mode button { color: #202124; }"
        "window.dark-mode button { color: #ffffff; }"

        /* MENU LABELS */
        "label.editor-menu-label-white,"
        ".editor-white-popover label {"
        " color: #202124;"
        "}"
        "label.editor-menu-label-dark,"
        ".editor-dark-popover label {"
        " color: #ffffff;"
        "}"

        /* HOVER */
        "button.editor-menu-item-white:hover,"
        ".editor-white-popover button:hover {"
        " background-color: #e8eaed;"
        " background-image: none;"
        " color: #202124;"
        "}"
        "button.editor-menu-item-dark:hover,"
        ".editor-dark-popover button:hover {"
        " background-color: #45474a;"
        " background-image: none;"
        " color: #ffffff;"
        "}";

    GtkCssProvider *provider = gtk_css_provider_new();

    gtk_css_provider_load_from_data(provider, css, -1);

    gtk_style_context_add_provider_for_display(
        display,
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);

    g_object_unref(provider);

    themes_initialized = TRUE;
}

/* =========================================
   MENU CREATION
   ========================================= */

static void add_menu_item(
    GtkWidget *menu,
    const char *label,
    GCallback callback,
    gpointer data)
{
    GtkWidget *button = gtk_button_new();
    GtkWidget *item_label = gtk_label_new(label);

    gtk_widget_add_css_class(
        button,
        "editor-menu-item-white");

    gtk_widget_add_css_class(
        item_label,
        "editor-menu-label-white");

    if (menu_item_labels == NULL)
        menu_item_labels = g_ptr_array_new();

    g_ptr_array_add(menu_item_labels, item_label);

    gtk_button_set_child(
        GTK_BUTTON(button),
        item_label);

    gtk_widget_set_halign(button, GTK_ALIGN_FILL);

    if (menu_item_buttons == NULL)
        menu_item_buttons = g_ptr_array_new();

    g_ptr_array_add(menu_item_buttons, button);

    g_signal_connect(
        button,
        "clicked",
        callback,
        data);

    gtk_box_append(GTK_BOX(menu), button);
}

static GtkWidget *create_menu(
    GtkWidget *menu_bar,
    const char *label)
{
    GtkWidget *button = gtk_menu_button_new();
    GtkWidget *popover = gtk_popover_new();

    GtkWidget *menu = gtk_box_new(
        GTK_ORIENTATION_VERTICAL,
        2);

    gtk_menu_button_set_label(
        GTK_MENU_BUTTON(button),
        label);

    gtk_widget_set_margin_start(menu, 5);
    gtk_widget_set_margin_end(menu, 5);
    gtk_widget_set_margin_top(menu, 5);
    gtk_widget_set_margin_bottom(menu, 5);

    gtk_popover_set_child(
        GTK_POPOVER(popover),
        menu);

    if (menu_popovers == NULL)
        menu_popovers = g_ptr_array_new();

    g_ptr_array_add(menu_popovers, popover);

    if (main_window != NULL &&
        gtk_widget_has_css_class(main_window, "dark-mode"))
    {
        gtk_widget_add_css_class(
            popover,
            "editor-dark-popover");
    }
    else
    {
        gtk_widget_add_css_class(
            popover,
            "editor-white-popover");
    }

    gtk_menu_button_set_popover(
        GTK_MENU_BUTTON(button),
        popover);

    gtk_box_append(GTK_BOX(menu_bar), button);

    return menu;
}

static GtkWidget *toolbar_button(const char *label, const char *tip,
                                 GCallback callback, gpointer data)
{
    GtkWidget *button = gtk_button_new_with_label(label);
    gtk_widget_set_tooltip_text(button, tip);
    g_signal_connect(button, "clicked", callback, data);
    gtk_widget_set_margin_start(button, 2);
    gtk_widget_set_margin_end(button, 2);
    return button;
}

static void recover_response(GtkDialog *dialog, int response, gpointer data)
{
    (void)data;
    if (response == GTK_RESPONSE_YES && recovery_path != NULL)
    {
        char *contents = NULL;
        gsize length = 0;
        GError *error = NULL;
        if (g_file_get_contents(recovery_path, &contents, &length, &error))
        {
            char *valid = g_utf8_make_valid(contents, (gssize)length);
            set_editor_text(valid);
            E.dirty = 1;
            update_status();
            g_free(valid);
            g_free(contents);
        }
        else if (error != NULL)
        {
            g_warning("Could not restore recovery file: %s", error->message);
            g_clear_error(&error);
        }
    }
    else
        clear_recovery_file();
    gtk_window_destroy(GTK_WINDOW(dialog));
}

static void offer_recovery(void)
{
    if (recovery_path == NULL || !g_file_test(recovery_path, G_FILE_TEST_EXISTS))
        return;
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(main_window),
        GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO,
        "A recovery copy was found. Restore it?");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Choose Yes to restore the autosaved text, or No to discard it.");
    g_signal_connect(dialog, "response", G_CALLBACK(recover_response), NULL);
    gtk_window_present(GTK_WINDOW(dialog));
}

typedef void (*PendingAction)(gpointer data);
typedef struct { PendingAction action; gpointer data; } ConfirmData;

static void confirm_unsaved_response(GtkDialog *dialog, int response, gpointer data)
{
    ConfirmData *pending = data;
    if (response == GTK_RESPONSE_ACCEPT)
    {
        clear_recovery_file();
        if (pending->action != NULL)
            pending->action(pending->data);
    }
    gtk_window_destroy(GTK_WINDOW(dialog));
    g_free(pending);
}

static void confirm_unsaved(GtkWindow *parent, const char *question,
                            PendingAction action, gpointer data)
{
    if (!E.dirty)
    {
        action(data);
        return;
    }
    GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL,
        GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", question);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Unsaved changes will be lost if you continue.");
    gtk_dialog_add_button(GTK_DIALOG(dialog), "Cancel", GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dialog), "Discard Changes", GTK_RESPONSE_ACCEPT);
    ConfirmData *pending = g_new0(ConfirmData, 1);
    pending->action = action;
    pending->data = data;
    g_signal_connect(dialog, "response", G_CALLBACK(confirm_unsaved_response), pending);
    gtk_window_present(GTK_WINDOW(dialog));
}

static void perform_new_document(gpointer data)
{
    (void)data;
    clear_recovery_file();
    reset_current_buffer();
    show_current_core_buffer();
    g_clear_object(&current_file);
    update_title();
    update_status();
}

static void perform_close_document(gpointer data)
{
    perform_new_document(data);
}

static void perform_exit(gpointer data)
{
    (void)data;
    allow_window_close = TRUE;
    gtk_window_close(GTK_WINDOW(main_window));
}

static gboolean on_main_window_close_request(GtkWindow *window, gpointer data)
{
    (void)data;
    if (allow_window_close)
        return FALSE;
    confirm_unsaved(window, "Close MyTextEditor?", perform_exit, NULL);
    return TRUE;
}

/* =========================================
   MAIN WINDOW
   ========================================= */

static void activate(GtkApplication *app, gpointer data)
{
    (void)data;

    setup_themes();

    GtkWidget *main_box;
    GtkWidget *menu_bar;
    GtkWidget *scrolled;
    GtkWidget *editor_row;
    GtkWidget *bottom_bar;

    GtkWidget *file_menu;
    GtkWidget *edit_menu;
    GtkWidget *search_menu;
    GtkWidget *display_menu;

    main_window = gtk_application_window_new(app);

    /* Start in White Mode. */
    gtk_widget_add_css_class(main_window, "white-mode");

    gtk_window_set_title(
        GTK_WINDOW(main_window),
        "MyTextEditor");

    gtk_window_set_default_size(
        GTK_WINDOW(main_window),
        900,
        600);

    main_box = gtk_box_new(
        GTK_ORIENTATION_VERTICAL,
        0);

    menu_bar = gtk_box_new(
        GTK_ORIENTATION_HORIZONTAL,
        5);

    gtk_widget_set_margin_start(menu_bar, 5);
    gtk_widget_set_margin_top(menu_bar, 3);
    gtk_widget_set_margin_bottom(menu_bar, 3);

    /* FILE MENU */

    file_menu = create_menu(menu_bar, "File");

    add_menu_item(
        file_menu,
        "New",
        G_CALLBACK(new_document),
        main_window);

    add_menu_item(
        file_menu,
        "Open",
        G_CALLBACK(open_file),
        main_window);

    add_menu_item(
        file_menu,
        "Save",
        G_CALLBACK(save_file),
        main_window);

    add_menu_item(
        file_menu,
        "Save As",
        G_CALLBACK(save_as_menu),
        main_window);

    add_menu_item(
        file_menu,
        "Rename",
        G_CALLBACK(rename_file),
        main_window);

    add_menu_item(
        file_menu,
        "Close",
        G_CALLBACK(close_document),
        main_window);

    add_menu_item(
        file_menu,
        "Exit",
        G_CALLBACK(exit_editor),
        main_window);

    /* EDIT MENU */

    edit_menu = create_menu(menu_bar, "Edit");

    add_menu_item(
        edit_menu,
        "Cut",
        G_CALLBACK(cut_text),
        NULL);

    add_menu_item(
        edit_menu,
        "Copy",
        G_CALLBACK(copy_text),
        NULL);

    add_menu_item(
        edit_menu,
        "Paste",
        G_CALLBACK(paste_text),
        NULL);

    add_menu_item(
        edit_menu,
        "Undo",
        G_CALLBACK(undo_text),
        NULL);

    add_menu_item(
        edit_menu,
        "Redo",
        G_CALLBACK(redo_text),
        NULL);

    add_menu_item(
        edit_menu,
        "Select All",
        G_CALLBACK(select_all),
        NULL);

    /* SEARCH MENU */

    search_menu = create_menu(menu_bar, "Search");

    add_menu_item(
        search_menu,
        "Find",
        G_CALLBACK(find_text),
        main_window);

    add_menu_item(
        search_menu,
        "Replace",
        G_CALLBACK(replace_text),
        main_window);

    /* DISPLAY MENU */

    display_menu = create_menu(menu_bar, "Display");

    add_menu_item(
        display_menu,
        "Dark Mode",
        G_CALLBACK(dark_mode),
        main_window);

    add_menu_item(
        display_menu,
        "White Mode",
        G_CALLBACK(white_mode),
        main_window);

    gtk_box_append(GTK_BOX(main_box), menu_bar);

    /* TOOLBAR */
    toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_start(toolbar, 6);
    gtk_widget_set_margin_end(toolbar, 6);
    gtk_widget_set_margin_top(toolbar, 4);
    gtk_widget_set_margin_bottom(toolbar, 4);
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("New", "New document (Ctrl+N)", G_CALLBACK(new_document), NULL));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Open", "Open file (Ctrl+O)", G_CALLBACK(open_file), main_window));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Save", "Save file (Ctrl+S)", G_CALLBACK(save_file), main_window));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Undo", "Undo (Ctrl+Z)", G_CALLBACK(undo_text), NULL));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Redo", "Redo (Ctrl+Y)", G_CALLBACK(redo_text), NULL));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Cut", "Cut (Ctrl+X)", G_CALLBACK(cut_text), NULL));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Copy", "Copy (Ctrl+C)", G_CALLBACK(copy_text), NULL));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Paste", "Paste (Ctrl+V)", G_CALLBACK(paste_text), NULL));
    gtk_box_append(GTK_BOX(toolbar), toolbar_button("Find", "Find (Ctrl+F)", G_CALLBACK(find_text), main_window));
    gtk_box_append(GTK_BOX(main_box), toolbar);

    /* TEXT EDITING AREA */

    scrolled = gtk_scrolled_window_new();

    gtk_widget_set_hexpand(scrolled, TRUE);
    gtk_widget_set_vexpand(scrolled, TRUE);

    text_view = gtk_text_view_new();

    gtk_widget_set_tooltip_text(
        text_view,
        "Shortcuts: Ctrl+N New | Ctrl+O Open | Ctrl+S Save | "
        "Ctrl+Shift+S Save As | Ctrl+W Close | Ctrl+Q Exit | "
        "Ctrl+X Cut | Ctrl+C Copy | Ctrl+V Paste | "
        "Ctrl+Z Undo | Ctrl+Y Redo | Ctrl+A Select All | "
        "Ctrl+F Find | Ctrl+H Replace");

    GtkEventController *key_controller = gtk_event_controller_key_new();
    g_signal_connect(
        key_controller,
        "key-pressed",
        G_CALLBACK(on_editor_key_pressed),
        NULL);
    gtk_widget_add_controller(text_view, key_controller);

    gtk_widget_add_css_class(
        text_view,
        "editor-text-white");

    gtk_text_view_set_wrap_mode(
        GTK_TEXT_VIEW(text_view),
        GTK_WRAP_WORD);

    gtk_text_view_set_left_margin(
        GTK_TEXT_VIEW(text_view),
        10);

    gtk_text_view_set_top_margin(
        GTK_TEXT_VIEW(text_view),
        10);

    /* Undo/redo is owned by the shared editor core, not GTK. */
    gtk_text_buffer_set_enable_undo(
        get_buffer(),
        FALSE);

    g_signal_connect(
        get_buffer(),
        "begin-user-action",
        G_CALLBACK(on_begin_user_action),
        NULL);

    g_signal_connect(
        get_buffer(),
        "end-user-action",
        G_CALLBACK(on_end_user_action),
        NULL);

    /* Connect GTK changes to the shared editor core. */
    g_signal_connect(
        get_buffer(),
        "changed",
        G_CALLBACK(on_buffer_changed),
        NULL);

    g_signal_connect(
        get_buffer(),
        "mark-set",
        G_CALLBACK(on_cursor_mark_set),
        NULL);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), text_view);

    editor_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    line_gutter = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(line_gutter), 38);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(line_gutter), draw_line_numbers, NULL, NULL);
    gtk_widget_set_vexpand(line_gutter, TRUE);
    gtk_box_append(GTK_BOX(editor_row), line_gutter);
    gtk_box_append(GTK_BOX(editor_row), scrolled);
    gtk_widget_set_vexpand(editor_row, TRUE);
    gtk_box_append(GTK_BOX(main_box), editor_row);

    /* STATUS BAR */
    bottom_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_margin_start(bottom_bar, 10);
    gtk_widget_set_margin_end(bottom_bar, 10);
    gtk_widget_set_margin_top(bottom_bar, 5);
    gtk_widget_set_margin_bottom(bottom_bar, 5);
    status_label = gtk_label_new("Line: 1   Column: 1   |   Untitled   |   Saved");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0.0f);
    gtk_box_append(GTK_BOX(bottom_bar), status_label);
    gtk_box_append(GTK_BOX(main_box), bottom_bar);

    gtk_window_set_child(GTK_WINDOW(main_window), main_box);
    g_signal_connect(main_window, "close-request", G_CALLBACK(on_main_window_close_request), NULL);

    vertical_adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrolled));
    g_signal_connect(vertical_adjustment, "value-changed", G_CALLBACK(gutter_adjustment_changed), NULL);

    /* Initialize GTK from the shared editor core. */
    set_editor_text("");
    update_status();
    update_gutter();

    if (autosave_source == 0)
        autosave_source = g_timeout_add_seconds(30, autosave_recovery, NULL);

    /* Apply White Mode and show the main window before any recovery dialog. */
    apply_editor_theme(FALSE);
    gtk_window_present(GTK_WINDOW(main_window));
    if (recovery_path != NULL)
        offer_recovery();
}

/* =========================================
   START APPLICATION
   ========================================= */

int gui_run(int argc, char **argv)
{
    /* Initialize the shared editor engine before GTK starts. */
    nfiles = 1;
    current = 0;

    if (!ensure(&E))
    {
        g_printerr("Failed to initialize editor buffer.\n");
        return 1;
    }

    char *state_dir = g_build_filename(g_get_user_state_dir(), "mytexteditor", NULL);
    g_mkdir_with_parents(state_dir, 0700);
    recovery_path = g_build_filename(state_dir, "recovery.txt", NULL);
    g_free(state_dir);

    GtkApplication *app = gtk_application_new(
        "com.mytexteditor.app",
        G_APPLICATION_DEFAULT_FLAGS);

    g_signal_connect(
        app,
        "activate",
        G_CALLBACK(activate),
        NULL);

    int app_status = g_application_run(
        G_APPLICATION(app),
        argc,
        argv);

    g_object_unref(app);

    g_clear_object(&current_file);
    if (autosave_source != 0)
        g_source_remove(autosave_source);
    g_free(recovery_path);
    recovery_path = NULL;

    if (menu_popovers != NULL)
        g_ptr_array_unref(menu_popovers);

    if (menu_item_buttons != NULL)
        g_ptr_array_unref(menu_item_buttons);

    if (menu_item_labels != NULL)
        g_ptr_array_unref(menu_item_labels);

    return app_status;
}


