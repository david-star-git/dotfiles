/* info.c : the details shown in the info pane for one selected item: a
 * thumbnail, the plain facts, and slower facts (camera data, media info,
 * folder size) that are fetched in the background and added when they arrive. */
#include "fm.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ rows */
GtkWidget *fm_info_row(GtkWidget *box, const char *key, const char *value)
{
    if (value == NULL || value[0] == '\0')
    {
        return NULL;
    }
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *k = gtk_label_new(key);
    GtkWidget *v = gtk_label_new(value);

    gtk_widget_add_css_class(k, "info-key");
    gtk_widget_add_css_class(v, "info-val");
    gtk_label_set_xalign(GTK_LABEL(k), 0.0f);
    gtk_label_set_xalign(GTK_LABEL(v), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(v), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(v), TRUE);
    gtk_box_append(GTK_BOX(row), k);
    gtk_box_append(GTK_BOX(row), v);
    gtk_box_append(GTK_BOX(box), row);
    g_object_set_data(G_OBJECT(row), "fm-value", v);
    return row;
}

/* ------------------------------------------------------------ async context */
typedef struct
{
    gint refs;
    GtkWidget *box; /* NULL once the pane was rebuilt */
    GCancellable *cancel;
    char *path;
    GFileInfo *info;
    guint thumb;
} Ctx;

static Ctx *ctx_ref(Ctx *c)
{
    g_atomic_int_inc(&c->refs);
    return c;
}

static void ctx_unref(Ctx *c)
{
    if (g_atomic_int_dec_and_test(&c->refs))
    {
        g_object_unref(c->cancel);
        g_free(c->path);
        g_clear_object(&c->info);
        g_free(c);
    }
}

/* called when the widget that owns the context is destroyed */
static void ctx_orphan(gpointer data)
{
    Ctx *c = data;

    c->box = NULL;
    g_cancellable_cancel(c->cancel);
    fm_thumb_cancel(c->thumb);
    c->thumb = 0;
    ctx_unref(c);
}

typedef void (*DoneFn)(Ctx *c, const char *out, gpointer data);

typedef struct
{
    Ctx *c;
    DoneFn fn;
    gpointer data;
} Job;

static void on_job(GObject *src, GAsyncResult *res, gpointer data)
{
    Job *j = data;
    GBytes *out = NULL;
    GError *err = NULL;

    g_subprocess_communicate_finish(G_SUBPROCESS(src), res, &out, NULL, &err);
    g_clear_error(&err);
    if (out != NULL && j->c->box != NULL && !g_cancellable_is_cancelled(j->c->cancel) &&
        g_subprocess_get_if_exited(G_SUBPROCESS(src)) && g_subprocess_get_exit_status(G_SUBPROCESS(src)) == 0)
    {
        gsize n;
        const char *b = g_bytes_get_data(out, &n);
        char *txt = g_strndup(b, n);

        j->fn(j->c, txt, j->data);
        g_free(txt);
    }
    g_clear_pointer(&out, g_bytes_unref);
    g_object_unref(src);
    ctx_unref(j->c);
    g_free(j);
}

static void run_job(Ctx *c, const char *const *argv, DoneFn fn, gpointer data)
{
    GError *err = NULL;
    GSubprocess *sp = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                        &err);

    g_clear_error(&err);
    if (sp == NULL)
    {
        return; /* the tool is not installed: that row is simply absent */
    }
    Job *j = g_new0(Job, 1);

    j->c = ctx_ref(c);
    j->fn = fn;
    j->data = data;
    g_subprocess_communicate_async(sp, NULL, c->cancel, on_job, j);
}

/* ------------------------------------------------------------ thumbnail */
static void on_thumb(GdkTexture *tex, gpointer data)
{
    Ctx *c = data;

    c->thumb = 0;
    if (c->box != NULL)
    {
        GtkWidget *img = g_object_get_data(G_OBJECT(c->box), "fm-img");

        if (img != NULL)
        {
            gtk_image_set_pixel_size(GTK_IMAGE(img), 168);
            gtk_image_set_from_paintable(GTK_IMAGE(img), GDK_PAINTABLE(tex));
            gtk_widget_add_css_class(img, "thumb");
        }
    }
}

/* ------------------------------------------------------------ helpers */
static char *perm_text(GFileInfo *info)
{
    if (!g_file_info_has_attribute(info, "unix::mode"))
    {
        return NULL;
    }
    guint32 m = g_file_info_get_attribute_uint32(info, "unix::mode");
    char s[10];
    const char *rwx = "rwxrwxrwx";

    for (int i = 0; i < 9; i++)
    {
        s[i] = (m & (1u << (8 - i))) != 0 ? rwx[i] : '-';
    }
    s[9] = '\0';
    return g_strdup_printf("%s  (%03o)", s, m & 0777);
}

static char *duration_text(double secs)
{
    int t = (int)(secs + 0.5);

    if (t >= 3600)
    {
        return g_strdup_printf("%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    }
    return g_strdup_printf("%d:%02d", t / 60, t % 60);
}

/* ------------------------------------------------------------ exiftool */
static void on_exif(Ctx *c, const char *out, gpointer data)
{
    static const char *const labels[] = { "Camera", "Lens", "ISO", "Aperture", "Shutter", "Focal length",
                                          "Taken", "Dimensions", "Software", "Artist", "Copyright", "GPS" };
    char **f = g_strsplit(out, "\t", -1);
    guint n = g_strv_length(f);

    for (guint i = 0; i < n && i < G_N_ELEMENTS(labels); i++)
    {
        char *v = g_strstrip(f[i]);

        if (v[0] == '\0' || strcmp(v, "-") == 0)
        {
            continue;
        }
        if (i == 7 && g_object_get_data(G_OBJECT(c->box), "fm-dim") != NULL)
        {
            continue; /* already known from the image header */
        }
        if (i == 3)
        {
            char *a = g_strdup_printf("f/%s", v);

            fm_info_row(c->box, labels[i], a);
            g_free(a);
        }
        else
        {
            fm_info_row(c->box, labels[i], v);
        }
    }
    g_strfreev(f);
}

/* ------------------------------------------------------------ ffprobe */
static void on_probe(Ctx *c, const char *out, gpointer data)
{
    char **lines = g_strsplit(out, "\n", -1);
    char *vcodec = NULL;
    char *acodec = NULL;
    char *dim = NULL;
    char *fps = NULL;
    char *dur = NULL;
    char *cur_codec = NULL;
    char *cur_type = NULL;
    int w = 0;
    int h = 0;
    char *rate = NULL;

    for (int i = 0; lines[i] != NULL; i++)
    {
        const char *l = lines[i];

        if (g_str_has_prefix(l, "[STREAM]"))
        {
            g_clear_pointer(&cur_codec, g_free);
            g_clear_pointer(&cur_type, g_free);
            g_clear_pointer(&rate, g_free);
            w = h = 0;
        }
        else if (g_str_has_prefix(l, "codec_name="))
        {
            g_free(cur_codec);
            cur_codec = g_strdup(l + 11);
        }
        else if (g_str_has_prefix(l, "codec_type="))
        {
            g_free(cur_type);
            cur_type = g_strdup(l + 11);
        }
        else if (g_str_has_prefix(l, "width="))
        {
            w = atoi(l + 6);
        }
        else if (g_str_has_prefix(l, "height="))
        {
            h = atoi(l + 7);
        }
        else if (g_str_has_prefix(l, "r_frame_rate="))
        {
            g_free(rate);
            rate = g_strdup(l + 13);
        }
        else if (g_str_has_prefix(l, "duration="))
        {
            double d = g_ascii_strtod(l + 9, NULL);

            if (d > 0 && dur == NULL)
            {
                dur = duration_text(d);
            }
        }
        else if (g_str_has_prefix(l, "[/STREAM]") && cur_type != NULL && cur_codec != NULL)
        {
            if (strcmp(cur_type, "video") == 0 && vcodec == NULL)
            {
                vcodec = g_strdup(cur_codec);
                if (w > 0 && h > 0)
                {
                    dim = g_strdup_printf("%d x %d", w, h);
                }
                if (rate != NULL)
                {
                    int a = 0;
                    int b = 1;

                    if (sscanf(rate, "%d/%d", &a, &b) >= 1 && b > 0 && a > 0)
                    {
                        fps = g_strdup_printf("%.3g fps", (double)a / b);
                    }
                }
            }
            else if (strcmp(cur_type, "audio") == 0 && acodec == NULL)
            {
                acodec = g_strdup(cur_codec);
            }
        }
    }
    fm_info_row(c->box, "Duration", dur);
    fm_info_row(c->box, "Dimensions", dim);
    fm_info_row(c->box, "Frame rate", fps);
    fm_info_row(c->box, "Video codec", vcodec);
    fm_info_row(c->box, "Audio codec", acodec);
    g_free(vcodec);
    g_free(acodec);
    g_free(dim);
    g_free(fps);
    g_free(dur);
    g_free(cur_codec);
    g_free(cur_type);
    g_free(rate);
    g_strfreev(lines);
}

/* ------------------------------------------------------------ folder size */
static void on_du(Ctx *c, const char *out, gpointer data)
{
    GtkWidget *label = data;
    gint64 bytes = g_ascii_strtoll(out, NULL, 10);
    char *s = fm_format_size(bytes);

    gtk_label_set_text(GTK_LABEL(label), s);
    g_free(s);
}

static void on_calc_clicked(GtkButton *b, gpointer data)
{
    Ctx *c = data;
    GtkWidget *label = g_object_get_data(G_OBJECT(b), "fm-label");

    if (c->box == NULL)
    {
        return;
    }
    gtk_label_set_text(GTK_LABEL(label), "Calculating...");
    gtk_widget_set_visible(GTK_WIDGET(b), FALSE);
    const char *argv[] = { "du", "-sb", "--", c->path, NULL };

    run_job(c, argv, on_du, label);
}

static void on_exist_count(GObject *src, GAsyncResult *res, gpointer data)
{
    GList *l = NULL;
    GFileEnumerator *en = g_file_enumerate_children_finish(G_FILE(src), res, NULL);
    Ctx *c = data;
    guint n = 0;

    if (en != NULL)
    {
        GFileInfo *i;

        while (n < 100000 && (i = g_file_enumerator_next_file(en, c->cancel, NULL)) != NULL)
        {
            n++;
            g_object_unref(i);
        }
        g_object_unref(en);
    }
    (void)l;
    if (c->box != NULL && !g_cancellable_is_cancelled(c->cancel))
    {
        char *t = g_strdup_printf("%u", n);

        fm_info_row(c->box, "Items", t);
        g_free(t);
    }
    ctx_unref(c);
}

/* ------------------------------------------------------------ main entry */
static void on_all_meta(GtkButton *b, gpointer data)
{
    Ctx *c = data;
    FmWindow *w = g_object_get_data(G_OBJECT(b), "fm-window");

    if (c->box != NULL && w != NULL)
    {
        fm_meta_show(w, c->info);
    }
}

void fm_info_single(FmWindow *win, GtkWidget *box, GFileInfo *info)
{
    GFile *f = fm_info_file(info);
    char *path = f != NULL ? g_file_get_path(f) : NULL;
    GtkWidget *img = gtk_image_new();
    GIcon *icon = g_file_info_get_icon(info);
    gboolean dir = fm_info_is_dir(info);
    GtkWidget *extra = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8); /* slow facts land here */
    Ctx *c = g_new0(Ctx, 1);

    c->refs = 1; /* owned by the extra box */
    c->cancel = g_cancellable_new();
    c->path = g_strdup(path);
    c->info = g_object_ref(info);
    c->box = extra;
    g_object_set_data_full(G_OBJECT(extra), "fm-ctx", c, ctx_orphan);
    g_object_set_data(G_OBJECT(extra), "fm-img", img);

    gtk_image_set_pixel_size(GTK_IMAGE(img), 112);
    gtk_widget_set_margin_bottom(img, 6);
    gtk_widget_add_css_class(img, "info-thumb");
    if (icon != NULL)
    {
        gtk_image_set_from_gicon(GTK_IMAGE(img), icon);
    }
    gtk_box_append(GTK_BOX(box), img);

    GtkWidget *name = gtk_label_new(g_file_info_get_display_name(info));

    gtk_widget_add_css_class(name, "info-name");
    gtk_label_set_wrap(GTK_LABEL(name), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(name), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_justify(GTK_LABEL(name), GTK_JUSTIFY_CENTER);
    gtk_label_set_selectable(GTK_LABEL(name), TRUE);
    gtk_box_append(GTK_BOX(box), name);

    char *kind = fm_kind_text(info);
    char *size = NULL;
    char *mod = fm_format_date(info, "time::modified");
    char *acc = fm_format_date(info, "time::access");
    char *perm = perm_text(info);
    char *where = f != NULL ? fm_display_path(f) : NULL;

    if (!dir)
    {
        char *human = fm_format_size(g_file_info_get_size(info));

        size = g_strdup_printf("%s  (%" G_GINT64_FORMAT " bytes)", human, (gint64)g_file_info_get_size(info));
        g_free(human);
    }
    fm_info_row(box, "Kind", kind);
    fm_info_row(box, "Size", size);
    if (dir)
    {
        if (path != NULL)
        {
            GtkWidget *row = fm_info_row(box, "Size", "Not calculated");
            GtkWidget *val = g_object_get_data(G_OBJECT(row), "fm-value");
            GtkWidget *btn = gtk_button_new_with_label("Calculate");

            gtk_widget_add_css_class(btn, "info-btn");
            gtk_widget_set_halign(btn, GTK_ALIGN_START);
            g_object_set_data(G_OBJECT(btn), "fm-label", val);
            g_signal_connect(btn, "clicked", G_CALLBACK(on_calc_clicked), c);
            gtk_box_append(GTK_BOX(row), btn);
        }
        if (f != NULL)
        {
            g_file_enumerate_children_async(f, "standard::name", G_FILE_QUERY_INFO_NONE, G_PRIORITY_LOW,
                                            c->cancel, on_exist_count, ctx_ref(c));
        }
    }
    gtk_box_append(GTK_BOX(box), extra);
    fm_info_row(box, "Modified", mod);
    fm_info_row(box, "Accessed", acc);
    fm_info_row(box, "Permissions", perm);
    fm_info_row(box, "Owner", g_file_info_get_attribute_string(info, "owner::user"));
    fm_info_row(box, "Where", where);

    const char *ct = g_file_info_get_content_type(info);

    if (path != NULL && !dir)
    {
        gboolean image = fm_file_is_image(info);
        gboolean media = ct != NULL && (g_str_has_prefix(ct, "video/") || g_str_has_prefix(ct, "audio/"));
        gboolean raw = fm_thumb_possible(info) && !image && !media && ct != NULL &&
                       !g_str_has_prefix(ct, "application/pdf");

        if (image)
        {
            int iw = 0;
            int ih = 0;

            if (gdk_pixbuf_get_file_info(path, &iw, &ih) != NULL)
            {
                char *d = g_strdup_printf("%d x %d", iw, ih);

                fm_info_row(extra, "Dimensions", d);
                g_object_set_data(G_OBJECT(extra), "fm-dim", GINT_TO_POINTER(1));
                g_free(d);
            }
        }
        if (image || raw)
        {
            char *et = g_find_program_in_path("exiftool");

            if (et == NULL)
            {
                fm_info_row(extra, "Camera data", "Install perl-image-exiftool to see it");
            }
            g_free(et);
        }
        if (image || raw)
        {
            const char *argv[] = { "exiftool", "-T", "-Model", "-LensModel", "-ISO", "-FNumber", "-ExposureTime",
                                   "-FocalLength", "-DateTimeOriginal", "-ImageSize", "-Software", "-Artist", "-Copyright",
                                   "-GPSPosition", path, NULL };

            run_job(c, argv, on_exif, NULL);
        }
        if (media)
        {
            const char *argv[] = { "ffprobe", "-v", "error", "-show_entries",
                                   "format=duration:stream=codec_type,codec_name,width,height,r_frame_rate",
                                   "-of", "default=nw=0", path, NULL };

            run_job(c, argv, on_probe, NULL);
        }
        c->thumb = fm_thumb_get(info, 256, on_thumb, c);
        if (image || raw)
        {
            GtkWidget *btn = gtk_button_new_with_label("All metadata...");

            gtk_widget_add_css_class(btn, "info-btn");
            gtk_widget_set_halign(btn, GTK_ALIGN_START);
            gtk_widget_set_margin_top(btn, 4);
            g_object_set_data(G_OBJECT(btn), "fm-window", win);
            g_signal_connect(btn, "clicked", G_CALLBACK(on_all_meta), c);
            gtk_box_append(GTK_BOX(box), btn);
        }
    }
    g_free(kind);
    g_free(size);
    g_free(mod);
    g_free(acc);
    g_free(perm);
    g_free(where);
    g_free(path);
}
