/*
 * FireMirror Personal - service identity for the AirPlay receiver.
 *
 * In RPiPlay/UxPlay this module registered the _airplay._tcp and _raop._tcp
 * services with Bonjour/Avahi. On Android the registration is done in Kotlin
 * with NsdManager (see AirPlayAdvertiser.kt); this module only keeps the
 * values the RTSP handlers need (name, device id, the encoded TXT records).
 *
 * GNU General Public License version 3 or later.
 */
#ifndef DNSSD_H
#define DNSSD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dnssd_s dnssd_t;

dnssd_t *dnssd_init(const char *name, const char *hw_addr, int hw_addr_len,
                    const char *airplay_txt, int airplay_txt_len,
                    const char *raop_txt, int raop_txt_len,
                    uint64_t features);
void dnssd_destroy(dnssd_t *dnssd);

const char *dnssd_get_airplay_txt(dnssd_t *dnssd, int *length);
const char *dnssd_get_raop_txt(dnssd_t *dnssd, int *length);
const char *dnssd_get_name(dnssd_t *dnssd, int *length);
const char *dnssd_get_hw_addr(dnssd_t *dnssd, int *length);
uint64_t dnssd_get_airplay_features(dnssd_t *dnssd);

#ifdef __cplusplus
}
#endif
#endif
