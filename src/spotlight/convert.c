/* convert.c : see convert.h */
#include "convert.h"

#include <ctype.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <string.h>

typedef enum
{
    D_LEN,
    D_MASS,
    D_VOL,
    D_AREA,
    D_SPEED,
    D_DATA,
    D_TIME,
    D_TEMP
} Dim;

typedef struct
{
    const char *symbol;
    const char *names; /* space separated, lower case */
    Dim dim;
    double factor;     /* to the base unit of the dimension */
} Unit;

/* Bases: m, kg, l, m2, m/s, byte, s. Temperature is handled apart. */
static const Unit UNITS[] = {
    { "m", "m meter meters metre metres", D_LEN, 1.0 },
    { "km", "km kilometer kilometers kilometre kilometres", D_LEN, 1000.0 },
    { "cm", "cm centimeter centimeters centimetre centimetres", D_LEN, 0.01 },
    { "mm", "mm millimeter millimeters millimetre millimetres", D_LEN, 0.001 },
    { "mi", "mi mile miles", D_LEN, 1609.344 },
    { "yd", "yd yard yards", D_LEN, 0.9144 },
    { "ft", "ft foot feet", D_LEN, 0.3048 },
    { "in", "in inch inches", D_LEN, 0.0254 },
    { "nmi", "nmi", D_LEN, 1852.0 },

    { "kg", "kg kilogram kilograms kilo kilos", D_MASS, 1.0 },
    { "g", "g gram grams", D_MASS, 0.001 },
    { "mg", "mg milligram milligrams", D_MASS, 0.000001 },
    { "lb", "lb lbs pound pounds", D_MASS, 0.45359237 },
    { "oz", "oz ounce ounces", D_MASS, 0.028349523125 },
    { "t", "t tonne tonnes", D_MASS, 1000.0 },
    { "st", "st stone", D_MASS, 6.35029318 },

    { "l", "l liter liters litre litres", D_VOL, 1.0 },
    { "ml", "ml milliliter milliliters millilitre millilitres", D_VOL, 0.001 },
    { "gal", "gal gallon gallons", D_VOL, 3.785411784 },
    { "qt", "qt quart quarts", D_VOL, 0.946352946 },
    { "pt", "pt pint pints", D_VOL, 0.473176473 },
    { "cup", "cup cups", D_VOL, 0.2365882365 },
    { "fl oz", "floz", D_VOL, 0.0295735295625 },
    { "tbsp", "tbsp tablespoon tablespoons", D_VOL, 0.01478676478125 },
    { "tsp", "tsp teaspoon teaspoons", D_VOL, 0.00492892159375 },

    { "m2", "m2 sqm", D_AREA, 1.0 },
    { "km2", "km2 sqkm", D_AREA, 1000000.0 },
    { "cm2", "cm2", D_AREA, 0.0001 },
    { "ha", "ha hectare hectares", D_AREA, 10000.0 },
    { "acre", "acre acres", D_AREA, 4046.8564224 },
    { "ft2", "ft2 sqft", D_AREA, 0.09290304 },
    { "mi2", "mi2 sqmi", D_AREA, 2589988.110336 },

    { "m/s", "m/s mps", D_SPEED, 1.0 },
    { "km/h", "km/h kmh kph", D_SPEED, 1.0 / 3.6 },
    { "mph", "mph", D_SPEED, 0.44704 },
    { "kn", "kn kt knot knots", D_SPEED, 1852.0 / 3600.0 },
    { "ft/s", "ft/s fps", D_SPEED, 0.3048 },

    { "bit", "bit bits", D_DATA, 0.125 },
    { "B", "byte bytes", D_DATA, 1.0 },
    { "kB", "kb", D_DATA, 1e3 },
    { "MB", "mb", D_DATA, 1e6 },
    { "GB", "gb", D_DATA, 1e9 },
    { "TB", "tb", D_DATA, 1e12 },
    { "PB", "pb", D_DATA, 1e15 },
    { "KiB", "kib", D_DATA, 1024.0 },
    { "MiB", "mib", D_DATA, 1048576.0 },
    { "GiB", "gib", D_DATA, 1073741824.0 },
    { "TiB", "tib", D_DATA, 1099511627776.0 },

    { "ms", "ms millisecond milliseconds", D_TIME, 0.001 },
    { "s", "s sec secs second seconds", D_TIME, 1.0 },
    { "min", "min mins minute minutes", D_TIME, 60.0 },
    { "h", "h hr hrs hour hours", D_TIME, 3600.0 },
    { "d", "d day days", D_TIME, 86400.0 },
    { "wk", "wk wks week weeks", D_TIME, 604800.0 },
    { "yr", "yr yrs year years", D_TIME, 31557600.0 },

    { "C", "c celsius degc", D_TEMP, 0.0 },
    { "F", "f fahrenheit degf", D_TEMP, 0.0 },
    { "K", "k kelvin", D_TEMP, 0.0 },
};

/* ------------------------------------------------------------------ rates */
static struct
{
    GHashTable *rates;
    gint64 stamp;
} R;

void mg_rates_set(GHashTable *rates, gint64 stamp)
{
    if (R.rates != NULL)
    {
        g_hash_table_unref(R.rates);
        R.rates = NULL;
    }
    if (rates != NULL)
    {
        GHashTableIter it;
        gpointer k, v;

        R.rates = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        g_hash_table_iter_init(&it, rates);
        while (g_hash_table_iter_next(&it, &k, &v))
        {
            double *d = g_new(double, 1);

            *d = *(double *)v;
            g_hash_table_insert(R.rates, g_strdup(k), d);
        }
    }
    R.stamp = stamp;
}

gint64 mg_rates_stamp(void)
{
    return R.rates != NULL ? R.stamp : 0;
}

GHashTable *mg_rates_parse(const char *json, gint64 *stamp)
{
    JsonParser *parser = json_parser_new();
    GHashTable *out = NULL;

    if (json != NULL && json_parser_load_from_data(parser, json, -1, NULL))
    {
        JsonNode *root = json_parser_get_root(parser);
        JsonObject *obj = root != NULL && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;

        if (obj != NULL && json_object_has_member(obj, "rates") &&
            JSON_NODE_HOLDS_OBJECT(json_object_get_member(obj, "rates")))
        {
            JsonObject *rates = json_object_get_object_member(obj, "rates");
            GList *names = json_object_get_members(rates);

            out = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
            for (GList *l = names; l != NULL; l = l->next)
            {
                double v = json_object_get_double_member(rates, l->data);

                if (v > 0.0 && isfinite(v) && strlen(l->data) == 3)
                {
                    double *d = g_new(double, 1);

                    *d = v;
                    g_hash_table_insert(out, g_ascii_strup(l->data, -1), d);
                }
            }
            g_list_free(names);
            if (g_hash_table_size(out) < 5 || !g_hash_table_contains(out, "USD"))
            {
                g_hash_table_unref(out);
                out = NULL;
            }
            else if (stamp != NULL)
            {
                *stamp = json_object_has_member(obj, "time_last_update_unix")
                             ? json_object_get_int_member(obj, "time_last_update_unix")
                             : g_get_real_time() / G_USEC_PER_SEC;
            }
        }
    }
    g_object_unref(parser);
    return out;
}

/* ---------------------------------------------------------------- parsing */
static gboolean parse_number(const char **p, double *out)
{
    const char *s = *p;
    char buf[40];
    int n = 0;

    if ((*s == '-' || *s == '+') && (isdigit((unsigned char)s[1]) || s[1] == '.'))
    {
        buf[n++] = *s++;
    }
    gboolean digits = FALSE;
    gboolean dot = FALSE;

    while (n < 38 && (isdigit((unsigned char)*s) || (*s == '.' && !dot)))
    {
        digits = digits || isdigit((unsigned char)*s);
        dot = dot || *s == '.';
        buf[n++] = *s++;
    }
    if (!digits)
    {
        return FALSE;
    }
    buf[n] = '\0';
    *out = g_ascii_strtod(buf, NULL);
    *p = s;
    return isfinite(*out);
}

static void skip_ws(const char **p)
{
    while (**p == ' ' || **p == '\t')
    {
        (*p)++;
    }
}

static gboolean eat_word(const char **p, const char *word)
{
    size_t n = strlen(word);

    if (g_ascii_strncasecmp(*p, word, n) == 0 && !isalnum((unsigned char)(*p)[n]))
    {
        *p += n;
        return TRUE;
    }
    return FALSE;
}

static char *fmt_num(double v)
{
    if (fabs(v) < 1e-12)
    {
        v = 0.0;
    }
    return g_strdup_printf("%.8g", v);
}

/* ---------------------------------------------------------------- percent */
static MgConvKind try_percent(const char *text, char **title, char **copy)
{
    const char *p = text;
    double a, b;

    skip_ws(&p);
    if (eat_word(&p, "what"))
    {
        if (*p == '\'' && p[1] == 's')
        {
            p += 2;
        }
        else
        {
            skip_ws(&p);
            if (!eat_word(&p, "is"))
            {
                return MG_CONV_NONE;
            }
        }
        skip_ws(&p);
    }
    if (!parse_number(&p, &a))
    {
        return MG_CONV_NONE;
    }
    skip_ws(&p);

    /* "P% of N", "P percent of N", "P% off N" */
    gboolean pct = FALSE;

    if (*p == '%')
    {
        p++;
        pct = TRUE;
    }
    else if (eat_word(&p, "percent"))
    {
        pct = TRUE;
    }
    if (pct)
    {
        skip_ws(&p);
        gboolean of = eat_word(&p, "of");
        gboolean off = !of && eat_word(&p, "off");

        if (!of && !off)
        {
            return MG_CONV_NONE;
        }
        skip_ws(&p);
        if (!parse_number(&p, &b))
        {
            return MG_CONV_NONE;
        }
        skip_ws(&p);
        if (*p != '\0' && *p != '?')
        {
            return MG_CONV_NONE;
        }
        double r = of ? b * a / 100.0 : b * (1.0 - a / 100.0);
        char *sa = fmt_num(a), *sb = fmt_num(b);

        *copy = fmt_num(r);
        *title = g_strdup_printf("%s%% %s %s = %s", sa, of ? "of" : "off", sb, *copy);
        g_free(sa);
        g_free(sb);
        return MG_CONV_PERCENT;
    }

    /* "N + P%", "N - P%", "N plus P%", "N minus P%" */
    int sign = 0;

    if (*p == '+' || eat_word(&p, "plus"))
    {
        sign = 1;
        if (*p == '+')
        {
            p++;
        }
    }
    else if (*p == '-' || eat_word(&p, "minus"))
    {
        sign = -1;
        if (*p == '-')
        {
            p++;
        }
    }
    if (sign == 0)
    {
        return MG_CONV_NONE;
    }
    skip_ws(&p);
    if (!parse_number(&p, &b))
    {
        return MG_CONV_NONE;
    }
    skip_ws(&p);
    if (*p == '%')
    {
        p++;
    }
    else if (!eat_word(&p, "percent"))
    {
        return MG_CONV_NONE;
    }
    skip_ws(&p);
    if (*p != '\0')
    {
        return MG_CONV_NONE;
    }
    double r = a * (1.0 + sign * b / 100.0);
    char *sa = fmt_num(a), *sb = fmt_num(b);

    *copy = fmt_num(r);
    *title = g_strdup_printf("%s %c %s%% = %s", sa, sign > 0 ? '+' : '-', sb, *copy);
    g_free(sa);
    g_free(sb);
    return MG_CONV_PERCENT;
}

/* ------------------------------------------------------------------ units */
static const Unit *find_unit(const char *name)
{
    for (guint i = 0; i < G_N_ELEMENTS(UNITS); i++)
    {
        char **names = g_strsplit(UNITS[i].names, " ", -1);
        gboolean hit = FALSE;

        for (int k = 0; names[k] != NULL && !hit; k++)
        {
            hit = strcmp(names[k], name) == 0;
        }
        g_strfreev(names);
        if (hit)
        {
            return &UNITS[i];
        }
    }
    return NULL;
}

static double temp_to_kelvin(const Unit *u, double v)
{
    switch (u->symbol[0])
    {
    case 'C':
        return v + 273.15;
    case 'F':
        return (v - 32.0) * 5.0 / 9.0 + 273.15;
    default:
        return v;
    }
}

static double temp_from_kelvin(const Unit *u, double k)
{
    switch (u->symbol[0])
    {
    case 'C':
        return k - 273.15;
    case 'F':
        return (k - 273.15) * 9.0 / 5.0 + 32.0;
    default:
        return k;
    }
}

static gboolean is_separator(const char *tok)
{
    return strcmp(tok, "in") == 0 || strcmp(tok, "to") == 0 || strcmp(tok, "as") == 0 ||
           strcmp(tok, "->") == 0 || strcmp(tok, "=>") == 0 || strcmp(tok, "=") == 0;
}

/* Split "<unit words> SEP <unit words>" after the number. */
static gboolean split_units(const char *rest, char **from, char **to)
{
    char *low = g_ascii_strdown(rest, -1);
    char **tok = g_strsplit_set(low, " \t", -1);
    GPtrArray *t = g_ptr_array_new();
    gboolean ok = FALSE;

    for (int i = 0; tok[i] != NULL; i++)
    {
        if (tok[i][0] != '\0')
        {
            g_ptr_array_add(t, tok[i]);
        }
    }
    for (guint s = 1; s + 1 < t->len && !ok; s++)
    {
        if (!is_separator(t->pdata[s]))
        {
            continue;
        }
        GString *a = g_string_new(NULL), *b = g_string_new(NULL);

        for (guint i = 0; i < s; i++)
        {
            g_string_append_printf(a, i > 0 ? " %s" : "%s", (char *)t->pdata[i]);
        }
        for (guint i = s + 1; i < t->len; i++)
        {
            g_string_append_printf(b, i > s + 1 ? " %s" : "%s", (char *)t->pdata[i]);
        }
        *from = g_string_free(a, FALSE);
        *to = g_string_free(b, FALSE);
        ok = TRUE;
    }
    g_ptr_array_free(t, TRUE);
    g_strfreev(tok);
    g_free(low);
    return ok;
}

static const char *currency_code(const char *name)
{
    static const struct
    {
        const char *alias;
        const char *code;
    } alias[] = {
        { "dollar", "USD" },   { "dollars", "USD" },  { "euro", "EUR" },  { "euros", "EUR" },
        { "guarani", "PYG" },  { "guaranies", "PYG" }, { "gs", "PYG" },  { "real", "BRL" },
        { "reais", "BRL" },    { "yen", "JPY" },
    };

    for (guint i = 0; i < G_N_ELEMENTS(alias); i++)
    {
        if (strcmp(alias[i].alias, name) == 0)
        {
            return alias[i].code;
        }
    }
    return NULL;
}

static const char *resolve_currency(const char *name, char *buf)
{
    const char *alias = currency_code(name);

    if (alias != NULL)
    {
        return alias;
    }
    if (strlen(name) == 3 && isalpha((unsigned char)name[0]) && isalpha((unsigned char)name[1]) &&
        isalpha((unsigned char)name[2]))
    {
        for (int i = 0; i < 3; i++)
        {
            buf[i] = (char)g_ascii_toupper(name[i]);
        }
        buf[3] = '\0';
        if (R.rates != NULL && g_hash_table_contains(R.rates, buf))
        {
            return buf;
        }
    }
    return NULL;
}

static char *fmt_money(const char *code, double v)
{
    static const char *const whole[] = { "PYG", "JPY", "KRW", "CLP", "VND", "ISK", "UGX", NULL };
    gboolean no_minor = FALSE;

    for (int i = 0; whole[i] != NULL; i++)
    {
        no_minor = no_minor || strcmp(whole[i], code) == 0;
    }
    char *raw = g_strdup_printf(no_minor ? "%.0f" : "%.2f", v);
    char *dot = strchr(raw, '.');
    size_t int_len = dot != NULL ? (size_t)(dot - raw) : strlen(raw);
    GString *out = g_string_new(NULL);
    size_t start = raw[0] == '-' ? 1 : 0;

    if (start == 1)
    {
        g_string_append_c(out, '-');
    }
    for (size_t i = start; i < int_len; i++)
    {
        g_string_append_c(out, raw[i]);
        if ((int_len - i - 1) % 3 == 0 && i + 1 < int_len)
        {
            g_string_append_c(out, ',');
        }
    }
    if (dot != NULL)
    {
        g_string_append(out, dot);
    }
    g_free(raw);
    return g_string_free(out, FALSE);
}

static MgConvKind try_units(const char *text, char **title, char **copy)
{
    const char *p = text;
    double v;

    skip_ws(&p);
    if (!parse_number(&p, &v))
    {
        return MG_CONV_NONE;
    }
    char *from = NULL, *to = NULL;

    if (!split_units(p, &from, &to))
    {
        return MG_CONV_NONE;
    }
    MgConvKind kind = MG_CONV_NONE;
    const Unit *uf = find_unit(from);
    const Unit *ut = find_unit(to);
    char b1[4], b2[4];

    if (uf != NULL && ut != NULL && uf->dim == ut->dim)
    {
        double r;

        if (uf->dim == D_TEMP)
        {
            r = temp_from_kelvin(ut, temp_to_kelvin(uf, v));
        }
        else
        {
            r = v * uf->factor / ut->factor;
        }
        char *sv = fmt_num(v);

        *copy = fmt_num(r);
        *title = g_strdup_printf("%s %s = %s %s", sv, uf->symbol, *copy, ut->symbol);
        g_free(sv);
        kind = MG_CONV_UNIT;
    }
    else if (uf == NULL && ut == NULL)
    {
        const char *cf = resolve_currency(from, b1);
        const char *ct = resolve_currency(to, b2);

        if (cf != NULL && ct != NULL && R.rates != NULL && g_hash_table_contains(R.rates, cf) &&
            g_hash_table_contains(R.rates, ct))
        {
            double rf = *(double *)g_hash_table_lookup(R.rates, cf);
            double rt = *(double *)g_hash_table_lookup(R.rates, ct);
            double r = v / rf * rt;
            char *sv = fmt_money(cf, v);
            char *sr = fmt_money(ct, r);

            *title = g_strdup_printf("%s %s = %s %s", sv, cf, sr, ct);
            *copy = g_strdup_printf(strchr(sr, '.') != NULL ? "%.2f" : "%.0f", r);
            g_free(sv);
            g_free(sr);
            kind = MG_CONV_CURRENCY;
        }
    }
    g_free(from);
    g_free(to);
    return kind;
}

MgConvKind mg_convert(const char *text, char **title, char **copy)
{
    MgConvKind k;

    *title = NULL;
    *copy = NULL;
    if (text == NULL || text[0] == '\0')
    {
        return MG_CONV_NONE;
    }
    k = try_percent(text, title, copy);
    if (k == MG_CONV_NONE)
    {
        k = try_units(text, title, copy);
    }
    return k;
}
