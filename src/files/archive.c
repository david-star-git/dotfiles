/* archive.c : extract and compress through the system tools. bsdtar when it
 * is installed (libarchive handles zip, tar.*, 7z and rar), otherwise unzip,
 * zip, tar and 7z by file extension. Runs in a subprocess, never blocks the UI. */
#include "fm.h"

#include <string.h>

static const char EXTRACT_SH[] =
    "a=$1; d=$2\n"
    "mkdir -p \"$d\" || exit 1\n"
    "if command -v bsdtar >/dev/null 2>&1; then bsdtar -xf \"$a\" -C \"$d\"\n"
    "else case \"$a\" in\n"
    "  *.zip|*.ZIP) unzip -q -o \"$a\" -d \"$d\" ;;\n"
    "  *.7z|*.rar) 7z x -y -o\"$d\" \"$a\" >/dev/null ;;\n"
    "  *) tar -xf \"$a\" -C \"$d\" ;;\n"
    "esac; fi\n";

static const char COMPRESS_SH[] =
    "cd \"$1\" || exit 1\n"
    "out=$2; shift 2\n"
    "if command -v bsdtar >/dev/null 2>&1; then bsdtar -a -cf \"$out\" -- \"$@\"\n"
    "else case \"$out\" in\n"
    "  *.zip) zip -rq \"$out\" -- \"$@\" ;;\n"
    "  *.tar.gz|*.tgz) tar -czf \"$out\" -- \"$@\" ;;\n"
    "  *.tar.xz) tar -cJf \"$out\" -- \"$@\" ;;\n"
    "  *.tar.zst) tar --zstd -cf \"$out\" -- \"$@\" ;;\n"
    "  *.tar.bz2) tar -cjf \"$out\" -- \"$@\" ;;\n"
    "  *.tar) tar -cf \"$out\" -- \"$@\" ;;\n"
    "  *.7z) 7z a -y \"$out\" \"$@\" >/dev/null ;;\n"
    "  *) echo \"unknown archive type\" >&2; exit 1 ;;\n"
    "esac; fi\n";

typedef struct
{
    FmWindow *w;
    GFile *result; /* folder or archive that appears */
    char *what;
    guint left;    /* extract jobs still running for this request */
} Req;

static void req_free(Req *r)
{
    g_clear_object(&r->result);
    g_free(r->what);
    g_free(r);
}

static void on_done(gboolean ok, const char *out, gpointer data)
{
    Req *r = data;
    char *first = g_strdup(out != NULL ? out : "");
    char *nl = strchr(first, '\n');

    if (nl != NULL)
    {
        *nl = '\0';
    }
    if (g_list_find(fm_windows(), r->w) != NULL)
    {
        if (ok)
        {
            char *m = g_strdup_printf("%s: done", r->what);

            fm_toast(r->w, m);
            g_free(m);
            GList *l = g_list_append(NULL, r->result);

            fm_ops_select_later(r->w, l);
            g_list_free(l);
        }
        else
        {
            char *m = g_strdup_printf("%s failed%s%s", r->what, first[0] != '\0' ? ": " : "", first);

            fm_toast(r->w, m);
            g_free(m);
        }
    }
    g_free(first);
    req_free(r);
}

static char *stem_of(const char *name)
{
    static const char *const exts[] = { ".tar.gz", ".tar.xz", ".tar.zst", ".tar.bz2", ".tar.lzma", NULL };

    for (int i = 0; exts[i] != NULL; i++)
    {
        if (g_str_has_suffix(name, exts[i]) && strlen(name) > strlen(exts[i]))
        {
            return g_strndup(name, strlen(name) - strlen(exts[i]));
        }
    }
    const char *dot = strrchr(name, '.');

    return (dot != NULL && dot != name) ? g_strndup(name, dot - name) : g_strdup(name);
}

static char *unique_path(const char *dir, const char *name, gboolean keep_ext)
{
    char *p = g_build_filename(dir, name, NULL);

    for (int n = 2; g_file_test(p, G_FILE_TEST_EXISTS) && n < 1000; n++)
    {
        char *stem = keep_ext ? stem_of(name) : g_strdup(name);
        const char *ext = keep_ext ? name + strlen(stem) : "";
        char *nn = g_strdup_printf("%s %d%s", stem, n, ext);

        g_free(p);
        p = g_build_filename(dir, nn, NULL);
        g_free(nn);
        g_free(stem);
    }
    return p;
}

void fm_archive_extract(FmWindow *w, GList *files)
{
    for (GList *l = files; l != NULL; l = l->next)
    {
        char *path = g_file_get_path(l->data);

        if (path == NULL)
        {
            fm_toast(w, "Extract needs a local file");
            continue;
        }
        char *base = g_path_get_basename(path);
        char *dir = g_path_get_dirname(path);
        char *stem = stem_of(base);
        char *dest = unique_path(dir, stem, FALSE);
        Req *r = g_new0(Req, 1);

        r->w = w;
        r->result = g_file_new_for_path(dest);
        r->what = g_strdup_printf("Extract %s", base);
        const char *argv[] = { "sh", "-c", EXTRACT_SH, "extract", path, dest, NULL };

        mg_run_argv(argv, on_done, r);
        fm_toast(w, r->what);
        g_free(base);
        g_free(dir);
        g_free(stem);
        g_free(dest);
        g_free(path);
    }
}

typedef struct
{
    FmWindow *w;
    GList *files;
} CompressCtx;

static void compress_done(int button, const char *text, gboolean checked, gpointer data)
{
    CompressCtx *c = data;

    if (button == 1 && text != NULL && text[0] != '\0' && strchr(text, '/') == NULL &&
        g_list_find(fm_windows(), c->w) != NULL)
    {
        char *first = g_file_get_path(c->files->data);
        char *dir = first != NULL ? g_path_get_dirname(first) : NULL;

        if (dir == NULL)
        {
            fm_toast(c->w, "Compress needs local files");
        }
        else
        {
            char *out = unique_path(dir, text, TRUE);
            char *outbase = g_path_get_basename(out);
            GPtrArray *argv = g_ptr_array_new();

            g_ptr_array_add(argv, (gpointer) "sh");
            g_ptr_array_add(argv, (gpointer) "-c");
            g_ptr_array_add(argv, (gpointer)COMPRESS_SH);
            g_ptr_array_add(argv, (gpointer) "compress");
            g_ptr_array_add(argv, dir);
            g_ptr_array_add(argv, out);
            GList *names = NULL;

            for (GList *l = c->files; l != NULL; l = l->next)
            {
                char *b = g_file_get_basename(l->data);

                names = g_list_append(names, b);
                g_ptr_array_add(argv, b);
            }
            g_ptr_array_add(argv, NULL);
            Req *r = g_new0(Req, 1);

            r->w = c->w;
            r->result = g_file_new_for_path(out);
            r->what = g_strdup_printf("Compress to %s", outbase);
            mg_run_argv((const char *const *)argv->pdata, on_done, r);
            fm_toast(c->w, r->what);
            g_list_free_full(names, g_free);
            g_ptr_array_free(argv, TRUE);
            g_free(outbase);
            g_free(out);
        }
        g_free(first);
        g_free(dir);
    }
    g_list_free_full(c->files, g_object_unref);
    g_free(c);
}

void fm_archive_compress(FmWindow *w, GList *files)
{
    if (files == NULL)
    {
        return;
    }
    static const char *const btns[] = { "Cancel", "Compress", NULL };
    CompressCtx *c = g_new0(CompressCtx, 1);
    char *base = g_file_get_basename(files->data);
    char *stem = g_list_length(files) == 1 ? stem_of(base) : g_strdup("Archive");
    char *init = g_strdup_printf("%s.zip", stem);

    c->w = w;
    for (GList *l = files; l != NULL; l = l->next)
    {
        c->files = g_list_append(c->files, g_object_ref(l->data));
    }
    fm_sheet(w, "Compress", "The extension picks the format: .zip, .tar.gz, .tar.xz, .tar.zst or .7z", init,
             TRUE, NULL, btns, -1, compress_done, c);
    g_free(base);
    g_free(stem);
    g_free(init);
}
