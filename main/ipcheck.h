#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Strict dotted-quad parser. Host-order result. */
bool ipcheck_parse(const char *s, uint32_t *out);
/* Validates a static IPv4 setup. mask may be empty (-> 255.255.255.0 is assumed by the caller). */
bool ipcheck_validate(const char *ip, const char *mask, const char *gw, const char *dns, char *err, size_t errlen);
