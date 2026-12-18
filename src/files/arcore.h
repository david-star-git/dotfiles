/* arcore.h : archive sessions for macglass Files. No GTK in here, so the test
 * program can link it.
 *
 * An archive is opened by extracting it into a staging tree
 * ($XDG_STATE_HOME/macglass/archives/<id>/tree). The file manager then works
 * on that tree like any folder. Saving repacks the tree into a temp file next
 * to the archive, verifies it by reading it back, keeps a backup of the old
 * archive, and swaps it in with one rename. A crash at any point leaves either
 * the old or the new archive on disk, and the staging tree is kept until the
 * edits are in the archive. */
#ifndef ARCORE_H
#define ARCORE_H

#include <glib.h>

#define ARC_ERROR arc_error_quark()
GQuark arc_error_quark(void);

typedef enum
{
    ARC_ERR_FORMAT,    /* not an archive libarchive can read */
    ARC_ERR_ENCRYPTED,
    ARC_ERR_TOO_BIG,
    ARC_ERR_SPACE,
    ARC_ERR_IO,
    ARC_ERR_CANCEL,
    ARC_ERR_CONFLICT,
    ARC_ERR_VERIFY,
    ARC_ERR_BUSY,
    ARC_ERR_READONLY,
    ARC_ERR_CHANGED    /* a file changed while it was being packed, try again */
} ArcErr;

typedef enum
{
    ARC_K_OTHER, /* browse only */
    ARC_K_ZIP,
    ARC_K_TAR,
    ARC_K_7Z
} ArcKind;

/* Roots can be moved for tests. NULL keeps the default. */
void arc_config(const char *state_root, const char *backup_root);
const char *arc_state_root(void);
const char *arc_backup_root(void);

/* File names that are worth trying as archives on double click (zip, jar,
 * tar.gz ...). More extensions can be added; the content decides in the end. */
gboolean arc_name_browsable(const char *name);
void arc_add_extension(const char *ext); /* without the dot */

/* ---- listing (Quick Look): headers only, nothing is written */
typedef struct
{
    char *path;
    gint64 size;
    char type; /* 'f' 'd' 'l' 'x' */
} ArcListEnt;

typedef struct
{
    GPtrArray *ents; /* ArcListEnt*, at most max_ents */
    gint64 n_files;
    gint64 n_dirs;
    gint64 total_size;
    gboolean truncated; /* more entries than listed, or the scan was cut short */
    gboolean complete;  /* the counts cover the whole archive */
    gboolean encrypted;
    char *format;       /* "zip", "tar", "7zip" ... */
    char *filter;       /* "gzip" ... or NULL */
} ArcListing;

ArcListing *arc_list(const char *path, guint max_ents, gint64 max_msec, GError **err);
void arc_listing_free(ArcListing *l);

/* ---- sessions */
typedef struct ArcSession ArcSession;

typedef void (*ArcProgress)(gint64 done, gint64 total, gpointer data); /* bytes of the archive file */

struct ArcSession
{
    char *id;
    char *source; /* realpath of the archive */
    char *name;   /* basename of the archive */
    char *dir;    /* session directory */
    char *tree;   /* staging tree, what the user browses */
    ArcKind kind;
    char *format;
    char *filter;
    gboolean editable;
    char *ro_reason; /* why it is browse only, or NULL */
    gboolean resumed; /* an earlier tree with unsaved edits was reused */
    gint64 src_size;
    gint64 src_mtime_ns;
    guint64 src_ino;
    /* private */
    int lock_fd;
    int refs;
    gboolean dotprefix;
    GHashTable *base;
    GMutex mutex;
};

/* Opens (extracts) the archive, or returns the live session for it. cancel
 * may be NULL; set it to non-zero from another thread to stop. Blocking. */
ArcSession *arc_open(const char *path, ArcProgress prog, gpointer data, volatile gint *cancel, GError **err);
ArcSession *arc_ref(ArcSession *s);
void arc_unref(ArcSession *s); /* last unref drops the lock; the tree stays */
ArcSession *arc_live_for_tree(const char *path); /* session whose tree contains path, or NULL (borrowed) */
/* path inside the tree -> path inside the archive ("" for the root); NULL when outside */
char *arc_inner_path(ArcSession *s, const char *path);

typedef struct
{
    gint n_added;
    gint n_removed;
    gint n_modified;
    gboolean dirty;
    char *example; /* one changed path, caller frees */
} ArcDiff;

/* Compare the tree with what the archive contained. */
gboolean arc_scan(ArcSession *s, ArcDiff *d, GError **err);
/* TRUE when the archive file changed on disk since the tree was made. */
gboolean arc_source_changed(ArcSession *s);
/* TRUE when an editor swap or backup file is in the tree. */
gboolean arc_editors_active(ArcSession *s);

typedef struct
{
    char *path;      /* where the archive was written */
    char *backup;    /* the previous version, or NULL (first copy / conflict) */
    gboolean copy;   /* TRUE: archive had changed elsewhere, edits went to a new file */
    gint64 size;
    ArcDiff diff;
} ArcSaved;

/* Pack, verify, back up, replace. Blocking. Never touches the original until
 * the new file has been read back successfully. */
gboolean arc_save(ArcSession *s, ArcSaved *out, GError **err);
void arc_saved_clear(ArcSaved *r);

/* Remove the staging tree when it has no unsaved edits. Returns FALSE (and
 * keeps everything) when it is dirty or editors are open. */
gboolean arc_release_tree(ArcSession *s);

/* A path inside some session tree (even a released one): the archive it came from
 * and the path inside it. NULL when the path is not in the staging area or the
 * session is unknown. */
char *arc_source_for_path(const char *path, char **inner);

/* ---- crash recovery */
typedef struct
{
    char *id;
    char *source;
    char *tree;
    gboolean source_changed; /* the archive file is not the one the tree came from */
    ArcDiff diff;
} ArcOrphan;

/* Sessions with unsaved edits that nobody holds (the app died). Also tidies
 * temp files and removes clean old trees. */
GPtrArray *arc_orphans(void);
void arc_orphan_free(gpointer o);
ArcSession *arc_adopt(const char *id, GError **err);
/* Move the tree out as a normal folder next to dest_parent and forget the session. */
gboolean arc_keep_tree(ArcSession *s, const char *dest_parent, char **out_path, GError **err);
/* Forget the session and delete its tree. */
void arc_discard(ArcSession *s);
/* Delete leftovers: clean trees nobody holds, sessions older than max_days. */
void arc_gc(int max_days);

#endif
