/* convert.h : "15% of 240", "30 km in mi", "20 c to f", "100 usd in pyg".
 *
 * Plain GLib so it can be tested on its own (see convert_test.c). */
#ifndef MG_CONVERT_H
#define MG_CONVERT_H

#include <glib.h>

typedef enum
{
    MG_CONV_NONE,
    MG_CONV_PERCENT,
    MG_CONV_UNIT,
    MG_CONV_CURRENCY
} MgConvKind;

/* If text is a percentage phrase, a unit conversion or (when rates are set) a
 * currency conversion, fill *title ("30 km = 18.6411 mi") and *copy (the bare
 * result, for the clipboard). Both are freed by the caller. */
MgConvKind mg_convert(const char *text, char **title, char **copy);

/* Currency rates: code -> double (units of that currency per 1 USD). The
 * table is copied. stamp is the unix time the rates were published. */
void mg_rates_set(GHashTable *rates, gint64 stamp);
gint64 mg_rates_stamp(void);

/* Parse the JSON from open.er-api.com ("rates": {"EUR": 0.9, ...}) into a
 * table suitable for mg_rates_set. Returns NULL on bad input. */
GHashTable *mg_rates_parse(const char *json, gint64 *stamp);

#endif
