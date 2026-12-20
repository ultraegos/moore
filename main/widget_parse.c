#include "widget_parse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

bool wp_weather(const char *json, float *temp, int *wmo_code)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m");
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(cur, "weather_code");
    bool ok = cJSON_IsNumber(t);
    if (ok) { *temp = (float)t->valuedouble; *wmo_code = cJSON_IsNumber(c) ? c->valueint : -1; }
    cJSON_Delete(root);
    return ok;
}

bool wp_currency(const char *json, const char *to, float *rate)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *rates = cJSON_GetObjectItemCaseSensitive(root, "rates");
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(rates, to);
    bool ok = cJSON_IsNumber(r) && r->valuedouble > 0;
    if (ok) *rate = (float)r->valuedouble;
    cJSON_Delete(root);
    return ok;
}

bool wp_finnhub(const char *json, float *price, float *change_pct)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "c");
    const cJSON *dp = cJSON_GetObjectItemCaseSensitive(root, "dp");
    const cJSON *pc = cJSON_GetObjectItemCaseSensitive(root, "pc");
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "t");
    bool ok = cJSON_IsNumber(c);
    if (ok && c->valuedouble == 0 && (!cJSON_IsNumber(pc) || pc->valuedouble == 0) && (!cJSON_IsNumber(t) || t->valuedouble == 0)) ok = false;  /* unknown symbol */
    if (ok) {
        *price = (float)c->valuedouble;
        if (cJSON_IsNumber(dp)) *change_pct = (float)dp->valuedouble;
        else if (cJSON_IsNumber(pc) && pc->valuedouble != 0) *change_pct = (float)((c->valuedouble - pc->valuedouble) / pc->valuedouble * 100.0);
        else *change_pct = 0;
    }
    cJSON_Delete(root);
    return ok;
}

static bool field(const char *line, int idx, char *out, size_t n)
{
    const char *p = line;
    for (int i = 0; i < idx; i++) { p = strchr(p, ','); if (!p) return false; p++; }
    size_t k = 0;
    while (*p && *p != ',' && *p != '\r' && *p != '\n' && k + 1 < n) out[k++] = *p++;
    out[k] = 0;
    return k > 0;
}

bool wp_stooq(const char *csv, float *price, float *change_pct)
{
    if (!csv) return false;
    const char *nl = strchr(csv, '\n');
    if (!nl) return false;
    const char *data = nl + 1;
    char open_s[24], close_s[24];
    if (!field(data, 3, open_s, sizeof(open_s)) || !field(data, 6, close_s, sizeof(close_s))) return false;
    if (!strcmp(close_s, "N/D") || !strcmp(open_s, "N/D")) return false;
    char *e1, *e2;
    double o = strtod(open_s, &e1), c = strtod(close_s, &e2);
    if (*e1 || *e2 || c <= 0) return false;
    *price = (float)c;
    *change_pct = o > 0 ? (float)((c - o) / o * 100.0) : 0;
    return true;
}

const char *wp_weather_text(int w)
{
    switch (w) {
    case 0: return "Clear";
    case 1: return "Mostly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: case 56: case 57: return "Drizzle";
    case 61: case 63: case 65: case 66: case 67: return "Rain";
    case 71: case 73: case 75: case 77: return "Snow";
    case 80: case 81: case 82: return "Showers";
    case 85: case 86: return "Snow showers";
    case 95: case 96: case 99: return "Thunderstorm";
    default: return "";
    }
}

void wp_format_price(float v, char *out, size_t n)
{
    float a = fabsf(v);
    if (a >= 1000) snprintf(out, n, "%.0f", v);
    else if (a >= 100) snprintf(out, n, "%.1f", v);
    else if (a >= 1) snprintf(out, n, "%.2f", v);
    else snprintf(out, n, "%.4f", v);
}
