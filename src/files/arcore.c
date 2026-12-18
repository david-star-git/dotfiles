/* arcore.c : see arcore.h. Safety rules, in the order they matter:
 *   1. The archive on disk is only replaced by rename(), after the new file
 *      was written, fsynced and read back completely and compared with the tree.
 *   2. The old archive is kept (hard link or copy) before it is replaced.
 *   3. Everything needed to finish or undo a save is on disk before the rename
 *      (manifest.new + pending record), so recovery never has to guess.
 *   4. A staging tree with unsaved edits is never deleted or overwritten.
 *   5. Hostile archives cannot write outside the tree (no .., no absolute
 *      names, no writing through symlinks); anything that would be lost on a
 *      repack makes the session browse only. */
#define _GNU_SOURCE
#include "arcore.h"

#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTRIES_EDIT 400000
#define MAX_ENTRIES_ALL 4000000
#define MAX_TOTAL_BYTES (16LL * 1024 * 1024 * 1024)
#define IOBUF (128 * 1024)

GQuark arc_error_quark(void)
{
    return g_quark_from_static_string("macglass-archive");
}

static gboolean fail(GError **err, ArcErr code, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static gboolean fail(GError **err, ArcErr code, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    if (err != NULL)
    {
        char *m = g_strdup_vprintf(fmt, ap);
        g_set_error_literal(err, ARC_ERROR, code, m);
        g_free(m);
    }
    va_end(ap);
    return FALSE;
}

/* ---- test hook: MACGLASS_ARCHIVE_CRASH=<point> kills the process there */
static void crash_point(const char *name)
{
    const char *want = g_getenv("MACGLASS_ARCHIVE_CRASH");

    if (want != NULL && strcmp(want, name) == 0)
    {
        _exit(137);
    }
}

/* ---- configuration */
static char *g_state_root;
static char *g_backup_root;
static GMutex g_cfg_mutex;

void arc_config(const char *state_root, const char *backup_root)
{
    g_mutex_lock(&g_cfg_mutex);
    g_free(g_state_root);
    g_free(g_backup_root);
    g_state_root = state_root != NULL ? g_strdup(state_root) : NULL;
    g_backup_root = backup_root != NULL ? g_strdup(backup_root) : NULL;
    g_mutex_unlock(&g_cfg_mutex);
}

const char *arc_state_root(void)
{
    g_mutex_lock(&g_cfg_mutex);
    if (g_state_root == NULL)
    {
        g_state_root = g_build_filename(g_get_user_state_dir(), "macglass", "archives", NULL);
    }
    g_mutex_unlock(&g_cfg_mutex);
    return g_state_root;
}

const char *arc_backup_root(void)
{
    g_mutex_lock(&g_cfg_mutex);
    if (g_backup_root == NULL)
    {
        g_backup_root = g_build_filename(g_get_user_data_dir(), "macglass", "archive-backups", NULL);
    }
    g_mutex_unlock(&g_cfg_mutex);
    return g_backup_root;
}

/* ---- names that are worth opening as archives */
static GPtrArray *g_exts;

static const char *const DEFAULT_EXTS[] = {
    "zip", "jar", "war", "ear", "aar", "apk", "whl", "xpi", "nupkg", "vsix", "crx", "tar", "tgz", "tbz",
    "tbz2", "txz", "tzst", "tlz", "7z", "rar", "iso", "deb", "rpm", "cab", "cpio", "lha", "lzh", "xar",
    "daedalus", NULL
};

void arc_add_extension(const char *ext)
{
    g_mutex_lock(&g_cfg_mutex);
    if (g_exts == NULL)
    {
        g_exts = g_ptr_array_new_with_free_func(g_free);
        for (int i = 0; DEFAULT_EXTS[i] != NULL; i++)
        {
            g_ptr_array_add(g_exts, g_strdup(DEFAULT_EXTS[i]));
        }
    }
    if (ext != NULL && *ext != '\0')
    {
        g_ptr_array_add(g_exts, g_ascii_strdown(ext[0] == '.' ? ext + 1 : ext, -1));
    }
    g_mutex_unlock(&g_cfg_mutex);
}

gboolean arc_name_browsable(const char *name)
{
    const char *dot = strrchr(name, '.');
    gboolean found = FALSE;
    char *low;

    if (dot == NULL || dot == name || dot[1] == '\0')
    {
        return FALSE;
    }
    arc_add_extension(NULL);
    low = g_ascii_strdown(dot + 1, -1);
    if (strcmp(low, "gz") == 0 || strcmp(low, "bz2") == 0 || strcmp(low, "xz") == 0 || strcmp(low, "zst") == 0 ||
        strcmp(low, "lzma") == 0 || strcmp(low, "lz4") == 0 || strcmp(low, "z") == 0)
    {
        /* only when it is a compressed tar: name.tar.gz */
        char *lname = g_ascii_strdown(name, -1);
        gboolean tar = strstr(lname, ".tar.") != NULL;

        g_free(lname);
        g_free(low);
        return tar;
    }
    g_mutex_lock(&g_cfg_mutex);
    for (guint i = 0; i < g_exts->len; i++)
    {
        if (strcmp(g_ptr_array_index(g_exts, i), low) == 0)
        {
            found = TRUE;
            break;
        }
    }
    g_mutex_unlock(&g_cfg_mutex);
    g_free(low);
    return found;
}

/* ---- small file helpers */
static char *hex_sha256(const char *s)
{
    return g_compute_checksum_for_string(G_CHECKSUM_SHA256, s, -1);
}

static gint64 ts_ns(const struct timespec *t)
{
    return (gint64)t->tv_sec * 1000000000LL + t->tv_nsec;
}

static gboolean write_durable(const char *path, const char *data, gsize len, GError **err)
{
    GError *e = NULL;

    if (!g_file_set_contents_full(path, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE,
                                  0600, &e))
    {
        fail(err, ARC_ERR_IO, "Could not write %s: %s", path, e->message);
        g_error_free(e);
        return FALSE;
    }
    return TRUE;
}

static void fsync_dir(const char *dir)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd >= 0)
    {
        fsync(fd);
        close(fd);
    }
}

/* remove a file or tree without following symlinks. Only inside roots we own. */
static void rm_rf(const char *path)
{
    struct stat st;

    if (lstat(path, &st) != 0)
    {
        return;
    }
    if (S_ISDIR(st.st_mode))
    {
        DIR *d;
        struct dirent *de;

        chmod(path, (st.st_mode & 07777) | 0700);
        d = opendir(path);
        if (d != NULL)
        {
            while ((de = readdir(d)) != NULL)
            {
                if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0)
                {
                    char *c = g_build_filename(path, de->d_name, NULL);
                    rm_rf(c);
                    g_free(c);
                }
            }
            closedir(d);
        }
        rmdir(path);
    }
    else
    {
        unlink(path);
    }
}

static gboolean path_inside(const char *root, const char *path)
{
    gsize n = strlen(root);

    return strncmp(path, root, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

/* ---- manifest entries */
typedef struct
{
    char type; /* f d l */
    gint64 size;
    gint64 mtime_ns;
    guint32 mode; /* permission bits */
    gint index;   /* order in the original archive, -1 when new */
    gboolean implicit; /* directory that only existed because of a child */
    char *link;
} ArcEnt;

static void ent_free(gpointer p)
{
    ArcEnt *e = p;

    if (e != NULL)
    {
        g_free(e->link);
        g_free(e);
    }
}

static GHashTable *ent_table(void)
{
    return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, ent_free);
}

/* editor leftovers that must never end up in an archive */
static gboolean editor_temp(const char *rel)
{
    const char *b = strrchr(rel, '/');
    gsize n;

    b = b != NULL ? b + 1 : rel;
    n = strlen(b);
    if (n == 0)
    {
        return FALSE;
    }
    if (strcmp(b, "4913") == 0 || strstr(b, ".mgtmp-") != NULL || g_str_has_prefix(b, ".#") ||
        g_str_has_prefix(b, ".goutputstream-") || b[n - 1] == '~')
    {
        return TRUE;
    }
    if (b[0] == '#' && b[n - 1] == '#')
    {
        return TRUE;
    }
    if (b[0] == '.' && (g_str_has_suffix(b, ".swp") || g_str_has_suffix(b, ".swo") || g_str_has_suffix(b, ".swx")))
    {
        return TRUE;
    }
    return FALSE;
}

/* walk the tree: path -> ArcEnt, current state of the disk */
static gboolean walk(const char *root, const char *rel, GHashTable *out, GError **err)
{
    char *dirpath = rel[0] != '\0' ? g_build_filename(root, rel, NULL) : g_strdup(root);
    DIR *d = opendir(dirpath);
    struct dirent *de;
    gboolean ok = TRUE;

    if (d == NULL)
    {
        ok = fail(err, ARC_ERR_IO, "Cannot read %s: %s", dirpath, g_strerror(errno));
        g_free(dirpath);
        return ok;
    }
    while (ok && (de = readdir(d)) != NULL)
    {
        struct stat st;
        char *r;
        ArcEnt *e;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
        {
            continue;
        }
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        {
            continue;
        }
        r = rel[0] != '\0' ? g_strconcat(rel, "/", de->d_name, NULL) : g_strdup(de->d_name);
        if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode))
        {
            g_free(r);
            continue;
        }
        e = g_new0(ArcEnt, 1);
        e->type = S_ISDIR(st.st_mode) ? 'd' : S_ISLNK(st.st_mode) ? 'l' : 'f';
        e->size = S_ISREG(st.st_mode) ? st.st_size : 0;
        e->mtime_ns = ts_ns(&st.st_mtim);
        e->mode = st.st_mode & 0777;
        e->index = -1;
        if (e->type == 'l')
        {
            char buf[4096];
            ssize_t n = readlinkat(dirfd(d), de->d_name, buf, sizeof buf - 1);

            e->link = g_strndup(buf, n > 0 ? (gsize)n : 0);
        }
        g_hash_table_insert(out, r, e);
        if (e->type == 'd')
        {
            char *copy = g_strdup(r); /* r now belongs to the table, and may be freed by rehash */
            ok = walk(root, copy, out, err);
            g_free(copy);
        }
    }
    closedir(d);
    g_free(dirpath);
    return ok;
}

static int cmp_str(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* ---- manifest file */
static char *manifest_text(GHashTable *m)
{
    GString *s = g_string_new("MGM1\n");
    GPtrArray *keys = g_ptr_array_new();
    GHashTableIter it;
    gpointer k;
    gpointer v;

    g_hash_table_iter_init(&it, m);
    while (g_hash_table_iter_next(&it, &k, &v))
    {
        g_ptr_array_add(keys, k);
    }
    g_ptr_array_sort(keys, cmp_str);
    for (guint i = 0; i < keys->len; i++)
    {
        const char *p = g_ptr_array_index(keys, i);
        ArcEnt *e = g_hash_table_lookup(m, p);
        char *ep = g_strescape(p, NULL);
        char *el = e->link != NULL ? g_strescape(e->link, NULL) : g_strdup("");

        g_string_append_printf(s, "%c\t%" G_GINT64_FORMAT "\t%" G_GINT64_FORMAT "\t%o\t%d\t%c\t%s\t%s\n", e->type,
                               e->size, e->mtime_ns, e->mode, e->index, e->implicit ? 'i' : '-', ep, el);
        g_free(ep);
        g_free(el);
    }
    g_ptr_array_free(keys, TRUE);
    return g_string_free(s, FALSE);
}

static GHashTable *manifest_parse(const char *text)
{
    GHashTable *m = ent_table();
    char **lines = g_strsplit(text, "\n", -1);
    gboolean ok = lines[0] != NULL && strcmp(lines[0], "MGM1") == 0;

    for (int i = 1; ok && lines[i] != NULL; i++)
    {
        char **f;
        ArcEnt *e;

        if (lines[i][0] == '\0')
        {
            continue;
        }
        f = g_strsplit(lines[i], "\t", 8);
        if (g_strv_length(f) != 8)
        {
            ok = FALSE;
            g_strfreev(f);
            break;
        }
        e = g_new0(ArcEnt, 1);
        e->type = f[0][0];
        e->size = g_ascii_strtoll(f[1], NULL, 10);
        e->mtime_ns = g_ascii_strtoll(f[2], NULL, 10);
        e->mode = (guint32)strtoul(f[3], NULL, 8);
        e->index = atoi(f[4]);
        e->implicit = f[5][0] == 'i';
        e->link = f[7][0] != '\0' ? g_strcompress(f[7]) : NULL;
        g_hash_table_replace(m, g_strcompress(f[6]), e);
        g_strfreev(f);
    }
    g_strfreev(lines);
    if (!ok)
    {
        g_hash_table_destroy(m);
        return NULL;
    }
    return m;
}

static GHashTable *manifest_load(const char *file)
{
    char *text = NULL;
    GHashTable *m = NULL;

    if (g_file_get_contents(file, &text, NULL, NULL))
    {
        m = manifest_parse(text);
        g_free(text);
    }
    return m;
}

/* ---- path normalisation for archive entries */
/* Returns the clean relative path ("" for the root), or NULL when unsafe. */
static char *norm_path(const char *raw)
{
    char **parts;
    GPtrArray *keep = g_ptr_array_new();
    char *res;

    if (raw == NULL || raw[0] == '/' || strchr(raw, '\0') != raw + strlen(raw))
    {
        g_ptr_array_free(keep, TRUE);
        return NULL;
    }
    parts = g_strsplit(raw, "/", -1);
    for (int i = 0; parts[i] != NULL; i++)
    {
        if (parts[i][0] == '\0' || strcmp(parts[i], ".") == 0)
        {
            continue;
        }
        if (strcmp(parts[i], "..") == 0)
        {
            g_strfreev(parts);
            g_ptr_array_free(keep, TRUE);
            return NULL;
        }
        g_ptr_array_add(keep, parts[i]);
    }
    g_ptr_array_add(keep, NULL);
    res = g_strjoinv("/", (char **)keep->pdata);
    g_ptr_array_free(keep, TRUE);
    g_strfreev(parts);
    return res;
}

static const char *entry_name(struct archive_entry *e)
{
    const char *n = archive_entry_pathname_utf8(e);

    if (n == NULL)
    {
        n = archive_entry_pathname(e);
        if (n != NULL && !g_utf8_validate(n, -1, NULL))
        {
            return NULL;
        }
    }
    return n;
}

/* ---- format detection */
static ArcKind kind_of(struct archive *a, char **format, char **filter)
{
    int fmt = archive_format(a) & ARCHIVE_FORMAT_BASE_MASK;
    int nf = archive_filter_count(a);
    int fc = nf > 0 ? archive_filter_code(a, 0) : ARCHIVE_FILTER_NONE;
    const char *fname = nf > 0 ? archive_filter_name(a, 0) : NULL;

    *format = g_strdup(archive_format_name(a));
    *filter = (fc != ARCHIVE_FILTER_NONE && fname != NULL) ? g_strdup(fname) : NULL;
    if (fmt == ARCHIVE_FORMAT_ZIP)
    {
        return ARC_K_ZIP;
    }
    if (fmt == ARCHIVE_FORMAT_TAR)
    {
        return ARC_K_TAR;
    }
    if (fmt == ARCHIVE_FORMAT_7ZIP)
    {
        return ARC_K_7Z;
    }
    return ARC_K_OTHER;
}

/* the filters we can write again; -1 when not */
static int writable_filter(struct archive *a)
{
    int nf = archive_filter_count(a);

    if (nf > 2)
    {
        return -1;
    }
    if (nf == 1)
    {
        return ARCHIVE_FILTER_NONE;
    }
    switch (archive_filter_code(a, 0))
    {
        case ARCHIVE_FILTER_NONE:
        case ARCHIVE_FILTER_GZIP:
        case ARCHIVE_FILTER_BZIP2:
        case ARCHIVE_FILTER_XZ:
        case ARCHIVE_FILTER_LZMA:
        case ARCHIVE_FILTER_ZSTD:
        case ARCHIVE_FILTER_LZ4:
            return archive_filter_code(a, 0);
        default:
            return -1;
    }
}

static struct archive *open_reader(const char *path, GError **err)
{
    struct archive *a = archive_read_new();

    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    archive_read_support_format_empty(a);
    if (archive_read_open_filename(a, path, 64 * 1024) != ARCHIVE_OK)
    {
        fail(err, ARC_ERR_FORMAT, "%s", archive_error_string(a) != NULL ? archive_error_string(a) : "Cannot open archive");
        archive_read_free(a);
        return NULL;
    }
    return a;
}

/* ---- listing */
ArcListing *arc_list(const char *path, guint max_ents, gint64 max_msec, GError **err)
{
    struct archive *a = open_reader(path, err);
    struct archive_entry *e;
    ArcListing *l;
    gint64 t0 = g_get_monotonic_time();
    int r;
    char *fmtn = NULL;
    char *fil = NULL;

    if (a == NULL)
    {
        return NULL;
    }
    l = g_new0(ArcListing, 1);
    l->ents = g_ptr_array_new();
    l->complete = TRUE;
    while ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN)
    {
        const char *raw = entry_name(e);
        char *p = raw != NULL ? norm_path(raw) : NULL;
        mode_t ft = archive_entry_filetype(e);
        char type = ft == AE_IFDIR ? 'd' : ft == AE_IFLNK ? 'l' : ft == AE_IFREG ? 'f' : 'x';
        gint64 size = archive_entry_size_is_set(e) ? archive_entry_size(e) : 0;

        if (archive_entry_is_encrypted(e))
        {
            l->encrypted = TRUE;
        }
        if (l->ents->len == 0 && fmtn == NULL)
        {
            ArcKind k = kind_of(a, &fmtn, &fil);
            (void)k;
        }
        if (p != NULL && p[0] != '\0')
        {
            if (type == 'd')
            {
                l->n_dirs++;
            }
            else
            {
                l->n_files++;
                l->total_size += size;
            }
            if (l->ents->len < max_ents)
            {
                ArcListEnt *le = g_new0(ArcListEnt, 1);

                le->path = p;
                le->size = size;
                le->type = type;
                g_ptr_array_add(l->ents, le);
                p = NULL;
            }
            else
            {
                l->truncated = TRUE;
            }
        }
        g_free(p);
        archive_read_data_skip(a);
        if (max_msec > 0 && g_get_monotonic_time() - t0 > max_msec * 1000)
        {
            l->complete = FALSE;
            l->truncated = TRUE;
            break;
        }
    }
    if (r != ARCHIVE_EOF && l->complete && r != ARCHIVE_OK && r != ARCHIVE_WARN)
    {
        l->complete = FALSE;
        l->truncated = TRUE;
    }
    if (fmtn == NULL)
    {
        kind_of(a, &fmtn, &fil);
    }
    l->format = fmtn;
    l->filter = fil;
    archive_read_free(a);
    return l;
}

void arc_listing_free(ArcListing *l)
{
    if (l == NULL)
    {
        return;
    }
    for (guint i = 0; i < l->ents->len; i++)
    {
        ArcListEnt *e = g_ptr_array_index(l->ents, i);
        g_free(e->path);
        g_free(e);
    }
    g_ptr_array_free(l->ents, TRUE);
    g_free(l->format);
    g_free(l->filter);
    g_free(l);
}

/* ---- sessions: registry and files */
static GHashTable *g_live; /* id -> ArcSession* */
static GMutex g_live_mutex;

static void session_free(ArcSession *s)
{
    if (s->lock_fd >= 0)
    {
        close(s->lock_fd);
    }
    g_free(s->id);
    g_free(s->source);
    g_free(s->name);
    g_free(s->dir);
    g_free(s->tree);
    g_free(s->format);
    g_free(s->filter);
    g_free(s->ro_reason);
    if (s->base != NULL)
    {
        g_hash_table_destroy(s->base);
    }
    g_mutex_clear(&s->mutex);
    g_free(s);
}

ArcSession *arc_ref(ArcSession *s)
{
    g_mutex_lock(&g_live_mutex);
    s->refs++;
    g_mutex_unlock(&g_live_mutex);
    return s;
}

void arc_unref(ArcSession *s)
{
    gboolean last;

    if (s == NULL)
    {
        return;
    }
    g_mutex_lock(&g_live_mutex);
    last = --s->refs <= 0;
    if (last && g_live != NULL)
    {
        g_hash_table_remove(g_live, s->id);
    }
    g_mutex_unlock(&g_live_mutex);
    if (last)
    {
        session_free(s);
    }
}

static gboolean session_lock(ArcSession *s)
{
    char *lf = g_build_filename(s->dir, "lock", NULL);

    s->lock_fd = open(lf, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    g_free(lf);
    if (s->lock_fd < 0)
    {
        return FALSE;
    }
    if (flock(s->lock_fd, LOCK_EX | LOCK_NB) != 0)
    {
        close(s->lock_fd);
        s->lock_fd = -1;
        return FALSE;
    }
    return TRUE;
}

static ArcSession *session_new(const char *id)
{
    ArcSession *s = g_new0(ArcSession, 1);

    s->id = g_strdup(id);
    s->dir = g_build_filename(arc_state_root(), id, NULL);
    s->tree = g_build_filename(s->dir, "tree", NULL);
    s->lock_fd = -1;
    s->refs = 1;
    g_mutex_init(&s->mutex);
    return s;
}

static gboolean session_write_ini(ArcSession *s, const char *state, const char *pending, GError **err)
{
    GKeyFile *kf = g_key_file_new();
    char *ini;
    char *data;
    gsize len;
    gboolean ok;

    g_key_file_set_string(kf, "session", "source", s->source != NULL ? s->source : "");
    g_key_file_set_int64(kf, "session", "src_size", s->src_size);
    g_key_file_set_int64(kf, "session", "src_mtime_ns", s->src_mtime_ns);
    g_key_file_set_uint64(kf, "session", "src_ino", s->src_ino);
    g_key_file_set_integer(kf, "session", "kind", s->kind);
    g_key_file_set_string(kf, "session", "format", s->format != NULL ? s->format : "");
    g_key_file_set_string(kf, "session", "filter", s->filter != NULL ? s->filter : "");
    g_key_file_set_boolean(kf, "session", "editable", s->editable);
    g_key_file_set_string(kf, "session", "ro_reason", s->ro_reason != NULL ? s->ro_reason : "");
    g_key_file_set_boolean(kf, "session", "dotprefix", s->dotprefix);
    g_key_file_set_string(kf, "session", "state", state);
    if (pending != NULL)
    {
        g_key_file_set_string(kf, "session", "pending", pending);
    }
    data = g_key_file_to_data(kf, &len, NULL);
    ini = g_build_filename(s->dir, "session.ini", NULL);
    ok = write_durable(ini, data, len, err);
    g_free(ini);
    g_free(data);
    g_key_file_free(kf);
    return ok;
}

/* returns the state string ("ready", ...) and fills s, or NULL when no valid ini */
static char *session_read_ini(ArcSession *s, char **pending)
{
    GKeyFile *kf = g_key_file_new();
    char *ini = g_build_filename(s->dir, "session.ini", NULL);
    char *state = NULL;

    if (g_key_file_load_from_file(kf, ini, G_KEY_FILE_NONE, NULL))
    {
        char *src = g_key_file_get_string(kf, "session", "source", NULL);

        state = g_key_file_get_string(kf, "session", "state", NULL);
        if (src != NULL && src[0] != '\0')
        {
            g_free(s->source);
            s->source = src;
            g_free(s->name);
            s->name = g_path_get_basename(src);
        }
        else
        {
            g_free(src);
        }
        s->src_size = g_key_file_get_int64(kf, "session", "src_size", NULL);
        s->src_mtime_ns = g_key_file_get_int64(kf, "session", "src_mtime_ns", NULL);
        s->src_ino = g_key_file_get_uint64(kf, "session", "src_ino", NULL);
        s->kind = g_key_file_get_integer(kf, "session", "kind", NULL);
        g_free(s->format);
        s->format = g_key_file_get_string(kf, "session", "format", NULL);
        g_free(s->filter);
        s->filter = g_key_file_get_string(kf, "session", "filter", NULL);
        if (s->filter != NULL && s->filter[0] == '\0')
        {
            g_free(s->filter);
            s->filter = NULL;
        }
        s->editable = g_key_file_get_boolean(kf, "session", "editable", NULL);
        g_free(s->ro_reason);
        s->ro_reason = g_key_file_get_string(kf, "session", "ro_reason", NULL);
        if (s->ro_reason != NULL && s->ro_reason[0] == '\0')
        {
            g_free(s->ro_reason);
            s->ro_reason = NULL;
        }
        s->dotprefix = g_key_file_get_boolean(kf, "session", "dotprefix", NULL);
        if (pending != NULL)
        {
            *pending = g_key_file_get_string(kf, "session", "pending", NULL);
        }
    }
    g_free(ini);
    g_key_file_free(kf);
    return state;
}

static gboolean stat_source(const char *path, struct stat *st)
{
    return stat(path, st) == 0 && S_ISREG(st->st_mode);
}

gboolean arc_source_changed(ArcSession *s)
{
    struct stat st;

    if (!stat_source(s->source, &st))
    {
        return TRUE;
    }
    return st.st_size != s->src_size || ts_ns(&st.st_mtim) != s->src_mtime_ns || (guint64)st.st_ino != s->src_ino;
}

static void remove_temp_leftovers(ArcSession *s)
{
    char *dir = g_path_get_dirname(s->source);
    char *prefix = g_strdup_printf(".%s.mgtmp-%.8s-", s->name, s->id);
    DIR *d = opendir(dir);
    struct dirent *de;

    if (d != NULL)
    {
        while ((de = readdir(d)) != NULL)
        {
            if (g_str_has_prefix(de->d_name, prefix))
            {
                char *p = g_build_filename(dir, de->d_name, NULL);
                unlink(p);
                g_free(p);
            }
        }
        closedir(d);
    }
    g_free(prefix);
    g_free(dir);
}

/* Finish or discard a save that was interrupted. Called with the lock held. */
static void reconcile(ArcSession *s, char *pending)
{
    char *mnew = g_build_filename(s->dir, "manifest.new", NULL);
    char *mcur = g_build_filename(s->dir, "manifest.tsv", NULL);

    if (s->source != NULL)
    {
        if (pending != NULL && g_file_test(mnew, G_FILE_TEST_EXISTS))
        {
            /* pending = ino:size:mtime_ns of the new archive */
            char **f = g_strsplit(pending, ":", 3);
            struct stat st;
            gboolean renamed = FALSE;

            if (g_strv_length(f) == 3 && stat_source(s->source, &st))
            {
                renamed = (guint64)st.st_ino == g_ascii_strtoull(f[0], NULL, 10) &&
                          st.st_size == g_ascii_strtoll(f[1], NULL, 10) &&
                          ts_ns(&st.st_mtim) == g_ascii_strtoll(f[2], NULL, 10);
                if (renamed)
                {
                    s->src_size = st.st_size;
                    s->src_mtime_ns = ts_ns(&st.st_mtim);
                    s->src_ino = st.st_ino;
                }
            }
            g_strfreev(f);
            if (renamed)
            {
                if (rename(mnew, mcur) == 0)
                {
                    fsync_dir(s->dir);
                }
            }
            else
            {
                unlink(mnew);
            }
            session_write_ini(s, "ready", NULL, NULL);
        }
        else if (pending != NULL)
        {
            session_write_ini(s, "ready", NULL, NULL);
        }
        remove_temp_leftovers(s);
    }
    g_free(mnew);
    g_free(mcur);
}

/* load an existing session directory. Returns TRUE when it holds a usable tree. */
static gboolean session_load(ArcSession *s)
{
    char *pending = NULL;
    char *state = session_read_ini(s, &pending);
    char *mcur = g_build_filename(s->dir, "manifest.tsv", NULL);
    gboolean usable = FALSE;

    if (state != NULL)
    {
        reconcile(s, pending);
        if (strcmp(state, "ready") == 0 && g_file_test(s->tree, G_FILE_TEST_IS_DIR))
        {
            if (s->base != NULL)
            {
                g_hash_table_destroy(s->base);
            }
            s->base = manifest_load(mcur);
            usable = s->base != NULL;
        }
    }
    g_free(state);
    g_free(pending);
    g_free(mcur);
    return usable;
}

/* ---- extraction */
typedef struct
{
    ArcSession *s;
    const char *root; /* tree.part */
    GHashTable *seen; /* path -> type char as GINT */
    GHashTable *explicit_dirs;
    GHashTable *index;
    gint64 written;
    gint64 cap;
    char *last_parent;
    gboolean unsafe;
    gboolean dup;
    gboolean special;
    gboolean badname;
    gboolean hardlink;
} Extract;

static void set_ro(ArcSession *s, const char *reason)
{
    if (s->ro_reason == NULL)
    {
        s->ro_reason = g_strdup(reason);
    }
    s->editable = FALSE;
}

/* make sure every parent directory exists and is a real directory (not a symlink) */
static gboolean ensure_parents(Extract *x, const char *rel)
{
    char *parent = g_path_get_dirname(rel);
    gboolean ok = TRUE;

    if (strcmp(parent, ".") == 0)
    {
        g_free(parent);
        return TRUE;
    }
    if (x->last_parent != NULL && strcmp(x->last_parent, parent) == 0)
    {
        g_free(parent);
        return TRUE;
    }
    {
        char **parts = g_strsplit(parent, "/", -1);
        GString *cur = g_string_new(NULL);

        for (int i = 0; ok && parts[i] != NULL; i++)
        {
            struct stat st;
            char *full;

            if (cur->len > 0)
            {
                g_string_append_c(cur, '/');
            }
            g_string_append(cur, parts[i]);
            full = g_build_filename(x->root, cur->str, NULL);
            if (lstat(full, &st) != 0)
            {
                if (mkdir(full, 0700) != 0)
                {
                    ok = FALSE;
                }
                else if (!g_hash_table_contains(x->seen, cur->str))
                {
                    g_hash_table_insert(x->seen, g_strdup(cur->str), GINT_TO_POINTER('d'));
                }
            }
            else if (!S_ISDIR(st.st_mode))
            {
                ok = FALSE; /* a file or symlink where a folder is needed */
            }
            g_free(full);
        }
        g_string_free(cur, TRUE);
        g_strfreev(parts);
    }
    if (ok)
    {
        g_free(x->last_parent);
        x->last_parent = parent;
    }
    else
    {
        g_free(parent);
    }
    return ok;
}

static gboolean extract_file(Extract *x, struct archive *a, struct archive_entry *e, const char *dest, GError **err)
{
    int fd = open(dest, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    const void *buf;
    size_t n;
    la_int64_t off;
    int r;
    mode_t perm = archive_entry_perm(e) & 0777;

    if (fd < 0)
    {
        return fail(err, ARC_ERR_IO, "Cannot create %s: %s", dest, g_strerror(errno));
    }
    while ((r = archive_read_data_block(a, &buf, &n, &off)) == ARCHIVE_OK || r == ARCHIVE_WARN)
    {
        const char *p = buf;
        gint64 pos = off;

        if (x->written + (gint64)n > x->cap)
        {
            close(fd);
            return fail(err, ARC_ERR_TOO_BIG, "The archive is too large to open this way");
        }
        while (n > 0)
        {
            ssize_t w = pwrite(fd, p, n, pos);

            if (w < 0)
            {
                int en = errno;

                if (en == EINTR)
                {
                    continue;
                }
                close(fd);
                return fail(err, en == ENOSPC ? ARC_ERR_SPACE : ARC_ERR_IO, "Write failed: %s", g_strerror(en));
            }
            p += w;
            pos += w;
            n -= (size_t)w;
            x->written += w;
        }
    }
    if (r != ARCHIVE_EOF)
    {
        close(fd);
        return fail(err, ARC_ERR_FORMAT, "%s", archive_error_string(a) != NULL ? archive_error_string(a) : "Read error");
    }
    if (archive_entry_size_is_set(e))
    {
        if (ftruncate(fd, archive_entry_size(e)) != 0)
        {
            int en = errno;

            close(fd);
            return fail(err, ARC_ERR_IO, "ftruncate: %s", g_strerror(en));
        }
    }
    if (perm == 0)
    {
        perm = 0644;
    }
    fchmod(fd, (perm | 0600) & 0777);
    if (archive_entry_mtime_is_set(e))
    {
        struct timespec ts[2];

        ts[0].tv_sec = 0;
        ts[0].tv_nsec = UTIME_OMIT;
        ts[1].tv_sec = archive_entry_mtime(e);
        ts[1].tv_nsec = archive_entry_mtime_nsec(e);
        futimens(fd, ts);
    }
    close(fd);
    return TRUE;
}

static gboolean extract_tree(ArcSession *s, const char *part, ArcProgress prog, gpointer pd, volatile gint *cancel,
                             GError **err)
{
    struct archive *a;
    struct archive_entry *e;
    Extract x = { .s = s, .root = part };
    int r;
    gint64 count = 0;
    gboolean ok = TRUE;
    gint64 total = s->src_size;
    struct statvfs sv;
    gint64 freeb;
    gboolean first = TRUE;
    gint idx = 0;
    gint64 last_report = 0;

    a = open_reader(s->source, err);
    if (a == NULL)
    {
        return FALSE;
    }
    x.seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    x.explicit_dirs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    x.index = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    x.cap = MAX_TOTAL_BYTES;
    if (statvfs(part, &sv) == 0)
    {
        freeb = (gint64)sv.f_bavail * (gint64)sv.f_frsize;
        if (freeb / 10 * 9 < x.cap)
        {
            x.cap = freeb / 10 * 9;
        }
    }
    mkdir(part, 0700);
    while (ok && ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN))
    {
        const char *raw;
        char *rel;
        char *dest;
        mode_t ft;

        if (cancel != NULL && g_atomic_int_get(cancel) != 0)
        {
            ok = fail(err, ARC_ERR_CANCEL, "Cancelled");
            break;
        }
        if (first)
        {
            s->kind = kind_of(a, &s->format, &s->filter);
            first = FALSE;
        }
        if (archive_entry_is_encrypted(e))
        {
            ok = fail(err, ARC_ERR_ENCRYPTED, "This archive is password protected");
            break;
        }
        if (++count > MAX_ENTRIES_ALL)
        {
            ok = fail(err, ARC_ERR_TOO_BIG, "The archive has too many entries");
            break;
        }
        if (archive_entry_hardlink(e) != NULL)
        {
            x.hardlink = TRUE;
            archive_read_data_skip(a);
            continue;
        }
        raw = entry_name(e);
        if (raw == NULL)
        {
            x.badname = TRUE;
            archive_read_data_skip(a);
            continue;
        }
        rel = norm_path(raw);
        if (rel == NULL)
        {
            x.unsafe = TRUE;
            archive_read_data_skip(a);
            continue;
        }
        if (rel[0] == '\0')
        {
            if (raw[0] == '.' && raw[1] == '/')
            {
                s->dotprefix = TRUE;
            }
            g_free(rel);
            archive_read_data_skip(a);
            continue;
        }
        if (g_str_has_prefix(raw, "./"))
        {
            s->dotprefix = TRUE;
        }
        ft = archive_entry_filetype(e);
        dest = g_build_filename(part, rel, NULL);
        if (!ensure_parents(&x, rel))
        {
            x.unsafe = TRUE;
            archive_read_data_skip(a);
            g_free(rel);
            g_free(dest);
            continue;
        }
        if (g_hash_table_contains(x.index, rel))
        {
            x.dup = TRUE; /* later entry wins, but a repack would lose the first */
        }
        if (ft == AE_IFDIR)
        {
            struct stat st;

            if (lstat(dest, &st) == 0)
            {
                if (!S_ISDIR(st.st_mode))
                {
                    x.unsafe = TRUE;
                }
            }
            else if (mkdir(dest, 0700) != 0)
            {
                ok = fail(err, ARC_ERR_IO, "Cannot create folder %s: %s", rel, g_strerror(errno));
            }
            if (ok)
            {
                mode_t m = archive_entry_perm(e) & 0777;

                chmod(dest, ((m != 0 ? m : 0755) | 0700) & 0777);
                g_hash_table_replace(x.explicit_dirs, g_strdup(rel), GINT_TO_POINTER(1));
                g_hash_table_replace(x.seen, g_strdup(rel), GINT_TO_POINTER('d'));
                if (!g_hash_table_contains(x.index, rel))
                {
                    g_hash_table_insert(x.index, g_strdup(rel), GINT_TO_POINTER(idx++ + 1));
                }
            }
        }
        else if (ft == AE_IFREG || ft == AE_IFLNK)
        {
            struct stat st;

            if (lstat(dest, &st) == 0)
            {
                if (S_ISDIR(st.st_mode))
                {
                    x.unsafe = TRUE;
                    archive_read_data_skip(a);
                    g_free(rel);
                    g_free(dest);
                    continue;
                }
                x.dup = TRUE;
                unlink(dest);
            }
            if (ft == AE_IFLNK)
            {
                const char *t = archive_entry_symlink_utf8(e);

                if (t == NULL)
                {
                    t = archive_entry_symlink(e);
                }
                if (t == NULL || symlink(t, dest) != 0)
                {
                    ok = fail(err, ARC_ERR_IO, "Cannot create link %s: %s", rel, g_strerror(errno));
                }
            }
            else
            {
                ok = extract_file(&x, a, e, dest, err);
            }
            if (ok)
            {
                g_hash_table_replace(x.seen, g_strdup(rel), GINT_TO_POINTER(ft == AE_IFLNK ? 'l' : 'f'));
                if (!g_hash_table_contains(x.index, rel))
                {
                    g_hash_table_insert(x.index, g_strdup(rel), GINT_TO_POINTER(idx++ + 1));
                }
            }
        }
        else
        {
            x.special = TRUE;
            archive_read_data_skip(a);
        }
        g_free(rel);
        g_free(dest);
        if (ok && count == 5)
        {
            crash_point("extract_mid");
        }
        if (prog != NULL)
        {
            gint64 pos = archive_filter_bytes(a, archive_filter_count(a) - 1);

            if (pos - last_report > 256 * 1024 || pos >= total)
            {
                prog(pos, total, pd);
                last_report = pos;
            }
        }
    }
    if (ok && r != ARCHIVE_EOF)
    {
        ok = fail(err, ARC_ERR_FORMAT, "%s", archive_error_string(a) != NULL ? archive_error_string(a) : "Damaged archive");
    }
    if (ok)
    {
        int wf = writable_filter(a);

        if (first)
        {
            s->kind = kind_of(a, &s->format, &s->filter);
        }
        if (archive_read_has_encrypted_entries(a) > 0)
        {
            ok = fail(err, ARC_ERR_ENCRYPTED, "This archive is password protected");
        }
        s->editable = s->kind != ARC_K_OTHER;
        if (s->kind == ARC_K_OTHER)
        {
            set_ro(s, "This archive type can be browsed but not changed.");
        }
        else if (s->kind == ARC_K_TAR && wf < 0)
        {
            set_ro(s, "This compression format cannot be written back.");
        }
        else if (s->kind != ARC_K_TAR && archive_filter_count(a) > 1 && archive_filter_code(a, 0) != ARCHIVE_FILTER_NONE)
        {
            set_ro(s, "This archive type can be browsed but not changed.");
        }
        if (x.unsafe)
        {
            set_ro(s, "Some entries had unsafe names and were skipped, so changes cannot be saved.");
        }
        if (x.dup)
        {
            set_ro(s, "The archive has several entries with the same name, so changes cannot be saved.");
        }
        if (x.special)
        {
            set_ro(s, "The archive has special files (devices, pipes) that cannot be kept, so changes cannot be saved.");
        }
        if (x.hardlink)
        {
            set_ro(s, "The archive has hard links, so changes cannot be saved.");
        }
        if (x.badname)
        {
            set_ro(s, "Some names are not valid UTF-8, so changes cannot be saved.");
        }
        if (count > MAX_ENTRIES_EDIT)
        {
            set_ro(s, "The archive has too many entries to edit safely.");
        }
        if (s->editable)
        {
            char *dir = g_path_get_dirname(s->source);

            if (access(dir, W_OK | X_OK) != 0 || access(s->source, W_OK) != 0)
            {
                set_ro(s, "You do not have permission to change this archive.");
            }
            g_free(dir);
        }
    }
    archive_read_free(a);
    if (ok)
    {
        /* manifest from what is on disk, with the archive order and implicit flags */
        GHashTable *m = ent_table();
        GError *e2 = NULL;
        GHashTableIter it;
        gpointer k;
        gpointer v;

        if (!walk(part, "", m, &e2))
        {
            g_propagate_error(err, e2);
            g_hash_table_destroy(m);
            ok = FALSE;
        }
        else
        {
            g_hash_table_iter_init(&it, m);
            while (g_hash_table_iter_next(&it, &k, &v))
            {
                ArcEnt *en = v;
                gpointer ix = g_hash_table_lookup(x.index, k);

                en->index = ix != NULL ? GPOINTER_TO_INT(ix) - 1 : 1000000000;
                if (en->type == 'd' && !g_hash_table_contains(x.explicit_dirs, k))
                {
                    en->implicit = TRUE;
                }
            }
            s->base = m;
        }
    }
    g_hash_table_destroy(x.seen);
    g_hash_table_destroy(x.explicit_dirs);
    g_hash_table_destroy(x.index);
    g_free(x.last_parent);
    return ok;
}

/* ---- open */
static char *make_id(const char *real)
{
    char *h = hex_sha256(real);

    h[16] = '\0';
    return h;
}

/* Unpack the archive into a new tree. A tree with unsaved edits never gets here. */
static gboolean fresh_extract(ArcSession *s, const char *real, const struct stat *st, ArcProgress prog, gpointer data,
                              volatile gint *cancel, GError **err)
{
    char *part;
    char *mcur;

    g_free(s->source);
    g_free(s->name);
    s->source = g_strdup(real);
    s->name = g_path_get_basename(real);
    s->src_size = st->st_size;
    s->src_mtime_ns = ts_ns(&st->st_mtim);
    s->src_ino = st->st_ino;
    g_free(s->ro_reason);
    s->ro_reason = NULL;
    g_free(s->format);
    s->format = NULL;
    g_free(s->filter);
    s->filter = NULL;
    s->dotprefix = FALSE;
    if (s->base != NULL)
    {
        g_hash_table_destroy(s->base);
        s->base = NULL;
    }
    session_write_ini(s, "extracting", NULL, NULL);
    mcur = g_build_filename(s->dir, "manifest.tsv", NULL);
    unlink(mcur);
    rm_rf(s->tree);
    part = g_build_filename(s->dir, "tree.part", NULL);
    rm_rf(part);
    if (!extract_tree(s, part, prog, data, cancel, err))
    {
        rm_rf(part);
        g_free(part);
        g_free(mcur);
        return FALSE;
    }
    {
        char *mt = manifest_text(s->base);
        gboolean ok = write_durable(mcur, mt, strlen(mt), err);

        g_free(mt);
        if (ok && rename(part, s->tree) != 0)
        {
            ok = fail(err, ARC_ERR_IO, "Cannot finish extraction: %s", g_strerror(errno));
        }
        if (ok)
        {
            fsync_dir(s->dir);
            ok = session_write_ini(s, "ready", NULL, err);
        }
        g_free(mcur);
        if (!ok)
        {
            rm_rf(part);
            g_free(part);
            return FALSE;
        }
    }
    g_free(part);
    return TRUE;
}

ArcSession *arc_open(const char *path, ArcProgress prog, gpointer data, volatile gint *cancel, GError **err)
{
    char *real = realpath(path, NULL);
    struct stat st;
    char *id;
    ArcSession *s;

    if (real == NULL || !stat_source(real, &st))
    {
        free(real);
        fail(err, ARC_ERR_IO, "Cannot open %s", path);
        return NULL;
    }
    id = make_id(real);
    g_mutex_lock(&g_live_mutex);
    if (g_live == NULL)
    {
        g_live = g_hash_table_new(g_str_hash, g_str_equal);
    }
    s = g_hash_table_lookup(g_live, id);
    if (s != NULL)
    {
        s->refs++;
        g_mutex_unlock(&g_live_mutex);
        g_free(id);
        if (!g_file_test(s->tree, G_FILE_TEST_IS_DIR))
        {
            /* the staging folder was removed behind our back: unpack it again */
            g_mutex_lock(&s->mutex);
            if (!fresh_extract(s, real, &st, prog, data, cancel, err))
            {
                g_mutex_unlock(&s->mutex);
                free(real);
                arc_unref(s);
                return NULL;
            }
            g_mutex_unlock(&s->mutex);
        }
        free(real);
        return s;
    }
    g_mutex_unlock(&g_live_mutex);

    s = session_new(id);
    g_free(id);
    g_mkdir_with_parents(s->dir, 0700);
    if (!session_lock(s))
    {
        fail(err, ARC_ERR_BUSY, "This archive is already open in another window or program");
        session_free(s);
        free(real);
        return NULL;
    }
    if (session_load(s))
    {
        ArcDiff d = { 0 };
        gboolean dirty = arc_scan(s, &d, NULL) && d.dirty;

        g_free(d.example);
        if (s->source == NULL || strcmp(s->source, real) != 0)
        {
            /* id collision cannot happen in practice; treat as unusable */
            dirty = FALSE;
            g_free(s->source);
            s->source = NULL;
        }
        if (dirty)
        {
            s->resumed = TRUE;
            free(real);
            goto register_session;
        }
        if (s->source != NULL && !arc_source_changed(s))
        {
            free(real);
            goto register_session;
        }
    }
    if (!fresh_extract(s, real, &st, prog, data, cancel, err))
    {
        free(real);
        session_free(s);
        return NULL;
    }
    free(real);

register_session:
    g_mutex_lock(&g_live_mutex);
    g_hash_table_insert(g_live, s->id, s);
    g_mutex_unlock(&g_live_mutex);
    return s;
}

ArcSession *arc_live_for_tree(const char *path)
{
    GHashTableIter it;
    gpointer k;
    gpointer v;
    ArcSession *found = NULL;

    g_mutex_lock(&g_live_mutex);
    if (g_live != NULL)
    {
        g_hash_table_iter_init(&it, g_live);
        while (g_hash_table_iter_next(&it, &k, &v))
        {
            ArcSession *s = v;

            if (path_inside(s->tree, path))
            {
                found = s;
                break;
            }
        }
    }
    g_mutex_unlock(&g_live_mutex);
    return found;
}

char *arc_inner_path(ArcSession *s, const char *path)
{
    gsize n = strlen(s->tree);

    if (!path_inside(s->tree, path))
    {
        return NULL;
    }
    return g_strdup(path[n] == '/' ? path + n + 1 : "");
}

char *arc_source_for_path(const char *path, char **inner)
{
    const char *root = arc_state_root();
    gsize n = strlen(root);
    char id[17];
    ArcSession *s;
    char *state;
    char *res = NULL;
    const char *rest;

    if (!path_inside(root, path) || path[n] != '/' || strlen(path + n + 1) < 16)
    {
        return NULL;
    }
    memcpy(id, path + n + 1, 16);
    id[16] = '\0';
    rest = path + n + 17;
    if (strncmp(rest, "/tree", 5) != 0 || (rest[5] != '/' && rest[5] != '\0'))
    {
        return NULL;
    }
    s = session_new(id);
    state = session_read_ini(s, NULL);
    if (state != NULL && s->source != NULL)
    {
        res = g_strdup(s->source);
        if (inner != NULL)
        {
            *inner = g_strdup(rest[5] == '/' ? rest + 6 : "");
        }
    }
    g_free(state);
    session_free(s);
    return res;
}

/* ---- scan */
static gboolean scan_unlocked(ArcSession *s, ArcDiff *d, GError **err)
{
    GHashTable *cur = ent_table();
    GHashTableIter it;
    gpointer k;
    gpointer v;
    gboolean ok;

    memset(d, 0, sizeof *d);
    if (s->base == NULL)
    {
        g_hash_table_destroy(cur);
        return fail(err, ARC_ERR_IO, "No manifest");
    }
    ok = walk(s->tree, "", cur, err);
    if (!ok)
    {
        g_hash_table_destroy(cur);
        return FALSE;
    }
    g_hash_table_iter_init(&it, cur);
    while (g_hash_table_iter_next(&it, &k, &v))
    {
        ArcEnt *c = v;
        ArcEnt *b = g_hash_table_lookup(s->base, k);

        if (b == NULL)
        {
            if (!editor_temp(k))
            {
                d->n_added++;
                if (d->example == NULL)
                {
                    d->example = g_strdup(k);
                }
            }
        }
        else if (b->type != c->type ||
                 (c->type == 'f' && (b->size != c->size || b->mtime_ns != c->mtime_ns)) ||
                 (c->type != 'l' && b->mode != c->mode) ||
                 (c->type == 'l' && g_strcmp0(b->link, c->link) != 0))
        {
            d->n_modified++;
            if (d->example == NULL)
            {
                d->example = g_strdup(k);
            }
        }
    }
    g_hash_table_iter_init(&it, s->base);
    while (g_hash_table_iter_next(&it, &k, &v))
    {
        ArcEnt *b = v;

        if (!g_hash_table_contains(cur, k) && !(b->type == 'd' && b->implicit))
        {
            d->n_removed++;
            if (d->example == NULL)
            {
                d->example = g_strdup(k);
            }
        }
    }
    d->dirty = d->n_added + d->n_removed + d->n_modified > 0;
    g_hash_table_destroy(cur);
    return TRUE;
}

gboolean arc_scan(ArcSession *s, ArcDiff *d, GError **err)
{
    gboolean ok;

    g_mutex_lock(&s->mutex);
    ok = scan_unlocked(s, d, err);
    g_mutex_unlock(&s->mutex);
    return ok;
}

gboolean arc_editors_active(ArcSession *s)
{
    GHashTable *cur = ent_table();
    GHashTableIter it;
    gpointer k;
    gboolean found = FALSE;

    if (!walk(s->tree, "", cur, NULL))
    {
        g_hash_table_destroy(cur);
        return FALSE;
    }
    g_hash_table_iter_init(&it, cur);
    while (!found && g_hash_table_iter_next(&it, &k, NULL))
    {
        const char *p = k;
        const char *b = strrchr(p, '/');

        b = b != NULL ? b + 1 : p;
        if (editor_temp(p) && (g_str_has_suffix(b, ".swp") || g_str_has_suffix(b, ".swo") || g_str_has_suffix(b, ".swx") ||
                               g_str_has_prefix(b, ".#") || strcmp(b, "4913") == 0) &&
            !g_hash_table_contains(s->base, p))
        {
            found = TRUE;
        }
    }
    g_hash_table_destroy(cur);
    return found;
}

/* ---- packing */
typedef struct
{
    char type;
    gint64 size;
    char *sha; /* files */
    char *link;
} PackRec;

static void pack_rec_free(gpointer p)
{
    PackRec *r = p;

    g_free(r->sha);
    g_free(r->link);
    g_free(r);
}

static void apply_write_filter(struct archive *w, int filter)
{
    switch (filter)
    {
        case ARCHIVE_FILTER_GZIP:
            archive_write_add_filter_gzip(w);
            break;
        case ARCHIVE_FILTER_BZIP2:
            archive_write_add_filter_bzip2(w);
            break;
        case ARCHIVE_FILTER_XZ:
            archive_write_add_filter_xz(w);
            break;
        case ARCHIVE_FILTER_LZMA:
            archive_write_add_filter_lzma(w);
            break;
        case ARCHIVE_FILTER_ZSTD:
            archive_write_add_filter_zstd(w);
            break;
        case ARCHIVE_FILTER_LZ4:
            archive_write_add_filter_lz4(w);
            break;
        default:
            archive_write_add_filter_none(w);
            break;
    }
}

/* header-only scan of the archive on disk: path -> cloned entry */
static GHashTable *orig_entries(const char *path)
{
    struct archive *a = open_reader(path, NULL);
    struct archive_entry *e;
    GHashTable *t;
    int r;

    if (a == NULL)
    {
        return NULL;
    }
    t = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)archive_entry_free);
    while ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN)
    {
        const char *raw = entry_name(e);
        char *p = raw != NULL ? norm_path(raw) : NULL;

        if (p != NULL)
        {
            g_hash_table_replace(t, p, archive_entry_clone(e));
        }
        archive_read_data_skip(a);
    }
    archive_read_free(a);
    return t;
}

static int cmp_ent_index(gconstpointer a, gconstpointer b, gpointer data)
{
    GHashTable *base = data;
    const char *pa = *(char *const *)a;
    const char *pb = *(char *const *)b;
    ArcEnt *ea = g_hash_table_lookup(base, pa);
    ArcEnt *eb = g_hash_table_lookup(base, pb);
    gint ia = ea != NULL ? ea->index : G_MAXINT;
    gint ib = eb != NULL ? eb->index : G_MAXINT;

    if (ia != ib)
    {
        return ia < ib ? -1 : 1;
    }
    return strcmp(pa, pb);
}

static gboolean same_as_base(ArcEnt *b, ArcEnt *c)
{
    if (b == NULL || b->type != c->type)
    {
        return FALSE;
    }
    if (c->type == 'f')
    {
        return b->size == c->size && b->mtime_ns == c->mtime_ns && b->mode == c->mode;
    }
    if (c->type == 'l')
    {
        return g_strcmp0(b->link, c->link) == 0;
    }
    return b->mode == c->mode;
}

/* Write the tree into tmp. Fills recs (path -> PackRec) and newbase (path -> ArcEnt, as packed). */
static gboolean pack_tree(ArcSession *s, const char *tmp, GHashTable *orig, GHashTable *recs, GHashTable *newbase,
                          GError **err)
{
    GHashTable *cur = ent_table();
    GPtrArray *keys;
    struct archive *w = NULL;
    int fd = -1;
    guint8 *buf = g_malloc(IOBUF);
    gboolean ok = TRUE;
    int filter = ARCHIVE_FILTER_NONE;
    guint i;
    guint written = 0;
    struct archive_entry *rootent = orig != NULL ? g_hash_table_lookup(orig, "") : NULL;

    if (!walk(s->tree, "", cur, err))
    {
        g_hash_table_destroy(cur);
        g_free(buf);
        return FALSE;
    }
    /* candidates in archive order, then new ones sorted by name */
    {
        GHashTableIter it;
        gpointer k;

        GHashTable *parents = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

        keys = g_ptr_array_new();
        g_hash_table_iter_init(&it, cur);
        while (g_hash_table_iter_next(&it, &k, NULL))
        {
            char *par = g_path_get_dirname(k);

            g_hash_table_replace(parents, par, GINT_TO_POINTER(1));
        }
        g_hash_table_iter_init(&it, cur);
        while (g_hash_table_iter_next(&it, &k, NULL))
        {
            ArcEnt *b = g_hash_table_lookup(s->base, k);

            if (b == NULL && editor_temp(k))
            {
                continue;
            }
            /* a folder that only existed because of its files is left out while it has files; an empty one is
             * written as a real entry so that it stays where the user sees it */
            if (b != NULL && b->type == 'd' && b->implicit && g_hash_table_contains(parents, k))
            {
                ArcEnt *c = g_hash_table_lookup(cur, k);
                ArcEnt *nb = g_new0(ArcEnt, 1);

                nb->type = 'd';
                nb->mode = c->mode;
                nb->mtime_ns = c->mtime_ns;
                nb->index = 1000000000;
                nb->implicit = TRUE;
                g_hash_table_replace(newbase, g_strdup(k), nb);
                continue;
            }
            g_ptr_array_add(keys, k);
        }
        g_ptr_array_sort_with_data(keys, cmp_ent_index, s->base);
        g_hash_table_destroy(parents);
    }
    if (s->kind == ARC_K_TAR)
    {
        if (s->filter != NULL)
        {
            if (g_ascii_strcasecmp(s->filter, "gzip") == 0)
            {
                filter = ARCHIVE_FILTER_GZIP;
            }
            else if (g_ascii_strcasecmp(s->filter, "bzip2") == 0)
            {
                filter = ARCHIVE_FILTER_BZIP2;
            }
            else if (g_ascii_strcasecmp(s->filter, "xz") == 0)
            {
                filter = ARCHIVE_FILTER_XZ;
            }
            else if (g_ascii_strcasecmp(s->filter, "lzma") == 0)
            {
                filter = ARCHIVE_FILTER_LZMA;
            }
            else if (g_ascii_strcasecmp(s->filter, "zstd") == 0)
            {
                filter = ARCHIVE_FILTER_ZSTD;
            }
            else if (g_ascii_strcasecmp(s->filter, "lz4") == 0)
            {
                filter = ARCHIVE_FILTER_LZ4;
            }
            else
            {
                ok = fail(err, ARC_ERR_READONLY, "Unsupported compression %s", s->filter);
            }
        }
    }
    if (ok)
    {
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0)
        {
            ok = fail(err, ARC_ERR_IO, "Cannot create %s: %s", tmp, g_strerror(errno));
        }
    }
    if (ok)
    {
        w = archive_write_new();
        if (s->kind == ARC_K_ZIP)
        {
            archive_write_set_format_zip(w);
        }
        else if (s->kind == ARC_K_7Z)
        {
            archive_write_set_format_7zip(w);
        }
        else
        {
            archive_write_set_format_pax_restricted(w);
            apply_write_filter(w, filter);
        }
        if (archive_write_open_fd(w, fd) != ARCHIVE_OK)
        {
            ok = fail(err, ARC_ERR_IO, "%s", archive_error_string(w));
        }
    }
    if (ok && rootent != NULL && s->kind == ARC_K_TAR)
    {
        struct archive_entry *c = archive_entry_clone(rootent);

        if (archive_write_header(w, c) != ARCHIVE_OK)
        {
            ok = fail(err, ARC_ERR_IO, "%s", archive_error_string(w));
        }
        archive_entry_free(c);
    }
    for (i = 0; ok && i < keys->len; i++)
    {
        const char *p = g_ptr_array_index(keys, i);
        ArcEnt *c = g_hash_table_lookup(cur, p);
        ArcEnt *b = g_hash_table_lookup(s->base, p);
        struct archive_entry *o = orig != NULL ? g_hash_table_lookup(orig, p) : NULL;
        struct archive_entry *e;
        gboolean usable_orig = o != NULL && b != NULL && b->type == c->type;
        gboolean same = same_as_base(b, c);
        char *full = g_build_filename(s->tree, p, NULL);
        int ffd = -1;
        struct stat st1;
        PackRec *rec = g_new0(PackRec, 1);
        ArcEnt *nb = g_new0(ArcEnt, 1);
        char *aname;
        GChecksum *sum = NULL;

        e = usable_orig ? archive_entry_clone(o) : archive_entry_new();
        if (c->type == 'd')
        {
            aname = g_strconcat(s->dotprefix && !usable_orig ? "./" : "", p, "/", NULL);
        }
        else
        {
            aname = g_strconcat(s->dotprefix && !usable_orig ? "./" : "", p, NULL);
        }
        if (!usable_orig && !archive_entry_update_pathname_utf8(e, aname))
        {
            archive_entry_set_pathname(e, aname);
        }
        if (c->type == 'f')
        {
            ffd = open(full, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (ffd < 0 || fstat(ffd, &st1) != 0 || !S_ISREG(st1.st_mode))
            {
                ok = fail(err, ARC_ERR_CHANGED, "%s changed while saving", p);
            }
            else
            {
                if (!usable_orig || !same)
                {
                    archive_entry_set_filetype(e, AE_IFREG);
                    archive_entry_set_mtime(e, st1.st_mtim.tv_sec, st1.st_mtim.tv_nsec);
                    if (!usable_orig || (b != NULL && b->mode != (st1.st_mode & 0777)))
                    {
                        archive_entry_set_perm(e, st1.st_mode & 0777);
                    }
                }
                if (!usable_orig)
                {
                    archive_entry_set_uid(e, 0);
                    archive_entry_set_gid(e, 0);
                }
                archive_entry_set_size(e, st1.st_size);
                rec->size = st1.st_size;
                nb->size = st1.st_size;
                nb->mtime_ns = ts_ns(&st1.st_mtim);
                nb->mode = st1.st_mode & 0777;
            }
        }
        else if (c->type == 'l')
        {
            archive_entry_set_filetype(e, AE_IFLNK);
            if (!archive_entry_update_symlink_utf8(e, c->link))
            {
                archive_entry_set_symlink(e, c->link);
            }
            archive_entry_set_size(e, 0);
            if (!usable_orig)
            {
                archive_entry_set_perm(e, 0777);
                archive_entry_set_mtime(e, c->mtime_ns / 1000000000LL, c->mtime_ns % 1000000000LL);
                archive_entry_set_uid(e, 0);
                archive_entry_set_gid(e, 0);
            }
            rec->link = g_strdup(c->link);
            nb->link = g_strdup(c->link);
            nb->mtime_ns = c->mtime_ns;
            nb->mode = c->mode;
        }
        else
        {
            archive_entry_set_filetype(e, AE_IFDIR);
            archive_entry_set_size(e, 0);
            if (!usable_orig || (b != NULL && b->mode != c->mode))
            {
                archive_entry_set_perm(e, c->mode);
            }
            if (!usable_orig)
            {
                archive_entry_set_mtime(e, c->mtime_ns / 1000000000LL, c->mtime_ns % 1000000000LL);
                archive_entry_set_uid(e, 0);
                archive_entry_set_gid(e, 0);
            }
            nb->mtime_ns = c->mtime_ns;
            nb->mode = c->mode;
        }
        rec->type = c->type;
        nb->type = c->type;
        nb->index = (gint)i;
        if (ok && archive_write_header(w, e) != ARCHIVE_OK)
        {
            ok = fail(err, ARC_ERR_IO, "%s", archive_error_string(w));
        }
        if (ok && c->type == 'f')
        {
            gint64 left = rec->size;
            struct stat st2;

            sum = g_checksum_new(G_CHECKSUM_SHA256);
            while (ok && left > 0)
            {
                ssize_t n = read(ffd, buf, (gsize)MIN((gint64)IOBUF, left));

                if (n < 0 && errno == EINTR)
                {
                    continue;
                }
                if (n <= 0)
                {
                    ok = fail(err, ARC_ERR_CHANGED, "%s changed while saving", p);
                    break;
                }
                g_checksum_update(sum, buf, n);
                if (archive_write_data(w, buf, (size_t)n) < 0)
                {
                    ok = fail(err, errno == ENOSPC ? ARC_ERR_SPACE : ARC_ERR_IO, "%s", archive_error_string(w));
                    break;
                }
                left -= n;
            }
            if (ok && (fstat(ffd, &st2) != 0 || st2.st_size != st1.st_size ||
                       ts_ns(&st2.st_mtim) != ts_ns(&st1.st_mtim)))
            {
                ok = fail(err, ARC_ERR_CHANGED, "%s changed while saving", p);
            }
            if (ok)
            {
                rec->sha = g_strdup(g_checksum_get_string(sum));
            }
        }
        if (sum != NULL)
        {
            g_checksum_free(sum);
        }
        if (ffd >= 0)
        {
            close(ffd);
        }
        archive_entry_free(e);
        g_free(aname);
        g_free(full);
        if (ok)
        {
            g_hash_table_replace(recs, g_strdup(p), rec);
            g_hash_table_replace(newbase, g_strdup(p), nb);
            written++;
            if (written == keys->len / 2 + 1)
            {
                crash_point("pack_mid");
            }
        }
        else
        {
            pack_rec_free(rec);
            ent_free(nb);
        }
    }
    if (w != NULL)
    {
        int cr = archive_write_close(w);

        if (ok && cr != ARCHIVE_OK)
        {
            ok = fail(err, ARC_ERR_IO, "%s", archive_error_string(w) != NULL ? archive_error_string(w) : "Write failed");
        }
        archive_write_free(w);
    }
    if (fd >= 0)
    {
        if (ok && fsync(fd) != 0)
        {
            ok = fail(err, ARC_ERR_IO, "fsync failed: %s", g_strerror(errno));
        }
        if (close(fd) != 0 && ok)
        {
            ok = fail(err, ARC_ERR_IO, "close failed: %s", g_strerror(errno));
        }
    }
    g_ptr_array_free(keys, TRUE);
    g_hash_table_destroy(cur);
    g_free(buf);
    return ok;
}

/* Read the new archive back and compare every entry with what was packed. */
static gboolean verify_pack(ArcSession *s, const char *tmp, GHashTable *recs, GError **err)
{
    struct archive *a = open_reader(tmp, err);
    struct archive_entry *e;
    guint8 *buf = g_malloc(IOBUF);
    int r;
    guint matched = 0;
    gboolean ok = TRUE;
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    char *fmt = NULL;
    char *fil = NULL;

    if (a == NULL)
    {
        g_free(buf);
        g_hash_table_destroy(seen);
        return FALSE;
    }
    while (ok && ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN))
    {
        const char *raw = entry_name(e);
        char *p = raw != NULL ? norm_path(raw) : NULL;
        PackRec *rec;
        mode_t ft = archive_entry_filetype(e);
        char type = ft == AE_IFDIR ? 'd' : ft == AE_IFLNK ? 'l' : 'f';

        if (matched == 0 && fmt == NULL)
        {
            ArcKind k = kind_of(a, &fmt, &fil);

            if (k != s->kind)
            {
                ok = fail(err, ARC_ERR_VERIFY, "Verification failed: wrong archive format was written");
                break;
            }
        }
        if (p == NULL)
        {
            ok = fail(err, ARC_ERR_VERIFY, "Verification failed: unsafe name in new archive");
            break;
        }
        if (p[0] == '\0')
        {
            g_free(p);
            archive_read_data_skip(a);
            continue;
        }
        rec = g_hash_table_lookup(recs, p);
        if (rec == NULL || g_hash_table_contains(seen, p) || rec->type != type)
        {
            ok = fail(err, ARC_ERR_VERIFY, "Verification failed: unexpected entry %s", p);
        }
        else if (type == 'f')
        {
            GChecksum *sum = g_checksum_new(G_CHECKSUM_SHA256);
            gint64 total = 0;
            ssize_t n;

            while ((n = archive_read_data(a, buf, IOBUF)) > 0)
            {
                g_checksum_update(sum, buf, n);
                total += n;
            }
            if (n < 0 || total != rec->size || strcmp(g_checksum_get_string(sum), rec->sha) != 0)
            {
                ok = fail(err, ARC_ERR_VERIFY, "Verification failed: contents of %s differ", p);
            }
            g_checksum_free(sum);
        }
        else if (type == 'l')
        {
            const char *t = archive_entry_symlink_utf8(e);

            if (t == NULL)
            {
                t = archive_entry_symlink(e);
            }
            if (g_strcmp0(t, rec->link) != 0)
            {
                ok = fail(err, ARC_ERR_VERIFY, "Verification failed: link %s differs", p);
            }
        }
        if (ok)
        {
            g_hash_table_insert(seen, g_strdup(p), GINT_TO_POINTER(1));
            matched++;
        }
        g_free(p);
    }
    if (ok && r != ARCHIVE_EOF)
    {
        ok = fail(err, ARC_ERR_VERIFY, "Verification failed: %s",
                  archive_error_string(a) != NULL ? archive_error_string(a) : "read error");
    }
    if (ok && matched != g_hash_table_size(recs))
    {
        ok = fail(err, ARC_ERR_VERIFY, "Verification failed: %u of %u entries found", matched,
                  g_hash_table_size(recs));
    }
    if (ok && archive_read_close(a) != ARCHIVE_OK)
    {
        ok = fail(err, ARC_ERR_VERIFY, "Verification failed: %s", archive_error_string(a));
    }
    archive_read_free(a);
    g_free(fmt);
    g_free(fil);
    g_free(buf);
    g_hash_table_destroy(seen);
    return ok;
}

/* ---- backups */
static int cmp_backup(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char *const *)b, *(char *const *)a); /* newest first (names sort by time) */
}

static void prune_backups(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *de;
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    gint64 now = g_get_real_time() / 1000000;

    if (d == NULL)
    {
        g_ptr_array_free(names, TRUE);
        return;
    }
    while ((de = readdir(d)) != NULL)
    {
        if (de->d_name[0] != '.')
        {
            g_ptr_array_add(names, g_strdup(de->d_name));
        }
    }
    closedir(d);
    g_ptr_array_sort(names, cmp_backup);
    /* keep the newest 10 always; beyond that keep only what is younger than 30 days */
    for (guint i = 10; i < names->len; i++)
    {
        char *p = g_build_filename(dir, g_ptr_array_index(names, i), NULL);
        struct stat st;

        if (lstat(p, &st) == 0 && now - st.st_mtime > 30 * 24 * 3600)
        {
            unlink(p);
        }
        g_free(p);
    }
    g_ptr_array_free(names, TRUE);
}

static int copy_file_verified(const char *from, const char *to)
{
    int in = open(from, O_RDONLY | O_CLOEXEC);
    int out;
    guint8 *buf;
    GChecksum *a;
    GChecksum *b;
    int rc = -1;
    gint64 total = 0;
    ssize_t n;

    if (in < 0)
    {
        return -1;
    }
    out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0)
    {
        close(in);
        return -1;
    }
    buf = g_malloc(IOBUF);
    a = g_checksum_new(G_CHECKSUM_SHA256);
    b = g_checksum_new(G_CHECKSUM_SHA256);
    while ((n = read(in, buf, IOBUF)) > 0)
    {
        gssize off = 0;

        g_checksum_update(a, buf, n);
        while (off < n)
        {
            ssize_t w = write(out, buf + off, (size_t)(n - off));

            if (w < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                goto done;
            }
            off += w;
        }
        total += n;
    }
    if (n < 0 || fsync(out) != 0)
    {
        goto done;
    }
    /* read the copy back */
    if (lseek(out, 0, SEEK_SET) == 0)
    {
        gint64 back = 0;
        int rd = open(to, O_RDONLY | O_CLOEXEC);

        if (rd >= 0)
        {
            while ((n = read(rd, buf, IOBUF)) > 0)
            {
                g_checksum_update(b, buf, n);
                back += n;
            }
            close(rd);
            if (n == 0 && back == total && strcmp(g_checksum_get_string(a), g_checksum_get_string(b)) == 0)
            {
                rc = 0;
            }
        }
    }
done:
    close(in);
    close(out);
    g_free(buf);
    g_checksum_free(a);
    g_checksum_free(b);
    if (rc != 0)
    {
        unlink(to);
    }
    return rc;
}

/* keep the current archive: hard link when possible, a verified copy otherwise */
static char *make_backup(ArcSession *s, GError **err)
{
    char *dir = g_build_filename(arc_backup_root(), s->id, NULL);
    GDateTime *now = g_date_time_new_now_utc();
    char *stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
    char *name;
    char *path;
    int tries = 0;
    gboolean ok = FALSE;

    g_date_time_unref(now);
    g_mkdir_with_parents(dir, 0700);
    do
    {
        name = tries == 0 ? g_strdup_printf("%s.%s", s->name, stamp) : g_strdup_printf("%s.%s-%d", s->name, stamp, tries);
        path = g_build_filename(dir, name, NULL);
        g_free(name);
        if (!g_file_test(path, G_FILE_TEST_EXISTS))
        {
            break;
        }
        g_free(path);
        path = NULL;
    } while (++tries < 100);
    if (path == NULL)
    {
        fail(err, ARC_ERR_IO, "Cannot name the backup");
    }
    else
    {
        if (link(s->source, path) == 0)
        {
            ok = TRUE;
        }
        else if (copy_file_verified(s->source, path) == 0)
        {
            ok = TRUE;
        }
        else
        {
            fail(err, ARC_ERR_IO, "Could not keep a backup of the old archive (%s). Nothing was changed.",
                 g_strerror(errno));
            g_free(path);
            path = NULL;
        }
    }
    if (ok)
    {
        fsync_dir(dir);
        prune_backups(dir);
    }
    g_free(dir);
    g_free(stamp);
    return path;
}

/* ---- save */
void arc_saved_clear(ArcSaved *r)
{
    g_free(r->path);
    g_free(r->backup);
    g_free(r->diff.example);
    memset(r, 0, sizeof *r);
}

static char *unique_copy_name(ArcSession *s)
{
    char *dir = g_path_get_dirname(s->source);
    const char *dot = strstr(s->name, ".tar.");
    gsize stem_len;
    char *stem;
    const char *ext;
    char *res = NULL;

    if (dot == NULL)
    {
        dot = strrchr(s->name, '.');
    }
    if (dot == NULL || dot == s->name)
    {
        dot = s->name + strlen(s->name);
    }
    stem_len = (gsize)(dot - s->name);
    stem = g_strndup(s->name, stem_len);
    ext = dot;
    for (int i = 0; i < 1000 && res == NULL; i++)
    {
        char *n = i == 0 ? g_strdup_printf("%s (edited)%s", stem, ext) : g_strdup_printf("%s (edited %d)%s", stem, i + 1, ext);
        char *p = g_build_filename(dir, n, NULL);

        g_free(n);
        if (!g_file_test(p, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        {
            res = p;
        }
        else
        {
            g_free(p);
        }
    }
    g_free(stem);
    g_free(dir);
    return res;
}

gboolean arc_save(ArcSession *s, ArcSaved *out, GError **err)
{
    ArcSaved dummy = { 0 };
    GHashTable *orig = NULL;
    GHashTable *recs = NULL;
    GHashTable *newbase = NULL;
    char *dir;
    char *tmp = NULL;
    gboolean conflict;
    struct stat sst;
    struct statvfs sv;
    gboolean ok = FALSE;
    GError *e = NULL;
    char *mnew = NULL;

    if (out == NULL)
    {
        out = &dummy;
    }
    memset(out, 0, sizeof *out);
    if (!s->editable)
    {
        return fail(err, ARC_ERR_READONLY, "%s", s->ro_reason != NULL ? s->ro_reason : "This archive cannot be changed");
    }
    g_mutex_lock(&s->mutex);
    if (!scan_unlocked(s, &out->diff, err))
    {
        g_mutex_unlock(&s->mutex);
        return FALSE;
    }
    if (!out->diff.dirty)
    {
        g_mutex_unlock(&s->mutex);
        out->path = g_strdup(s->source);
        return TRUE;
    }
    conflict = arc_source_changed(s);
    dir = g_path_get_dirname(s->source);
    if (!conflict && statvfs(dir, &sv) == 0 &&
        (gint64)sv.f_bavail * (gint64)sv.f_frsize < s->src_size + 8 * 1024 * 1024)
    {
        fail(err, ARC_ERR_SPACE, "Not enough free space next to the archive to save safely");
        goto out;
    }
    tmp = g_strdup_printf("%s/.%s.mgtmp-%.8s-%d", dir, s->name, s->id, (int)getpid());
    unlink(tmp);
    recs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, pack_rec_free);
    newbase = ent_table();
    if (!conflict)
    {
        orig = orig_entries(s->source);
    }
    if (!pack_tree(s, tmp, orig, recs, newbase, &e))
    {
        g_propagate_error(err, e);
        unlink(tmp);
        goto out;
    }
    crash_point("after_pack");
    if (g_getenv("MACGLASS_ARCHIVE_CORRUPT") != NULL)
    {
        /* test hook: damage the new file to prove that verification catches it */
        int cf = open(tmp, O_RDWR | O_CLOEXEC);
        struct stat cst;
        guint8 b;

        if (cf >= 0 && fstat(cf, &cst) == 0 && cst.st_size > 16 && pread(cf, &b, 1, cst.st_size / 2) == 1)
        {
            b ^= 0x5a;
            if (pwrite(cf, &b, 1, cst.st_size / 2) != 1)
            {
                /* ignore */
            }
        }
        if (cf >= 0)
        {
            close(cf);
        }
    }
    if (!verify_pack(s, tmp, recs, &e))
    {
        g_propagate_error(err, e);
        unlink(tmp);
        goto out;
    }
    crash_point("after_verify");
    /* the archive may have been changed by someone else while we packed */
    if (!conflict && arc_source_changed(s))
    {
        conflict = TRUE;
    }
    if (!conflict && stat_source(s->source, &sst))
    {
        if (chmod(tmp, sst.st_mode & 07777) != 0)
        {
            /* keep the private mode; it is still a valid archive */
        }
        if (chown(tmp, sst.st_uid, sst.st_gid) != 0)
        {
            /* not our file to chown; fine */
        }
    }
    if (conflict)
    {
        /* never overwrite an archive that changed behind our back */
        char *final = NULL;
        struct stat tst;

        if (!g_file_test(s->source, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        {
            final = g_strdup(s->source);
        }
        else
        {
            final = unique_copy_name(s);
        }
        if (final == NULL || link(tmp, final) != 0)
        {
            fail(err, ARC_ERR_IO, "Could not save a copy of the edited archive: %s", g_strerror(errno));
            g_free(final);
            goto out_keep_tmp_removed;
        }
        unlink(tmp);
        fsync_dir(dir);
        stat(final, &tst);
        /* the session now follows the new file */
        g_free(s->source);
        s->source = final;
        g_free(s->name);
        s->name = g_path_get_basename(final);
        s->src_size = tst.st_size;
        s->src_mtime_ns = ts_ns(&tst.st_mtim);
        s->src_ino = tst.st_ino;
        if (s->base != NULL)
        {
            g_hash_table_destroy(s->base);
        }
        s->base = newbase;
        newbase = NULL;
        {
            char *mt = manifest_text(s->base);
            char *mcur = g_build_filename(s->dir, "manifest.tsv", NULL);

            write_durable(mcur, mt, strlen(mt), NULL);
            g_free(mt);
            g_free(mcur);
        }
        session_write_ini(s, "ready", NULL, NULL);
        out->copy = TRUE;
        out->path = g_strdup(final);
        out->size = tst.st_size;
        ok = TRUE;
        goto out;
    }
    out->backup = make_backup(s, &e);
    if (out->backup == NULL)
    {
        g_propagate_error(err, e);
        unlink(tmp);
        goto out;
    }
    crash_point("after_backup");
    {
        struct stat tst;
        char *pend;
        char *mt;

        if (stat(tmp, &tst) != 0)
        {
            fail(err, ARC_ERR_IO, "Temp file vanished");
            goto out;
        }
        mnew = g_build_filename(s->dir, "manifest.new", NULL);
        mt = manifest_text(newbase);
        if (!write_durable(mnew, mt, strlen(mt), err))
        {
            g_free(mt);
            unlink(tmp);
            goto out;
        }
        g_free(mt);
        pend = g_strdup_printf("%" G_GUINT64_FORMAT ":%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT, (guint64)tst.st_ino,
                               (gint64)tst.st_size, ts_ns(&tst.st_mtim));
        if (!session_write_ini(s, "ready", pend, err))
        {
            g_free(pend);
            unlink(mnew);
            unlink(tmp);
            goto out;
        }
        g_free(pend);
        crash_point("after_journal");
        if (rename(tmp, s->source) != 0)
        {
            fail(err, ARC_ERR_IO, "Could not replace the archive: %s", g_strerror(errno));
            unlink(mnew);
            session_write_ini(s, "ready", NULL, NULL);
            unlink(tmp);
            goto out;
        }
        fsync_dir(dir);
        crash_point("after_rename");
        {
            char *mcur = g_build_filename(s->dir, "manifest.tsv", NULL);

            if (rename(mnew, mcur) == 0)
            {
                fsync_dir(s->dir);
            }
            g_free(mcur);
        }
        if (s->base != NULL)
        {
            g_hash_table_destroy(s->base);
        }
        s->base = newbase;
        newbase = NULL;
        s->src_size = tst.st_size;
        s->src_mtime_ns = ts_ns(&tst.st_mtim);
        s->src_ino = tst.st_ino;
        crash_point("after_promote");
        session_write_ini(s, "ready", NULL, NULL);
        out->path = g_strdup(s->source);
        out->size = tst.st_size;
        ok = TRUE;
    }
    goto out;

out_keep_tmp_removed:
    unlink(tmp);
out:
    g_mutex_unlock(&s->mutex);
    g_free(tmp);
    g_free(mnew);
    g_free(dir);
    if (orig != NULL)
    {
        g_hash_table_destroy(orig);
    }
    if (recs != NULL)
    {
        g_hash_table_destroy(recs);
    }
    if (newbase != NULL)
    {
        g_hash_table_destroy(newbase);
    }
    if (out == &dummy)
    {
        arc_saved_clear(&dummy);
    }
    else if (!ok)
    {
        g_free(out->backup);
        out->backup = NULL;
    }
    return ok;
}

gboolean arc_release_tree(ArcSession *s)
{
    ArcDiff d;
    gboolean ok = FALSE;

    if (s->base != NULL && arc_scan(s, &d, NULL))
    {
        g_free(d.example);
        if (!d.dirty && !arc_editors_active(s))
        {
            rm_rf(s->tree);
            ok = TRUE;
        }
    }
    return ok;
}

/* ---- recovery */
void arc_orphan_free(gpointer p)
{
    ArcOrphan *o = p;

    g_free(o->id);
    g_free(o->source);
    g_free(o->tree);
    g_free(o->diff.example);
    g_free(o);
}

static GPtrArray *list_session_ids(void)
{
    GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
    DIR *d = opendir(arc_state_root());
    struct dirent *de;

    if (d != NULL)
    {
        while ((de = readdir(d)) != NULL)
        {
            if (strlen(de->d_name) == 16)
            {
                g_ptr_array_add(ids, g_strdup(de->d_name));
            }
        }
        closedir(d);
    }
    return ids;
}

static gboolean is_live_id(const char *id)
{
    gboolean live;

    g_mutex_lock(&g_live_mutex);
    live = g_live != NULL && g_hash_table_contains(g_live, id);
    g_mutex_unlock(&g_live_mutex);
    return live;
}

GPtrArray *arc_orphans(void)
{
    GPtrArray *ids = list_session_ids();
    GPtrArray *res = g_ptr_array_new_with_free_func(arc_orphan_free);

    for (guint i = 0; i < ids->len; i++)
    {
        const char *id = g_ptr_array_index(ids, i);
        ArcSession *s;

        if (is_live_id(id))
        {
            continue;
        }
        s = session_new(id);
        if (session_lock(s))
        {
            if (session_load(s))
            {
                ArcDiff d = { 0 };

                if (s->editable && arc_scan(s, &d, NULL) && d.dirty)
                {
                    ArcOrphan *o = g_new0(ArcOrphan, 1);

                    o->id = g_strdup(id);
                    o->source = g_strdup(s->source);
                    o->tree = g_strdup(s->tree);
                    o->source_changed = arc_source_changed(s);
                    o->diff = d;
                    g_ptr_array_add(res, o);
                }
                else
                {
                    g_free(d.example);
                }
            }
        }
        session_free(s);
    }
    g_ptr_array_free(ids, TRUE);
    return res;
}

ArcSession *arc_adopt(const char *id, GError **err)
{
    ArcSession *s;

    g_mutex_lock(&g_live_mutex);
    if (g_live == NULL)
    {
        g_live = g_hash_table_new(g_str_hash, g_str_equal);
    }
    s = g_hash_table_lookup(g_live, id);
    if (s != NULL)
    {
        s->refs++;
        g_mutex_unlock(&g_live_mutex);
        return s;
    }
    g_mutex_unlock(&g_live_mutex);
    s = session_new(id);
    if (!session_lock(s))
    {
        fail(err, ARC_ERR_BUSY, "Session is in use");
        session_free(s);
        return NULL;
    }
    if (!session_load(s))
    {
        fail(err, ARC_ERR_IO, "Session is not usable");
        session_free(s);
        return NULL;
    }
    g_mutex_lock(&g_live_mutex);
    g_hash_table_insert(g_live, s->id, s);
    g_mutex_unlock(&g_live_mutex);
    return s;
}

gboolean arc_keep_tree(ArcSession *s, const char *dest_parent, char **out_path, GError **err)
{
    char *base = g_strdup_printf("%s (recovered)", s->name);
    char *dest = NULL;
    gboolean ok = FALSE;

    for (int i = 0; i < 1000 && dest == NULL; i++)
    {
        char *n = i == 0 ? g_strdup(base) : g_strdup_printf("%s %d", base, i + 1);
        char *p = g_build_filename(dest_parent, n, NULL);

        g_free(n);
        if (!g_file_test(p, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        {
            dest = p;
        }
        else
        {
            g_free(p);
        }
    }
    g_free(base);
    if (dest == NULL)
    {
        return fail(err, ARC_ERR_IO, "Cannot name the recovered folder");
    }
    if (rename(s->tree, dest) == 0)
    {
        ok = TRUE;
    }
    else
    {
        /* other filesystem: copy, check, then remove */
        char *argv[] = { "cp", "-a", "--", s->tree, dest, NULL };
        int status = 0;

        if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL) &&
            g_spawn_check_wait_status(status, NULL))
        {
            ok = TRUE;
            rm_rf(s->tree);
        }
        else
        {
            rm_rf(dest);
            fail(err, ARC_ERR_IO, "Could not copy the files out; they are still in the session");
        }
    }
    if (ok)
    {
        char *dirp = g_strdup(s->dir);

        /* forget the session (the tree is gone, the meta can go too) */
        if (path_inside(arc_state_root(), dirp))
        {
            ArcSession *keep = s;

            (void)keep;
            rm_rf(dirp);
        }
        g_free(dirp);
        if (out_path != NULL)
        {
            *out_path = dest;
        }
        else
        {
            g_free(dest);
        }
    }
    else
    {
        g_free(dest);
    }
    return ok;
}

void arc_discard(ArcSession *s)
{
    if (path_inside(arc_state_root(), s->dir))
    {
        rm_rf(s->dir);
    }
}

void arc_gc(int max_days)
{
    GPtrArray *ids = list_session_ids();
    gint64 now = g_get_real_time() / 1000000;

    for (guint i = 0; i < ids->len; i++)
    {
        const char *id = g_ptr_array_index(ids, i);
        ArcSession *s;

        if (is_live_id(id))
        {
            continue;
        }
        s = session_new(id);
        if (session_lock(s))
        {
            struct stat st;
            char *ini = g_build_filename(s->dir, "session.ini", NULL);
            gboolean usable = session_load(s);
            ArcDiff d = { 0 };
            gboolean dirty = usable && arc_scan(s, &d, NULL) && d.dirty;

            g_free(d.example);
            if (!dirty)
            {
                rm_rf(s->tree);
                if (lstat(ini, &st) != 0 || now - st.st_mtime > (gint64)max_days * 24 * 3600)
                {
                    if (path_inside(arc_state_root(), s->dir))
                    {
                        rm_rf(s->dir);
                    }
                }
            }
            g_free(ini);
        }
        session_free(s);
    }
    g_ptr_array_free(ids, TRUE);
}
