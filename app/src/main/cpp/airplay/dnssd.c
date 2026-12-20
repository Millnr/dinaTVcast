/*
 * FireMirror Personal - service identity for the AirPlay receiver.
 * GNU General Public License version 3 or later.
 */
#include <stdlib.h>
#include <string.h>

#include "dnssd.h"

struct dnssd_s {
    char *name;
    int name_len;
    char *hw_addr;
    int hw_addr_len;
    char *airplay_txt;
    int airplay_txt_len;
    char *raop_txt;
    int raop_txt_len;
    uint64_t features;
};

static char *dup_bytes(const char *src, int len) {
    char *dst = malloc(len + 1);
    if (dst) {
        if (len) memcpy(dst, src, len);
        dst[len] = 0;
    }
    return dst;
}

dnssd_t *dnssd_init(const char *name, const char *hw_addr, int hw_addr_len,
                    const char *airplay_txt, int airplay_txt_len,
                    const char *raop_txt, int raop_txt_len,
                    uint64_t features) {
    dnssd_t *d = calloc(1, sizeof(dnssd_t));
    if (!d) return NULL;
    d->name_len = (int) strlen(name);
    d->name = dup_bytes(name, d->name_len);
    d->hw_addr_len = hw_addr_len;
    d->hw_addr = dup_bytes(hw_addr, hw_addr_len);
    d->airplay_txt_len = airplay_txt_len;
    d->airplay_txt = dup_bytes(airplay_txt, airplay_txt_len);
    d->raop_txt_len = raop_txt_len;
    d->raop_txt = dup_bytes(raop_txt, raop_txt_len);
    d->features = features;
    if (!d->name || !d->hw_addr || !d->airplay_txt || !d->raop_txt) {
        dnssd_destroy(d);
        return NULL;
    }
    return d;
}

void dnssd_destroy(dnssd_t *d) {
    if (!d) return;
    free(d->name);
    free(d->hw_addr);
    free(d->airplay_txt);
    free(d->raop_txt);
    free(d);
}

const char *dnssd_get_airplay_txt(dnssd_t *d, int *length) { *length = d->airplay_txt_len; return d->airplay_txt; }
const char *dnssd_get_raop_txt(dnssd_t *d, int *length) { *length = d->raop_txt_len; return d->raop_txt; }
const char *dnssd_get_name(dnssd_t *d, int *length) { *length = d->name_len; return d->name; }
const char *dnssd_get_hw_addr(dnssd_t *d, int *length) { *length = d->hw_addr_len; return d->hw_addr; }
uint64_t dnssd_get_airplay_features(dnssd_t *d) { return d->features; }
