#include "ipcheck.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

bool ipcheck_parse(const char *s, uint32_t *out)
{
    if (!s || !*s) return false;
    uint32_t v = 0;
    for (int part = 0; part < 4; part++) {
        if (!isdigit((unsigned char)*s)) return false;
        unsigned n = 0; int digits = 0;
        while (isdigit((unsigned char)*s)) { n = n * 10 + (unsigned)(*s++ - '0'); if (++digits > 3 || n > 255) return false; }
        v = (v << 8) | n;
        if (part < 3) { if (*s++ != '.') return false; }
    }
    if (*s) return false;
    *out = v;
    return true;
}

bool ipcheck_validate(const char *ip_s, const char *mask_s, const char *gw_s, const char *dns_s, char *err, size_t errlen)
{
    uint32_t ip, mask, gw, dns;
    if (!ipcheck_parse(ip_s, &ip) || ip == 0 || (ip >> 28) == 0xE || ip == 0xFFFFFFFFu || (ip >> 24) == 127) {
        snprintf(err, errlen, "invalid IP address"); return false;
    }
    if (!ipcheck_parse(mask_s && mask_s[0] ? mask_s : "255.255.255.0", &mask) || mask == 0 || ((~mask + 1) & ~mask) != 0) {
        snprintf(err, errlen, "invalid netmask (for example 255.255.255.0)"); return false;
    }
    if ((ip & ~mask) == 0 || (ip | mask) == 0xFFFFFFFFu) {
        snprintf(err, errlen, "that is the network or broadcast address"); return false;
    }
    if (gw_s && gw_s[0]) {
        if (!ipcheck_parse(gw_s, &gw)) { snprintf(err, errlen, "invalid gateway"); return false; }
        if ((gw & mask) != (ip & mask)) { snprintf(err, errlen, "gateway is not on the same network as the IP"); return false; }
        if (gw == ip) { snprintf(err, errlen, "gateway cannot be the panel's own address"); return false; }
    }
    if (dns_s && dns_s[0] && !ipcheck_parse(dns_s, &dns)) { snprintf(err, errlen, "invalid DNS server"); return false; }
    return true;
}
