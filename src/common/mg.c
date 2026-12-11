#include "mg.h"

#include <string.h>

typedef struct
{
    MgRunDone done;
    gpointer user;
} RunCtx;

static void run_finished(GObject *source, GAsyncResult *res, gpointer data)
{
    RunCtx *ctx = data;
    GSubprocess *proc = G_SUBPROCESS(source);
    char *out = NULL;
    gboolean ok = FALSE;

    if (g_subprocess_communicate_utf8_finish(proc, res, &out, NULL, NULL))
    {
        ok = g_subprocess_get_successful(proc);
    }
    if (out == NULL)
    {
        out = g_strdup("");
    }
    if (ctx->done != NULL)
    {
        ctx->done(ok, out, ctx->user);
    }
    g_free(out);
    g_free(ctx);
    g_object_unref(proc);
}

void mg_run_argv(const char *const *argv, MgRunDone done, gpointer user)
{
    GError *err = NULL;
    GSubprocess *proc = g_subprocess_newv(
        argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &err);

    if (proc == NULL)
    {
        if (done != NULL)
        {
            done(FALSE, err->message, user);
        }
        g_error_free(err);
        return;
    }

    RunCtx *ctx = g_new0(RunCtx, 1);
    ctx->done = done;
    ctx->user = user;
    g_subprocess_communicate_utf8_async(proc, NULL, NULL, run_finished, ctx);
}

static const char **collect_args(const char *first, va_list ap)
{
    GPtrArray *arr = g_ptr_array_new();
    const char *a = first;

    while (a != NULL)
    {
        g_ptr_array_add(arr, (gpointer)a);
        a = va_arg(ap, const char *);
    }
    g_ptr_array_add(arr, NULL);
    return (const char **)g_ptr_array_free(arr, FALSE);
}

void mg_run(MgRunDone done, gpointer user, const char *first, ...)
{
    va_list ap;

    va_start(ap, first);
    const char **argv = collect_args(first, ap);
    va_end(ap);
    mg_run_argv(argv, done, user);
    g_free(argv);
}

void mg_spawn(const char *first, ...)
{
    va_list ap;

    va_start(ap, first);
    const char **argv = collect_args(first, ap);
    va_end(ap);

    GError *err = NULL;

    if (!g_spawn_async(NULL, (char **)argv, NULL,
                       G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                       NULL, NULL, NULL, &err))
    {
        g_printerr("macglass: cannot start %s: %s\n", first, err->message);
        g_error_free(err);
    }
    g_free(argv);
}

char *mg_script_path(const char *name)
{
    const char *dir = g_getenv("MACGLASS_SCRIPTS");

    if (dir != NULL && dir[0] != '\0')
    {
        return g_build_filename(dir, name, NULL);
    }
    return g_build_filename(g_get_home_dir(), ".config", "eww", "scripts", name, NULL);
}

void mg_script(MgRunDone done, gpointer user, const char *name, ...)
{
    va_list ap;
    char *path = mg_script_path(name);
    GPtrArray *arr = g_ptr_array_new();
    const char *a;

    g_ptr_array_add(arr, path);
    va_start(ap, name);
    while ((a = va_arg(ap, const char *)) != NULL)
    {
        g_ptr_array_add(arr, (gpointer)a);
    }
    va_end(ap);
    g_ptr_array_add(arr, NULL);

    mg_run_argv((const char *const *)arr->pdata, done, user);
    g_ptr_array_free(arr, TRUE);
    g_free(path);
}

static char *read_file(const char *path)
{
    char *text = NULL;

    if (!g_file_get_contents(path, &text, NULL, NULL))
    {
        return NULL;
    }
    return text;
}

static void on_css_error(GtkCssProvider *provider, GtkCssSection *section, GError *error,
                         gpointer user)
{
    (void)provider;
    (void)user;
    char *where = section != NULL ? gtk_css_section_to_string(section) : g_strdup("?");

    g_printerr("macglass: css %s: %s\n", where, error->message);
    g_free(where);
}

void mg_style_init(const char *stylesheet)
{
    GtkSettings *settings = gtk_settings_get_default();

    /* Same look on every machine, whatever GTK theme the desktop uses. */
    g_object_set(settings, "gtk-theme-name", "Adwaita",
                 "gtk-application-prefer-dark-theme", TRUE, NULL);

    const char *cfg = g_getenv("MACGLASS_CONFIG");
    char *dir = (cfg != NULL && cfg[0] != '\0')
                    ? g_strdup(cfg)
                    : g_build_filename(g_get_user_config_dir(), "macglass", NULL);
    char *pal_path = g_build_filename(dir, "palette.css", NULL);
    char *css_path = g_build_filename(dir, stylesheet, NULL);
    char *pal = read_file(pal_path);
    char *css = read_file(css_path);

    if (pal == NULL || css == NULL)
    {
        g_printerr("macglass: missing %s or %s (run install.sh)\n", pal_path, css_path);
    }
    else
    {
        /* Resolve the palette ourselves instead of relying on @define-color,
         * so any GTK version sees plain literal colors. Longest names first,
         * because mg_tile is a prefix of mg_tile_hover. */
        GString *all = g_string_new(css);
        GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
        GPtrArray *values = g_ptr_array_new_with_free_func(g_free);
        char **lines = g_strsplit(pal, "\n", -1);

        for (int i = 0; lines[i] != NULL; i++)
        {
            const char *prefix = "@define-color ";
            if (!g_str_has_prefix(lines[i], prefix))
            {
                continue;
            }
            char *rest = lines[i] + strlen(prefix);
            char *sp = strchr(rest, ' ');
            char *semi = strrchr(rest, ';');
            if (sp == NULL || semi == NULL || semi < sp)
            {
                continue;
            }
            g_ptr_array_add(names, g_strndup(rest, (gsize)(sp - rest)));
            g_ptr_array_add(values, g_strndup(sp + 1, (gsize)(semi - sp - 1)));
        }
        g_strfreev(lines);
        for (guint pass = 0; pass < names->len; pass++)
        {
            guint best = G_MAXUINT;
            gsize best_len = 0;

            for (guint i = 0; i < names->len; i++)
            {
                gsize len = names->pdata[i] != NULL ? strlen(names->pdata[i]) : 0;
                if (len > best_len)
                {
                    best_len = len;
                    best = i;
                }
            }
            if (best == G_MAXUINT)
            {
                break;
            }
            char *needle = g_strconcat("@", (char *)names->pdata[best], NULL);
            g_string_replace(all, needle, values->pdata[best], 0);
            g_free(needle);
            g_free(names->pdata[best]);
            names->pdata[best] = NULL;
        }
        g_ptr_array_free(names, TRUE);
        g_ptr_array_free(values, TRUE);

        GtkCssProvider *provider = gtk_css_provider_new();

        g_signal_connect(provider, "parsing-error", G_CALLBACK(on_css_error), NULL);
        gtk_css_provider_load_from_string(provider, all->str);
        gtk_style_context_add_provider_for_display(
            gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
            GTK_STYLE_PROVIDER_PRIORITY_USER);
        g_object_unref(provider);
        g_printerr("macglass: style %s loaded (%u bytes, build %s)\n", stylesheet,
                   (unsigned)all->len, __DATE__ " " __TIME__);
        g_string_free(all, TRUE);
    }
    g_free(pal);
    g_free(css);
    g_free(pal_path);
    g_free(css_path);
    g_free(dir);
}

GtkWindow *mg_overlay_new(GtkApplication *app, const char *ns)
{
    GtkWindow *win = GTK_WINDOW(gtk_window_new());

    gtk_window_set_application(win, app);
    gtk_window_set_decorated(win, FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(win), "mg-root");

    gtk_layer_init_for_window(win);
    gtk_layer_set_namespace(win, ns);
    gtk_layer_set_layer(win, GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_anchor(win, GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(win, GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(win, GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(win, GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    gtk_layer_set_exclusive_zone(win, -1);
    gtk_layer_set_keyboard_mode(win, GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    return win;
}

GtkWidget *mg_glyph(const char *glyph, const char *css_class)
{
    GtkWidget *label = gtk_label_new(glyph);

    gtk_widget_add_css_class(label, "glyph");
    if (css_class != NULL)
    {
        gtk_widget_add_css_class(label, css_class);
    }
    return label;
}

gboolean mg_point_outside(GtkWidget *widget, GtkWidget *root, double x, double y)
{
    graphene_rect_t rect;

    if (!gtk_widget_compute_bounds(widget, root, &rect))
    {
        return TRUE;
    }
    graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y);
    return !graphene_rect_contains_point(&rect, &p);
}

gint64 mg_now_ms(void)
{
    return g_get_monotonic_time() / 1000;
}

int mg_monitor_height(void)
{
    GdkDisplay *display = gdk_display_get_default();
    GListModel *mons = gdk_display_get_monitors(display);
    GdkMonitor *mon = g_list_model_get_n_items(mons) > 0 ? g_list_model_get_item(mons, 0) : NULL;
    int h = 1080;

    if (mon != NULL)
    {
        GdkRectangle geo;

        gdk_monitor_get_geometry(mon, &geo);
        if (geo.height > 0)
        {
            h = geo.height;
        }
        g_object_unref(mon);
    }
    return h;
}
