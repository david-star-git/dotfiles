/* window.c : a Files window. Toolbar and path bar on top, tab strip, the
 * folder views, an optional info pane, a status line, and Mac-style sheets
 * for questions. */
#include "fm.h"

#include <string.h>

struct FmWindow
{
    GtkWidget *win;
    GtkWidget *overlay;
    GtkWidget *sidebar;
    GtkWidget *back, *fwd;
    GtkWidget *path_stack, *path_scroll, *path_box, *path_entry;
    GtkWidget *view_btn[3];
    GtkWidget *sort_check[4];
    GtkWidget *asc_check, *folders_check, *hidden_check, *size_scale, *size_row;
    GtkWidget *search_bar, *search_entry, *search_toggle;
    GtkWidget *ops_btn, *ops_pop;
    GtkWidget *tabbar, *tabstrip;
    GtkWidget *tab_stack;
    GtkWidget *info_rev, *info_box;
    GtkWidget *status_left, *status_right;
    GtkWidget *toast;
    GtkWidget *sheet_layer;
    GPtrArray *tabs;
    FmTab *cur;
    gboolean updating;
    guint toast_id;
    GList *ctx_files;
    GList *ctx_infos;
    GFile *ctx_dir;
    guint free_query_gen;
};

static GList *all_windows;

GList *fm_windows(void)
{
    return all_windows;
}

/* servers are not watched for changes: reload their folders after we changed something */
void fm_window_reload_remote(void)
{
    for (GList *l = all_windows; l != NULL; l = l->next)
    {
        FmWindow *w = l->data;

        for (guint i = 0; i < w->tabs->len; i++)
        {
            FmTab *t = g_ptr_array_index(w->tabs, i);
            GFile *d = fm_tab_dir(t);

            if (d != NULL && !fm_dir_monitorable(d))
            {
                fm_tab_reload(t);
            }
        }
    }
}

gboolean fm_window_uses_path(const char *root)
{
    gsize n = strlen(root);

    for (GList *l = all_windows; l != NULL; l = l->next)
    {
        FmWindow *w = l->data;

        for (guint i = 0; i < w->tabs->len; i++)
        {
            FmTab *t = g_ptr_array_index(w->tabs, i);
            GFile *d = fm_tab_dir(t);
            char *p = d != NULL && g_file_is_native(d) ? g_file_get_path(d) : NULL;
            gboolean in = p != NULL && strncmp(p, root, n) == 0 && (p[n] == '/' || p[n] == '\0');

            g_free(p);
            if (in)
            {
                return TRUE;
            }
        }
    }
    return FALSE;
}

GtkWidget *fm_window_overlay(FmWindow *w)
{
    return w->overlay;
}

FmTab *fm_window_current_tab(FmWindow *w)
{
    return w->cur;
}

GtkWindow *fm_window_gtk(FmWindow *w)
{
    return GTK_WINDOW(w->win);
}

/* ---------------------------------------------------------------- toast */
static gboolean toast_hide(gpointer data)
{
    FmWindow *w = data;

    w->toast_id = 0;
    gtk_widget_set_visible(w->toast, FALSE);
    return G_SOURCE_REMOVE;
}

void fm_toast(FmWindow *w, const char *text)
{
    gtk_label_set_text(GTK_LABEL(w->toast), text);
    gtk_widget_set_visible(w->toast, TRUE);
    if (w->toast_id != 0)
    {
        g_source_remove(w->toast_id);
    }
    w->toast_id = g_timeout_add(3200, toast_hide, w);
}

/* ---------------------------------------------------------------- sheet */
typedef struct
{
    FmWindow *w;
    GtkWidget *backdrop;
    GtkWidget *default_btn;
    GtkWidget *entry;
    GtkWidget *check;
    FmSheetCb cb;
    gpointer data;
    guint n_buttons;
    gboolean done;
    GtkWidget *prev_focus;
} Sheet;

static void sheet_finish(Sheet *s, int button)
{
    if (s->done)
    {
        return;
    }
    s->done = TRUE;
    char *text = s->entry != NULL ? g_strdup(gtk_editable_get_text(GTK_EDITABLE(s->entry))) : NULL;
    gboolean checked = s->check != NULL && gtk_check_button_get_active(GTK_CHECK_BUTTON(s->check));
    GtkWidget *back = s->backdrop;
    FmWindow *w = s->w;
    FmSheetCb cb = s->cb;
    gpointer data = s->data;

    gtk_overlay_remove_overlay(GTK_OVERLAY(w->overlay), back);
    if (w->cur != NULL)
    {
        fm_tab_grab_focus(w->cur);
    }
    g_free(s);
    if (cb != NULL)
    {
        cb(button, text, checked, data);
    }
    g_free(text);
}

static void on_sheet_button(GtkButton *b, gpointer data)
{
    Sheet *s = g_object_get_data(G_OBJECT(b), "fm-sheet");
    int idx = GPOINTER_TO_INT(data);

    sheet_finish(s, idx);
}

static void on_sheet_map(GtkWidget *back, gpointer data)
{
    /* focus has to be inside the sheet for Escape/Return to reach it */
    Sheet *s = data;
    GtkWidget *f = s->entry != NULL ? s->entry : s->default_btn;

    if (f != NULL)
    {
        gtk_widget_grab_focus(f);
    }
}

/* Tab inside a sheet or dialog wraps around instead of leaving it */
static gboolean on_trap_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType m, gpointer data)
{
    GtkWidget *card = data;

    if ((keyval != GDK_KEY_Tab && keyval != GDK_KEY_ISO_Left_Tab) || (m & (GDK_CONTROL_MASK | GDK_ALT_MASK)) != 0)
    {
        return FALSE;
    }
    GtkDirectionType dir = (keyval == GDK_KEY_ISO_Left_Tab || (m & GDK_SHIFT_MASK) != 0) ? GTK_DIR_TAB_BACKWARD
                                                                                          : GTK_DIR_TAB_FORWARD;

    if (!gtk_widget_child_focus(card, dir))
    {
        GtkRoot *root = gtk_widget_get_root(card);

        if (root != NULL)
        {
            gtk_window_set_focus(GTK_WINDOW(root), NULL);
        }
        gtk_widget_child_focus(card, dir);
    }
    return TRUE;
}

void fm_trap_focus(GtkWidget *back, GtkWidget *card)
{
    GtkEventController *kc = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
    g_signal_connect(kc, "key-pressed", G_CALLBACK(on_trap_key), card);
    gtk_widget_add_controller(back, kc);
}

static gboolean on_sheet_key(GtkEventControllerKey *c, guint keyval, guint code,
                             GdkModifierType m, gpointer data)
{
    Sheet *s = data;

    if (keyval == GDK_KEY_Escape)
    {
        sheet_finish(s, -1);
        return TRUE;
    }
    if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && s->entry != NULL)
    {
        sheet_finish(s, (int)s->n_buttons - 1);
        return TRUE;
    }
    return FALSE;
}

static void sheet_build(FmWindow *w, const char *title, const char *message, const char *entry_initial,
                        gboolean select_stem, const char *check_label, const char *const *buttons,
                        int destructive, FmSheetCb cb, gpointer data, gboolean secret)
{
    Sheet *s = g_new0(Sheet, 1);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    /* an overlay, not a box: a box would stretch the centered card to the full window width */
    GtkWidget *back = gtk_overlay_new();
    GtkWidget *dim = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    s->w = w;
    s->cb = cb;
    s->data = data;
    s->backdrop = back;
    gtk_widget_add_css_class(dim, "sheet-backdrop");
    gtk_overlay_set_child(GTK_OVERLAY(back), dim);
    gtk_widget_add_css_class(back, "sheet-root");
    gtk_widget_set_halign(back, GTK_ALIGN_FILL);
    gtk_widget_set_valign(back, GTK_ALIGN_FILL);
    gtk_widget_add_css_class(card, "sheet");
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_START);
    gtk_widget_set_margin_top(card, 64);
    gtk_widget_set_size_request(card, 380, -1);

    GtkWidget *t = gtk_label_new(title);

    gtk_widget_add_css_class(t, "sheet-title");
    gtk_label_set_wrap(GTK_LABEL(t), TRUE);
    gtk_box_append(GTK_BOX(card), t);
    if (message != NULL && message[0] != '\0')
    {
        GtkWidget *m = gtk_label_new(message);

        gtk_widget_add_css_class(m, "sheet-msg");
        gtk_label_set_wrap(GTK_LABEL(m), TRUE);
        gtk_label_set_width_chars(GTK_LABEL(m), 46);
        gtk_label_set_max_width_chars(GTK_LABEL(m), 52);
        gtk_label_set_xalign(GTK_LABEL(m), 0.0f);
        gtk_label_set_selectable(GTK_LABEL(m), FALSE);
        gtk_box_append(GTK_BOX(card), m);
    }
    if (entry_initial != NULL)
    {
        s->entry = gtk_entry_new();
        gtk_editable_set_text(GTK_EDITABLE(s->entry), entry_initial);
        gtk_widget_add_css_class(s->entry, "sheet-entry");
        if (secret)
        {
            gtk_entry_set_visibility(GTK_ENTRY(s->entry), FALSE);
            gtk_entry_set_input_purpose(GTK_ENTRY(s->entry), GTK_INPUT_PURPOSE_PASSWORD);
            gtk_entry_set_placeholder_text(GTK_ENTRY(s->entry), "Password");
        }
        gtk_box_append(GTK_BOX(card), s->entry);
    }
    if (check_label != NULL)
    {
        s->check = gtk_check_button_new_with_label(check_label);
        gtk_widget_add_css_class(s->check, "sheet-check");
        gtk_box_append(GTK_BOX(card), s->check);
    }
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    gtk_widget_set_halign(row, GTK_ALIGN_END);
    gtk_widget_set_margin_top(row, 4);
    GtkWidget *default_btn = NULL;

    for (int i = 0; buttons[i] != NULL; i++)
    {
        GtkWidget *b = gtk_button_new_with_label(buttons[i]);

        gtk_widget_add_css_class(b, "sheet-btn");
        s->n_buttons++;
        g_object_set_data(G_OBJECT(b), "fm-sheet", s);
        g_signal_connect(b, "clicked", G_CALLBACK(on_sheet_button), GINT_TO_POINTER(i));
        gtk_box_append(GTK_BOX(row), b);
        default_btn = b;
        if (i == destructive)
        {
            gtk_widget_add_css_class(b, "destructive");
        }
    }
    if (default_btn != NULL)
    {
        gtk_widget_add_css_class(default_btn, "default");
    }
    gtk_box_append(GTK_BOX(card), row);
    gtk_overlay_add_overlay(GTK_OVERLAY(back), card);

    GtkEventController *kc = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
    g_signal_connect(kc, "key-pressed", G_CALLBACK(on_sheet_key), s);
    fm_trap_focus(back, card);
    gtk_widget_add_controller(back, kc);
    s->default_btn = default_btn;
    g_signal_connect(back, "map", G_CALLBACK(on_sheet_map), s);
    gtk_overlay_add_overlay(GTK_OVERLAY(w->overlay), back);
    if (s->entry != NULL)
    {
        gtk_widget_grab_focus(s->entry);
        if (select_stem)
        {
            const char *dot = strrchr(entry_initial, '.');
            int len = (dot != NULL && dot != entry_initial)
                          ? (int)g_utf8_strlen(entry_initial, dot - entry_initial)
                          : (int)g_utf8_strlen(entry_initial, -1);

            gtk_editable_select_region(GTK_EDITABLE(s->entry), 0, len);
        }
        else
        {
            gtk_editable_select_region(GTK_EDITABLE(s->entry), 0, -1);
        }
    }
    else if (default_btn != NULL)
    {
        gtk_widget_grab_focus(default_btn);
    }
}

void fm_sheet(FmWindow *w, const char *title, const char *message, const char *entry_initial,
              gboolean select_stem, const char *check_label, const char *const *buttons,
              int destructive, FmSheetCb cb, gpointer data)
{
    sheet_build(w, title, message, entry_initial, select_stem, check_label, buttons, destructive, cb, data, FALSE);
}

void fm_sheet_password(FmWindow *w, const char *title, const char *message, const char *check_label,
                       const char *const *buttons, int destructive, FmSheetCb cb, gpointer data)
{
    sheet_build(w, title, message, "", FALSE, check_label, buttons, destructive, cb, data, TRUE);
}

/* ------------------------------------------------------------- path bar */
static void on_seg_clicked(GtkButton *b, gpointer data)
{
    FmWindow *w = data;
    GFile *f = g_object_get_data(G_OBJECT(b), "fm-file");

    if (w->cur != NULL && f != NULL)
    {
        fm_tab_load(w->cur, f, TRUE);
    }
}

static void show_path_entry(FmWindow *w)
{
    if (w->cur == NULL || fm_tab_dir(w->cur) == NULL)
    {
        return;
    }
    char *p = fm_file_path_or_uri(fm_tab_dir(w->cur));

    gtk_editable_set_text(GTK_EDITABLE(w->path_entry), p);
    g_free(p);
    gtk_stack_set_visible_child_name(GTK_STACK(w->path_stack), "entry");
    gtk_widget_grab_focus(w->path_entry);
    gtk_editable_select_region(GTK_EDITABLE(w->path_entry), 0, -1);
}

static void hide_path_entry(FmWindow *w)
{
    gtk_stack_set_visible_child_name(GTK_STACK(w->path_stack), "bar");
    if (w->cur != NULL)
    {
        fm_tab_grab_focus(w->cur);
    }
}

static gboolean scroll_path_end(gpointer data)
{
    FmWindow *w = data;
    GtkAdjustment *adj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(w->path_scroll));

    gtk_adjustment_set_value(adj, gtk_adjustment_get_upper(adj));
    return G_SOURCE_REMOVE;
}

static void rebuild_pathbar(FmWindow *w)
{
    fm_clear_children(w->path_box);
    if (w->cur == NULL || fm_tab_dir(w->cur) == NULL)
    {
        return;
    }
    GFile *dir = fm_tab_dir(w->cur);
    GList *chain = fm_arch_path_chain(dir); /* root first; set when inside an archive */
    gboolean in_archive = chain != NULL;
    GFile *home = g_file_new_for_path(g_get_home_dir());
    GFile *f = g_object_ref(dir);

    while (!in_archive && f != NULL)
    {
        chain = g_list_prepend(chain, f);
        if (g_file_equal(f, home))
        {
            f = NULL;
            break;
        }
        GFile *parent = g_file_get_parent(f);

        f = parent;
    }
    g_clear_object(&f);
    g_object_unref(home);

    gboolean first = TRUE;

    for (GList *l = chain; l != NULL; l = l->next)
    {
        GFile *seg = l->data;
        char *label;
        const char *glyph = NULL;
        gboolean is_home = FALSE;
        GFile *h2 = g_file_new_for_path(g_get_home_dir());

        is_home = g_file_equal(seg, h2);
        g_object_unref(h2);
        if (g_object_get_data(G_OBJECT(seg), "fm-label") != NULL)
        {
            label = g_strdup(g_object_get_data(G_OBJECT(seg), "fm-label"));
            glyph = g_object_get_data(G_OBJECT(seg), "fm-glyph");
        }
        else if (is_home)
        {
            label = g_strdup(g_get_user_name());
            glyph = "\U000f02dc";
        }
        else if (g_file_has_uri_scheme(seg, "file") && g_file_get_parent(seg) == NULL)
        {
            label = g_strdup("Computer");
            glyph = "\U000f0322";
        }
        else if (g_file_has_uri_scheme(seg, "trash") && g_file_get_parent(seg) == NULL)
        {
            label = g_strdup("Trash");
            glyph = "\U000f0a79";
        }
        else if (g_file_get_parent(seg) == NULL && (label = fm_server_name_for_root(seg)) != NULL)
        {
            glyph = "\U000f048b";
        }
        else
        {
            label = g_file_get_basename(seg);
            if (label == NULL || label[0] == '\0' || strcmp(label, "/") == 0)
            {
                g_free(label);
                label = g_file_get_uri(seg);
            }
        }
        if (!first)
        {
            gtk_box_append(GTK_BOX(w->path_box), mg_glyph(MG_G_CHEV_RIGHT, "path-sep"));
        }
        GtkWidget *b = gtk_button_new();
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

        if (glyph != NULL)
        {
            gtk_box_append(GTK_BOX(row), mg_glyph(glyph, "path-glyph"));
        }
        gtk_box_append(GTK_BOX(row), gtk_label_new(label));
        gtk_button_set_child(GTK_BUTTON(b), row);
        gtk_widget_add_css_class(b, "seg");
        gtk_widget_set_focusable(b, FALSE);
        if (l->next == NULL)
        {
            gtk_widget_add_css_class(b, "last");
        }
        g_object_set_data_full(G_OBJECT(b), "fm-file", g_object_ref(seg), g_object_unref);
        g_signal_connect(b, "clicked", G_CALLBACK(on_seg_clicked), w);
        gtk_box_append(GTK_BOX(w->path_box), b);
        g_free(label);
        first = FALSE;
    }
    g_list_free_full(chain, g_object_unref);
    g_idle_add(scroll_path_end, w);
}

static void on_path_activate(GtkEntry *e, gpointer data)
{
    FmWindow *w = data;
    const char *text = gtk_editable_get_text(GTK_EDITABLE(e));
    GFile *f = fm_file_from_arg(text);
    GFileInfo *info = g_file_query_info(f, "standard::type,standard::content-type",
                                        G_FILE_QUERY_INFO_NONE, NULL, NULL);

    if (info == NULL)
    {
        fm_toast(w, "No such folder");
    }
    else if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY ||
             fm_info_is_dir(info))
    {
        hide_path_entry(w);
        fm_tab_load(w->cur, f, TRUE);
    }
    else
    {
        hide_path_entry(w);
        fm_window_select_in_dir(w, f);
    }
    g_clear_object(&info);
    g_object_unref(f);
}

static gboolean on_path_key(GtkEventControllerKey *c, guint keyval, guint code,
                            GdkModifierType m, gpointer data)
{
    FmWindow *w = data;

    if (keyval == GDK_KEY_Escape)
    {
        hide_path_entry(w);
        return TRUE;
    }
    if (keyval == GDK_KEY_Tab)
    {
        /* complete the last path component with the common prefix of folders */
        const char *text = gtk_editable_get_text(GTK_EDITABLE(w->path_entry));
        char *expanded = NULL;

        if (text[0] == '~')
        {
            expanded = g_build_filename(g_get_home_dir(), text[1] == '/' ? text + 2 : text + 1, NULL);
        }
        else
        {
            expanded = g_strdup(text);
        }
        char *dirpart = g_str_has_suffix(expanded, "/") ? g_strdup(expanded) : g_path_get_dirname(expanded);
        const char *base = g_str_has_suffix(expanded, "/") ? "" : strrchr(expanded, '/') + 1;
        GDir *d = g_dir_open(dirpart, 0, NULL);
        GString *common = NULL;
        const char *name;

        while (d != NULL && (name = g_dir_read_name(d)) != NULL)
        {
            char *full = g_build_filename(dirpart, name, NULL);

            if (g_str_has_prefix(name, base) && g_file_test(full, G_FILE_TEST_IS_DIR))
            {
                if (common == NULL)
                {
                    common = g_string_new(name);
                }
                else
                {
                    size_t i = 0;

                    while (i < common->len && name[i] != '\0' && common->str[i] == name[i])
                    {
                        i++;
                    }
                    g_string_truncate(common, i);
                }
            }
            g_free(full);
        }
        if (d != NULL)
        {
            g_dir_close(d);
        }
        if (common != NULL && common->len >= strlen(base))
        {
            char *res = g_build_filename(dirpart, common->str, NULL);
            char *shown = g_str_has_prefix(res, g_get_home_dir())
                              ? g_strconcat("~", res + strlen(g_get_home_dir()), NULL)
                              : g_strdup(res);

            gtk_editable_set_text(GTK_EDITABLE(w->path_entry), shown);
            gtk_editable_set_position(GTK_EDITABLE(w->path_entry), -1);
            g_free(shown);
            g_free(res);
        }
        if (common != NULL)
        {
            g_string_free(common, TRUE);
        }
        g_free(dirpart);
        g_free(expanded);
        return TRUE;
    }
    return FALSE;
}

static void on_path_bg_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    FmWindow *w = data;
    GtkWidget *picked = gtk_widget_pick(w->path_scroll, x, y, GTK_PICK_DEFAULT);

    for (GtkWidget *p = picked; p != NULL && p != w->path_scroll; p = gtk_widget_get_parent(p))
    {
        if (GTK_IS_BUTTON(p))
        {
            return;
        }
    }
    show_path_entry(w);
}

/* ------------------------------------------------------------- tab strip */
static void select_tab(FmWindow *w, FmTab *t);
static void close_tab(FmWindow *w, FmTab *t);

static void on_tab_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    FmTab *t = data;
    FmWindow *w = fm_tab_window(t);
    guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
    GtkWidget *box = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    GtkWidget *hit = gtk_widget_pick(box, x, y, GTK_PICK_DEFAULT);

    /* a press on the close button belongs to the button: selecting the tab here
     * would rebuild the strip and destroy the button before it can click */
    for (GtkWidget *p = hit; p != NULL && p != box; p = gtk_widget_get_parent(p))
    {
        if (GTK_IS_BUTTON(p))
        {
            return;
        }
    }
    if (button == GDK_BUTTON_MIDDLE)
    {
        close_tab(w, t);
    }
    else if (button == GDK_BUTTON_PRIMARY)
    {
        select_tab(w, t);
    }
}

static void on_tab_close(GtkButton *b, gpointer data)
{
    FmTab *t = data;

    close_tab(fm_tab_window(t), t);
}

static void rebuild_tabstrip(FmWindow *w)
{
    fm_clear_children(w->tabstrip);
    gtk_widget_set_visible(w->tabbar, w->tabs->len > 1);
    for (guint i = 0; i < w->tabs->len; i++)
    {
        FmTab *t = g_ptr_array_index(w->tabs, i);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char *title = fm_tab_title(t);
        GtkWidget *lab = gtk_label_new(title);
        GtkWidget *close = fm_glyph_button(MG_G_CLOSE, NULL, "tab-close");

        g_free(title);
        gtk_label_set_ellipsize(GTK_LABEL(lab), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(lab), 22);
        gtk_widget_set_hexpand(lab, TRUE);
        gtk_box_append(GTK_BOX(box), lab);
        gtk_box_append(GTK_BOX(box), close);
        gtk_widget_add_css_class(box, "tab");
        if (t == w->cur)
        {
            gtk_widget_add_css_class(box, "active");
        }
        gtk_widget_set_hexpand(box, TRUE);
        gtk_widget_set_size_request(box, 120, -1);
        g_signal_connect(close, "clicked", G_CALLBACK(on_tab_close), t);
        GtkGesture *g = gtk_gesture_click_new();

        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
        g_signal_connect(g, "pressed", G_CALLBACK(on_tab_click), t);
        gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(g));
        gtk_box_append(GTK_BOX(w->tabstrip), box);
    }
}

static void update_nav(FmWindow *w)
{
    gtk_widget_set_sensitive(w->back, w->cur != NULL && fm_tab_can_back(w->cur));
    gtk_widget_set_sensitive(w->fwd, w->cur != NULL && fm_tab_can_forward(w->cur));
}

static void update_free_space(FmWindow *w);

static void update_title(FmWindow *w)
{
    char *t = w->cur != NULL ? fm_tab_title(w->cur) : g_strdup("Files");

    if (fm_admin_mode())
    {
        char *a = g_strdup_printf("Administrator - %s", t);

        g_free(t);
        t = a;
    }
    gtk_window_set_title(GTK_WINDOW(w->win), t);
    g_free(t);
}

static void sync_prefs_widgets(FmWindow *w)
{
    FmPrefs *p = fm_prefs();

    w->updating = TRUE;
    for (int i = 0; i < 3; i++)
    {
        if ((int)p->view == i)
        {
            gtk_widget_add_css_class(w->view_btn[i], "on");
        }
        else
        {
            gtk_widget_remove_css_class(w->view_btn[i], "on");
        }
    }
    gtk_check_button_set_active(GTK_CHECK_BUTTON(w->sort_check[p->sort]), TRUE);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(w->asc_check), p->ascending);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(w->folders_check), p->folders_first);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(w->hidden_check), p->show_hidden);
    gtk_range_set_value(GTK_RANGE(w->size_scale), p->icon_size);
    gtk_widget_set_visible(w->size_row, p->view == FM_VIEW_ICONS);
    gtk_revealer_set_reveal_child(GTK_REVEALER(w->info_rev), p->info_pane);
    w->updating = FALSE;
}

void fm_window_tab_changed(FmWindow *w, FmTab *t)
{
    rebuild_tabstrip(w);
    if (t != w->cur)
    {
        return;
    }
    rebuild_pathbar(w);
    update_nav(w);
    update_title(w);
    fm_sidebar_set_current(w->sidebar, fm_tab_dir(t));
    update_free_space(w);
    gtk_editable_set_text(GTK_EDITABLE(w->search_entry), "");
}

static void select_tab(FmWindow *w, FmTab *t)
{
    w->cur = t;
    gtk_stack_set_visible_child(GTK_STACK(w->tab_stack), fm_tab_widget(t));
    rebuild_tabstrip(w);
    rebuild_pathbar(w);
    update_nav(w);
    update_title(w);
    fm_sidebar_set_current(w->sidebar, fm_tab_dir(t));
    update_free_space(w);
    fm_window_status_refresh(w);
    fm_tab_grab_focus(t);
}

static FmTab *add_tab(FmWindow *w, GFile *dir)
{
    FmTab *t = fm_tab_new(w);

    g_ptr_array_add(w->tabs, t);
    gtk_stack_add_child(GTK_STACK(w->tab_stack), fm_tab_widget(t));
    w->cur = t;
    fm_tab_load(t, dir, TRUE);
    select_tab(w, t);
    return t;
}

static void close_tab(FmWindow *w, FmTab *t)
{
    if (w->tabs->len <= 1)
    {
        gtk_window_close(GTK_WINDOW(w->win));
        return;
    }
    guint idx = 0;

    for (guint i = 0; i < w->tabs->len; i++)
    {
        if (g_ptr_array_index(w->tabs, i) == t)
        {
            idx = i;
        }
    }
    g_ptr_array_remove_index(w->tabs, idx);
    gtk_stack_remove(GTK_STACK(w->tab_stack), fm_tab_widget(t));
    fm_tab_free(t);
    if (w->cur == t)
    {
        FmTab *next = g_ptr_array_index(w->tabs, idx < w->tabs->len ? idx : w->tabs->len - 1);

        select_tab(w, next);
    }
    else
    {
        rebuild_tabstrip(w);
    }
}

static void cycle_tab(FmWindow *w, int dir)
{
    guint n = w->tabs->len;

    if (n < 2)
    {
        return;
    }
    guint idx = 0;

    for (guint i = 0; i < n; i++)
    {
        if (g_ptr_array_index(w->tabs, i) == w->cur)
        {
            idx = i;
        }
    }
    select_tab(w, g_ptr_array_index(w->tabs, (idx + (guint)(dir + (int)n)) % n));
}

void fm_window_open_dir(FmWindow *w, GFile *dir, gboolean new_tab)
{
    if (new_tab || w->cur == NULL)
    {
        add_tab(w, dir);
    }
    else
    {
        fm_tab_load(w->cur, dir, TRUE);
        fm_tab_grab_focus(w->cur);
    }
}

void fm_window_select_in_dir(FmWindow *w, GFile *file)
{
    GFile *parent = g_file_get_parent(file);

    if (parent == NULL)
    {
        return;
    }
    if (w->cur == NULL)
    {
        add_tab(w, parent);
    }
    else if (fm_tab_dir(w->cur) == NULL || !g_file_equal(fm_tab_dir(w->cur), parent))
    {
        fm_tab_load(w->cur, parent, TRUE);
    }
    GList *l = g_list_append(NULL, file);

    fm_tab_select_when_loaded(w->cur, l);
    g_list_free(l);
    g_object_unref(parent);
}

/* --------------------------------------------------------------- status */
static void on_fs_info(GObject *src, GAsyncResult *res, gpointer data)
{
    FmWindow *w = data;
    GFileInfo *info = g_file_query_filesystem_info_finish(G_FILE(src), res, NULL);

    if (info != NULL && g_list_find(all_windows, w) != NULL)
    {
        if (g_file_info_has_attribute(info, "filesystem::free"))
        {
            char *s = fm_format_size((gint64)g_file_info_get_attribute_uint64(info, "filesystem::free"));
            char *t = g_strdup_printf("%s available", s);

            gtk_label_set_text(GTK_LABEL(w->status_right), t);
            g_free(s);
            g_free(t);
        }
        else
        {
            gtk_label_set_text(GTK_LABEL(w->status_right), "");
        }
    }
    g_clear_object(&info);
}

static void update_free_space(FmWindow *w)
{
    if (w->cur == NULL || fm_tab_dir(w->cur) == NULL)
    {
        return;
    }
    g_file_query_filesystem_info_async(fm_tab_dir(w->cur), "filesystem::free", G_PRIORITY_LOW, NULL,
                                       on_fs_info, w);
}

static void update_info_pane(FmWindow *w);
static void prime_ctx(FmWindow *w);
static void cmd_open(gpointer d);

void fm_window_open_selection(FmWindow *w)
{
    prime_ctx(w);
    cmd_open(w);
}

void fm_window_status_refresh(FmWindow *w)
{
    if (w->cur == NULL)
    {
        return;
    }
    guint n = fm_tab_n_items(w->cur);
    GList *sel = fm_tab_selected_infos(w->cur);
    guint ns = g_list_length(sel);
    char *text;

    if (ns == 0)
    {
        text = g_strdup_printf("%u item%s", n, n == 1 ? "" : "s");
    }
    else
    {
        gint64 total = 0;

        for (GList *l = sel; l != NULL; l = l->next)
        {
            if (!fm_info_is_dir(l->data))
            {
                total += g_file_info_get_size(l->data);
            }
        }
        char *sz = fm_format_size(total);

        text = g_strdup_printf("%u of %u selected, %s", ns, n, sz);
        g_free(sz);
    }
    guint nch = 0;
    const char *br = fm_tab_git_branch(w->cur, &nch);

    if (br != NULL)
    {
        char *t2 = nch > 0 ? g_strdup_printf("%s  |  git: %s, %u changed", text, br, nch)
                           : g_strdup_printf("%s  |  git: %s, clean", text, br);

        g_free(text);
        text = t2;
    }
    {
        char *as = fm_tab_dir(w->cur) != NULL ? fm_arch_status(fm_tab_dir(w->cur)) : NULL;

        if (as != NULL)
        {
            char *t3 = g_strdup_printf("%s  |  %s", text, as);

            g_free(text);
            g_free(as);
            text = t3;
        }
    }
    gtk_label_set_text(GTK_LABEL(w->status_left), text);
    g_free(text);
    g_list_free_full(sel, g_object_unref);
}

void fm_window_selection_changed(FmWindow *w, FmTab *t)
{
    if (t != w->cur)
    {
        return;
    }
    fm_window_status_refresh(w);
    update_info_pane(w);
    fm_quicklook_update(w);
}

/* ------------------------------------------------------------ info pane */
#define info_row fm_info_row

void fm_window_refresh_info(FmWindow *w)
{
    update_info_pane(w);
}

static void update_info_pane(FmWindow *w)
{
    if (!fm_prefs()->info_pane || w->cur == NULL)
    {
        return;
    }
    fm_clear_children(w->info_box);
    GList *sel = fm_tab_selected_infos(w->cur);
    guint ns = g_list_length(sel);
    GtkWidget *img = ns == 1 ? NULL : gtk_image_new();

    if (img != NULL)
    {
        gtk_image_set_pixel_size(GTK_IMAGE(img), 112);
        gtk_widget_set_margin_bottom(img, 6);
    }
    if (ns == 1)
    {
        fm_info_single(w, w->info_box, sel->data);
    }
    else if (ns > 1)
    {
        gint64 total = 0;

        gtk_image_set_from_icon_name(GTK_IMAGE(img), "edit-copy");
        gtk_box_append(GTK_BOX(w->info_box), img);
        for (GList *l = sel; l != NULL; l = l->next)
        {
            if (!fm_info_is_dir(l->data))
            {
                total += g_file_info_get_size(l->data);
            }
        }
        char *t = g_strdup_printf("%u items", ns);
        char *sz = fm_format_size(total);
        GtkWidget *name = gtk_label_new(t);

        gtk_widget_add_css_class(name, "info-name");
        gtk_box_append(GTK_BOX(w->info_box), name);
        info_row(w->info_box, "Total size", sz);
        g_free(t);
        g_free(sz);
    }
    else
    {
        GIcon *icon = g_themed_icon_new("folder");

        gtk_image_set_from_gicon(GTK_IMAGE(img), icon);
        g_object_unref(icon);
        gtk_box_append(GTK_BOX(w->info_box), img);
        char *title = fm_tab_title(w->cur);
        GtkWidget *name = gtk_label_new(title);
        char *items = g_strdup_printf("%u", fm_tab_n_items(w->cur));
        char *path = fm_display_path(fm_tab_dir(w->cur));

        gtk_widget_add_css_class(name, "info-name");
        gtk_box_append(GTK_BOX(w->info_box), name);
        info_row(w->info_box, "Items", items);
        info_row(w->info_box, "Where", path);
        g_free(title);
        g_free(items);
        g_free(path);
    }
    g_list_free_full(sel, g_object_unref);
}

/* ----------------------------------------------------------- activation */
static void launch_default(FmWindow *w, GFile *f);

void fm_window_launch_default(FmWindow *w, GFile *f)
{
    launch_default(w, f);
}

static void launch_default(FmWindow *w, GFile *f)
{
    GError *err = NULL;
    GFileInfo *fi = g_file_query_info(f, "standard::content-type", G_FILE_QUERY_INFO_NONE, NULL, NULL);
    const char *ct = fi != NULL ? g_file_info_get_content_type(fi) : NULL;
    GAppInfo *app = ct != NULL ? g_app_info_get_default_for_type(ct, FALSE) : NULL;
    gboolean ok;

    if (app != NULL)
    {
        GList *one = g_list_append(NULL, f);

        ok = fm_launch_app(app, one, &err);
        g_list_free(one);
        g_object_unref(app);
    }
    else
    {
        char *uri = g_file_get_uri(f);

        ok = g_app_info_launch_default_for_uri(uri, NULL, &err);
        g_free(uri);
    }
    if (!ok)
    {
        char *msg = g_strdup_printf("Could not open this file%s%s", err != NULL ? ": " : "",
                                    err != NULL ? err->message : "");

        fm_toast(w, msg);
        g_free(msg);
        g_clear_error(&err);
    }
    g_clear_object(&fi);
}

void fm_window_activate_info(FmWindow *w, FmTab *t, GFileInfo *info, gboolean new_tab)
{
    GFile *f = fm_info_file(info);

    if (f == NULL)
    {
        return;
    }
    if (fm_info_is_dir(info))
    {
        fm_window_open_dir(w, f, new_tab);
    }
    else if (!fm_admin_mode() && fm_arch_activate(w, f, info, new_tab))
    {
        /* archives open as folders; text inside them opens in Neovim, the rest previews */
    }
    else if (fm_admin_mode() && g_file_is_native(f) && fm_file_is_texty(info))
    {
        char *p = g_file_get_path(f);

        mg_spawn("kitty", "-e", "nvim", p, NULL); /* root edits in a terminal, never in a GUI app */
        g_free(p);
    }
    else
    {
        launch_default(w, f);
    }
}

/* ------------------------------------------------------------ context menu */
static void ctx_clear(FmWindow *w)
{
    g_list_free_full(w->ctx_files, g_object_unref);
    g_list_free_full(w->ctx_infos, g_object_unref);
    g_clear_object(&w->ctx_dir);
    w->ctx_files = NULL;
    w->ctx_infos = NULL;
}

static void cmd_open(gpointer d)
{
    FmWindow *w = d;

    for (GList *l = w->ctx_infos; l != NULL; l = l->next)
    {
        fm_window_activate_info(w, w->cur, l->data, FALSE);
    }
}

static void cmd_open_archive(gpointer d)
{
    FmWindow *w = d;

    if (w->ctx_files != NULL)
    {
        fm_arch_open_file(w, w->ctx_files->data, FALSE);
    }
}

static void cmd_open_tab(gpointer d)
{
    FmWindow *w = d;

    for (GList *l = w->ctx_infos; l != NULL; l = l->next)
    {
        if (fm_info_is_dir(l->data))
        {
            fm_window_activate_info(w, w->cur, l->data, TRUE);
        }
    }
}

static void cmd_cut(gpointer d)
{
    FmWindow *w = d;

    fm_ops_copy_to_clipboard(w->ctx_files, TRUE);
    fm_toast(w, "Cut. Paste to move");
}

static void cmd_copy(gpointer d)
{
    FmWindow *w = d;

    fm_ops_copy_to_clipboard(w->ctx_files, FALSE);
}

static void cmd_paste(gpointer d)
{
    FmWindow *w = d;
    GFile *dest = w->ctx_dir != NULL ? w->ctx_dir : fm_tab_dir(w->cur);

    fm_ops_paste(w, dest);
}

static void on_rename_done(int button, const char *text, gboolean checked, gpointer data)
{
    FmWindow *w = data;

    if (button == 1 && text != NULL && text[0] != '\0' && w->ctx_files != NULL)
    {
        fm_ops_rename(w, w->ctx_files->data, text);
    }
}

static void cmd_rename(gpointer d)
{
    FmWindow *w = d;
    static const char *const btns[] = { "Cancel", "Rename", NULL };

    if (w->ctx_infos == NULL)
    {
        return;
    }
    GFileInfo *info = w->ctx_infos->data;

    if (w->cur != NULL && fm_arch_block(w, fm_tab_dir(w->cur)))
    {
        return;
    }
    fm_sheet(w, "Rename", NULL, g_file_info_get_display_name(info), !fm_info_is_dir(info), NULL, btns,
             -1, on_rename_done, w);
}

static void cmd_delete(gpointer d);

static void cmd_trash(gpointer d)
{
    FmWindow *w = d;

    if (fm_admin_mode())
    {
        cmd_delete(w); /* root has no Trash here: ask, then delete for good */
        return;
    }
    fm_ops_trash(w, w->ctx_files);
}

static void on_delete_done(int button, const char *text, gboolean checked, gpointer data)
{
    FmWindow *w = data;

    if (button == 1)
    {
        fm_ops_delete(w, w->ctx_files);
    }
}

static void cmd_delete(gpointer d)
{
    FmWindow *w = d;
    static const char *const btns[] = { "Cancel", "Delete Permanently", NULL };
    char *msg = g_strdup_printf("%u item%s will be deleted immediately. This cannot be undone.",
                                g_list_length(w->ctx_files), g_list_length(w->ctx_files) == 1 ? "" : "s");

    fm_sheet(w, "Delete permanently?", msg, NULL, FALSE, NULL, btns, 1, on_delete_done, w);
    g_free(msg);
}

static void on_new_folder_done(int button, const char *text, gboolean checked, gpointer data)
{
    FmWindow *w = data;

    if (button == 1 && text != NULL && text[0] != '\0' && w->cur != NULL)
    {
        fm_ops_new_folder(w, fm_tab_dir(w->cur), text);
    }
}

static void cmd_new_folder(gpointer d)
{
    FmWindow *w = d;
    static const char *const btns[] = { "Cancel", "Create", NULL };

    if (w->cur != NULL && fm_arch_block(w, fm_tab_dir(w->cur)))
    {
        return;
    }
    fm_sheet(w, "New Folder", NULL, "untitled folder", FALSE, NULL, btns, -1, on_new_folder_done, w);
}

static void on_new_file_done(int button, const char *text, gboolean checked, gpointer data)
{
    FmWindow *w = data;

    if (button == 1 && text != NULL && text[0] != '\0' && w->cur != NULL)
    {
        fm_ops_new_file(w, fm_tab_dir(w->cur), text);
    }
}

static void cmd_new_file(gpointer d)
{
    FmWindow *w = d;
    static const char *const btns[] = { "Cancel", "Create", NULL };

    if (w->cur != NULL && fm_arch_block(w, fm_tab_dir(w->cur)))
    {
        return;
    }
    fm_sheet(w, "New File", NULL, "untitled.txt", TRUE, NULL, btns, -1, on_new_file_done, w);
}

static void cmd_copy_path(gpointer d)
{
    FmWindow *w = d;
    GString *s = g_string_new(NULL);

    for (GList *l = w->ctx_files; l != NULL; l = l->next)
    {
        char *p = fm_file_path_or_uri(l->data);

        g_string_append_printf(s, "%s%s", s->len > 0 ? "\n" : "", p);
        g_free(p);
    }
    gdk_clipboard_set_text(gtk_widget_get_clipboard(w->win), s->str);
    g_string_free(s, TRUE);
    fm_toast(w, "Path copied");
}

static GFile *terminal_dir(FmWindow *w)
{
    if (w->ctx_infos != NULL && w->ctx_files != NULL && w->ctx_files->next == NULL &&
        fm_info_is_dir(w->ctx_infos->data))
    {
        return w->ctx_files->data;
    }
    return fm_tab_dir(w->cur);
}

static void open_terminal(FmWindow *w, gboolean tmux)
{
    GFile *dir = terminal_dir(w);
    char *p = dir != NULL ? g_file_get_path(dir) : NULL;

    if (p == NULL)
    {
        fm_toast(w, "Not a local folder");
        return;
    }
    if (tmux)
    {
        mg_spawn("kitty", "--directory", p, "-e", "tmux", "new-session", "-c", p, NULL);
    }
    else
    {
        mg_spawn("kitty", "--directory", p, NULL);
    }
    g_free(p);
}

static void cmd_admin_here(gpointer d)
{
    FmWindow *w = d;
    GFile *dir = terminal_dir(w);

    fm_admin_open(w, dir);
}

static void cmd_terminal_tmux(gpointer d)
{
    open_terminal(d, TRUE);
}

static void cmd_terminal(gpointer d)
{
    open_terminal(d, FALSE);
}

static void cmd_nvim(gpointer d)
{
    FmWindow *w = d;

    for (GList *l = w->ctx_files; l != NULL; l = l->next)
    {
        char *p = g_file_get_path(l->data);
        GFile *parent = g_file_get_parent(l->data);
        char *dir = parent != NULL ? g_file_get_path(parent) : NULL;

        if (p != NULL && dir != NULL)
        {
            mg_spawn("kitty", "--directory", dir, "-e", "nvim", p, NULL);
        }
        g_free(p);
        g_free(dir);
        g_clear_object(&parent);
    }
}

static void cmd_info(gpointer d)
{
    FmWindow *w = d;
    FmPrefs *p = fm_prefs();

    p->info_pane = !p->info_pane;
    fm_prefs_save();
    gtk_revealer_set_reveal_child(GTK_REVEALER(w->info_rev), p->info_pane);
    sync_prefs_widgets(w);
    update_info_pane(w);
}

static void cmd_add_sidebar(gpointer d)
{
    FmWindow *w = d;

    if (w->ctx_files != NULL)
    {
        fm_sidebar_add_bookmark(w->ctx_files->data);
    }
}

static void cmd_restore(gpointer d)
{
    FmWindow *w = d;

    fm_ops_restore(w, w->ctx_files);
}

static void cmd_empty_trash(gpointer d)
{
    fm_ops_empty_trash(d);
}

static void cmd_toggle_hidden(gpointer d)
{
    FmPrefs *p = fm_prefs();

    p->show_hidden = !p->show_hidden;
    fm_prefs_save();
    fm_window_apply_prefs_all();
}

static void cmd_bulk_rename(gpointer d);
static void cmd_extract(gpointer d);
static void cmd_compress(gpointer d);
static void prime_ctx(FmWindow *w);
static void cmd_meta_show(gpointer d);
static void cmd_meta_strip(gpointer d);

typedef struct
{
    FmWindow *w;
    GAppInfo *app;
} OpenWith;

static void cmd_open_with(gpointer d)
{
    OpenWith *ow = d;
    GError *err = NULL;

    if (!fm_launch_app(ow->app, ow->w->ctx_files, &err))
    {
        fm_toast(ow->w, err != NULL ? err->message : "Could not launch");
        g_clear_error(&err);
    }
}

typedef struct
{
    FmWindow *w;
    GList *files;      /* strong refs, copied when the chooser opened */
    char *content_type;
} OtherReq;

static void on_other_app_chosen(GAppInfo *app, gboolean always, gpointer data)
{
    OtherReq *rq = data;

    if (app != NULL)
    {
        GError *err = NULL;

        if (!fm_launch_app(app, rq->files, &err))
        {
            fm_toast(rq->w, err != NULL ? err->message : "Could not launch");
            g_clear_error(&err);
        }
        else if (always && rq->content_type != NULL)
        {
            if (g_app_info_set_as_default_for_type(app, rq->content_type, &err))
            {
                fm_toast(rq->w, "Default app updated");
            }
            g_clear_error(&err);
        }
    }
    g_list_free_full(rq->files, g_object_unref);
    g_free(rq->content_type);
    g_free(rq);
}

static void cmd_open_other(gpointer d)
{
    FmWindow *w = d;

    if (w->ctx_infos == NULL)
    {
        return;
    }
    OtherReq *rq = g_new0(OtherReq, 1);
    const char *ct = g_file_info_get_content_type(w->ctx_infos->data);

    rq->w = w;
    rq->content_type = g_strdup(ct);
    for (GList *l = w->ctx_files; l != NULL; l = l->next)
    {
        rq->files = g_list_append(rq->files, g_object_ref(l->data));
    }
    fm_app_chooser(w, ct != NULL ? ct : "application/octet-stream",
                   g_file_info_get_display_name(w->ctx_infos->data), on_other_app_chosen, rq);
}

#define MAX_MENU 40

void fm_window_context_menu(FmWindow *w, FmTab *t, GtkWidget *anchor, double x, double y,
                            gboolean on_item)
{
    FmMenuItem items[MAX_MENU];
    guint n = 0;
    static FmMenuItem subs[16];
    static OpenWith ows[16];
    guint nsub = 0;

    ctx_clear(w);
    w->ctx_infos = on_item ? fm_tab_selected_infos(t) : NULL;
    w->ctx_files = on_item ? fm_tab_selected(t) : NULL;
    gboolean in_trash = fm_tab_dir(t) != NULL && g_file_has_uri_scheme(fm_tab_dir(t), "trash");

    if (w->ctx_files != NULL)
    {
        GFileInfo *first = w->ctx_infos->data;
        gboolean one = w->ctx_files->next == NULL;
        gboolean dir = one && fm_info_is_dir(first);

        if (in_trash)
        {
            items[n++] = (FmMenuItem){ .label = "Restore", .cb = cmd_restore, .data = w };
            items[n++] = (FmMenuItem){ .label = "Delete Permanently", .cb = cmd_delete, .data = w };
            items[n++] = (FmMenuItem){ .label = "Empty Trash", .cb = cmd_empty_trash, .data = w, .separator = TRUE };
        }
        else
        {
            items[n++] = (FmMenuItem){ .label = "Open", .hint = "Return", .cb = cmd_open, .data = w };
            if (dir)
            {
                items[n++] = (FmMenuItem){ .label = "Open in New Tab", .hint = "Ctrl+Return", .cb = cmd_open_tab, .data = w };
            }
            if (!dir || TRUE)
            {
                const char *ct = g_file_info_get_content_type(first);
                GList *apps = ct != NULL ? g_app_info_get_all_for_type(ct) : NULL;
                guint first_sub = nsub;

                for (GList *l = apps; l != NULL && nsub < 14; l = l->next)
                {
                    ows[nsub].w = w;
                    ows[nsub].app = l->data;
                    subs[nsub] = (FmMenuItem){ .label = g_app_info_get_display_name(l->data),
                                               .cb = cmd_open_with, .data = &ows[nsub],
                                               .icon = g_app_info_get_icon(l->data) };
                    nsub++;
                }
                subs[nsub] = (FmMenuItem){ .label = "Other...", .cb = cmd_open_other, .data = w,
                                           .separator = nsub > first_sub };
                nsub++;
                items[n++] = (FmMenuItem){ .label = "Open With", .sub = &subs[first_sub],
                                           .n_sub = nsub - first_sub };
                /* the GAppInfo objects stay alive in the apps list until the
                 * menu callback ran, so do not free it here */
                g_object_set_data_full(G_OBJECT(w->win), "fm-apps", apps, (GDestroyNotify)g_list_free);
            }
            items[n++] = (FmMenuItem){ .label = "Cut", .hint = "Ctrl+X", .cb = cmd_cut, .data = w, .separator = TRUE };
            items[n++] = (FmMenuItem){ .label = "Copy", .hint = "Ctrl+C", .cb = cmd_copy, .data = w };
            if (dir)
            {
                items[n++] = (FmMenuItem){ .label = "Paste Into Folder", .cb = cmd_paste, .data = w,
                                           .disabled = !fm_ops_clipboard_has_files() };
                w->ctx_dir = g_object_ref(w->ctx_files->data);
            }
            items[n++] = (FmMenuItem){ .label = "Rename", .hint = "F2", .cb = cmd_rename, .data = w,
                                       .disabled = !one, .separator = TRUE };
            if (!one)
            {
                items[n++] = (FmMenuItem){ .label = "Bulk Rename...", .cb = cmd_bulk_rename, .data = w };
            }
            items[n++] = (FmMenuItem){ .label = "Move to Trash", .hint = "Delete", .cb = cmd_trash, .data = w };
            if (one && fm_file_is_archive(first))
            {
                items[n++] = (FmMenuItem){ .label = "Open as Archive", .cb = cmd_open_archive, .data = w,
                                           .separator = TRUE };
                items[n++] = (FmMenuItem){ .label = "Extract Here", .cb = cmd_extract, .data = w };
            }
            items[n++] = (FmMenuItem){ .label = "Compress...", .cb = cmd_compress, .data = w,
                                       .separator = !(one && fm_file_is_archive(first)) };
            if (one && !dir)
            {
                items[n++] = (FmMenuItem){ .label = "Show Metadata...", .cb = cmd_meta_show, .data = w,
                                           .separator = TRUE };
            }
            if (fm_meta_can_strip(w->ctx_infos))
            {
                items[n++] = (FmMenuItem){ .label = "Remove Metadata...", .cb = cmd_meta_strip, .data = w,
                                           .separator = !(one && !dir) };
            }
            items[n++] = (FmMenuItem){ .label = "Open in Terminal (tmux)", .cb = cmd_terminal_tmux, .data = w, .separator = TRUE };
            items[n++] = (FmMenuItem){ .label = "Open in Terminal", .cb = cmd_terminal, .data = w };
            if (!fm_admin_mode() && dir)
            {
                items[n++] = (FmMenuItem){ .label = "Open as Administrator", .cb = cmd_admin_here, .data = w };
            }
            if (one && !dir)
            {
                const char *ct = g_file_info_get_content_type(first);

                if (ct != NULL && (g_content_type_is_a(ct, "text/plain") || g_content_type_is_a(ct, "application/json") ||
                                   g_content_type_is_a(ct, "application/x-shellscript")))
                {
                    items[n++] = (FmMenuItem){ .label = "Edit in Neovim", .cb = cmd_nvim, .data = w };
                }
            }
            items[n++] = (FmMenuItem){ .label = "Copy Path", .cb = cmd_copy_path, .data = w, .separator = TRUE };
            if (dir)
            {
                items[n++] = (FmMenuItem){ .label = "Add to Sidebar", .cb = cmd_add_sidebar, .data = w };
            }
            items[n++] = (FmMenuItem){ .label = "Get Info", .hint = "Ctrl+I", .cb = cmd_info, .data = w };
        }
    }
    else
    {
        if (in_trash)
        {
            items[n++] = (FmMenuItem){ .label = "Empty Trash", .cb = cmd_empty_trash, .data = w };
        }
        else
        {
            items[n++] = (FmMenuItem){ .label = "New Folder", .hint = "Ctrl+Shift+N", .cb = cmd_new_folder, .data = w };
            items[n++] = (FmMenuItem){ .label = "New File", .cb = cmd_new_file, .data = w };
            items[n++] = (FmMenuItem){ .label = "Paste", .hint = "Ctrl+V", .cb = cmd_paste, .data = w,
                                       .disabled = !fm_ops_clipboard_has_files(), .separator = TRUE };
            items[n++] = (FmMenuItem){ .label = "Open in Terminal (tmux)", .cb = cmd_terminal_tmux, .data = w, .separator = TRUE };
            items[n++] = (FmMenuItem){ .label = "Open in Terminal", .cb = cmd_terminal, .data = w };
            if (!fm_admin_mode())
            {
                items[n++] = (FmMenuItem){ .label = "Open as Administrator", .hint = "Ctrl+Shift+A",
                                           .cb = cmd_admin_here, .data = w };
            }
            items[n++] = (FmMenuItem){ .label = fm_prefs()->show_hidden ? "Hide Hidden Files" : "Show Hidden Files",
                                       .hint = "Ctrl+H", .cb = cmd_toggle_hidden, .data = w, .separator = TRUE };
            items[n++] = (FmMenuItem){ .label = "Get Info", .hint = "Ctrl+I", .cb = cmd_info, .data = w };
        }
    }
    fm_menu_popup(fm_tab_widget(t), x, y, items, n);
}

static void on_bulk_done(int button, const char *text, gboolean checked, gpointer data)
{
    FmWindow *w = data;

    if (button == 1 && text != NULL && text[0] != '\0' && w->ctx_files != NULL)
    {
        fm_ops_rename_many(w, w->ctx_files, text);
    }
}

static void cmd_bulk_rename(gpointer d)
{
    FmWindow *w = d;
    static const char *const btns[] = { "Cancel", "Rename", NULL };

    if (w->ctx_files == NULL)
    {
        return;
    }
    char *old = g_file_get_basename(w->ctx_files->data);
    char *ex = fm_bulk_name("Photo {nn}", old, 1);
    char *msg = g_strdup_printf("Counter {n} {nn} {nnn}, old name {name}, extension {ext}. "
                                "Or find=>replace inside the names. \"Photo {nn}\" turns %s into %s.",
                                old, ex);

    fm_sheet(w, "Rename items", msg, "Photo {nn}", FALSE, NULL, btns, -1, on_bulk_done, w);
    g_free(old);
    g_free(ex);
    g_free(msg);
}

static void cmd_extract(gpointer d)
{
    FmWindow *w = d;

    fm_archive_extract(w, w->ctx_files);
}

static void cmd_compress(gpointer d)
{
    FmWindow *w = d;

    fm_archive_compress(w, w->ctx_files);
}

static void cmd_meta_show(gpointer d)
{
    FmWindow *w = d;

    if (w->ctx_infos != NULL)
    {
        fm_meta_show(w, w->ctx_infos->data);
    }
}

static void cmd_meta_strip(gpointer d)
{
    FmWindow *w = d;

    fm_meta_strip(w, w->ctx_files);
}

/* -------------------------------------------------------------- keyboard */
static void do_new_folder(FmWindow *w)
{
    cmd_new_folder(w);
}

static void prime_ctx(FmWindow *w)
{
    ctx_clear(w);
    if (w->cur != NULL)
    {
        w->ctx_infos = fm_tab_selected_infos(w->cur);
        w->ctx_files = fm_tab_selected(w->cur);
    }
}

void fm_window_focus_filter(FmWindow *w)
{
    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(w->search_bar), TRUE);
    gtk_widget_grab_focus(w->search_entry);
}

static void close_filter(FmWindow *w)
{
    gtk_editable_set_text(GTK_EDITABLE(w->search_entry), "");
    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(w->search_bar), FALSE);
    if (w->cur != NULL)
    {
        fm_tab_grab_focus(w->cur);
    }
}

static void set_view(FmWindow *w, FmView v)
{
    fm_prefs()->view = v;
    fm_prefs_save();
    fm_window_apply_prefs_all();
}

static gboolean focus_in_editable(FmWindow *w)
{
    GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(w->win));

    return f != NULL && (GTK_IS_EDITABLE(f) || GTK_IS_TEXT(f));
}

static gboolean focus_in_popover(FmWindow *w)
{
    GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(w->win));

    return f != NULL && gtk_widget_get_ancestor(f, GTK_TYPE_POPOVER) != NULL;
}

static gboolean focus_in_sheet(FmWindow *w)
{
    GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(w->win));

    while (f != NULL)
    {
        if (gtk_widget_has_css_class(f, "sheet-root"))
        {
            return TRUE;
        }
        f = gtk_widget_get_parent(f);
    }
    return FALSE;
}

static gboolean on_window_key(GtkEventControllerKey *c, guint keyval, guint code,
                              GdkModifierType m, gpointer data)
{
    FmWindow *w = data;
    gboolean ctrl = (m & GDK_CONTROL_MASK) != 0;
    gboolean shift = (m & GDK_SHIFT_MASK) != 0;
    gboolean alt = (m & GDK_ALT_MASK) != 0;
    gboolean editing = focus_in_editable(w);

    if (w->cur == NULL || focus_in_popover(w) || focus_in_sheet(w))
    {
        return FALSE;
    }
    if (fm_meta_active(w))
    {
        return fm_meta_key(w, keyval);
    }
    if (fm_quicklook_active(w))
    {
        return fm_quicklook_key(w, keyval);
    }
    if (!editing && (keyval == GDK_KEY_Menu || (shift && keyval == GDK_KEY_F10)))
    {
        GList *sel = fm_tab_selected(w->cur);
        gboolean has = sel != NULL;

        g_list_free_full(sel, g_object_unref);
        fm_window_context_menu(w, w->cur, fm_tab_widget(w->cur), 80, has ? 70 : 120, has);
        return TRUE;
    }
    if (keyval == GDK_KEY_Escape)
    {
        if (gtk_search_bar_get_search_mode(GTK_SEARCH_BAR(w->search_bar)))
        {
            close_filter(w);
            return TRUE;
        }
        if (!editing)
        {
            fm_tab_select_none(w->cur);
            return TRUE;
        }
        return FALSE;
    }
    if (ctrl && !alt)
    {
        switch (keyval)
        {
        case GDK_KEY_t:
        {
            add_tab(w, fm_tab_dir(w->cur));
            return TRUE;
        }
        case GDK_KEY_k:
            fm_server_dialog(w, NULL); /* Connect to Server */
            return TRUE;
        case GDK_KEY_w:
            close_tab(w, w->cur);
            return TRUE;
        case GDK_KEY_n:
            if (shift)
            {
                do_new_folder(w);
            }
            else
            {
                g_application_activate(G_APPLICATION(fm_app()));
            }
            return TRUE;
        case GDK_KEY_N:
            do_new_folder(w);
            return TRUE;
        case GDK_KEY_l:
            show_path_entry(w);
            return TRUE;
        case GDK_KEY_f:
            fm_window_focus_filter(w);
            return TRUE;
        case GDK_KEY_h:
            if (!editing)
            {
                cmd_toggle_hidden(w);
                return TRUE;
            }
            return FALSE;
        case GDK_KEY_1:
            set_view(w, FM_VIEW_LIST);
            return TRUE;
        case GDK_KEY_2:
            set_view(w, FM_VIEW_ICONS);
            return TRUE;
        case GDK_KEY_3:
            set_view(w, FM_VIEW_COLUMNS);
            return TRUE;
        case GDK_KEY_i:
            cmd_info(w);
            return TRUE;
        case GDK_KEY_r:
            fm_tab_reload(w->cur);
            return TRUE;
        case GDK_KEY_Tab:
            cycle_tab(w, 1);
            return TRUE;
        case GDK_KEY_ISO_Left_Tab:
            cycle_tab(w, -1);
            return TRUE;
        case GDK_KEY_Up:
            if (!editing)
            {
                fm_tab_up(w->cur);
                return TRUE;
            }
            return FALSE;
        case GDK_KEY_Down:
        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter:
            if (!editing)
            {
                prime_ctx(w);
                if (keyval == GDK_KEY_Down)
                {
                    cmd_open(w);
                }
                else
                {
                    cmd_open_tab(w);
                }
                return TRUE;
            }
            return FALSE;
        case GDK_KEY_d:
            if (!editing && fm_tab_dir(w->cur) != NULL)
            {
                fm_sidebar_add_bookmark(fm_tab_dir(w->cur));
                fm_toast(w, "Added to sidebar");
                return TRUE;
            }
            return FALSE;
        default:
            break;
        }
        if (!editing)
        {
            switch (keyval)
            {
            case GDK_KEY_a:
                if (shift)
                {
                    ctx_clear(w);
                    fm_admin_open(w, fm_tab_dir(w->cur));
                    return TRUE;
                }
                fm_tab_select_all(w->cur);
                return TRUE;
            case GDK_KEY_A:
                ctx_clear(w);
                fm_admin_open(w, fm_tab_dir(w->cur));
                return TRUE;
            case GDK_KEY_c:
                prime_ctx(w);
                cmd_copy(w);
                return TRUE;
            case GDK_KEY_x:
                prime_ctx(w);
                cmd_cut(w);
                return TRUE;
            case GDK_KEY_v:
                ctx_clear(w);
                cmd_paste(w);
                return TRUE;
            case GDK_KEY_z:
                fm_ops_undo(w);
                return TRUE;
            case GDK_KEY_o:
                prime_ctx(w);
                if (shift)
                {
                    cmd_open_other(w);
                }
                else
                {
                    cmd_open(w);
                }
                return TRUE;
            case GDK_KEY_O:
                prime_ctx(w);
                cmd_open_other(w);
                return TRUE;
            default:
                break;
            }
        }
    }
    if (alt && !ctrl)
    {
        switch (keyval)
        {
        case GDK_KEY_Left:
            fm_tab_back(w->cur);
            return TRUE;
        case GDK_KEY_Right:
            fm_tab_forward(w->cur);
            return TRUE;
        case GDK_KEY_Up:
            fm_tab_up(w->cur);
            return TRUE;
        default:
            if (keyval >= GDK_KEY_1 && keyval <= GDK_KEY_9)
            {
                guint idx = keyval - GDK_KEY_1;

                if (idx < w->tabs->len)
                {
                    select_tab(w, g_ptr_array_index(w->tabs, idx));
                }
                return TRUE;
            }
            break;
        }
    }
    if (editing)
    {
        return FALSE;
    }
    switch (keyval)
    {
    case GDK_KEY_F2:
        prime_ctx(w);
        cmd_rename(w);
        return TRUE;
    case GDK_KEY_F5:
        fm_tab_reload(w->cur);
        return TRUE;
    case GDK_KEY_Delete:
    case GDK_KEY_KP_Delete:
        prime_ctx(w);
        if (w->ctx_files == NULL)
        {
            return TRUE;
        }
        if (shift || (fm_tab_dir(w->cur) != NULL && g_file_has_uri_scheme(fm_tab_dir(w->cur), "trash")))
        {
            cmd_delete(w);
        }
        else
        {
            cmd_trash(w);
        }
        return TRUE;
    case GDK_KEY_BackSpace:
        fm_tab_up(w->cur);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        if (ctrl)
        {
            return FALSE;
        }
        return FALSE; /* the view activates the row */
    case GDK_KEY_slash:
        fm_window_focus_filter(w);
        return TRUE;
    case GDK_KEY_j:
        if (!ctrl)
        {
            fm_tab_move_focus(w->cur, 0, 1);
            return TRUE;
        }
        break;
    case GDK_KEY_k:
        if (!ctrl)
        {
            fm_tab_move_focus(w->cur, 0, -1);
            return TRUE;
        }
        break;
    case GDK_KEY_h:
        if (!ctrl)
        {
            fm_tab_move_focus(w->cur, -1, 0);
            return TRUE;
        }
        break;
    case GDK_KEY_l:
        if (!ctrl)
        {
            fm_tab_move_focus(w->cur, 1, 0);
            return TRUE;
        }
        break;
    case GDK_KEY_g:
        fm_tab_jump(w->cur, FALSE);
        return TRUE;
    case GDK_KEY_G:
        fm_tab_jump(w->cur, TRUE);
        return TRUE;
    case GDK_KEY_space:
        fm_quicklook_toggle(w);
        return TRUE;
    default:
        break;
    }
    return FALSE;
}

/* -------------------------------------------------------------- toolbar */
static void on_back(GtkButton *b, gpointer data)
{
    fm_tab_back(((FmWindow *)data)->cur);
}

static void on_fwd(GtkButton *b, gpointer data)
{
    fm_tab_forward(((FmWindow *)data)->cur);
}

static void on_view_btn(GtkButton *b, gpointer data)
{
    FmWindow *w = g_object_get_data(G_OBJECT(b), "fm-win");

    set_view(w, (FmView)GPOINTER_TO_INT(data));
}

static void on_sort_check(GtkCheckButton *b, gpointer data)
{
    FmWindow *w = g_object_get_data(G_OBJECT(b), "fm-win");

    if (w->updating || !gtk_check_button_get_active(b))
    {
        return;
    }
    fm_prefs()->sort = (FmSort)GPOINTER_TO_INT(data);
    fm_prefs_save();
    fm_window_apply_prefs_all();
}

static void on_flag_check(GtkCheckButton *b, gpointer data)
{
    FmWindow *w = g_object_get_data(G_OBJECT(b), "fm-win");
    FmPrefs *p = fm_prefs();
    gboolean on = gtk_check_button_get_active(b);

    if (w->updating)
    {
        return;
    }
    switch (GPOINTER_TO_INT(data))
    {
    case 0:
        p->ascending = on;
        break;
    case 1:
        p->folders_first = on;
        break;
    default:
        p->show_hidden = on;
        break;
    }
    fm_prefs_save();
    fm_window_apply_prefs_all();
}

static void on_size_changed(GtkRange *r, gpointer data)
{
    FmWindow *w = data;

    if (w->updating)
    {
        return;
    }
    fm_prefs()->icon_size = (int)gtk_range_get_value(r);
    fm_prefs_save();
    fm_window_apply_prefs_all();
}

static void on_info_toggle(GtkButton *b, gpointer data)
{
    cmd_info(data);
}

static void on_search_changed(GtkSearchEntry *e, gpointer data)
{
    FmWindow *w = data;

    if (w->cur != NULL)
    {
        fm_tab_set_filter(w->cur, gtk_editable_get_text(GTK_EDITABLE(e)));
    }
}

static void on_search_stop(GtkSearchEntry *e, gpointer data)
{
    close_filter(data);
}

static void on_search_activate(GtkSearchEntry *e, gpointer data)
{
    FmWindow *w = data;

    if (w->cur != NULL)
    {
        fm_tab_grab_focus(w->cur);
        fm_tab_move_focus(w->cur, 0, 1);
    }
}

static void on_new_tab_clicked(GtkButton *b, gpointer data)
{
    FmWindow *w = data;

    if (w->cur != NULL)
    {
        add_tab(w, fm_tab_dir(w->cur));
    }
}

static GtkWidget *check_row(FmWindow *w, GtkWidget *box, const char *label, GtkCheckButton *group,
                            GCallback cb, gpointer data)
{
    GtkWidget *c = gtk_check_button_new_with_label(label);

    if (group != NULL)
    {
        gtk_check_button_set_group(GTK_CHECK_BUTTON(c), group);
    }
    g_object_set_data(G_OBJECT(c), "fm-win", w);
    g_signal_connect(c, "toggled", cb, data);
    gtk_widget_add_css_class(c, "pop-check");
    gtk_box_append(GTK_BOX(box), c);
    return c;
}

static GtkWidget *build_sort_popover(FmWindow *w)
{
    GtkWidget *pop = gtk_popover_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    static const char *const names[] = { "Name", "Date Modified", "Size", "Kind" };

    gtk_widget_add_css_class(pop, "fm-popover");
    gtk_widget_add_css_class(box, "fm-menu");
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    GtkWidget *hd = gtk_label_new("Sort by");

    gtk_widget_add_css_class(hd, "side-header");
    gtk_label_set_xalign(GTK_LABEL(hd), 0.0f);
    gtk_box_append(GTK_BOX(box), hd);
    for (int i = 0; i < 4; i++)
    {
        w->sort_check[i] = check_row(w, box, names[i], i > 0 ? GTK_CHECK_BUTTON(w->sort_check[0]) : NULL,
                                     G_CALLBACK(on_sort_check), GINT_TO_POINTER(i));
    }
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    w->asc_check = check_row(w, box, "Ascending", NULL, G_CALLBACK(on_flag_check), GINT_TO_POINTER(0));
    w->folders_check = check_row(w, box, "Folders first", NULL, G_CALLBACK(on_flag_check), GINT_TO_POINTER(1));
    w->hidden_check = check_row(w, box, "Show hidden files", NULL, G_CALLBACK(on_flag_check), GINT_TO_POINTER(2));
    w->size_row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *sl = gtk_label_new("Icon size");

    gtk_widget_add_css_class(sl, "side-header");
    gtk_label_set_xalign(GTK_LABEL(sl), 0.0f);
    gtk_box_append(GTK_BOX(w->size_row), sl);
    w->size_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 48, 160, 8);
    gtk_scale_set_draw_value(GTK_SCALE(w->size_scale), FALSE);
    gtk_widget_set_size_request(w->size_scale, 180, -1);
    g_signal_connect(w->size_scale, "value-changed", G_CALLBACK(on_size_changed), w);
    gtk_box_append(GTK_BOX(w->size_row), w->size_scale);
    gtk_box_append(GTK_BOX(box), w->size_row);
    gtk_popover_set_child(GTK_POPOVER(pop), box);
    return pop;
}

static void on_ops_clicked(GtkButton *b, gpointer data)
{
    FmWindow *w = data;
    GtkWidget *pop = gtk_popover_new();

    gtk_widget_add_css_class(pop, "fm-popover");
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_popover_set_child(GTK_POPOVER(pop), fm_ops_progress_widget());
    gtk_widget_set_parent(pop, w->ops_btn);
    g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_unparent), NULL);
    gtk_popover_popup(GTK_POPOVER(pop));
}

static void ops_changed(void)
{
    for (GList *l = all_windows; l != NULL; l = l->next)
    {
        FmWindow *w = l->data;

        gtk_widget_set_visible(w->ops_btn, fm_ops_active() > 0);
        if (w->cur != NULL)
        {
            fm_window_status_refresh(w);
        }
    }
}

void fm_window_apply_prefs_all(void)
{
    for (GList *l = all_windows; l != NULL; l = l->next)
    {
        FmWindow *w = l->data;

        sync_prefs_widgets(w);
        for (guint i = 0; i < w->tabs->len; i++)
        {
            fm_tab_apply_prefs(g_ptr_array_index(w->tabs, i));
        }
        if (w->cur != NULL)
        {
            fm_tab_grab_focus(w->cur);
        }
        update_info_pane(w);
    }
}

static gboolean on_close_request(GtkWindow *win, gpointer data)
{
    FmWindow *w = data;

    all_windows = g_list_remove(all_windows, w);
    for (guint i = 0; i < w->tabs->len; i++)
    {
        fm_tab_free(g_ptr_array_index(w->tabs, i));
    }
    g_ptr_array_free(w->tabs, TRUE);
    ctx_clear(w);
    if (w->toast_id != 0)
    {
        g_source_remove(w->toast_id);
    }
    return FALSE;
}

static gboolean startup_idle(gpointer data)
{
    if (g_list_find(all_windows, data) != NULL && !fm_admin_mode())
    {
        fm_arch_startup(data); /* unsaved archive edits from a crash, once per run */
    }
    return G_SOURCE_REMOVE;
}

FmWindow *fm_window_new(GtkApplication *app)
{
    FmWindow *w = g_new0(FmWindow, 1);

    w->tabs = g_ptr_array_new();
    w->win = gtk_application_window_new(app);
    gtk_window_set_default_size(GTK_WINDOW(w->win), 1100, 700);
    gtk_window_set_decorated(GTK_WINDOW(w->win), FALSE);
    gtk_widget_add_css_class(w->win, "fm-win");
    if (fm_admin_mode())
    {
        gtk_widget_add_css_class(w->win, "admin");
    }
    g_signal_connect(w->win, "close-request", G_CALLBACK(on_close_request), w);

    w->overlay = gtk_overlay_new();
    gtk_window_set_child(GTK_WINDOW(w->win), w->overlay);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_overlay_set_child(GTK_OVERLAY(w->overlay), root);

    /* sidebar with a drag handle on top */
    GtkWidget *side_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *handle = gtk_window_handle_new();
    GtkWidget *hspace = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_set_size_request(hspace, -1, 46);
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), hspace);
    gtk_box_append(GTK_BOX(side_col), handle);
    w->sidebar = fm_sidebar_new(w);
    gtk_widget_set_vexpand(w->sidebar, TRUE);
    gtk_box_append(GTK_BOX(side_col), w->sidebar);
    gtk_widget_add_css_class(side_col, "side-col");
    gtk_widget_set_size_request(side_col, 220, -1);
    gtk_widget_set_hexpand(side_col, FALSE);
    gtk_widget_set_hexpand(w->sidebar, FALSE);
    gtk_box_append(GTK_BOX(root), side_col);

    GtkWidget *main_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    gtk_widget_set_hexpand(main_col, TRUE);
    gtk_widget_add_css_class(main_col, "main-col");
    gtk_box_append(GTK_BOX(root), main_col);

    /* toolbar */
    GtkWidget *th = gtk_window_handle_new();
    GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    gtk_widget_add_css_class(tb, "fm-toolbar");
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(th), tb);
    if (fm_admin_mode())
    {
        GtkWidget *badge = gtk_label_new("Administrator");

        gtk_widget_add_css_class(badge, "admin-badge");
        gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(tb), badge);
    }
    w->back = fm_glyph_button(MG_G_CHEV_LEFT, "Back", NULL);
    w->fwd = fm_glyph_button(MG_G_CHEV_RIGHT, "Forward", NULL);
    g_signal_connect(w->back, "clicked", G_CALLBACK(on_back), w);
    g_signal_connect(w->fwd, "clicked", G_CALLBACK(on_fwd), w);
    GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_add_css_class(nav, "seg-group");
    gtk_box_append(GTK_BOX(nav), w->back);
    gtk_box_append(GTK_BOX(nav), w->fwd);
    gtk_box_append(GTK_BOX(tb), nav);

    w->path_stack = gtk_stack_new();
    gtk_widget_set_hexpand(w->path_stack, TRUE);
    w->path_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(w->path_box, "pathbar");
    w->path_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->path_scroll), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(w->path_scroll), w->path_box);
    gtk_widget_set_hexpand(w->path_scroll, TRUE);
    GtkGesture *pg = gtk_gesture_click_new();

    g_signal_connect(pg, "pressed", G_CALLBACK(on_path_bg_click), w);
    gtk_widget_add_controller(w->path_scroll, GTK_EVENT_CONTROLLER(pg));
    gtk_stack_add_named(GTK_STACK(w->path_stack), w->path_scroll, "bar");
    w->path_entry = gtk_entry_new();
    gtk_widget_add_css_class(w->path_entry, "path-entry");
    g_signal_connect(w->path_entry, "activate", G_CALLBACK(on_path_activate), w);
    GtkEventController *pk = gtk_event_controller_key_new();

    g_signal_connect(pk, "key-pressed", G_CALLBACK(on_path_key), w);
    gtk_widget_add_controller(w->path_entry, pk);
    gtk_stack_add_named(GTK_STACK(w->path_stack), w->path_entry, "entry");
    gtk_widget_add_css_class(w->path_stack, "path-frame");
    gtk_box_append(GTK_BOX(tb), w->path_stack);

    GtkWidget *views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    static const char *const vglyph[] = { "\U000f0572", "\U000f0570", "\U000f056d" };
    static const char *const vtip[] = { "List (Ctrl+1)", "Icons (Ctrl+2)", "Columns (Ctrl+3)" };

    gtk_widget_add_css_class(views, "seg-group");
    for (int i = 0; i < 3; i++)
    {
        w->view_btn[i] = fm_glyph_button(vglyph[i], vtip[i], NULL);
        g_object_set_data(G_OBJECT(w->view_btn[i]), "fm-win", w);
        g_signal_connect(w->view_btn[i], "clicked", G_CALLBACK(on_view_btn), GINT_TO_POINTER(i));
        gtk_box_append(GTK_BOX(views), w->view_btn[i]);
    }
    gtk_box_append(GTK_BOX(tb), views);

    GtkWidget *sortb = gtk_menu_button_new();

    gtk_menu_button_set_child(GTK_MENU_BUTTON(sortb), mg_glyph("\U000f04ba", NULL));
    gtk_widget_add_css_class(sortb, "tb");
    gtk_widget_set_tooltip_text(sortb, "Sort and view options");
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(sortb), build_sort_popover(w));
    gtk_widget_set_focusable(sortb, FALSE);
    gtk_box_append(GTK_BOX(tb), sortb);

    GtkWidget *infob = fm_glyph_button("\U000f02fc", "Info (Ctrl+I)", NULL);

    g_signal_connect(infob, "clicked", G_CALLBACK(on_info_toggle), w);
    gtk_box_append(GTK_BOX(tb), infob);
    w->search_toggle = fm_glyph_button(MG_G_SEARCH, "Filter (Ctrl+F)", NULL);
    g_signal_connect_swapped(w->search_toggle, "clicked", G_CALLBACK(fm_window_focus_filter), w);
    gtk_box_append(GTK_BOX(tb), w->search_toggle);
    w->ops_btn = fm_glyph_button("\U000f0997", "Transfers", "ops-btn");
    gtk_widget_set_visible(w->ops_btn, FALSE);
    g_signal_connect(w->ops_btn, "clicked", G_CALLBACK(on_ops_clicked), w);
    gtk_box_append(GTK_BOX(tb), w->ops_btn);
    gtk_box_append(GTK_BOX(main_col), th);

    /* filter bar */
    w->search_bar = gtk_search_bar_new();
    w->search_entry = gtk_search_entry_new();
    gtk_widget_add_css_class(w->search_bar, "filter-bar");
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(w->search_entry), "Filter this folder");
    gtk_widget_set_hexpand(w->search_entry, TRUE);
    gtk_search_bar_set_child(GTK_SEARCH_BAR(w->search_bar), w->search_entry);
    gtk_search_bar_connect_entry(GTK_SEARCH_BAR(w->search_bar), GTK_EDITABLE(w->search_entry));
    g_signal_connect(w->search_entry, "search-changed", G_CALLBACK(on_search_changed), w);
    g_signal_connect(w->search_entry, "stop-search", G_CALLBACK(on_search_stop), w);
    g_signal_connect(w->search_entry, "activate", G_CALLBACK(on_search_activate), w);
    gtk_box_append(GTK_BOX(main_col), w->search_bar);

    /* tab strip */
    w->tabbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(w->tabbar, "tabbar");
    w->tabstrip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_hexpand(w->tabstrip, TRUE);
    gtk_box_append(GTK_BOX(w->tabbar), w->tabstrip);
    GtkWidget *plus = fm_glyph_button("\U000f0415", "New tab (Ctrl+T)", NULL);

    g_signal_connect(plus, "clicked", G_CALLBACK(on_new_tab_clicked), w);
    gtk_box_append(GTK_BOX(w->tabbar), plus);
    gtk_widget_set_visible(w->tabbar, FALSE);
    gtk_box_append(GTK_BOX(main_col), w->tabbar);

    /* content + info pane */
    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_set_vexpand(mid, TRUE);
    w->tab_stack = gtk_stack_new();
    gtk_widget_set_hexpand(w->tab_stack, TRUE);
    gtk_box_append(GTK_BOX(mid), w->tab_stack);
    w->info_rev = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(w->info_rev), GTK_REVEALER_TRANSITION_TYPE_SLIDE_LEFT);
    w->info_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(w->info_box, "info-pane");
    gtk_widget_set_size_request(w->info_box, 230, -1);
    GtkWidget *info_scroll = gtk_scrolled_window_new();

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(info_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(info_scroll), w->info_box);
    gtk_revealer_set_child(GTK_REVEALER(w->info_rev), info_scroll);
    gtk_box_append(GTK_BOX(mid), w->info_rev);
    gtk_box_append(GTK_BOX(main_col), mid);

    /* status line */
    GtkWidget *st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    gtk_widget_add_css_class(st, "statusbar");
    w->status_left = gtk_label_new("");
    w->status_right = gtk_label_new("");
    gtk_widget_set_hexpand(w->status_left, TRUE);
    gtk_label_set_xalign(GTK_LABEL(w->status_left), 0.0f);
    gtk_box_append(GTK_BOX(st), w->status_left);
    gtk_box_append(GTK_BOX(st), w->status_right);
    gtk_box_append(GTK_BOX(main_col), st);

    /* toast */
    w->toast = gtk_label_new("");
    gtk_widget_add_css_class(w->toast, "toast");
    gtk_widget_set_halign(w->toast, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(w->toast, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(w->toast, 44);
    gtk_widget_set_can_target(w->toast, FALSE);
    gtk_widget_set_visible(w->toast, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(w->overlay), w->toast);

    GtkEventController *kc = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
    g_signal_connect(kc, "key-pressed", G_CALLBACK(on_window_key), w);
    gtk_widget_add_controller(w->win, kc);

    all_windows = g_list_prepend(all_windows, w);
    fm_ops_set_notify(ops_changed);
    sync_prefs_widgets(w);
    g_idle_add(startup_idle, w);
    return w;
}
