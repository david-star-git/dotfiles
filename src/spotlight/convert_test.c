/* convert_test.c : run with `make test`. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "convert.h"

static int fails;

static void expect(const char *in, MgConvKind kind, const char *title)
{
    char *t = NULL, *c = NULL;
    MgConvKind k = mg_convert(in, &t, &c);

    if (k != kind || (title != NULL && (t == NULL || strcmp(t, title) != 0)))
    {
        printf("FAIL %-28s kind=%d title=%s (want %d %s)\n", in, k, t != NULL ? t : "-", kind,
               title != NULL ? title : "-");
        fails++;
    }
    g_free(t);
    g_free(c);
}

int main(void)
{
    const char *json = "{\"result\":\"success\",\"time_last_update_unix\":1797000000,\"rates\":{\"USD\":1,"
                       "\"EUR\":0.9,\"PYG\":7000,\"BRL\":5.0,\"JPY\":150,\"GBP\":0.8}}";
    gint64 stamp = 0;
    GHashTable *rates = mg_rates_parse(json, &stamp);

    if (rates == NULL || stamp != 1797000000)
    {
        printf("FAIL rates parse\n");
        fails++;
    }
    expect("100 usd in pyg", MG_CONV_NONE, NULL); /* no rates yet */
    mg_rates_set(rates, stamp);

    expect("15% of 240", MG_CONV_PERCENT, "15% of 240 = 36");
    expect("what is 15% of 240?", MG_CONV_PERCENT, "15% of 240 = 36");
    expect("20% off 80", MG_CONV_PERCENT, "20% off 80 = 64");
    expect("240 + 15%", MG_CONV_PERCENT, "240 + 15% = 276");
    expect("240 minus 10 percent", MG_CONV_PERCENT, "240 - 10% = 216");
    expect("12.5% of 8", MG_CONV_PERCENT, "12.5% of 8 = 1");
    expect("5 + 3", MG_CONV_NONE, NULL);

    expect("30 km in mi", MG_CONV_UNIT, "30 km = 18.641136 mi");
    expect("1 mile to km", MG_CONV_UNIT, "1 mi = 1.609344 km");
    expect("5km to m", MG_CONV_UNIT, "5 km = 5000 m");
    expect("6 ft in cm", MG_CONV_UNIT, "6 ft = 182.88 cm");
    expect("5 in in cm", MG_CONV_UNIT, "5 in = 12.7 cm");
    expect("12 inches to ft", MG_CONV_UNIT, "12 in = 1 ft");
    expect("20 c to f", MG_CONV_UNIT, "20 C = 68 F");
    expect("68 f in c", MG_CONV_UNIT, "68 F = 20 C");
    expect("0 c to k", MG_CONV_UNIT, "0 C = 273.15 K");
    expect("-40 c to f", MG_CONV_UNIT, "-40 C = -40 F");
    expect("2 kg to lb", MG_CONV_UNIT, "2 kg = 4.4092452 lb");
    expect("1 gb to mb", MG_CONV_UNIT, "1 GB = 1000 MB");
    expect("1 gib to mib", MG_CONV_UNIT, "1 GiB = 1024 MiB");
    expect("100 km/h to mph", MG_CONV_UNIT, "100 km/h = 62.137119 mph");
    expect("1 h to min", MG_CONV_UNIT, "1 h = 60 min");
    expect("2 gal to l", MG_CONV_UNIT, "2 gal = 7.5708236 l");
    expect("3 km to kg", MG_CONV_NONE, NULL);
    expect("5 apples to pears", MG_CONV_NONE, NULL);

    expect("100 usd in pyg", MG_CONV_CURRENCY, "100.00 USD = 700,000 PYG");
    expect("700000 pyg to usd", MG_CONV_CURRENCY, "700,000 PYG = 100.00 USD");
    expect("50 eur to brl", MG_CONV_CURRENCY, "50.00 EUR = 277.78 BRL");
    expect("1500 dollars in gs", MG_CONV_CURRENCY, "1,500.00 USD = 10,500,000 PYG");
    expect("100 xyz in usd", MG_CONV_NONE, NULL);

    expect("", MG_CONV_NONE, NULL);
    expect("firefox", MG_CONV_NONE, NULL);
    expect("1e999 km to m", MG_CONV_NONE, NULL);
    expect("0x10 km to m", MG_CONV_NONE, NULL);

    char *t = NULL, *c = NULL;

    mg_convert("30 km in mi", &t, &c);
    if (c == NULL || strcmp(c, "18.641136") != 0)
    {
        printf("FAIL copy value %s\n", c != NULL ? c : "-");
        fails++;
    }
    g_free(t);
    g_free(c);
    if (rates != NULL)
    {
        g_hash_table_unref(rates);
    }
    printf(fails == 0 ? "convert_test: all ok\n" : "convert_test: %d failures\n", fails);
    return fails != 0;
}
