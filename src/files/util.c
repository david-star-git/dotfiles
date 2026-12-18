/* util.c : small helpers shared by the Files modules. */
#include "fm.h"

#include <gio/gdesktopappinfo.h>
#include <string.h>

char *fm_format_size(gint64 bytes)
{
    return g_format_size_full((guint64)bytes, G_FORMAT_SIZE_DEFAULT);
}

char *fm_format_date(GFileInfo *info, const char *attr)
{
    if (!g_file_info_has_attribute(info, attr))
    {
        return g_strdup("--");
    }
    GDateTime *dt = g_file_info_get_modification_date_time(info);

    if (dt == NULL || strcmp(attr, G_FILE_ATTRIBUTE_TIME_MODIFIED) != 0)
    {
        guint64 t = g_file_info_get_attribute_uint64(info, attr);

        if (dt != NULL)
        {
            g_date_time_unref(dt);
        }
        dt = g_date_time_new_from_unix_local((gint64)t);
    }
    GDateTime *now = g_date_time_new_now_local();
    GDateTime *yesterday = g_date_time_add_days(now, -1);
    char *out;

    if (g_date_time_get_year(dt) == g_date_time_get_year(now) &&
        g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(now))
    {
        char *t = g_date_time_format(dt, "%H:%M");

        out = g_strdup_printf("Today, %s", t);
        g_free(t);
    }
    else if (g_date_time_get_year(dt) == g_date_time_get_year(yesterday) &&
             g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(yesterday))
    {
        char *t = g_date_time_format(dt, "%H:%M");

        out = g_strdup_printf("Yesterday, %s", t);
        g_free(t);
    }
    else if (g_date_time_get_year(dt) == g_date_time_get_year(now))
    {
        out = g_date_time_format(dt, "%-d %b, %H:%M");
    }
    else
    {
        out = g_date_time_format(dt, "%-d %b %Y");
    }
    g_date_time_unref(dt);
    g_date_time_unref(now);
    g_date_time_unref(yesterday);
    return out;
}

char *fm_kind_text(GFileInfo *info)
{
    if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY)
    {
        return g_strdup("Folder");
    }
    const char *ct = g_file_info_get_content_type(info);

    if (g_file_info_get_is_symlink(info) && ct == NULL)
    {
        return g_strdup("Alias");
    }
    if (ct == NULL)
    {
        return g_strdup("Document");
    }
    char *desc = g_content_type_get_description(ct);

    if (desc == NULL)
    {
        return g_strdup(ct);
    }
    return desc;
}

GFile *fm_info_file(GFileInfo *info)
{
    GObject *o = g_file_info_get_attribute_object(info, "standard::file");

    return o != NULL ? G_FILE(o) : NULL;
}

/* sftp and ftp backends do not always report is-hidden / is-backup; the getters complain then */
gboolean fm_dir_monitorable(GFile *dir)
{
    return dir == NULL || g_file_is_native(dir) || g_file_has_uri_scheme(dir, "trash");
}

gboolean fm_info_hidden(GFileInfo *info)
{
    const char *name = g_file_info_get_name(info);

    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN))
    {
        if (g_file_info_get_is_hidden(info))
        {
            return TRUE;
        }
    }
    else if (name != NULL && name[0] == '.')
    {
        return TRUE;
    }
    if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_BACKUP))
    {
        return g_file_info_get_is_backup(info);
    }
    return name != NULL && g_str_has_suffix(name, "~");
}

gboolean fm_info_is_dir(GFileInfo *info)
{
    GFileType t = g_file_info_get_file_type(info);

    if (t == G_FILE_TYPE_DIRECTORY)
    {
        return TRUE;
    }
    /* A symlink to a folder reports as symbolic link with a directory content type. */
    const char *ct = g_file_info_get_content_type(info);

    return t == G_FILE_TYPE_SYMBOLIC_LINK && ct != NULL && strcmp(ct, "inode/directory") == 0;
}

char *fm_file_path_or_uri(GFile *f)
{
    char *p = g_file_get_path(f);

    return p != NULL ? p : g_file_get_uri(f);
}

char *fm_display_path(GFile *f)
{
    char *arch = fm_arch_display_path(f);

    if (arch != NULL)
    {
        return arch;
    }
    char *p = g_file_get_path(f);

    if (p == NULL)
    {
        return g_file_get_uri(f);
    }
    const char *home = g_get_home_dir();
    size_t hl = strlen(home);

    if (strcmp(p, home) == 0)
    {
        g_free(p);
        return g_strdup("~");
    }
    if (strncmp(p, home, hl) == 0 && p[hl] == '/')
    {
        char *out = g_strconcat("~", p + hl, NULL);

        g_free(p);
        return out;
    }
    return p;
}

GFile *fm_file_from_arg(const char *arg)
{
    if (arg == NULL || arg[0] == '\0')
    {
        return g_file_new_for_path(g_get_home_dir());
    }
    if (arg[0] == '~' && (arg[1] == '\0' || arg[1] == '/'))
    {
        char *p = g_build_filename(g_get_home_dir(), arg[1] == '/' ? arg + 2 : "", NULL);
        GFile *f = g_file_new_for_path(p);

        g_free(p);
        return f;
    }
    if (strstr(arg, "://") != NULL || g_str_has_prefix(arg, "trash:") || g_str_has_prefix(arg, "file:"))
    {
        return g_file_new_for_uri(arg);
    }
    return g_file_new_for_commandline_arg(arg);
}

const char *fm_ckey(GFileInfo *info)
{
    const char *key = g_object_get_data(G_OBJECT(info), "fm-ckey");

    if (key == NULL)
    {
        const char *name = g_file_info_get_display_name(info);
        char *k = g_utf8_collate_key_for_filename(name != NULL ? name : "", -1);

        g_object_set_data_full(G_OBJECT(info), "fm-ckey", k, g_free);
        key = k;
    }
    return key;
}

GtkWidget *fm_glyph_button(const char *glyph, const char *tip, const char *css)
{
    GtkWidget *b = gtk_button_new();

    gtk_button_set_child(GTK_BUTTON(b), mg_glyph(glyph, NULL));
    gtk_widget_add_css_class(b, "tb");
    if (css != NULL)
    {
        gtk_widget_add_css_class(b, css);
    }
    if (tip != NULL)
    {
        gtk_widget_set_tooltip_text(b, tip);
    }
    gtk_widget_set_focusable(b, FALSE);
    return b;
}

void fm_clear_children(GtkWidget *box)
{
    GtkWidget *c;

    while ((c = gtk_widget_get_first_child(box)) != NULL)
    {
        gtk_widget_unparent(c);
    }
}

gboolean fm_file_is_archive(GFileInfo *info)
{
    const char *ct = g_file_info_get_content_type(info);

    if (ct == NULL)
    {
        return FALSE;
    }
    static const char *const types[] = {
        "application/zip",          "application/x-tar",       "application/x-compressed-tar",
        "application/x-7z-compressed", "application/x-rar",    "application/vnd.rar",
        "application/gzip",         "application/x-xz",        "application/x-bzip2",
        "application/zstd",         "application/x-zstd-compressed-tar",
        "application/x-xz-compressed-tar", "application/x-bzip-compressed-tar",
        "application/x-bzip2-compressed-tar", "application/x-lzma-compressed-tar", NULL
    };

    for (int i = 0; types[i] != NULL; i++)
    {
        if (g_content_type_is_a(ct, types[i]))
        {
            return TRUE;
        }
    }
    return FALSE;
}

gboolean fm_file_is_texty(GFileInfo *info)
{
    const char *ct = g_file_info_get_content_type(info);

    return ct != NULL && (g_content_type_is_a(ct, "text/plain") || g_content_type_is_a(ct, "application/json") ||
                          g_content_type_is_a(ct, "application/x-shellscript") ||
                          g_content_type_is_a(ct, "application/xml") || g_content_type_is_a(ct, "application/toml") ||
                          g_content_type_is_a(ct, "application/x-yaml"));
}

gboolean fm_file_is_image(GFileInfo *info)
{
    const char *ct = g_file_info_get_content_type(info);

    return ct != NULL && g_str_has_prefix(ct, "image/");
}

/* --------------------------------------------------------------- menus */
typedef struct
{
    GtkWidget *popover;
    void (*cb)(gpointer);
    gpointer data;
} MenuClick;

static void on_menu_click(GtkButton *b, gpointer data)
{
    MenuClick *mc = data;
    GtkWidget *top = mc->popover;

    /* close the whole chain of popovers */
    while (top != NULL)
    {
        GtkWidget *par = gtk_widget_get_parent(top);

        gtk_popover_popdown(GTK_POPOVER(top));
        top = (par != NULL) ? gtk_widget_get_ancestor(par, GTK_TYPE_POPOVER) : NULL;
    }
    if (mc->cb != NULL)
    {
        mc->cb(mc->data);
    }
}

static void on_sub_click(GtkButton *b, gpointer data)
{
    gtk_popover_popup(GTK_POPOVER(data));
}

static gboolean unparent_idle(gpointer data)
{
    gtk_widget_unparent(GTK_WIDGET(data));
    g_object_unref(data);
    return G_SOURCE_REMOVE;
}

static void on_popover_closed(GtkPopover *p, gpointer data)
{
    g_idle_add(unparent_idle, g_object_ref(p));
}

static void on_sub_button_destroy(GtkWidget *b, gpointer data)
{
    gtk_widget_unparent(GTK_WIDGET(data));
}

static GtkWidget *build_menu(const FmMenuItem *items, guint n, GtkWidget *popover)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    gtk_widget_add_css_class(box, "fm-menu");
    for (guint i = 0; i < n; i++)
    {
        const FmMenuItem *it = &items[i];

        if (it->separator && i > 0)
        {
            GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);

            gtk_widget_add_css_class(sep, "fm-menu-sep");
            gtk_box_append(GTK_BOX(box), sep);
        }
        GtkWidget *b = gtk_button_new();
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget *lab = gtk_label_new(it->label);

        gtk_widget_add_css_class(b, "fm-menu-item");
        gtk_button_set_has_frame(GTK_BUTTON(b), FALSE);
        gtk_widget_set_focus_on_click(b, FALSE);
        if (it->icon != NULL)
        {
            GtkWidget *img = gtk_image_new_from_gicon(it->icon);

            gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
            gtk_box_append(GTK_BOX(row), img);
        }
        gtk_label_set_xalign(GTK_LABEL(lab), 0.0f);
        gtk_widget_set_hexpand(lab, TRUE);
        gtk_box_append(GTK_BOX(row), lab);
        if (it->hint != NULL)
        {
            GtkWidget *h = gtk_label_new(it->hint);

            gtk_widget_add_css_class(h, "fm-menu-hint");
            gtk_box_append(GTK_BOX(row), h);
        }
        if (it->sub != NULL)
        {
            gtk_box_append(GTK_BOX(row), mg_glyph(MG_G_CHEV_RIGHT, "fm-menu-hint"));
        }
        gtk_button_set_child(GTK_BUTTON(b), row);
        gtk_widget_set_sensitive(b, !it->disabled);
        if (it->sub != NULL)
        {
            GtkWidget *sp = gtk_popover_new();

            gtk_widget_add_css_class(sp, "fm-popover");
            gtk_popover_set_has_arrow(GTK_POPOVER(sp), FALSE);
            gtk_popover_set_position(GTK_POPOVER(sp), GTK_POS_RIGHT);
            gtk_popover_set_child(GTK_POPOVER(sp), build_menu(it->sub, it->n_sub, sp));
            gtk_widget_set_parent(sp, b);
            g_signal_connect(b, "clicked", G_CALLBACK(on_sub_click), sp);
            g_signal_connect(b, "destroy", G_CALLBACK(on_sub_button_destroy), sp);
        }
        else
        {
            MenuClick *mc = g_new0(MenuClick, 1);

            mc->popover = popover;
            mc->cb = it->cb;
            mc->data = it->data;
            g_object_set_data_full(G_OBJECT(b), "fm-mc", mc, g_free);
            g_signal_connect(b, "clicked", G_CALLBACK(on_menu_click), mc);
        }
        gtk_box_append(GTK_BOX(box), b);
    }
    return box;
}

void fm_menu_popup(GtkWidget *parent, double x, double y, const FmMenuItem *items, guint n)
{
    GtkWidget *pop = gtk_popover_new();
    GdkRectangle r = { (int)x, (int)y, 1, 1 };

    gtk_widget_add_css_class(pop, "fm-popover");
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_BOTTOM);
    gtk_widget_set_halign(pop, GTK_ALIGN_START);
    GtkWidget *menu = build_menu(items, n, pop);

    gtk_popover_set_child(GTK_POPOVER(pop), menu);
    gtk_widget_set_parent(pop, parent);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &r);
    g_signal_connect(pop, "closed", G_CALLBACK(on_popover_closed), NULL);
    gtk_popover_popup(GTK_POPOVER(pop));
    /* keyboard: focus the first entry so the arrow keys work */
    gtk_widget_child_focus(menu, GTK_DIR_TAB_FORWARD);
}

/* ------------------------------------------------------------ launching apps */
static char *file_arg(GFile *f)
{
    char *p = g_file_get_path(f);

    return p != NULL ? p : g_file_get_uri(f);
}

/* Replace the Desktop Entry field codes in one Exec token. FILES are the
 * arguments. Returns a list of tokens (a %F or %U token can expand to many). */
static void expand_token(GPtrArray *out, const char *tok, GList *files, const char *name)
{
    if (strcmp(tok, "%F") == 0 || strcmp(tok, "%U") == 0)
    {
        for (GList *l = files; l != NULL; l = l->next)
        {
            g_ptr_array_add(out, file_arg(l->data));
        }
        return;
    }
    GString *s = g_string_new(NULL);

    for (const char *p = tok; *p != '\0'; p++)
    {
        if (p[0] != '%' || p[1] == '\0')
        {
            g_string_append_c(s, *p);
            continue;
        }
        p++;
        switch (*p)
        {
        case '%':
            g_string_append_c(s, '%');
            break;
        case 'f':
        case 'u':
            if (files != NULL)
            {
                char *a = file_arg(files->data);

                g_string_append(s, a);
                g_free(a);
            }
            break;
        case 'c':
            g_string_append(s, name != NULL ? name : "");
            break;
        default:
            break; /* %i %k %F %U inside a word and the deprecated codes: dropped */
        }
    }
    if (s->len > 0)
    {
        g_ptr_array_add(out, g_string_free(s, FALSE));
    }
    else
    {
        g_string_free(s, TRUE);
    }
}

/* Launch APP with FILES. GIO can only start "Terminal=true" apps (nvim, htop)
 * through a short list of terminals that does not include kitty, so those are
 * started in kitty here. */
gboolean fm_launch_app(GAppInfo *app, GList *files, GError **err)
{
    if (G_IS_DESKTOP_APP_INFO(app) && g_desktop_app_info_get_boolean(G_DESKTOP_APP_INFO(app), "Terminal"))
    {
        const char *cmd = g_app_info_get_commandline(app);
        int argc = 0;
        char **argv = NULL;

        if (cmd == NULL || !g_shell_parse_argv(cmd, &argc, &argv, err))
        {
            return FALSE;
        }
        GPtrArray *a = g_ptr_array_new_with_free_func(g_free);

        g_ptr_array_add(a, g_strdup("kitty"));
        if (files != NULL)
        {
            GFile *parent = g_file_get_parent(files->data);
            char *dir = parent != NULL ? g_file_get_path(parent) : NULL;

            if (dir != NULL)
            {
                g_ptr_array_add(a, g_strdup("--directory"));
                g_ptr_array_add(a, dir);
            }
            g_clear_object(&parent);
        }
        g_ptr_array_add(a, g_strdup("-e"));
        guint before = a->len;

        for (int i = 0; i < argc; i++)
        {
            expand_token(a, argv[i], files, g_app_info_get_display_name(app));
        }
        g_strfreev(argv);
        g_ptr_array_add(a, NULL);
        gboolean ok = a->len > before + 1 &&
                      g_spawn_async(NULL, (char **)a->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                                                                       G_SPAWN_STDERR_TO_DEV_NULL,
                                    NULL, NULL, NULL, err);

        g_ptr_array_free(a, TRUE);
        return ok;
    }
    GdkDisplay *disp = gdk_display_get_default();
    GAppLaunchContext *ctx = G_APP_LAUNCH_CONTEXT(gdk_display_get_app_launch_context(disp));
    gboolean ok = g_app_info_launch(app, files, ctx, err);

    g_object_unref(ctx);
    return ok;
}
