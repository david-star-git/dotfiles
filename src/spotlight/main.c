/* macglass-spotlight : apps, files, clipboard history and a calculator.
 *
 * One resident process. The first run starts it, every later run (the key
 * bind) just asks it to toggle, so the window opens with no start-up cost.
 *
 *   macglass-spotlight             toggle
 *   macglass-spotlight clipboard   toggle, opened on clipboard history
 *   macglass-spotlight preload     start hidden (used at login)
 *   macglass-spotlight quit
 */

#include <gio/gdesktopappinfo.h>
#include <stdlib.h>
#include <string.h>

#include "../common/mg.h"
#include "calc.h"
#include "convert.h"
#include "extras.h"

#define APP_ID "dev.macglass.Spotlight"
#define MAX_APPS 8
#define MAX_FILES 6
#define MAX_CLIPS 4

typedef enum
{
    KIND_CALC,
    KIND_APP,
    KIND_FILE,
    KIND_CLIP,
    KIND_CMD,
    KIND_ACT,
    KIND_WEB
} Kind;

typedef enum
{
    SCOPE_ALL,
    SCOPE_APPS,
    SCOPE_FILES,
    SCOPE_CLIP,
    SCOPE_COUNT
} Scope;

static const char *const SCOPE_NAMES[SCOPE_COUNT] = { "All", "Apps", "Files", "Clipboard" };

typedef struct
{
    Kind kind;
    char *title;
    char *hint;
    char *payload; /* path, clipboard id, calc result or shell command */
    GAppInfo *app;
    const char *glyph; /* actions only */
    gboolean confirm;  /* actions only: needs a second Return */
    int score;
} Item;

static struct
{
    GtkApplication *app;
    GtkWindow *win;
    GtkWidget *card;
    GtkWidget *entry;
    GtkWidget *scope_chip;
    GtkWidget *scroller;
    GtkWidget *list;
    GtkWidget *footer_scope;

    GPtrArray *items;  /* Item*, in display order */
    GPtrArray *rows;   /* GtkWidget* per item */
    int sel;
    Scope scope;
    gint64 shown_at;

    GList *apps;                 /* GAppInfo* */
    GHashTable *freq;            /* app id -> launch count */
    char *freq_path;

    GPtrArray *clip;             /* raw cliphist lines */
    char *armed;                 /* payload of the action waiting for a second Return */

    char *file_bin;              /* fd, fdfind or NULL */
    guint file_timer;
    guint file_gen;
    GSubprocess *file_proc;
    GPtrArray *file_hits;        /* Item* for file_query */
    char *file_query;
} S;

/* ------------------------------------------------------------------ items */
static void item_free(gpointer data)
{
    Item *it = data;

    g_free(it->title);
    g_free(it->hint);
    g_free(it->payload);
    g_clear_object(&it->app);
    g_free(it);
}

static Item *item_new(Kind kind, const char *title, const char *hint, const char *payload)
{
    Item *it = g_new0(Item, 1);

    it->kind = kind;
    it->title = g_strdup(title);
    it->hint = g_strdup(hint != NULL ? hint : "");
    it->payload = g_strdup(payload != NULL ? payload : "");
    return it;
}

/* ------------------------------------------------------------------ usage */
static void freq_load(void)
{
    char *text = NULL;

    S.freq = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    S.freq_path = g_build_filename(g_get_user_cache_dir(), "macglass", "spotlight-freq", NULL);
    if (!g_file_get_contents(S.freq_path, &text, NULL, NULL))
    {
        return;
    }

    char **lines = g_strsplit(text, "\n", -1);

    for (int i = 0; lines[i] != NULL; i++)
    {
        char *sp = strrchr(lines[i], ' ');

        if (sp == NULL)
        {
            continue;
        }
        *sp = '\0';
        g_hash_table_replace(S.freq, g_strdup(lines[i]), GINT_TO_POINTER(atoi(sp + 1)));
    }
    g_strfreev(lines);
    g_free(text);
}

static void freq_bump(const char *id)
{
    int n = GPOINTER_TO_INT(g_hash_table_lookup(S.freq, id)) + 1;
    GString *out = g_string_new(NULL);
    GHashTableIter iter;
    gpointer key, value;
    char *dir = g_path_get_dirname(S.freq_path);

    g_hash_table_replace(S.freq, g_strdup(id), GINT_TO_POINTER(n));
    g_hash_table_iter_init(&iter, S.freq);
    while (g_hash_table_iter_next(&iter, &key, &value))
    {
        g_string_append_printf(out, "%s %d\n", (const char *)key, GPOINTER_TO_INT(value));
    }
    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(S.freq_path, out->str, -1, NULL);
    g_string_free(out, TRUE);
    g_free(dir);
}

static int freq_get(const char *id)
{
    return GPOINTER_TO_INT(g_hash_table_lookup(S.freq, id));
}

/* ------------------------------------------------------------------- apps */
static void apps_reload(void)
{
    g_list_free_full(S.apps, g_object_unref);
    S.apps = NULL;

    GList *all = g_app_info_get_all();

    for (GList *l = all; l != NULL; l = l->next)
    {
        if (g_app_info_should_show(l->data))
        {
            S.apps = g_list_prepend(S.apps, g_object_ref(l->data));
        }
    }
    g_list_free_full(all, g_object_unref);
}

static gboolean has_word_prefix(const char *hay, const char *q)
{
    for (const char *p = hay; *p != '\0'; p++)
    {
        if ((p == hay || p[-1] == ' ' || p[-1] == '-' || p[-1] == '_' || p[-1] == '.') &&
            g_str_has_prefix(p, q))
        {
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean is_subsequence(const char *hay, const char *q)
{
    const char *h = hay;

    for (const char *c = q; *c != '\0'; c++)
    {
        h = strchr(h, *c);
        if (h == NULL)
        {
            return FALSE;
        }
        h++;
    }
    return TRUE;
}

static gboolean field_has(const char *field, const char *q)
{
    gboolean hit = FALSE;

    if (field != NULL && field[0] != '\0')
    {
        char *f = g_utf8_casefold(field, -1);

        hit = strstr(f, q) != NULL;
        g_free(f);
    }
    return hit;
}

static int score_app(GAppInfo *app, const char *q)
{
    const char *name = g_app_info_get_display_name(app);
    char *n = g_utf8_casefold(name, -1);
    int score = 0;

    if (strcmp(n, q) == 0)
    {
        score = 1000;
    }
    else if (g_str_has_prefix(n, q))
    {
        score = 800;
    }
    else if (has_word_prefix(n, q))
    {
        score = 600;
    }
    else if (strstr(n, q) != NULL)
    {
        score = 400;
    }
    else
    {
        if (field_has(g_app_info_get_description(app), q) ||
            field_has(g_app_info_get_executable(app), q))
        {
            score = 200;
        }
        if (G_IS_DESKTOP_APP_INFO(app))
        {
            GDesktopAppInfo *d = G_DESKTOP_APP_INFO(app);
            const char *const *kw = g_desktop_app_info_get_keywords(d);

            if (field_has(g_desktop_app_info_get_generic_name(d), q))
            {
                score = MAX(score, 250);
            }
            for (int i = 0; kw != NULL && kw[i] != NULL; i++)
            {
                if (field_has(kw[i], q))
                {
                    score = MAX(score, 220);
                }
            }
        }
        if (score == 0 && strlen(q) >= 3 && is_subsequence(n, q))
        {
            score = 100;
        }
    }
    g_free(n);
    return score;
}

static int cmp_items(gconstpointer a, gconstpointer b)
{
    const Item *x = *(Item *const *)a;
    const Item *y = *(Item *const *)b;

    if (x->score != y->score)
    {
        return y->score - x->score;
    }
    return g_utf8_collate(x->title, y->title);
}

static void collect_apps(const char *q, GPtrArray *out, int limit)
{
    GPtrArray *hits = g_ptr_array_new_with_free_func(item_free);

    for (GList *l = S.apps; l != NULL; l = l->next)
    {
        GAppInfo *app = l->data;
        const char *id = g_app_info_get_id(app);
        int f = id != NULL ? freq_get(id) : 0;
        int score = q[0] == '\0' ? 1 : score_app(app, q);

        if (score <= 0)
        {
            continue;
        }
        Item *it = item_new(KIND_APP, g_app_info_get_display_name(app), "", id);

        it->app = g_object_ref(app);
        it->score = score + MIN(f * 5, 60);
        if (q[0] == '\0')
        {
            it->score = f; /* empty query: most used first */
        }
        g_ptr_array_add(hits, it);
    }
    g_ptr_array_sort(hits, cmp_items);

    for (int i = 0; i < limit && hits->len > 0; i++)
    {
        g_ptr_array_add(out, g_ptr_array_steal_index(hits, 0));
    }
    g_ptr_array_free(hits, TRUE);
}

static void launch_app(Item *it, gboolean in_terminal)
{
    GAppInfo *app = it->app;
    GError *err = NULL;
    gboolean terminal = in_terminal;

    if (G_IS_DESKTOP_APP_INFO(app) &&
        g_desktop_app_info_get_boolean(G_DESKTOP_APP_INFO(app), "Terminal"))
    {
        terminal = TRUE;
    }

    if (terminal)
    {
        /* GIO only knows a few terminals. Strip the field codes and run it in kitty. */
        const char *cmd = g_app_info_get_commandline(app);
        char *plain = g_strdup(cmd != NULL ? cmd : "");

        for (char *p = plain; *p != '\0'; p++)
        {
            if (p[0] == '%' && p[1] != '\0')
            {
                p[0] = ' ';
                p[1] = ' ';
            }
        }
        mg_spawn("kitty", "-e", "sh", "-c", plain, NULL);
        g_free(plain);
    }
    else
    {
        GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gdk_display_get_default());

        if (!g_app_info_launch(app, NULL, G_APP_LAUNCH_CONTEXT(ctx), &err))
        {
            g_printerr("macglass-spotlight: %s\n", err->message);
            g_error_free(err);
        }
        g_object_unref(ctx);
    }
    if (it->payload[0] != '\0')
    {
        freq_bump(it->payload);
    }
}

/* ------------------------------------------------------------- clipboard */
static void clip_done(gboolean ok, const char *out, gpointer user)
{
    (void)user;
    if (S.clip != NULL)
    {
        g_ptr_array_unref(S.clip);
    }
    S.clip = g_ptr_array_new_with_free_func(g_free);
    if (ok)
    {
        char **lines = g_strsplit(out, "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            if (lines[i][0] != '\0')
            {
                g_ptr_array_add(S.clip, g_strdup(lines[i]));
            }
        }
        g_strfreev(lines);
    }
}

static void clip_refresh(void)
{
    mg_run(clip_done, NULL, "cliphist", "list", NULL);
}

static char *flatten(const char *s, int max_chars)
{
    char *copy = g_strdup(s);

    for (char *p = copy; *p != '\0'; p++)
    {
        if (*p == '\n' || *p == '\t' || *p == '\r')
        {
            *p = ' ';
        }
    }
    char *trimmed = g_strstrip(copy);

    if (g_utf8_strlen(trimmed, -1) > max_chars)
    {
        char *end = g_utf8_offset_to_pointer(trimmed, max_chars);
        char *cut = g_strndup(trimmed, (gsize)(end - trimmed));
        char *res = g_strconcat(cut, "...", NULL);

        g_free(cut);
        g_free(copy);
        return res;
    }
    char *res = g_strdup(trimmed);

    g_free(copy);
    return res;
}

static void collect_clips(const char *q, GPtrArray *out, int limit)
{
    if (S.clip == NULL)
    {
        return;
    }
    char *ql = g_utf8_casefold(q, -1);
    int n = 0;

    for (guint i = 0; i < S.clip->len && n < limit; i++)
    {
        const char *line = g_ptr_array_index(S.clip, i);
        const char *tab = strchr(line, '\t');

        if (tab == NULL)
        {
            continue;
        }
        char *id = g_strndup(line, (gsize)(tab - line));
        char *text = g_utf8_casefold(tab + 1, -1);

        if (ql[0] == '\0' || strstr(text, ql) != NULL)
        {
            char *title = flatten(tab + 1, 100);

            g_ptr_array_add(out, item_new(KIND_CLIP, title, "", id));
            g_free(title);
            n++;
        }
        g_free(id);
        g_free(text);
    }
    g_free(ql);
}

/* ------------------------------------------------------------------ files */
static char *tilde(const char *path)
{
    const char *home = g_get_home_dir();
    size_t n = strlen(home);

    if (strncmp(path, home, n) == 0 && (path[n] == '/' || path[n] == '\0'))
    {
        return g_strconcat("~", path + n, NULL);
    }
    return g_strdup(path);
}

static void rebuild(void);

static void files_done(GObject *source, GAsyncResult *res, gpointer data)
{
    guint gen = GPOINTER_TO_UINT(data);
    GSubprocess *proc = G_SUBPROCESS(source);
    char *out = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(proc, res, &out, NULL, NULL);

    if (ok && gen == S.file_gen && out != NULL)
    {
        if (S.file_hits != NULL)
        {
            g_ptr_array_unref(S.file_hits);
        }
        S.file_hits = g_ptr_array_new_with_free_func(item_free);

        char **lines = g_strsplit(out, "\n", -1);
        char *ql = g_utf8_casefold(S.file_query, -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            if (lines[i][0] == '\0')
            {
                continue;
            }
            char *base = g_path_get_basename(lines[i]);
            char *dir = g_path_get_dirname(lines[i]);
            char *hint = tilde(dir);
            char *bl = g_utf8_casefold(base, -1);
            Item *it = item_new(KIND_FILE, base, hint, lines[i]);

            it->score = g_str_has_prefix(bl, ql) ? 2 : (strstr(bl, ql) != NULL ? 1 : 0);
            g_ptr_array_add(S.file_hits, it);
            g_free(base);
            g_free(dir);
            g_free(hint);
            g_free(bl);
        }
        g_ptr_array_sort(S.file_hits, cmp_items);
        g_strfreev(lines);
        g_free(ql);
        rebuild();
    }
    g_free(out);
    g_object_unref(proc);
}

static gboolean files_start(gpointer data)
{
    (void)data;
    S.file_timer = 0;

    const char *q = gtk_editable_get_text(GTK_EDITABLE(S.entry));
    GError *err = NULL;
    GSubprocess *proc;
    char *home = (char *)g_get_home_dir();

    g_free(S.file_query);
    S.file_query = g_strdup(q);
    S.file_gen++;

    if (S.file_proc != NULL)
    {
        g_subprocess_force_exit(S.file_proc);
        g_clear_object(&S.file_proc);
    }

    if (S.file_bin != NULL)
    {
        proc = g_subprocess_new(
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &err,
            S.file_bin, "--hidden", "--ignore-case", "--fixed-strings", "--max-depth", "7",
            "--max-results", "60", "--exclude", ".git", "--exclude", "node_modules",
            "--exclude", ".cache", "--", q, home, NULL);
    }
    else
    {
        char *glob = g_strdup_printf("*%s*", q);

        proc = g_subprocess_new(
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &err,
            "find", home, "-maxdepth", "6", "-not", "-path", "*/.*", "-iname", glob, NULL);
        g_free(glob);
    }
    if (proc == NULL)
    {
        g_error_free(err);
        return G_SOURCE_REMOVE;
    }
    S.file_proc = g_object_ref(proc);
    g_subprocess_communicate_utf8_async(proc, NULL, NULL, files_done, GUINT_TO_POINTER(S.file_gen));
    return G_SOURCE_REMOVE;
}

static void files_schedule(const char *q)
{
    if (S.file_timer != 0)
    {
        g_source_remove(S.file_timer);
        S.file_timer = 0;
    }
    if (strlen(q) < 2 || (S.scope != SCOPE_ALL && S.scope != SCOPE_FILES))
    {
        S.file_gen++;
        return;
    }
    S.file_timer = g_timeout_add(140, files_start, NULL);
}

/* ------------------------------------------------------------------- list */
static GtkWidget *make_icon_box(const char *glyph)
{
    GtkWidget *box = gtk_center_box_new();

    gtk_widget_add_css_class(box, "ai");
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_center_box_set_center_widget(GTK_CENTER_BOX(box), mg_glyph(glyph, "ai-glyph"));
    return box;
}

static GtkWidget *make_row(Item *it)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *icon;
    GtkWidget *title = gtk_label_new(it->title);
    GtkWidget *hint = gtk_label_new(it->hint);

    gtk_widget_add_css_class(row, "it");

    switch (it->kind)
    {
    case KIND_APP:
    {
        GIcon *gicon = g_app_info_get_icon(it->app);

        icon = gicon != NULL ? gtk_image_new_from_gicon(gicon)
                             : gtk_image_new_from_icon_name("application-x-executable");
        gtk_image_set_pixel_size(GTK_IMAGE(icon), 28);
        gtk_widget_add_css_class(icon, "app-icon");
        break;
    }
    case KIND_FILE:
        icon = make_icon_box(it->hint[0] != '\0' && g_file_test(it->payload, G_FILE_TEST_IS_DIR)
                                 ? MG_G_FOLDER
                                 : MG_G_FILE);
        break;
    case KIND_CLIP:
        icon = make_icon_box(MG_G_CLIPBOARD);
        gtk_widget_add_css_class(title, "mono");
        break;
    case KIND_CALC:
        icon = make_icon_box(MG_G_CALC);
        gtk_widget_add_css_class(title, "calc");
        break;
    case KIND_ACT:
        icon = make_icon_box(it->glyph != NULL ? it->glyph : MG_G_POWER);
        break;
    case KIND_WEB:
        icon = make_icon_box(MG_G_WEB);
        break;
    default:
        icon = make_icon_box(MG_G_TERMINAL);
        break;
    }

    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_widget_add_css_class(hint, "hint");
    gtk_label_set_ellipsize(GTK_LABEL(hint), PANGO_ELLIPSIZE_START);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 34);

    gtk_box_append(GTK_BOX(row), icon);
    gtk_box_append(GTK_BOX(row), title);
    gtk_box_append(GTK_BOX(row), hint);
    return row;
}

static GtkWidget *make_header(const char *text)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_widget_add_css_class(label, "hd");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    return label;
}

static const char *section_name(Kind kind)
{
    switch (kind)
    {
    case KIND_APP:
        return "Applications";
    case KIND_FILE:
        return "Files";
    case KIND_CLIP:
        return "Clipboard";
    case KIND_CMD:
        return "Command";
    case KIND_ACT:
        return "Actions";
    case KIND_WEB:
        return "Web";
    default:
        return NULL;
    }
}

static void activate_index(int idx, gboolean in_terminal);

static void on_row_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    (void)g;
    (void)n;
    (void)x;
    (void)y;
    activate_index(GPOINTER_TO_INT(data), FALSE);
}

static void select_index(int idx)
{
    if (S.items->len == 0)
    {
        S.sel = -1;
        return;
    }
    idx = CLAMP(idx, 0, (int)S.items->len - 1);

    if (S.sel >= 0 && S.sel < (int)S.rows->len)
    {
        gtk_widget_remove_css_class(g_ptr_array_index(S.rows, S.sel), "sel");
    }
    S.sel = idx;

    GtkWidget *row = g_ptr_array_index(S.rows, idx);

    gtk_widget_add_css_class(row, "sel");

    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(S.scroller));
    graphene_rect_t r;

    if (idx == 0)
    {
        gtk_adjustment_set_value(adj, 0);
    }
    else if (gtk_widget_compute_bounds(row, S.list, &r))
    {
        double top = r.origin.y;
        double bottom = top + r.size.height;
        double v = gtk_adjustment_get_value(adj);
        double page = gtk_adjustment_get_page_size(adj);

        if (top < v + 30)
        {
            gtk_adjustment_set_value(adj, MAX(0, top - 30));
        }
        else if (bottom > v + page)
        {
            gtk_adjustment_set_value(adj, bottom - page + 6);
        }
    }
}

static void render(void)
{
    GtkWidget *child;
    Kind last = (Kind)-1;

    while ((child = gtk_widget_get_first_child(S.list)) != NULL)
    {
        gtk_box_remove(GTK_BOX(S.list), child);
    }
    g_ptr_array_set_size(S.rows, 0);

    for (guint i = 0; i < S.items->len; i++)
    {
        Item *it = g_ptr_array_index(S.items, i);

        if (it->kind != last)
        {
            const char *name = section_name(it->kind);

            if (name != NULL)
            {
                gtk_box_append(GTK_BOX(S.list), make_header(name));
            }
            last = it->kind;
        }

        GtkWidget *row = make_row(it);
        GtkGesture *click = gtk_gesture_click_new();

        g_signal_connect(click, "released", G_CALLBACK(on_row_click), GINT_TO_POINTER((int)i));
        gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(click));
        gtk_box_append(GTK_BOX(S.list), row);
        g_ptr_array_add(S.rows, row);
    }

    if (S.items->len == 0 && gtk_editable_get_text(GTK_EDITABLE(S.entry))[0] != '\0')
    {
        GtkWidget *none = gtk_label_new("No results");

        gtk_widget_add_css_class(none, "none");
        gtk_box_append(GTK_BOX(S.list), none);
    }

    gtk_widget_set_visible(S.scroller, S.items->len > 0 ||
                                           gtk_editable_get_text(GTK_EDITABLE(S.entry))[0] != '\0');
    S.sel = -1;
    select_index(0);
}

static void rebuild(void)
{
    const char *q = gtk_editable_get_text(GTK_EDITABLE(S.entry));
    char *qc = g_utf8_casefold(g_strstrip(g_strdup(q)), -1);
    char *qraw = g_strstrip(g_strdup(q));

    g_ptr_array_set_size(S.items, 0);

    char *web_title = NULL, *web_hint = NULL, *web_url = NULL;

    if (qraw[0] == '>')
    {
        const char *cmd = g_strstrip(qraw + 1);

        if (cmd[0] != '\0')
        {
            g_ptr_array_add(S.items, item_new(KIND_CMD, cmd, "Run in kitty (Ctrl+Return: in the background)", cmd));
        }
    }
    else if (S.scope == SCOPE_ALL && ex_web_keyword(qraw, &web_title, &web_hint, &web_url))
    {
        g_ptr_array_add(S.items, item_new(KIND_WEB, web_title, web_hint, web_url));
    }
    else
    {
        double value;
        char *conv_title = NULL, *conv_copy = NULL;
        gboolean answered = FALSE;

        if (S.scope == SCOPE_ALL && ex_web_address(qraw, &web_title, &web_url))
        {
            g_ptr_array_add(S.items, item_new(KIND_WEB, web_title, "Open in browser", web_url));
        }
        if (S.scope == SCOPE_ALL)
        {
            MgConvKind ck = mg_convert(qraw, &conv_title, &conv_copy);

            if (ck != MG_CONV_NONE)
            {
                char *hint = ck == MG_CONV_CURRENCY ? ex_rates_hint() : g_strdup("Return to copy");

                g_ptr_array_add(S.items, item_new(KIND_CALC, conv_title, hint, conv_copy));
                g_free(hint);
                answered = TRUE;
            }
            else if (mg_calc(qraw, &value))
            {
                char *res = mg_calc_format(value);
                char *title = g_strdup_printf("%s = %s", qraw, res);

                g_ptr_array_add(S.items, item_new(KIND_CALC, title, "Return to copy", res));
                g_free(title);
                g_free(res);
                answered = TRUE;
            }
            g_free(conv_title);
            g_free(conv_copy);
        }
        if (S.scope == SCOPE_ALL || S.scope == SCOPE_APPS)
        {
            collect_apps(qc, S.items, S.scope == SCOPE_APPS ? 20 : (qc[0] == '\0' ? 6 : MAX_APPS));
        }
        if (S.scope == SCOPE_ALL)
        {
            for (guint i = 0; i < ex_action_count(); i++)
            {
                if (!ex_action_match(i, qc))
                {
                    continue;
                }
                const ExAction *a = ex_action(i);
                gboolean armed = S.armed != NULL && strcmp(S.armed, a->command) == 0;
                char *title = armed ? g_strdup_printf("%s? Press Return again", a->title)
                                    : g_strdup(a->title);
                Item *it = item_new(KIND_ACT, title, a->confirm ? "Asks to confirm" : "", a->command);

                it->glyph = a->glyph;
                it->confirm = a->confirm;
                g_ptr_array_add(S.items, it);
                g_free(title);
            }
        }
        if ((S.scope == SCOPE_ALL || S.scope == SCOPE_FILES) && S.file_hits != NULL &&
            S.file_query != NULL && strcmp(S.file_query, q) == 0)
        {
            int limit = S.scope == SCOPE_FILES ? 30 : MAX_FILES;

            for (guint i = 0; i < S.file_hits->len && (int)i < limit; i++)
            {
                Item *src = g_ptr_array_index(S.file_hits, i);

                g_ptr_array_add(S.items, item_new(KIND_FILE, src->title, src->hint, src->payload));
            }
        }
        if (S.scope == SCOPE_CLIP || (S.scope == SCOPE_ALL && qc[0] != '\0'))
        {
            collect_clips(qraw, S.items, S.scope == SCOPE_CLIP ? 30 : MAX_CLIPS);
        }
        g_free(web_title);
        g_free(web_hint);
        g_free(web_url);
        web_title = web_hint = web_url = NULL;
        if (S.scope == SCOPE_ALL && !answered && qraw[0] != '\0' &&
            ex_web_fallback(qraw, &web_title, &web_hint, &web_url))
        {
            g_ptr_array_add(S.items, item_new(KIND_WEB, web_title, web_hint, web_url));
        }
    }
    g_free(web_title);
    g_free(web_hint);
    g_free(web_url);

    g_free(qc);
    g_free(qraw);
    render();
}

/* ---------------------------------------------------------------- actions */
static void hide_window(void)
{
    gtk_widget_set_visible(GTK_WIDGET(S.win), FALSE);
}

static void activate_index(int idx, gboolean in_terminal)
{
    if (idx < 0 || idx >= (int)S.items->len)
    {
        return;
    }
    Item *it = g_ptr_array_index(S.items, idx);

    switch (it->kind)
    {
    case KIND_APP:
        launch_app(it, in_terminal);
        break;
    case KIND_FILE:
        mg_spawn("xdg-open", it->payload, NULL);
        break;
    case KIND_CLIP:
        mg_spawn("sh", "-c", "printf '%s' \"$1\" | cliphist decode | wl-copy", "sh", it->payload, NULL);
        break;
    case KIND_CALC:
        mg_spawn("sh", "-c", "printf '%s' \"$1\" | wl-copy", "sh", it->payload, NULL);
        break;
    case KIND_WEB:
        mg_spawn("xdg-open", it->payload, NULL);
        break;
    case KIND_ACT:
        if (it->confirm && (S.armed == NULL || strcmp(S.armed, it->payload) != 0))
        {
            /* First Return arms the action, the second one runs it. */
            g_free(S.armed);
            S.armed = g_strdup(it->payload);
            rebuild();
            select_index(idx);
            return;
        }
        mg_spawn("sh", "-c", it->payload, NULL);
        break;
    case KIND_CMD:
        if (in_terminal)
        {
            mg_spawn("sh", "-c", it->payload, NULL); /* Ctrl+Return: quietly in the background */
        }
        else
        {
            /* Return: a plain kitty window runs it and stays open as a shell afterwards */
            mg_spawn("kitty", "sh", "-c", "eval \"$1\"; exec \"${SHELL:-sh}\"", "sh", it->payload, NULL);
        }
        break;
    }
    hide_window();
}

static void set_scope(Scope scope)
{
    g_clear_pointer(&S.armed, g_free);
    S.scope = scope;
    gtk_label_set_text(GTK_LABEL(S.scope_chip), SCOPE_NAMES[scope]);
    gtk_widget_set_visible(S.scope_chip, scope != SCOPE_ALL);
    files_schedule(gtk_editable_get_text(GTK_EDITABLE(S.entry)));
    rebuild();
}

static void on_changed(GtkEditable *e, gpointer data)
{
    (void)data;
    g_clear_pointer(&S.armed, g_free);
    files_schedule(gtk_editable_get_text(e));
    rebuild();
}

static gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode,
                       GdkModifierType state, gpointer data)
{
    (void)c;
    (void)keycode;
    (void)data;
    gboolean ctrl = (state & GDK_CONTROL_MASK) != 0;
    gboolean shift = (state & GDK_SHIFT_MASK) != 0;

    switch (keyval)
    {
    case GDK_KEY_Escape:
        hide_window();
        return TRUE;
    case GDK_KEY_Down:
        select_index(S.sel + 1);
        return TRUE;
    case GDK_KEY_Up:
        select_index(S.sel - 1);
        return TRUE;
    case GDK_KEY_Page_Down:
        select_index(S.sel + 5);
        return TRUE;
    case GDK_KEY_Page_Up:
        select_index(S.sel - 5);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        activate_index(S.sel, ctrl);
        return TRUE;
    case GDK_KEY_Tab:
        set_scope((Scope)((S.scope + 1) % SCOPE_COUNT));
        return TRUE;
    case GDK_KEY_ISO_Left_Tab:
        set_scope((Scope)((S.scope + SCOPE_COUNT - 1) % SCOPE_COUNT));
        return TRUE;
    default:
        break;
    }
    if (ctrl && !shift)
    {
        switch (keyval)
        {
        case GDK_KEY_n:
        case GDK_KEY_j:
            select_index(S.sel + 1);
            return TRUE;
        case GDK_KEY_p:
        case GDK_KEY_k:
            select_index(S.sel - 1);
            return TRUE;
        default:
            break;
        }
    }
    return FALSE;
}

static void on_root_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    (void)g;
    (void)n;
    (void)data;
    if (mg_point_outside(S.card, GTK_WIDGET(S.win), x, y))
    {
        hide_window();
    }
}

static void on_active_changed(GObject *obj, GParamSpec *pspec, gpointer data)
{
    (void)pspec;
    (void)data;
    /* Lost focus (another surface took the keyboard): close. */
    if (g_getenv("MACGLASS_KEEP_OPEN") != NULL)
    {
        return;
    }
    if (!gtk_window_is_active(GTK_WINDOW(obj)) && gtk_widget_get_visible(GTK_WIDGET(obj)) &&
        mg_now_ms() - S.shown_at > 400)
    {
        hide_window();
    }
}

static void rates_changed(void)
{
    if (gtk_widget_get_visible(GTK_WIDGET(S.win)))
    {
        rebuild();
    }
}

static void show_window(Scope scope)
{
    g_clear_pointer(&S.armed, g_free);
    ex_rates_refresh(rates_changed);
    clip_refresh();
    apps_reload();
    S.shown_at = mg_now_ms();
    gtk_editable_set_text(GTK_EDITABLE(S.entry), "");
    g_clear_pointer(&S.file_hits, g_ptr_array_unref);
    S.scope = scope;
    gtk_label_set_text(GTK_LABEL(S.scope_chip), SCOPE_NAMES[scope]);
    gtk_widget_set_visible(S.scope_chip, scope != SCOPE_ALL);
    rebuild();
    gtk_window_present(S.win);
    gtk_widget_grab_focus(S.entry);
}

/* ------------------------------------------------------------------- build */
static void build_ui(void)
{
    mg_style_init("spotlight.css");
    ex_init();

    S.items = g_ptr_array_new_with_free_func(item_free);
    S.rows = g_ptr_array_new();
    S.sel = -1;
    S.file_bin = g_find_program_in_path("fd");
    if (S.file_bin == NULL)
    {
        S.file_bin = g_find_program_in_path("fdfind");
    }
    freq_load();
    apps_reload();

    S.win = mg_overlay_new(S.app, "macglass-spotlight");

    S.card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(S.card, "sp");
    gtk_widget_set_size_request(S.card, 720, -1);
    gtk_widget_set_halign(S.card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(S.card, GTK_ALIGN_START);
    gtk_widget_set_margin_top(S.card, 200);

    GtkWidget *input = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);

    gtk_widget_add_css_class(input, "in");
    gtk_box_append(GTK_BOX(input), mg_glyph(MG_G_SEARCH, "in-glyph"));

    S.entry = gtk_text_new();
    gtk_widget_set_hexpand(S.entry, TRUE);
    gtk_text_set_placeholder_text(GTK_TEXT(S.entry), "Spotlight Search");
    gtk_widget_add_css_class(S.entry, "in-text");
    g_signal_connect(S.entry, "changed", G_CALLBACK(on_changed), NULL);
    gtk_box_append(GTK_BOX(input), S.entry);

    S.scope_chip = gtk_label_new("All");
    gtk_widget_add_css_class(S.scope_chip, "chip");
    gtk_widget_set_visible(S.scope_chip, FALSE);
    gtk_box_append(GTK_BOX(input), S.scope_chip);
    gtk_box_append(GTK_BOX(S.card), input);

    S.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    S.scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(S.scroller), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(S.scroller), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(S.scroller), 520);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(S.scroller), S.list);
    gtk_box_append(GTK_BOX(S.card), S.scroller);

    GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);

    gtk_widget_add_css_class(foot, "ft");
    gtk_box_append(GTK_BOX(foot), gtk_label_new("Return open"));
    gtk_box_append(GTK_BOX(foot), gtk_label_new("Ctrl+Return in terminal"));
    gtk_box_append(GTK_BOX(foot), gtk_label_new("Tab switch: all, apps, files, clipboard"));
    gtk_box_append(GTK_BOX(S.card), foot);

    gtk_window_set_child(S.win, S.card);

    GtkEventController *keys = gtk_event_controller_key_new();

    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(GTK_WIDGET(S.win), keys);

    GtkGesture *click = gtk_gesture_click_new();

    g_signal_connect(click, "pressed", G_CALLBACK(on_root_click), NULL);
    gtk_widget_add_controller(GTK_WIDGET(S.win), GTK_EVENT_CONTROLLER(click));

    g_signal_connect(S.win, "notify::is-active", G_CALLBACK(on_active_changed), NULL);
}

/* ------------------------------------------------------------ application */
static void on_startup(GApplication *app, gpointer data)
{
    (void)data;
    S.app = GTK_APPLICATION(app);
    g_application_hold(app);
    build_ui();
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer data)
{
    (void)data;
    int argc = 0;
    char **argv = g_application_command_line_get_arguments(cl, &argc);
    const char *cmd = argc > 1 ? argv[1] : "toggle";
    gboolean visible = gtk_widget_get_visible(GTK_WIDGET(S.win));

    if (g_strcmp0(cmd, "quit") == 0)
    {
        g_application_quit(app);
    }
    else if (g_strcmp0(cmd, "preload") == 0)
    {
        /* resident and hidden; nothing to show */
    }
    else if (g_strcmp0(cmd, "clipboard") == 0)
    {
        if (visible && S.scope == SCOPE_CLIP)
        {
            hide_window();
        }
        else
        {
            show_window(SCOPE_CLIP);
        }
    }
    else if (visible)
    {
        hide_window();
    }
    else
    {
        show_window(SCOPE_ALL);
    }
    g_strfreev(argv);
    return 0;
}

int main(int argc, char **argv)
{
    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);

    g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);
    return status;
}
