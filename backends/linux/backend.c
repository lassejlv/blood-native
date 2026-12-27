#if !__has_include(<adwaita.h>)
#error "blood-native needs libadwaita's development files: libadwaita-1-dev on Debian and Ubuntu, libadwaita-devel on Fedora, libadwaita on Arch."
#endif

#include <adwaita.h>
#include <glib-unix.h>
#include <string.h>
#include "backend.h"

#if !ADW_CHECK_VERSION(1, 5, 0)
#error "blood-native needs libadwaita 1.5 or later."
#endif

typedef struct {
    uint32_t kind, id, parent, role, padding;
    gboolean quiet, glass;
    GtkWidget *widget;
    GtkWidget *label; // checkbox: its title
    GtkWidget *pane;  // list: the scrolling frame
    GtkListBox *rows; // list: what's inside the frame
} Node;

static struct {
    GtkWindow *window;
    GtkWidget *header, *content;
    GHashTable *nodes;
    GQueue events;
    GtkCssProvider *css;
    GString *rules;
    guint terminate;
    int width, height;
    gboolean applying; // the core is changing a control, so its signals aren't the user's
    GCancellable *request; // the one that hasn't been answered
    GString *answer;
    uint32_t picking;
    GtkFileFilter *filter; // the files that can be picked, or NULL for all
    char *extension;       // what a name typed without one gets
    GFile *replacing;      // the file the user is asked about
} app;

static Node *node(uint32_t id) { return g_hash_table_lookup(app.nodes, GUINT_TO_POINTER(id)); }

static void emit(uint32_t kind, uint32_t id) {
    if (app.applying) return;
    BNEvent *event = g_new(BNEvent, 1);
    *event = (BNEvent){ kind, id };
    g_queue_push_tail(&app.events, event);
}

static void pressed(GtkWidget *widget, gpointer id) { emit(BN_PRESS, GPOINTER_TO_UINT(id)); }
static void changed(GtkWidget *widget, gpointer id) { emit(BN_CHANGE, GPOINTER_TO_UINT(id)); }
static void submitted(GtkWidget *widget, gpointer id) { emit(BN_SUBMIT, GPOINTER_TO_UINT(id)); }

static gboolean close_requested(GtkWindow *window, gpointer data) {
    emit(BN_QUIT, 0);
    return TRUE;
}

static gboolean quit_shortcut(GtkWidget *widget, GVariant *arguments, gpointer data) {
    emit(BN_QUIT, 0);
    return TRUE;
}

// How a session ends an app when the user logs out.
static gboolean terminated(gpointer data) {
    emit(BN_QUIT, 0);
    return G_SOURCE_CONTINUE;
}

// GTK drops a request to close the window while a file picker is open.
static gboolean surface_event(GdkSurface *surface, GdkEvent *event, gpointer data) {
    if (gdk_event_get_event_type(event) != GDK_DELETE) return FALSE;
    emit(BN_QUIT, 0);
    return TRUE;
}

static void add_shortcut(GtkEventController *shortcuts, guint key) {
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(shortcuts),
        gtk_shortcut_new(gtk_keyval_trigger_new(key, GDK_CONTROL_MASK), gtk_callback_action_new(quit_shortcut, NULL, NULL)));
}

static void add_rule(const char *rule) {
    if (strstr(app.rules->str, rule)) return;
    g_string_append(app.rules, rule);
    gtk_css_provider_load_from_string(app.css, app.rules->str);
}

static void free_node(gpointer data) {
    Node *n = data;
    g_object_unref(n->widget);
    g_free(n);
}

// The desktop groups windows, and finds an app's icon, by the name of its program.
static void name_program(void) {
    if (g_get_prgname()) return;
    char *path = g_file_read_link("/proc/self/exe", NULL);
    if (!path) return;
    char *name = g_path_get_basename(path);
    g_set_prgname(name);
    g_free(name);
    g_free(path);
}

uint32_t bn_open(const uint8_t *title, size_t length, uint32_t width, uint32_t height) {
    name_program();
    if (!gtk_init_check()) return 0;
    adw_init();
    char *name = g_utf8_make_valid((const char *)title, (gssize)length);
    app.nodes = g_hash_table_new_full(NULL, NULL, NULL, free_node);
    g_queue_init(&app.events);
    app.width = (int)width;
    app.height = (int)height;

    app.css = gtk_css_provider_new();
    app.rules = g_string_new("");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(app.css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    add_rule(".bn-list list { background: none; }");
    add_rule(".bn-list row { padding: 6px 12px; }");

    app.window = GTK_WINDOW(adw_window_new());
    gtk_window_set_title(app.window, name);
    g_free(name);
    app.header = adw_header_bar_new();
    app.content = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(app.content), app.header);
    adw_window_set_content(ADW_WINDOW(app.window), app.content);

    // An open alert stops keys on their way up, so catch these on the way down.
    GtkEventController *shortcuts = gtk_shortcut_controller_new();
    gtk_event_controller_set_propagation_phase(shortcuts, GTK_PHASE_CAPTURE);
    add_shortcut(shortcuts, GDK_KEY_q);
    add_shortcut(shortcuts, GDK_KEY_w);
    gtk_widget_add_controller(GTK_WIDGET(app.window), shortcuts);
    // libadwaita's own handler would only close an open alert.
    guint request = g_signal_lookup("close-request", GTK_TYPE_WINDOW);
    gulong handler;
    while ((handler = g_signal_handler_find(app.window, G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_UNBLOCKED, request, 0, NULL, NULL, NULL)))
        g_signal_handler_block(app.window, handler);
    g_signal_connect(app.window, "close-request", G_CALLBACK(close_requested), NULL);
    app.terminate = g_unix_signal_add(SIGTERM, terminated, NULL);
    return 1;
}

static GtkWidget *line(void) {
    GtkWidget *label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    return label;
}

static void make_list(Node *n) {
    n->rows = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(n->rows, GTK_SELECTION_NONE);
    gtk_list_box_set_show_separators(n->rows, TRUE);

    // The frame ends after the last row, and scrolls once the rows need more than the space there is.
    n->pane = gtk_scrolled_window_new();
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(n->pane);
    gtk_scrolled_window_set_child(scroll, GTK_WIDGET(n->rows));
    gtk_scrolled_window_set_policy(scroll, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(scroll, TRUE);
    gtk_widget_add_css_class(n->pane, "card");
    gtk_widget_add_css_class(n->pane, "bn-list");
    gtk_widget_set_overflow(n->pane, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_valign(n->pane, GTK_ALIGN_START);
    gtk_widget_set_visible(n->pane, FALSE);

    n->widget = adw_bin_new();
    adw_bin_set_child(ADW_BIN(n->widget), n->pane);
    gtk_widget_set_size_request(n->widget, 120, 96);
    gtk_widget_set_hexpand(n->widget, TRUE);
    gtk_widget_set_vexpand(n->widget, TRUE);
}

void bn_create(uint32_t id, uint32_t kind) {
    Node *n = g_new0(Node, 1);
    n->id = id;
    n->kind = kind;
    gpointer data = GUINT_TO_POINTER(id);
    switch (kind) {
        case BN_ROW: n->widget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0); break;
        case BN_LABEL: n->widget = line(); break;
        case BN_LIST: make_list(n); break;
        case BN_BUTTON:
            n->widget = gtk_button_new_with_label("");
            g_signal_connect(n->widget, "clicked", G_CALLBACK(pressed), data);
            break;
        case BN_CHECKBOX:
            // GtkCheckButton's own label can't be cut short.
            n->label = line();
            n->widget = gtk_check_button_new();
            gtk_check_button_set_child(GTK_CHECK_BUTTON(n->widget), n->label);
            g_signal_connect(n->widget, "toggled", G_CALLBACK(changed), data);
            break;
        case BN_TEXT_FIELD:
            n->widget = gtk_entry_new();
            gtk_widget_set_hexpand(n->widget, TRUE);
            g_signal_connect(n->widget, "changed", G_CALLBACK(changed), data);
            g_signal_connect(n->widget, "activate", G_CALLBACK(submitted), data);
            break;
        default: n->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0); break;
    }
    g_object_ref_sink(n->widget);
    g_hash_table_insert(app.nodes, data, n);
}

static void set_field(GtkEditable *field, const char *value) {
    int start, end, size = (int)g_utf8_strlen(value, -1);
    gtk_editable_get_selection_bounds(field, &start, &end);
    gtk_editable_set_text(field, value);
    gtk_editable_select_region(field, MIN(start, size), MIN(end, size));
}

void bn_set_text(uint32_t id, uint32_t property, const uint8_t *text, size_t length) {
    Node *n = node(id);
    char *value = g_utf8_make_valid((const char *)text, (gssize)length);
    app.applying = TRUE;
    if (n->kind == BN_TEXT_FIELD && property == BN_TEXT) {
        set_field(GTK_EDITABLE(n->widget), value);
    } else {
        g_strdelimit(value, "\r\n", ' ');
        switch (n->kind) {
            case BN_TEXT_FIELD: gtk_entry_set_placeholder_text(GTK_ENTRY(n->widget), value); break;
            case BN_LABEL: gtk_label_set_text(GTK_LABEL(n->widget), value); break;
            case BN_BUTTON: gtk_button_set_label(GTK_BUTTON(n->widget), value); break;
            case BN_CHECKBOX:
                gtk_label_set_text(GTK_LABEL(n->label), value);
                gtk_accessible_update_property(GTK_ACCESSIBLE(n->widget), GTK_ACCESSIBLE_PROPERTY_LABEL, value, -1);
                break;
        }
    }
    app.applying = FALSE;
    g_free(value);
}

static void style(Node *n, const char *name, gboolean on) {
    if (on) gtk_widget_add_css_class(n->widget, name);
    else gtk_widget_remove_css_class(n->widget, name);
}

static void style_button(Node *n) {
    style(n, "flat", n->quiet);
    style(n, "suggested-action", n->role == 1);
    style(n, "destructive-action", n->role == 2 && !n->quiet);
    style(n, "error", n->role == 2 && n->quiet);
}

// How a control sits in its parent, and whether it wants the space its siblings leave. GTK passes
// that wish on to the rows and columns around it.
static void arrange(Node *n) {
    Node *parent = node(n->parent);
    gboolean stack = n->kind == BN_COLUMN || n->kind == BN_ROW;
    gboolean fills = stack || n->kind == BN_LIST || n->kind == BN_SPACER;
    if (parent && parent->kind == BN_ROW) {
        gtk_widget_set_halign(n->widget, GTK_ALIGN_FILL);
        gtk_widget_set_valign(n->widget, fills && !(n->kind == BN_ROW && n->glass) ? GTK_ALIGN_FILL : GTK_ALIGN_CENTER);
    } else {
        gtk_widget_set_halign(n->widget, fills || n->kind == BN_TEXT_FIELD ? GTK_ALIGN_FILL : GTK_ALIGN_START);
        gtk_widget_set_valign(n->widget, GTK_ALIGN_FILL);
    }
    if (n->kind == BN_SPACER) {
        gtk_widget_set_hexpand(n->widget, parent && parent->kind == BN_ROW);
        gtk_widget_set_vexpand(n->widget, parent && parent->kind == BN_COLUMN);
    }
    // GTK has no translucent material, so a glass pane is a solid card. The window stays solid.
    if (stack) style(n, "card", n->glass && parent);
}

static void set_padding(Node *n, uint32_t padding) {
    char *old = g_strdup_printf("bn-padding-%u", n->padding), *new = g_strdup_printf("bn-padding-%u", padding);
    char *rule = g_strdup_printf(".%s { padding: %upx; }", new, padding);
    add_rule(rule);
    style(n, old, FALSE);
    style(n, new, TRUE);
    n->padding = padding;
    g_free(old);
    g_free(new);
    g_free(rule);
}

void bn_set_number(uint32_t id, uint32_t property, uint32_t value) {
    Node *n = node(id);
    app.applying = TRUE;
    switch (property) {
        case BN_ENABLED: gtk_widget_set_sensitive(n->widget, value != 0); break;
        case BN_CHECKED: gtk_check_button_set_active(GTK_CHECK_BUTTON(n->widget), value != 0); break;
        case BN_ROLE:
            n->role = value;
            style_button(n);
            if (value == 1) gtk_window_set_default_widget(app.window, n->widget);
            else if (gtk_window_get_default_widget(app.window) == n->widget) gtk_window_set_default_widget(app.window, NULL);
            break;
        case BN_QUIET:
            n->quiet = value != 0;
            style_button(n);
            break;
        case BN_GLASS:
            n->glass = value != 0;
            if (n->parent) arrange(n);
            break;
        case BN_SPACING: gtk_box_set_spacing(GTK_BOX(n->widget), (int)value); break;
        case BN_PADDING: set_padding(n, value); break;
        case BN_LOOK:
            style(n, "title-2", value == 1);
            style(n, "caption", value == 2);
            style(n, "dim-label", value == 2);
            break;
    }
    app.applying = FALSE;
}

static void insert_row(Node *list, GtkWidget *widget, uint32_t index) {
    GtkWidget *row = gtk_widget_get_ancestor(widget, GTK_TYPE_LIST_BOX_ROW);
    GtkWidget *focus = gtk_window_get_focus(app.window);
    if (row) {
        // GtkListBox can't move a row, and taking it out drops the focus.
        if (focus && !gtk_widget_is_ancestor(focus, row)) focus = NULL;
        g_object_ref(row);
        gtk_list_box_remove(list->rows, row);
        gtk_list_box_insert(list->rows, row, (int)index);
        g_object_unref(row);
        if (GTK_IS_TEXT(focus)) gtk_text_grab_focus_without_selecting(GTK_TEXT(focus));
        else if (focus) gtk_widget_grab_focus(focus);
        return;
    }
    row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_widget_set_focusable(row, FALSE);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), widget);
    gtk_list_box_insert(list->rows, row, (int)index);
    gtk_widget_set_visible(list->pane, TRUE);
}

static void insert_child(GtkBox *box, GtkWidget *widget, uint32_t index) {
    GtkWidget *before = NULL, *child = gtk_widget_get_first_child(GTK_WIDGET(box));
    for (; child && index; child = gtk_widget_get_next_sibling(child)) {
        if (child == widget) continue;
        before = child;
        index--;
    }
    if (gtk_widget_get_parent(widget)) gtk_box_reorder_child_after(box, widget, before);
    else gtk_box_insert_child_after(box, widget, before);
}

void bn_place(uint32_t parent, uint32_t id, uint32_t index) {
    Node *n = node(id), *container = node(parent);
    n->parent = parent;
    arrange(n);
    if (!container) adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(app.content), n->widget);
    else if (container->kind == BN_LIST) insert_row(container, n->widget, index);
    else insert_child(GTK_BOX(container->widget), n->widget, index);
}

void bn_remove(uint32_t id) {
    Node *n = node(id), *parent = node(n->parent);
    if (parent && parent->kind == BN_LIST) {
        gtk_list_box_remove(parent->rows, gtk_widget_get_ancestor(n->widget, GTK_TYPE_LIST_BOX_ROW));
        gtk_widget_set_visible(parent->pane, gtk_list_box_get_row_at_index(parent->rows, 0) != NULL);
    } else if (parent) {
        gtk_box_remove(GTK_BOX(parent->widget), n->widget);
    }
    g_hash_table_remove(app.nodes, GUINT_TO_POINTER(id));
}

static GtkWidget *first_field(GtkWidget *widget) {
    if (GTK_IS_ENTRY(widget) && gtk_widget_get_sensitive(widget)) return widget;
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *found = first_field(child);
        if (found) return found;
    }
    return NULL;
}

static void focus(GtkWidget *widget) {
    // Focusing a field the usual way would select its text.
    if (GTK_IS_ENTRY(widget)) gtk_entry_grab_focus_without_selecting(GTK_ENTRY(widget));
    else gtk_widget_grab_focus(widget);
}

void bn_show(void) {
    // The title bar is part of the window here, so add its height to the size the app asked for.
    int bar;
    gtk_widget_measure(app.header, GTK_ORIENTATION_VERTICAL, -1, NULL, &bar, NULL, NULL);
    gtk_window_set_default_size(app.window, app.width, app.height + bar);
    GtkWidget *field = first_field(app.content);
    if (field) focus(field);
    gtk_window_present(app.window);
    g_signal_connect(gtk_native_get_surface(GTK_NATIVE(app.window)), "event", G_CALLBACK(surface_event), NULL);
}

void bn_focus(uint32_t id) { focus(node(id)->widget); }

void bn_wait(BNEvent *event) {
    while (g_queue_is_empty(&app.events)) g_main_context_iteration(NULL, TRUE);
    BNEvent *oldest = g_queue_pop_head(&app.events);
    *event = *oldest;
    g_free(oldest);
}

size_t bn_read_text(uint32_t id, uint8_t *buffer, size_t capacity) {
    const char *text = gtk_editable_get_text(GTK_EDITABLE(node(id)->widget));
    size_t length = strlen(text);
    if (length && length <= capacity) memcpy(buffer, text, length);
    return length;
}

uint32_t bn_read_checked(uint32_t id) {
    return gtk_check_button_get_active(GTK_CHECK_BUTTON(node(id)->widget));
}

static void clipboard_stored(GObject *clipboard, GAsyncResult *result, gpointer waiting) {
    gdk_clipboard_store_finish(GDK_CLIPBOARD(clipboard), result, NULL);
    *(gboolean *)waiting = FALSE;
}

// On X11 the clipboard's text belongs to the app, and is lost with it unless a clipboard manager takes over.
static void keep_clipboard(void) {
    static gboolean waiting;
    GdkClipboard *clipboard = gdk_display_get_clipboard(gdk_display_get_default());
    if (!gdk_clipboard_is_local(clipboard)) return;
    waiting = TRUE;
    gdk_clipboard_store_async(clipboard, G_PRIORITY_HIGH, NULL, clipboard_stored, &waiting);
    gint64 end = g_get_monotonic_time() + G_USEC_PER_SEC;
    while (waiting && g_get_monotonic_time() < end) {
        if (!g_main_context_iteration(NULL, FALSE)) g_usleep(1000);
    }
}

void bn_close(void) {
    app.applying = TRUE;
    g_source_remove(app.terminate);
    if (app.request) {
        GCancellable *request = g_steal_pointer(&app.request);
        g_cancellable_cancel(request);
        g_object_unref(request);
    }
    gtk_window_destroy(app.window);
    keep_clipboard();
    if (app.answer) g_string_free(app.answer, TRUE);
    g_clear_object(&app.filter);
    g_clear_object(&app.replacing);
    g_free(app.extension);
    g_hash_table_destroy(app.nodes);
    g_queue_clear_full(&app.events, g_free);
    gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(app.css));
    g_object_unref(app.css);
    g_string_free(app.rules, TRUE);
    gdk_display_flush(gdk_display_get_default());
    memset(&app, 0, sizeof app);
}

// Each request has its own GCancellable, which its callbacks hold on to. A callback whose request isn't
// the open one is late: the request has been answered, or the app has quit.
static GCancellable *begin(void) {
    if (app.answer) g_string_free(app.answer, TRUE);
    app.answer = NULL;
    app.request = g_cancellable_new();
    return app.request;
}

static void finish(GCancellable *request, uint32_t number) {
    if (request != app.request) return;
    g_clear_object(&app.request);
    emit(BN_ANSWER, number);
}

static void show_alert(AdwDialog *alert, GCallback response) {
    g_signal_connect_data(alert, "response", response, g_object_ref(app.request), (GClosureNotify)(void (*)(void))g_object_unref, 0);
    // With one button, libadwaita leaves the focus on the text, where Return does nothing.
    adw_dialog_set_focus(alert, adw_dialog_get_default_widget(alert));
    adw_dialog_present(alert, GTK_WIDGET(app.window));
}

static void alert_answered(AdwAlertDialog *alert, const char *response, gpointer request) {
    finish(request, (uint32_t)g_ascii_strtoull(response, NULL, 10));
}

static void add_choice(AdwAlertDialog *alert, size_t number, const char *title, uint32_t role) {
    char *id = g_strdup_printf("%zu", number);
    // An underscore would underline the letter after it.
    GString *label = g_string_new(title);
    g_string_replace(label, "_", "__", 0);
    adw_alert_dialog_add_response(alert, id, label->str);
    if (role == 1) adw_alert_dialog_set_default_response(alert, id);
    if (role == 1 && number) adw_alert_dialog_set_response_appearance(alert, id, ADW_RESPONSE_SUGGESTED);
    if (role == 2) adw_alert_dialog_set_response_appearance(alert, id, ADW_RESPONSE_DESTRUCTIVE);
    g_string_free(label, TRUE);
    g_free(id);
}

// GNOME's alerts have no icons, so all styles look the same.
void bn_alert(uint32_t style, const uint8_t *title, size_t title_length, const uint8_t *message, size_t message_length,
              const uint8_t *labels, size_t labels_length, const uint32_t *roles, size_t count) {
    begin();
    char *heading = g_utf8_make_valid((const char *)title, (gssize)title_length);
    char *body = g_utf8_make_valid((const char *)message, (gssize)message_length);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, body));
    const char **titles = g_new(const char *, count);
    const char *next = (const char *)labels;
    size_t primary = 0;
    for (size_t i = 0; i < count; i++) {
        titles[i] = next;
        next += strlen(next) + 1;
        if (roles[i] == 1) primary = i;
    }
    // Cancel comes first and the button for Return last.
    add_choice(alert, 0, titles[0], roles[0]);
    for (size_t i = count - 1; i > 0; i--) {
        if (i != primary) add_choice(alert, i, titles[i], roles[i]);
    }
    if (primary) add_choice(alert, primary, titles[primary], roles[primary]);
    adw_alert_dialog_set_close_response(alert, "0");
    show_alert(ADW_DIALOG(alert), G_CALLBACK(alert_answered));
    g_free(titles);
    g_free(heading);
    g_free(body);
}

static void picked(GObject *source, GAsyncResult *result, gpointer request);

// Starts at `file` when there is one, and suggests its name when saving.
static void show_picker(GFile *file, const char *name) {
    GtkFileDialog *dialog = gtk_file_dialog_new();
    if (app.filter) {
        GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
        g_list_store_append(filters, app.filter);
        gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
        g_object_unref(filters);
    }
    if (file) gtk_file_dialog_set_initial_file(dialog, file);
    else if (name && *name) gtk_file_dialog_set_initial_name(dialog, name);
    gpointer request = g_object_ref(app.request);
    switch (app.picking) {
        case BN_PICK_FILES: gtk_file_dialog_open_multiple(dialog, app.window, app.request, picked, request); break;
        case BN_PICK_FOLDER: gtk_file_dialog_select_folder(dialog, app.window, app.request, picked, request); break;
        case BN_PICK_SAVE: gtk_file_dialog_save(dialog, app.window, app.request, picked, request); break;
        default: gtk_file_dialog_open(dialog, app.window, app.request, picked, request); break;
    }
    g_object_unref(dialog);
}

static GListModel *picked_files(GtkFileDialog *dialog, GAsyncResult *result) {
    GFile *file;
    switch (app.picking) {
        case BN_PICK_FILES: return gtk_file_dialog_open_multiple_finish(dialog, result, NULL);
        case BN_PICK_FOLDER: file = gtk_file_dialog_select_folder_finish(dialog, result, NULL); break;
        case BN_PICK_SAVE: file = gtk_file_dialog_save_finish(dialog, result, NULL); break;
        default: file = gtk_file_dialog_open_finish(dialog, result, NULL); break;
    }
    if (!file) return NULL;
    GListStore *files = g_list_store_new(G_TYPE_FILE);
    g_list_store_append(files, file);
    g_object_unref(file);
    return G_LIST_MODEL(files);
}

static gboolean fits_filter(const char *path) {
    if (!app.filter) return TRUE;
    char *name = g_filename_display_basename(path);
    GFileInfo *info = g_file_info_new();
    g_file_info_set_display_name(info, name);
    gboolean fits = gtk_filter_match(GTK_FILTER(app.filter), info);
    g_object_unref(info);
    g_free(name);
    return fits;
}

// "note.md" has an extension. ".note", "note." and "Meeting 12.30" don't.
static gboolean has_extension(const char *path) {
    const char *name = strrchr(path, '/') + 1, *dot = strrchr(name, '.');
    if (!dot || dot == name || strchr(dot, ' ')) return FALSE;
    while (*++dot) if (!g_ascii_isdigit(*dot)) return TRUE;
    return FALSE;
}

static void finish_with_path(GCancellable *request, const char *path) {
    app.answer = g_string_new(path);
    g_string_append_c(app.answer, '\0');
    finish(request, 1);
}

static void replace_answered(AdwAlertDialog *alert, const char *response, gpointer request) {
    if (request != app.request) return;
    GFile *file = g_steal_pointer(&app.replacing);
    if (g_str_equal(response, "replace")) finish_with_path(request, g_file_peek_path(file));
    else show_picker(file, NULL);
    g_object_unref(file);
}

// The picker asks about the name as it was typed, so ask again about the one with its extension. The words
// are GTK's own, which come translated.
static void ask_to_replace(const char *path) {
    char *name = g_filename_display_basename(path);
    char *question = g_strdup_printf(g_dgettext("gtk40", "A file named “%s” already exists.  Do you want to replace it?"), name);
    AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_alert_dialog_new(question, NULL));
    adw_alert_dialog_add_responses(alert, "cancel", g_dgettext("gtk40", "_Cancel"), "replace", g_dgettext("gtk40", "_Replace"), NULL);
    adw_alert_dialog_set_response_appearance(alert, "replace", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(alert, "cancel");
    adw_alert_dialog_set_close_response(alert, "cancel");
    app.replacing = g_file_new_for_path(path);
    show_alert(ADW_DIALOG(alert), G_CALLBACK(replace_answered));
    g_free(question);
    g_free(name);
}

static void save_picked(GCancellable *request, const char *path) {
    if (fits_filter(path) || has_extension(path)) {
        finish_with_path(request, path);
        return;
    }
    char *full = g_strconcat(path, g_str_has_suffix(path, ".") ? "" : ".", app.extension, NULL);
    if (g_file_test(full, G_FILE_TEST_EXISTS)) ask_to_replace(full);
    else finish_with_path(request, full);
    g_free(full);
}

static void open_picked(GCancellable *request, GListModel *files) {
    GString *paths = g_string_new(NULL);
    for (guint i = 0; i < g_list_model_get_n_items(files); i++) {
        GFile *file = g_list_model_get_item(files, i);
        const char *path = g_file_peek_path(file);
        // The user can type the name of a file that's hidden by the filter, or that isn't there.
        if (path && !(fits_filter(path) && g_file_test(path, G_FILE_TEST_EXISTS))) {
            show_picker(file, NULL);
            g_object_unref(file);
            g_string_free(paths, TRUE);
            return;
        }
        // A file on a server may have no path.
        if (path) g_string_append_len(paths, path, (gssize)strlen(path) + 1);
        g_object_unref(file);
    }
    app.answer = paths;
    finish(request, paths->len > 0);
}

static void picked(GObject *source, GAsyncResult *result, gpointer request) {
    if (request == app.request) {
        GListModel *files = picked_files(GTK_FILE_DIALOG(source), result);
        GFile *first = files ? g_list_model_get_item(files, 0) : NULL;
        const char *path = first ? g_file_peek_path(first) : NULL;
        if (!first) finish(request, 0);
        else if (app.picking != BN_PICK_SAVE) open_picked(request, files);
        else if (path) save_picked(request, path);
        else finish(request, 0);
        g_clear_object(&first);
        g_clear_object(&files);
    }
    g_object_unref(request);
}

void bn_pick(uint32_t kind, const uint8_t *name, size_t name_length, const uint8_t *extensions, size_t extensions_length) {
    begin();
    app.picking = kind;
    g_clear_object(&app.filter);
    g_clear_pointer(&app.extension, g_free);
    if (extensions_length) {
        const char *next = (const char *)extensions, *end = next + extensions_length;
        app.extension = g_strdup(next);
        app.filter = gtk_file_filter_new();
        GString *title = g_string_new(NULL);
        for (; next < end; next += strlen(next) + 1) {
            gtk_file_filter_add_suffix(app.filter, next);
            g_string_append_printf(title, "%s*.%s", title->len ? ", " : "", next);
        }
        gtk_file_filter_set_name(app.filter, title->str);
        g_string_free(title, TRUE);
    }
    char *suggested = g_utf8_make_valid((const char *)name, (gssize)name_length);
    show_picker(NULL, suggested);
    g_free(suggested);
}

void bn_write_clipboard(const uint8_t *text, size_t length) {
    char *value = g_utf8_make_valid((const char *)text, (gssize)length);
    gdk_clipboard_set_text(gdk_display_get_clipboard(gdk_display_get_default()), value);
    g_free(value);
}

static void clipboard_read(GObject *clipboard, GAsyncResult *result, gpointer request) {
    char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(clipboard), result, NULL);
    if (request == app.request) {
        if (text) {
            app.answer = g_string_new(text);
            g_string_replace(app.answer, "\r\n", "\n", 0);
        }
        finish(request, text != NULL);
    }
    g_free(text);
    g_object_unref(request);
}

static gboolean clipboard_timed_out(gpointer request) {
    finish(request, 0);
    g_cancellable_cancel(request);
    return G_SOURCE_REMOVE;
}

void bn_read_clipboard(void) {
    GCancellable *request = begin();
    // The text comes from the app that copied it, which may hang.
    g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, 5, clipboard_timed_out, g_object_ref(request), g_object_unref);
    gdk_clipboard_read_text_async(gdk_display_get_clipboard(gdk_display_get_default()), request, clipboard_read, g_object_ref(request));
}

static void url_launched(GObject *launcher, GAsyncResult *result, gpointer request) {
    finish(request, gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(launcher), result, NULL));
    g_object_unref(request);
}

static void file_launched(GObject *launcher, GAsyncResult *result, gpointer request) {
    finish(request, gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(launcher), result, NULL));
    g_object_unref(request);
}

void bn_launch(uint32_t kind, const uint8_t *target, size_t length) {
    GCancellable *request = begin();
    char *text = g_strndup((const char *)target, length);
    if (kind == BN_LAUNCH_URL) {
        // GTK refuses spaces and letters such as ø. Escape those and leave the rest of the address alone.
        char *url = g_uri_escape_string(text, "%:/?#[]@!$&'()*+,;=", FALSE);
        GtkUriLauncher *launcher = gtk_uri_launcher_new(url);
        gtk_uri_launcher_launch(launcher, app.window, request, url_launched, g_object_ref(request));
        g_object_unref(launcher);
        g_free(url);
    } else if (g_file_test(text, G_FILE_TEST_EXISTS)) {
        GFile *file = g_file_new_for_path(text);
        GtkFileLauncher *launcher = gtk_file_launcher_new(file);
        gtk_file_launcher_launch(launcher, app.window, request, file_launched, g_object_ref(request));
        g_object_unref(launcher);
        g_object_unref(file);
    } else {
        finish(request, 0);
    }
    g_free(text);
}

size_t bn_read_answer(uint8_t *buffer, size_t capacity) {
    size_t length = app.answer ? app.answer->len : 0;
    if (length && length <= capacity) memcpy(buffer, app.answer->str, length);
    return length;
}
