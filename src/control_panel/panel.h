/* panel.h : shared declarations for the Control Panel. */
#ifndef MG_PANEL_H
#define MG_PANEL_H

#include <json-glib/json-glib.h>

#include "../common/mg.h"

/* ------------------------------------------------------------------ json */
JsonNode *pj_parse(const char *text);
gboolean pj_bool(JsonObject *o, const char *key, gboolean fallback);
int pj_int(JsonObject *o, const char *key, int fallback);
const char *pj_str(JsonObject *o, const char *key);

/* ----------------------------------------------------- reusable widgets */
typedef struct
{
    GtkWidget *root;
    GtkWidget *ib;
    GtkWidget *icon;
    GtkWidget *title;
    GtkWidget *sub;
    GtkWidget *chev;
    gboolean on;
} Tile;

typedef void (*TileClick)(Tile *tile, gpointer user);

/* A Control Center tile: round icon, title, subtitle, optional chevron.
 * on_click runs for the main area, on_chev for the chevron (may be NULL). */
Tile *tile_new(const char *glyph, const char *title, TileClick on_click, TileClick on_chev,
               gpointer user);
void tile_set(Tile *tile, gboolean on, const char *sub, const char *glyph);

typedef void (*SliderChanged)(double value, gpointer user);

typedef struct
{
    GtkWidget *root;
    GtkWidget *scale;
    GtkWidget *icon;
    SliderChanged changed;
    gpointer user;
    gulong handler;
    guint timer;
    gint64 last_user;
    double pending;
} Slider;

/* Pill slider, 0..100. changed is called (debounced) for user input only. */
Slider *slider_new(const char *glyph, gboolean thin, SliderChanged changed, gpointer user);
void slider_set(Slider *slider, double value);

typedef void (*SegPicked)(const char *id, gpointer user);

typedef struct
{
    GtkWidget *root;
    GPtrArray *labels;
    GPtrArray *ids;
    SegPicked picked;
    gpointer user;
} Seg;

Seg *seg_new(const char *const *ids, const char *const *labels, SegPicked picked, gpointer user);
void seg_set(Seg *seg, const char *id);

/* Gesture helper: call fn when widget is clicked. */
void click_connect(GtkWidget *widget, GCallback fn, gpointer user);

/* --------------------------------------------------------------- pages */
typedef struct PanelPages PanelPages;

/* Provided by main.c to the pages. */
void panel_goto(const char *page);
void panel_back(void);
void panel_refresh(const char *key);
void panel_set_override(const char *key, int value);

/* pages.c */
GtkWidget *page_wifi_new(void);
GtkWidget *page_bluetooth_new(void);
GtkWidget *page_mobile_new(void);
void page_wifi_enter(void);
void page_wifi_leave(void);
void page_bluetooth_enter(void);
void page_bluetooth_leave(void);
void page_mobile_enter(void);
void page_mobile_leave(void);
void page_mobile_apply(JsonObject *wwan);
void page_mobile_usage(const char *text);
void page_wifi_state(gboolean enabled);
void page_bluetooth_state(gboolean enabled);

/* Header used by every sub page: back chevron, title, optional extra widget. */
GtkWidget *page_header(const char *title, GtkWidget *extra);

#endif
