#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Pure parsers for the data-widget services (no IDF dependencies, unit-testable on a PC). */

/* Open-Meteo /v1/forecast?current=temperature_2m,weather_code : { "current": { "temperature_2m": 18.0, "weather_code": 3 } } */
bool wp_weather(const char *json, float *temp, int *wmo_code);
/* Frankfurter /v1/latest?base=USD&symbols=BRL : { "rates": { "BRL": 5.43 } } */
bool wp_currency(const char *json, const char *to, float *rate);
/* Finnhub /api/v1/quote : { "c": 178.7, "d": 2.38, "dp": 1.35, "pc": 176.3, "t": 1702569600 }. Unknown symbols return zeros. */
bool wp_finnhub(const char *json, float *price, float *change_pct);
/* Stooq /q/l/?s=aapl.us&f=sd2t2ohlcv&h&e=csv : header line, then "AAPL.US,2026-12-15,22:00:11,Open,High,Low,Close,Volume".
 * change_pct is close vs open (Stooq's quote line has no previous close). */
bool wp_stooq(const char *csv, float *price, float *change_pct);
/* Short description for a WMO weather code. */
const char *wp_weather_text(int wmo);
/* "5.43", "189.2", "12 345" style compact price formatting. */
void wp_format_price(float v, char *out, size_t n);
