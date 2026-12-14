/* thumbs.c : thumbnails for images, RAW photos, video, PDF and anything a
 * freedesktop .thumbnailer file covers. Results are cached the standard way
 * in ~/.cache/thumbnails/{normal,large}, so other file managers share them.
 * Generation runs in a small thread pool; the newest request goes first, so
 * scrolling shows what is on screen before what was scrolled past. */
#include "fm.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    guint id;
    char *uri;
    char *path;
    char *ctype;
    gint64 mtime;
    int px;       /* wanted size in px */
    char *key;    /* in-memory cache key */
    gint cancelled;
    GdkTexture *tex;
    FmThumbFunc cb;
    gpointer data;
} Req;

static GThreadPool *pool;
static GHashTable *live;     /* id -> Req, main thread */
static GHashTable *mem;      /* "px:uri:mtime" -> GdkTexture */
static GHashTable *failed;   /* uri:mtime */
static guint seq;
static GMutex fail_lock;

typedef struct
{
    char *mime;
    char **argv; /* template with %i %o %s %u */
} Thumbnailer;

static GPtrArray *thumbnailers;

static const char *const RAW_EXT[] = { "cr2", "cr3", "crw", "nef", "nrw", "arw", "srf", "sr2", "dng", "raf", "orf",
                                       "rw2", "pef", "srw", "x3f", "3fr", "erf", "kdc", "mrw", "raw", "rwl",
                                       "iiq", "mef", "mos", "dcr", NULL };

static gboolean is_raw_path(const char *path)
{
    const char *dot = strrchr(path, '.');

    if (dot == NULL)
    {
        return FALSE;
    }
    for (int i = 0; RAW_EXT[i] != NULL; i++)
    {
        if (g_ascii_strcasecmp(dot + 1, RAW_EXT[i]) == 0)
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* ------------------------------------------------- thumbnailer files */
static void load_thumbnailers(void)
{
    thumbnailers = g_ptr_array_new();
    const char *const *dirs = g_get_system_data_dirs();
    GPtrArray *roots = g_ptr_array_new_with_free_func(g_free);

    g_ptr_array_add(roots, g_build_filename(g_get_user_data_dir(), "thumbnailers", NULL));
    for (int i = 0; dirs[i] != NULL; i++)
    {
        g_ptr_array_add(roots, g_build_filename(dirs[i], "thumbnailers", NULL));
    }
    for (guint r = 0; r < roots->len; r++)
    {
        GDir *d = g_dir_open(g_ptr_array_index(roots, r), 0, NULL);
        const char *n;

        while (d != NULL && (n = g_dir_read_name(d)) != NULL)
        {
            if (!g_str_has_suffix(n, ".thumbnailer"))
            {
                continue;
            }
            char *p = g_build_filename(g_ptr_array_index(roots, r), n, NULL);
            GKeyFile *kf = g_key_file_new();

            if (g_key_file_load_from_file(kf, p, G_KEY_FILE_NONE, NULL))
            {
                char *exec = g_key_file_get_string(kf, "Thumbnailer Entry", "Exec", NULL);
                char *try = g_key_file_get_string(kf, "Thumbnailer Entry", "TryExec", NULL);
                char **mimes = g_key_file_get_string_list(kf, "Thumbnailer Entry", "MimeType", NULL, NULL);
                char **argv = NULL;
                gboolean ok = exec != NULL && mimes != NULL && g_shell_parse_argv(exec, NULL, &argv, NULL);

                if (ok && try != NULL)
                {
                    char *found = g_find_program_in_path(try);

                    ok = found != NULL;
                    g_free(found);
                }
                else if (ok)
                {
                    char *found = g_find_program_in_path(argv[0]);

                    ok = found != NULL;
                    g_free(found);
                }
                for (int i = 0; ok && mimes[i] != NULL; i++)
                {
                    Thumbnailer *t = g_new0(Thumbnailer, 1);

                    t->mime = g_strdup(mimes[i]);
                    t->argv = g_strdupv(argv);
                    g_ptr_array_add(thumbnailers, t);
                }
                g_strfreev(argv);
                g_strfreev(mimes);
                g_free(exec);
                g_free(try);
            }
            g_key_file_free(kf);
            g_free(p);
        }
        if (d != NULL)
        {
            g_dir_close(d);
        }
    }
    g_ptr_array_free(roots, TRUE);
}

static Thumbnailer *find_thumbnailer(const char *ctype)
{
    for (guint i = 0; i < thumbnailers->len; i++)
    {
        Thumbnailer *t = g_ptr_array_index(thumbnailers, i);

        if (g_content_type_is_a(ctype, t->mime))
        {
            return t;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------ helpers */
static GdkPixbuf *scale_to(GdkPixbuf *src, int px)
{
    int w = gdk_pixbuf_get_width(src);
    int h = gdk_pixbuf_get_height(src);

    if (w <= px && h <= px)
    {
        return g_object_ref(src);
    }
    double s = (double)px / (w > h ? w : h);
    int nw = (int)(w * s + 0.5);
    int nh = (int)(h * s + 0.5);

    return gdk_pixbuf_scale_simple(src, nw > 0 ? nw : 1, nh > 0 ? nh : 1, GDK_INTERP_BILINEAR);
}

static GdkPixbuf *from_bytes(GBytes *b)
{
    if (b == NULL || g_bytes_get_size(b) < 16)
    {
        return NULL;
    }
    GInputStream *in = g_memory_input_stream_new_from_bytes(b);
    GdkPixbuf *pb = gdk_pixbuf_new_from_stream(in, NULL, NULL);

    g_object_unref(in);
    return pb;
}

static GBytes *run_capture(const char *const *argv)
{
    GSubprocess *sp = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                        NULL);
    GBytes *out = NULL;

    if (sp == NULL)
    {
        return NULL;
    }
    if (!g_subprocess_communicate(sp, NULL, NULL, &out, NULL, NULL) || !g_subprocess_get_if_exited(sp) ||
        g_subprocess_get_exit_status(sp) != 0)
    {
        g_clear_pointer(&out, g_bytes_unref);
    }
    g_object_unref(sp);
    return out;
}

static GdkPixbuf *rotate_for(GdkPixbuf *pb, int orient)
{
    GdkPixbuf *r = NULL;

    switch (orient)
    {
    case 3:
        r = gdk_pixbuf_rotate_simple(pb, GDK_PIXBUF_ROTATE_UPSIDEDOWN);
        break;
    case 6:
        r = gdk_pixbuf_rotate_simple(pb, GDK_PIXBUF_ROTATE_CLOCKWISE);
        break;
    case 8:
        r = gdk_pixbuf_rotate_simple(pb, GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE);
        break;
    default:
        return pb;
    }
    g_object_unref(pb);
    return r;
}

static GdkPixbuf *gen_raw(Req *r)
{
    static const char *const tags[] = { "-PreviewImage", "-JpgFromRaw", "-ThumbnailImage", NULL };
    GdkPixbuf *pb = NULL;

    for (int i = 0; tags[i] != NULL && pb == NULL; i++)
    {
        const char *argv[] = { "exiftool", "-b", tags[i], r->path, NULL };
        GBytes *b = run_capture(argv);

        pb = from_bytes(b);
        g_clear_pointer(&b, g_bytes_unref);
    }
    if (pb == NULL)
    {
        const char *argv[] = { "dcraw", "-e", "-c", r->path, NULL };
        GBytes *b = run_capture(argv);

        pb = from_bytes(b);
        g_clear_pointer(&b, g_bytes_unref);
    }
    if (pb != NULL)
    {
        const char *oargv[] = { "exiftool", "-n", "-s3", "-Orientation", r->path, NULL };
        GBytes *ob = run_capture(oargv);

        if (ob != NULL)
        {
            gsize n;
            const char *s = g_bytes_get_data(ob, &n);

            if (n > 0)
            {
                pb = rotate_for(pb, atoi(s));
            }
            g_bytes_unref(ob);
        }
    }
    return pb;
}

static GdkPixbuf *gen_video(Req *r, int px)
{
    char *size = g_strdup_printf("%d", px);
    char *vf = g_strdup_printf("scale=%d:%d:force_original_aspect_ratio=decrease", px, px);
    GdkPixbuf *pb = NULL;
    const char *a1[] = { "ffmpegthumbnailer", "-i", r->path, "-o", "-", "-c", "png", "-s", size, NULL };
    GBytes *b = run_capture(a1);

    pb = from_bytes(b);
    g_clear_pointer(&b, g_bytes_unref);
    if (pb == NULL)
    {
        const char *a2[] = { "ffmpeg", "-v", "error", "-ss", "1", "-i", r->path, "-frames:v", "1", "-vf", vf,
                             "-f", "image2pipe", "-vcodec", "png", "-", NULL };

        b = run_capture(a2);
        pb = from_bytes(b);
        g_clear_pointer(&b, g_bytes_unref);
    }
    if (pb == NULL)
    {
        const char *a3[] = { "ffmpeg", "-v", "error", "-i", r->path, "-frames:v", "1", "-vf", vf, "-f",
                             "image2pipe", "-vcodec", "png", "-", NULL };

        b = run_capture(a3);
        pb = from_bytes(b);
        g_clear_pointer(&b, g_bytes_unref);
    }
    g_free(size);
    g_free(vf);
    return pb;
}

static GdkPixbuf *gen_pdf(Req *r, int px)
{
    char *size = g_strdup_printf("%d", px);
    const char *argv[] = { "pdftoppm", "-png", "-f", "1", "-l", "1", "-singlefile", "-scale-to", size, r->path,
                           NULL };
    GBytes *b = run_capture(argv);
    GdkPixbuf *pb = from_bytes(b);

    g_clear_pointer(&b, g_bytes_unref);
    g_free(size);
    return pb;
}

static GdkPixbuf *gen_external(Req *r, Thumbnailer *t, int px)
{
    char *tmpdir = g_dir_make_tmp("fm-thumb-XXXXXX", NULL);
    GdkPixbuf *pb = NULL;

    if (tmpdir == NULL)
    {
        return NULL;
    }
    char *out = g_build_filename(tmpdir, "out.png", NULL);
    GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);

    for (int i = 0; t->argv[i] != NULL; i++)
    {
        char *a = g_strdup(t->argv[i]);
        const char *keys[] = { "%i", "%u", "%o", "%s", NULL };
        char *size = g_strdup_printf("%d", px);
        const char *vals[] = { r->path, r->uri, out, size, NULL };

        for (int k = 0; keys[k] != NULL; k++)
        {
            char **parts = g_strsplit(a, keys[k], -1);
            char *n = g_strjoinv(vals[k], parts);

            g_strfreev(parts);
            g_free(a);
            a = n;
        }
        g_free(size);
        g_ptr_array_add(argv, a);
    }
    g_ptr_array_add(argv, NULL);
    GSubprocess *sp = g_subprocess_newv((const char *const *)argv->pdata, G_SUBPROCESS_FLAGS_STDERR_SILENCE |
                                                                              G_SUBPROCESS_FLAGS_STDOUT_SILENCE,
                                        NULL);

    if (sp != NULL)
    {
        if (g_subprocess_wait_check(sp, NULL, NULL))
        {
            pb = gdk_pixbuf_new_from_file(out, NULL);
        }
        g_object_unref(sp);
    }
    g_unlink(out);
    g_rmdir(tmpdir);
    g_ptr_array_free(argv, TRUE);
    g_free(out);
    g_free(tmpdir);
    return pb;
}

static GdkPixbuf *gen_image(Req *r, int px)
{
    GError *err = NULL;
    int iw = 0;
    int ih = 0;
    GdkPixbuf *pb;

    /* never enlarge small images: only scale down when they are bigger than wanted */
    if (gdk_pixbuf_get_file_info(r->path, &iw, &ih) != NULL && iw <= px && ih <= px)
    {
        pb = gdk_pixbuf_new_from_file(r->path, &err);
    }
    else
    {
        pb = gdk_pixbuf_new_from_file_at_scale(r->path, px, px, TRUE, &err);
    }

    g_clear_error(&err);
    if (pb != NULL)
    {
        GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);

        g_object_unref(pb);
        pb = o;
    }
    return pb;
}

/* ------------------------------------------------------------ cache */
static char *cache_path(const char *sub, const char *uri)
{
    char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
    char *name = g_strdup_printf("%s.png", md5);
    char *p = g_build_filename(g_get_user_cache_dir(), "thumbnails", sub, name, NULL);

    g_free(md5);
    g_free(name);
    return p;
}

static GdkPixbuf *cache_load(const char *sub, Req *r)
{
    char *p = cache_path(sub, r->uri);
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(p, NULL);

    g_free(p);
    if (pb != NULL)
    {
        const char *mt = gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime");

        if (mt == NULL || g_ascii_strtoll(mt, NULL, 10) != r->mtime)
        {
            g_object_unref(pb);
            return NULL;
        }
    }
    return pb;
}

static void cache_save(const char *sub, Req *r, GdkPixbuf *pb)
{
    char *p = cache_path(sub, r->uri);
    char *dir = g_path_get_dirname(p);
    char *tmp = g_strdup_printf("%s.%u.tmp", p, g_random_int());
    char *mt = g_strdup_printf("%" G_GINT64_FORMAT, r->mtime);

    g_mkdir_with_parents(dir, 0700);
    if (gdk_pixbuf_save(pb, tmp, "png", NULL, "tEXt::Thumb::URI", r->uri, "tEXt::Thumb::MTime", mt,
                        "tEXt::Software", "macglass-files", NULL))
    {
        g_chmod(tmp, 0600);
        g_rename(tmp, p);
    }
    else
    {
        g_unlink(tmp);
    }
    g_free(mt);
    g_free(tmp);
    g_free(dir);
    g_free(p);
}

static char *fail_key(Req *r)
{
    return g_strdup_printf("%s:%" G_GINT64_FORMAT, r->uri, r->mtime);
}

static void fail_mark(Req *r)
{
    char *k = fail_key(r);

    g_mutex_lock(&fail_lock);
    g_hash_table_add(failed, k);
    g_mutex_unlock(&fail_lock);
}

static gboolean fail_known(Req *r)
{
    char *k = fail_key(r);
    g_mutex_lock(&fail_lock);
    gboolean f = g_hash_table_contains(failed, k);

    g_mutex_unlock(&fail_lock);
    g_free(k);
    return f;
}

/* ------------------------------------------------------------ worker */
static gboolean deliver(gpointer data)
{
    Req *r = data;

    if (r->tex != NULL)
    {
        if (g_hash_table_size(mem) > 1500)
        {
            g_hash_table_remove_all(mem);
        }
        g_hash_table_replace(mem, g_strdup(r->key), g_object_ref(r->tex));
        if (!g_atomic_int_get(&r->cancelled) && r->cb != NULL)
        {
            r->cb(r->tex, r->data);
        }
    }
    g_hash_table_remove(live, GUINT_TO_POINTER(r->id));
    g_clear_object(&r->tex);
    g_free(r->uri);
    g_free(r->path);
    g_free(r->ctype);
    g_free(r->key);
    g_free(r);
    return G_SOURCE_REMOVE;
}

static void work(gpointer data, gpointer user)
{
    Req *r = data;
    GdkPixbuf *pb = NULL;
    gboolean huge = r->px > 256; /* Quick Look size: memory cache only */
    const char *sub = r->px > 128 ? "large" : "normal";
    int gen = huge ? 1024 : (r->px > 128 ? 256 : 128);

    if (!g_atomic_int_get(&r->cancelled) && !fail_known(r))
    {
        pb = huge ? NULL : cache_load(sub, r);
        if (pb == NULL && !g_atomic_int_get(&r->cancelled))
        {
            if (is_raw_path(r->path))
            {
                pb = gen_raw(r);
            }
            else if (g_str_has_prefix(r->ctype, "video/"))
            {
                pb = gen_video(r, gen);
            }
            else if (strcmp(r->ctype, "application/pdf") == 0)
            {
                pb = gen_pdf(r, gen);
            }
            else if (g_str_has_prefix(r->ctype, "image/"))
            {
                pb = gen_image(r, gen);
            }
            if (pb == NULL && !g_atomic_int_get(&r->cancelled))
            {
                Thumbnailer *t = find_thumbnailer(r->ctype);

                if (t != NULL)
                {
                    pb = gen_external(r, t, gen);
                }
            }
            if (pb != NULL)
            {
                GdkPixbuf *s = scale_to(pb, gen);

                g_object_unref(pb);
                pb = s;
                if (!huge)
                {
                    cache_save(sub, r, pb);
                }
            }
            else
            {
                fail_mark(r);
            }
        }
    }
    if (pb != NULL)
    {
        /* gdk_texture_new_for_pixbuf is deprecated in newer GTK: wrap the pixels directly */
        GBytes *bytes = g_bytes_new_with_free_func(gdk_pixbuf_read_pixels(pb), gdk_pixbuf_get_byte_length(pb),
                                                   (GDestroyNotify)g_object_unref, g_object_ref(pb));

        r->tex = gdk_memory_texture_new(gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb),
                                        gdk_pixbuf_get_has_alpha(pb) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
                                        bytes, (gsize)gdk_pixbuf_get_rowstride(pb));
        g_bytes_unref(bytes);
        g_object_unref(pb);
    }
    g_idle_add(deliver, r);
}

static gint sort_newest(gconstpointer a, gconstpointer b, gpointer user)
{
    const Req *x = a;
    const Req *y = b;

    return (x->id < y->id) - (x->id > y->id);
}

/* ------------------------------------------------------------ public */
static void thumbs_init(void)
{
    if (pool != NULL)
    {
        return;
    }
    live = g_hash_table_new(g_direct_hash, g_direct_equal);
    mem = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
    failed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    load_thumbnailers();
    pool = g_thread_pool_new(work, NULL, 3, FALSE, NULL);
    g_thread_pool_set_sort_function(pool, sort_newest, NULL);
}

gboolean fm_thumb_possible(GFileInfo *info)
{
    if (info == NULL || g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR)
    {
        return FALSE;
    }
    const char *ct = g_file_info_get_content_type(info);
    const char *name = g_file_info_get_name(info);

    if (ct == NULL)
    {
        return FALSE;
    }
    thumbs_init();
    return g_str_has_prefix(ct, "image/") || g_str_has_prefix(ct, "video/") || strcmp(ct, "application/pdf") == 0 ||
           (name != NULL && is_raw_path(name)) || find_thumbnailer(ct) != NULL;
}

guint fm_thumb_get(GFileInfo *info, int px, FmThumbFunc cb, gpointer data)
{
    GFile *f = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
    char *path = f != NULL ? g_file_get_path(f) : NULL;

    if (path == NULL || !fm_thumb_possible(info))
    {
        g_free(path);
        return 0;
    }
    GDateTime *dt = g_file_info_get_modification_date_time(info);
    gint64 mtime = dt != NULL ? g_date_time_to_unix(dt) : 0;
    char *uri = g_file_get_uri(f);
    char *key = g_strdup_printf("%d:%s:%" G_GINT64_FORMAT, px > 256 ? 1024 : (px > 128 ? 256 : 128), uri, mtime);
    GdkTexture *hit = g_hash_table_lookup(mem, key);

    g_clear_pointer(&dt, g_date_time_unref);
    if (hit != NULL)
    {
        cb(hit, data);
        g_free(key);
        g_free(uri);
        g_free(path);
        return 0;
    }
    Req *r = g_new0(Req, 1);

    r->id = ++seq;
    r->uri = uri;
    r->path = path;
    r->ctype = g_strdup(g_file_info_get_content_type(info));
    r->mtime = mtime;
    r->px = px;
    r->cb = cb;
    r->data = data;
    r->key = key;
    g_hash_table_insert(live, GUINT_TO_POINTER(r->id), r);
    g_thread_pool_push(pool, r, NULL);
    return r->id;
}

void fm_thumb_cancel(guint id)
{
    if (id == 0 || live == NULL)
    {
        return;
    }
    Req *r = g_hash_table_lookup(live, GUINT_TO_POINTER(id));

    if (r != NULL)
    {
        g_atomic_int_set(&r->cancelled, 1);
        r->cb = NULL;
    }
}
