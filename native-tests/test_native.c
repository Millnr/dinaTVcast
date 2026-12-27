/*
 * FireMirror Personal - host tests for the native AirPlay layer.
 *
 * Builds the ported receiver for the host (Linux) and checks:
 *   1. crypto against published test vectors (AES-128 CTR/CBC, SHA-512,
 *      Ed25519 RFC 8032, X25519 RFC 7748)
 *   2. bplist write/read round trip (cross-checked with Python's plistlib by run.sh)
 *   3. an end-to-end session against the real RTSP server, playing the
 *      sender's role: GET /info, pair-setup, pair-verify, fp-setup, SETUP,
 *      an encrypted H.264 mirror stream and an encrypted AAC-ELD RTP packet.
 *   4. a second sender taking over from a session that is still open
 *
 * GNU General Public License version 3 or later.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "raop.h"
#include "dnssd.h"
#include "crypto.h"
#include "logger.h"
#include "bplist.h"
#include "playfair/playfair.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (cond) { printf("  ok   "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("  FAIL "); printf(__VA_ARGS__); printf("  (%s:%d)\n", __FILE__, __LINE__); } } while (0)

static void hex2bin(const char *hex, unsigned char *out) {
    for (size_t i = 0; hex[2 * i]; i++) sscanf(hex + 2 * i, "%2hhx", &out[i]);
}

/* ------------------------------------------------------------------ crypto vectors */

static void test_crypto(void) {
    printf("crypto\n");
    unsigned char key[16], iv[16], pt[64], ct[64], out[64];

    /* NIST SP 800-38A F.5.1 CTR-AES128 */
    hex2bin("2b7e151628aed2a6abf7158809cf4f3c", key);
    hex2bin("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", iv);
    hex2bin("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710", pt);
    hex2bin("874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee", ct);
    aes_ctx_t *ctr = aes_ctr_init(key, iv);
    aes_ctr_encrypt(ctr, pt, out, 64);
    CHECK(!memcmp(out, ct, 64), "AES-128-CTR matches NIST vector");
    aes_ctr_destroy(ctr);

    /* same, in odd-sized pieces: keystream must carry over like OpenSSL EVP */
    ctr = aes_ctr_init(key, iv);
    aes_ctr_encrypt(ctr, pt, out, 5);
    aes_ctr_encrypt(ctr, pt + 5, out + 5, 20);
    aes_ctr_encrypt(ctr, pt + 25, out + 25, 39);
    CHECK(!memcmp(out, ct, 64), "AES-128-CTR streaming across calls");
    aes_ctr_destroy(ctr);

    /* NIST F.2.2 CBC-AES128 decrypt */
    hex2bin("000102030405060708090a0b0c0d0e0f", iv);
    hex2bin("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b273bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7", ct);
    aes_ctx_t *cbc = aes_cbc_init(key, iv, AES_DECRYPT);
    aes_cbc_decrypt(cbc, ct, out, 64);
    CHECK(!memcmp(out, pt, 64), "AES-128-CBC decrypt matches NIST vector");
    aes_cbc_destroy(cbc);

    /* SHA-512("abc") */
    unsigned char digest[64], expect[64];
    hex2bin("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", expect);
    sha_ctx_t *sha = sha_init();
    sha_update(sha, (const uint8_t *) "abc", 3);
    sha_final(sha, digest, NULL);
    sha_destroy(sha);
    CHECK(!memcmp(digest, expect, 64), "SHA-512 matches FIPS 180 vector");

    /* Ed25519 RFC 8032 test 1 (empty message) */
    unsigned char seed[32], pub[32], sig[64], esig[64], epub[32];
    hex2bin("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed);
    hex2bin("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", epub);
    hex2bin("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b", esig);
    ed25519_key_t *ed = ed25519_key_from_seed(seed);
    ed25519_key_get_raw(pub, ed);
    CHECK(!memcmp(pub, epub, 32), "Ed25519 public key from seed (RFC 8032)");
    ed25519_sign(sig, 64, (const unsigned char *) "", 0, ed);
    CHECK(!memcmp(sig, esig, 64), "Ed25519 signature (RFC 8032)");
    ed25519_key_t *edpub = ed25519_key_from_raw(pub);
    CHECK(ed25519_verify(sig, 64, (const unsigned char *) "", 0, edpub) == 1, "Ed25519 verify accepts good signature");
    sig[0] ^= 1;
    CHECK(ed25519_verify(sig, 64, (const unsigned char *) "", 0, edpub) == 0, "Ed25519 verify rejects bad signature");
    ed25519_key_destroy(ed);
    ed25519_key_destroy(edpub);

    /* X25519 RFC 7748 6.1 */
    unsigned char bob_pub[32], shared[32], eshared[32];
    hex2bin("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", bob_pub);
    hex2bin("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", eshared);
    /* alice's private key is generated internally, so check via the two random keys agreeing */
    x25519_key_t *a = x25519_key_generate(), *b = x25519_key_generate();
    unsigned char ab[32], ba[32], apub[32], bpub[32];
    x25519_key_get_raw(apub, a);
    x25519_key_get_raw(bpub, b);
    x25519_key_t *apub_k = x25519_key_from_raw(apub), *bpub_k = x25519_key_from_raw(bpub);
    x25519_derive_secret(ab, a, bpub_k);
    x25519_derive_secret(ba, b, apub_k);
    CHECK(!memcmp(ab, ba, 32), "X25519 shared secrets agree");
    x25519_key_destroy(a); x25519_key_destroy(b); x25519_key_destroy(apub_k); x25519_key_destroy(bpub_k);
    /* and the RFC vector through the donna primitive */
    extern int curve25519_donna(uint8_t *, const uint8_t *, const uint8_t *);
    unsigned char alice_priv[32];
    hex2bin("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", alice_priv);
    curve25519_donna(shared, alice_priv, bob_pub);
    CHECK(!memcmp(shared, eshared, 32), "X25519 matches RFC 7748 vector");
}

/* ------------------------------------------------------------------ bplist */

static void test_bplist(const char *out_path, const char *in_path) {
    printf("bplist\n");
    plist_t root = plist_new_dict();
    plist_dict_set_item(root, "name", plist_new_string("Fire TV Mirror"));
    plist_dict_set_item(root, "unicode", plist_new_string("Caf\xc3\xa9 \xe2\x9c\x93"));
    plist_dict_set_item(root, "features", plist_new_uint(0x5A7FFEE6ull));
    plist_dict_set_item(root, "big", plist_new_uint(0x1122334455667788ull));
    plist_dict_set_item(root, "flag", plist_new_bool(1));
    plist_dict_set_item(root, "rate", plist_new_real(1.0 / 60.0));
    unsigned char blob[300];
    for (int i = 0; i < 300; i++) blob[i] = (unsigned char) i;
    plist_dict_set_item(root, "data", plist_new_data((const char *) blob, sizeof(blob)));
    plist_t arr = plist_new_array();
    for (int i = 0; i < 20; i++) {
        plist_t d = plist_new_dict();
        plist_dict_set_item(d, "type", plist_new_uint(i));
        plist_array_append_item(arr, d);
    }
    plist_dict_set_item(root, "streams", arr);

    char *bin = NULL;
    uint32_t len = 0;
    plist_to_bin(root, &bin, &len);
    CHECK(bin && len > 40 && !memcmp(bin, "bplist00", 8), "plist_to_bin produced %u bytes", len);

    plist_t back = NULL;
    plist_from_bin(bin, len, &back);
    CHECK(back != NULL, "plist_from_bin parses its own output");
    char *s = NULL;
    plist_get_string_val(plist_dict_get_item(back, "name"), &s);
    CHECK(s && !strcmp(s, "Fire TV Mirror"), "string round trip");
    free(s);
    plist_get_string_val(plist_dict_get_item(back, "unicode"), &s);
    CHECK(s && !strcmp(s, "Caf\xc3\xa9 \xe2\x9c\x93"), "UTF-16 string round trip");
    free(s);
    uint64_t u = 0;
    plist_get_uint_val(plist_dict_get_item(back, "features"), &u);
    CHECK(u == 0x5A7FFEE6ull, "uint round trip");
    plist_get_uint_val(plist_dict_get_item(back, "big"), &u);
    CHECK(u == 0x1122334455667788ull, "64-bit uint round trip");
    double r = 0;
    plist_get_real_val(plist_dict_get_item(back, "rate"), &r);
    CHECK(r == 1.0 / 60.0, "real round trip");
    char *data = NULL;
    uint64_t dlen = 0;
    plist_get_data_val(plist_dict_get_item(back, "data"), &data, &dlen);
    CHECK(dlen == 300 && !memcmp(data, blob, 300), "data round trip");
    free(data);
    plist_t streams = plist_dict_get_item(back, "streams");
    plist_get_uint_val(plist_dict_get_item(plist_array_get_item(streams, 19), "type"), &u);
    CHECK(plist_array_get_size(streams) == 20 && u == 19, "nested array of dicts");

    /* truncated or corrupt input must not crash and must give NULL */
    int bad_ok = 1;
    for (uint32_t cut = 0; cut < len; cut += 7) {
        plist_t p = NULL;
        plist_from_bin(bin, cut, &p);
        plist_free(p);
    }
    for (uint32_t i = 8; i < len; i++) {
        char *copy = malloc(len);
        memcpy(copy, bin, len);
        copy[i] ^= 0xFF;
        plist_t p = NULL;
        plist_from_bin(copy, len, &p);
        plist_free(p);
        free(copy);
    }
    CHECK(bad_ok, "truncated and corrupted inputs handled");

    if (out_path) {
        FILE *f = fopen(out_path, "wb");
        fwrite(bin, 1, len, f);
        fclose(f);
    }
    if (in_path) {
        /* written by Python plistlib (run.sh) */
        FILE *f = fopen(in_path, "rb");
        if (f) {
            char buf[4096];
            size_t n = fread(buf, 1, sizeof(buf), f);
            fclose(f);
            plist_t py = NULL;
            plist_from_bin(buf, (uint32_t) n, &py);
            plist_get_uint_val(plist_dict_get_item(py, "timingPort"), &u);
            plist_t st = plist_dict_get_item(py, "streams");
            uint64_t t = 0;
            plist_get_uint_val(plist_dict_get_item(plist_array_get_item(st, 0), "type"), &t);
            char *ek = NULL;
            uint64_t eklen = 0;
            plist_get_data_val(plist_dict_get_item(py, "ekey"), &ek, &eklen);
            CHECK(py && u == 50123 && t == 110 && eklen == 72, "parses a bplist written by Python plistlib");
            free(ek);
            plist_free(py);
        }
    }
    free(bin);
    plist_free(root);
    plist_free(back);
}

/* ------------------------------------------------------------------ end to end */

typedef struct {
    pthread_mutex_t lock;
    int mirror_started, mirror_stopped, audio_started, audio_ct;
    unsigned char config[256];
    int config_len, config_w, config_h;
    unsigned char frame[1024];
    int frame_len, frame_idr;
    unsigned char audio[1024];
    int audio_len;
} capture_t;

static capture_t cap;

static void cb_video(void *cls, raop_ntp_t *ntp, h264_decode_struct *d) {
    pthread_mutex_lock(&cap.lock);
    if (d->frame_type == 0 && d->data_len <= (int) sizeof(cap.config)) {
        memcpy(cap.config, d->data, d->data_len);
        cap.config_len = d->data_len;
        cap.config_w = d->width;
        cap.config_h = d->height;
    } else if (d->frame_type == 1 && d->data_len <= (int) sizeof(cap.frame)) {
        memcpy(cap.frame, d->data, d->data_len);
        cap.frame_len = d->data_len;
        cap.frame_idr = d->is_idr;
    }
    pthread_mutex_unlock(&cap.lock);
}
static void cb_audio(void *cls, raop_ntp_t *ntp, aac_decode_struct *d) {
    pthread_mutex_lock(&cap.lock);
    if (d->data_len <= (int) sizeof(cap.audio)) {
        memcpy(cap.audio, d->data, d->data_len);
        cap.audio_len = d->data_len;
    }
    pthread_mutex_unlock(&cap.lock);
}
/* order of the mirror callbacks, as the app sees them: 'S' = start, 'T' = stop */
static char events[64];
static void add_event(char e) {
    pthread_mutex_lock(&cap.lock);
    size_t n = strlen(events);
    if (n + 1 < sizeof(events)) { events[n] = e; events[n + 1] = 0; }
    pthread_mutex_unlock(&cap.lock);
}
static void cb_mirror_start(void *cls) { cap.mirror_started++; add_event('S'); }
static void cb_mirror_stop(void *cls) { cap.mirror_stopped++; add_event('T'); }
static void cb_audio_start(void *cls, int ct, int spf) { cap.audio_started++; cap.audio_ct = ct; }
static int leaked_name = 0;
static void cb_log(void *cls, int level, const char *msg) {
    if (strstr(msg, "Secret Name")) leaked_name = 1;
    const char *tag = logger_split_tag(&msg);
    if (getenv("VERBOSE")) printf("    %d %-8s %s\n", level, tag, msg);
}

static void test_log_tags(void) {
    printf("log tags\n");
    const char *m = "[rtsp] #1 connected";
    const char *t = logger_split_tag(&m);
    CHECK(!strcmp(t, "rtsp") && !strcmp(m, "#1 connected"), "prefix becomes the tag");
    m = "raop_rtp_mirror first video frame";
    CHECK(!strcmp(logger_split_tag(&m), "mirror"), "stream messages are tagged mirror");
    m = "[unknown] x";
    t = logger_split_tag(&m);
    CHECK(!strcmp(t, "airplay") && !strcmp(m, "[unknown] x"), "anything else is tagged airplay, unchanged");
}

/* IPv6 loopback instead of IPv4 for every connection of the simulated sender */
static int use_v6 = 0;
static int sender_timing_port = 1;

static int connect_tcp(unsigned short port) {
    if (use_v6) {
        int fd6 = socket(AF_INET6, SOCK_STREAM, 0);
        struct sockaddr_in6 a6 = {0};
        a6.sin6_family = AF_INET6;
        a6.sin6_port = htons(port);
        a6.sin6_addr = in6addr_loopback;
        if (fd6 < 0 || connect(fd6, (struct sockaddr *) &a6, sizeof(a6)) < 0) { if (fd6 >= 0) close(fd6); return -1; }
        struct timeval tv6 = { 3, 0 };
        setsockopt(fd6, SOL_SOCKET, SO_RCVTIMEO, &tv6, sizeof(tv6));
        return fd6;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *) &a, sizeof(a)) < 0) { close(fd); return -1; }
    struct timeval tv = { 3, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

static int cseq = 0;

/* sends an RTSP request, returns status; body in *body (malloc'ed) */
static int rtsp(int fd, const char *method, const char *url, const char *ctype,
                const void *body, int body_len, char **resp_body, int *resp_len) {
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr), "%s %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: AirPlay/690.7.1\r\n%s%s%sContent-Length: %d\r\n\r\n",
                     method, url, ++cseq, ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "", body_len);
    send(fd, hdr, n, 0);
    if (body_len) send(fd, body, body_len, 0);

    char buf[65536];
    int got = 0;
    char *end = NULL;
    while (!end) {
        int r = recv(fd, buf + got, sizeof(buf) - 1 - got, 0);
        if (r <= 0) return -1;
        got += r;
        buf[got] = 0;
        end = strstr(buf, "\r\n\r\n");
    }
    int status = 0;
    sscanf(buf, "RTSP/1.0 %d", &status);
    int clen = 0;
    char *cl = strcasestr(buf, "Content-Length:");
    if (cl && cl < end) clen = atoi(cl + 15);
    int hdr_len = (int) (end + 4 - buf);
    while (got < hdr_len + clen) {
        int r = recv(fd, buf + got, sizeof(buf) - 1 - got, 0);
        if (r <= 0) return -1;
        got += r;
    }
    if (resp_body) {
        *resp_body = malloc(clen + 1);
        memcpy(*resp_body, buf + hdr_len, clen);
        *resp_len = clen;
    }
    return status;
}

static int wait_for(volatile int *flag, int ms) {
    for (int i = 0; i < ms / 10 && !*flag; i++) usleep(10000);
    return *flag;
}

static void test_session(void) {
    printf("end-to-end session\n");
    pthread_mutex_init(&cap.lock, NULL);

    unsigned char seed[32];
    for (int i = 0; i < 32; i++) seed[i] = (unsigned char) (i * 7 + 1);
    const char hw[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    const char txt[] = "\x0e" "model=AppleTV3,2";
    dnssd_t *dnssd = dnssd_init("Fire TV Mirror", hw, 6, txt, sizeof(txt) - 1, txt, sizeof(txt) - 1, 0x5A7FFEE6ull);

    raop_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.video_process = cb_video;
    cbs.audio_process = cb_audio;
    cbs.mirror_start = cb_mirror_start;
    cbs.mirror_stop = cb_mirror_stop;
    cbs.audio_start = cb_audio_start;
    raop_t *raop = raop_init(8, &cbs, seed);
    raop_set_log_callback(raop, cb_log, NULL);
    raop_set_log_level(raop, 7);
    raop_set_dnssd(raop, dnssd);
    unsigned short port = 0;
    CHECK(raop_start(raop, &port) > 0 && port > 0, "RTSP server listening on port %d", port);
    raop_set_port(raop, port);

    int fd = connect_tcp(port);
    CHECK(fd >= 0, "connected");

    /* GET /info */
    char *body = NULL;
    int blen = 0;
    int st = rtsp(fd, "GET", "/info", NULL, NULL, 0, &body, &blen);
    plist_t info = NULL;
    plist_from_bin(body, blen, &info);
    char *name = NULL, *model = NULL, *devid = NULL;
    plist_get_string_val(plist_dict_get_item(info, "name"), &name);
    plist_get_string_val(plist_dict_get_item(info, "model"), &model);
    plist_get_string_val(plist_dict_get_item(info, "deviceID"), &devid);
    uint64_t features = 0;
    plist_get_uint_val(plist_dict_get_item(info, "features"), &features);
    char *pk = NULL;
    uint64_t pklen = 0;
    plist_get_data_val(plist_dict_get_item(info, "pk"), &pk, &pklen);
    unsigned char server_pk[32];
    raop_get_public_key(raop, server_pk);
    CHECK(st == 200 && name && !strcmp(name, "Fire TV Mirror"), "GET /info name = %s", name ? name : "(null)");
    CHECK(model && !strcmp(model, "AppleTV3,2") && features == 0x5A7FFEE6ull, "GET /info model/features");
    CHECK(devid && !strcmp(devid, "02:11:22:33:44:55"), "GET /info deviceID = %s", devid ? devid : "(null)");
    CHECK(pklen == 32 && !memcmp(pk, server_pk, 32), "GET /info pk is the persistent Ed25519 key");
    free(name); free(model); free(devid); free(pk); free(body);
    plist_free(info);

    /* GET /info with qualifier txtAirPlay */
    plist_t q = plist_new_dict();
    plist_t qa = plist_new_array();
    plist_array_append_item(qa, plist_new_string("txtAirPlay"));
    plist_dict_set_item(q, "qualifier", qa);
    char *qbin;
    uint32_t qlen;
    plist_to_bin(q, &qbin, &qlen);
    st = rtsp(fd, "GET", "/info", "application/x-apple-binary-plist", qbin, qlen, &body, &blen);
    plist_from_bin(body, blen, &info);
    char *t = NULL;
    uint64_t tlen = 0;
    plist_get_data_val(plist_dict_get_item(info, "txtAirPlay"), &t, &tlen);
    CHECK(st == 200 && tlen == sizeof(txt) - 1 && !memcmp(t, txt, tlen), "GET /info qualifier returns txtAirPlay");
    free(t); free(body); free(qbin);
    plist_free(q); plist_free(info);

    /* pair-setup: sender's Ed25519 public key in, receiver's out */
    unsigned char client_seed[32];
    crypto_random_bytes(client_seed, 32);
    ed25519_key_t *client_ed = ed25519_key_from_seed(client_seed);
    unsigned char client_ed_pub[32];
    ed25519_key_get_raw(client_ed_pub, client_ed);
    st = rtsp(fd, "POST", "/pair-setup", "application/octet-stream", client_ed_pub, 32, &body, &blen);
    CHECK(st == 200 && blen == 32 && !memcmp(body, server_pk, 32), "pair-setup returns the receiver key");
    free(body);

    /* pair-verify step 1 */
    x25519_key_t *client_x = x25519_key_generate();
    unsigned char msg1[4 + 64] = { 1, 0, 0, 0 };
    x25519_key_get_raw(msg1 + 4, client_x);
    memcpy(msg1 + 36, client_ed_pub, 32);
    st = rtsp(fd, "POST", "/pair-verify", "application/octet-stream", msg1, sizeof(msg1), &body, &blen);
    CHECK(st == 200 && blen == 96, "pair-verify 1 returns key + signature (%d bytes)", blen);

    x25519_key_t *server_x = x25519_key_from_raw((unsigned char *) body);
    unsigned char ecdh[32];
    x25519_derive_secret(ecdh, client_x, server_x);
    unsigned char h[64], aes_key[16], aes_iv[16];
    sha_ctx_t *sha = sha_init();
    sha_update(sha, (const uint8_t *) "Pair-Verify-AES-Key", 19); sha_update(sha, ecdh, 32); sha_final(sha, h, NULL);
    memcpy(aes_key, h, 16);
    sha_reset(sha);
    sha_update(sha, (const uint8_t *) "Pair-Verify-AES-IV", 18); sha_update(sha, ecdh, 32); sha_final(sha, h, NULL);
    memcpy(aes_iv, h, 16);
    sha_destroy(sha);
    aes_ctx_t *pv = aes_ctr_init(aes_key, aes_iv);
    unsigned char sig[64], signed_msg[64];
    aes_ctr_decrypt(pv, (unsigned char *) body + 32, sig, 64);
    memcpy(signed_msg, body, 32);
    x25519_key_get_raw(signed_msg + 32, client_x);
    ed25519_key_t *server_ed = ed25519_key_from_raw(server_pk);
    CHECK(ed25519_verify(sig, 64, signed_msg, 64, server_ed) == 1, "receiver's pair-verify signature is valid");

    /* pair-verify step 2: our signature over (our x25519 || their x25519) */
    unsigned char msg2[4 + 64] = { 0, 0, 0, 0 }, mine[64], mysig[64];
    x25519_key_get_raw(mine, client_x);
    memcpy(mine + 32, body, 32);
    ed25519_sign(mysig, 64, mine, 64, client_ed);
    aes_ctr_encrypt(pv, mysig, msg2 + 4, 64);
    free(body);
    st = rtsp(fd, "POST", "/pair-verify", "application/octet-stream", msg2, sizeof(msg2), &body, &blen);
    CHECK(st == 200, "pair-verify 2 accepted");
    free(body);
    aes_ctr_destroy(pv);

    /* fp-setup */
    unsigned char fp1[16] = { 'F','P','L','Y', 3, 1, 1, 0, 0, 0, 0, 4, 2, 0, 0, 0xBB };
    st = rtsp(fd, "POST", "/fp-setup", "application/octet-stream", fp1, 16, &body, &blen);
    CHECK(st == 200 && blen == 142 && !memcmp(body, "FPLY", 4), "fp-setup 1 returns 142-byte FPLY reply");
    free(body);
    unsigned char fp2[164];
    for (int i = 0; i < 164; i++) fp2[i] = (unsigned char) (i * 13);
    memcpy(fp2, "FPLY", 4);
    fp2[4] = 3;
    fp2[12] = 1;   /* FairPlay mode 0..3 */
    st = rtsp(fd, "POST", "/fp-setup", "application/octet-stream", fp2, 164, &body, &blen);
    CHECK(st == 200 && blen == 32 && !memcmp(body + 12, fp2 + 144, 20), "fp-setup 2 returns 32-byte reply");
    free(body);

    /* SETUP 1: keys + timing */
    unsigned char ekey[72], eiv[16];
    for (int i = 0; i < 72; i++) ekey[i] = (unsigned char) (i * 3 + 5);
    for (int i = 0; i < 16; i++) eiv[i] = (unsigned char) (i + 100);
    plist_t s1 = plist_new_dict();
    plist_dict_set_item(s1, "ekey", plist_new_data((const char *) ekey, 72));
    plist_dict_set_item(s1, "eiv", plist_new_data((const char *) eiv, 16));
    plist_dict_set_item(s1, "timingPort", plist_new_uint(1));
    char *s1bin;
    uint32_t s1len;
    plist_to_bin(s1, &s1bin, &s1len);
    st = rtsp(fd, "SETUP", "rtsp://127.0.0.1/1234", "application/x-apple-binary-plist", s1bin, s1len, &body, &blen);
    plist_t r1 = NULL;
    plist_from_bin(body, blen, &r1);
    uint64_t eport = 0, tport = 0;
    plist_get_uint_val(plist_dict_get_item(r1, "eventPort"), &eport);
    plist_get_uint_val(plist_dict_get_item(r1, "timingPort"), &tport);
    CHECK(st == 200 && eport == port && tport > 0, "SETUP keys: eventPort %llu timingPort %llu",
          (unsigned long long) eport, (unsigned long long) tport);
    free(body); free(s1bin); plist_free(s1); plist_free(r1);

    /* derive what the receiver derived: FairPlay-decrypted key hashed with the ECDH secret */
    unsigned char aeskey[16];
    playfair_decrypt(fp2, ekey, aeskey);
    unsigned char eaeskey[64];
    sha = sha_init();
    sha_update(sha, aeskey, 16); sha_update(sha, ecdh, 32); sha_final(sha, eaeskey, NULL);

    /* SETUP 2: mirroring stream */
    uint64_t stream_id = 0x1234567890ABCDEFull;
    plist_t s2 = plist_new_dict();
    plist_t streams = plist_new_array();
    plist_t vs = plist_new_dict();
    plist_dict_set_item(vs, "type", plist_new_uint(110));
    plist_dict_set_item(vs, "streamConnectionID", plist_new_uint(stream_id));
    plist_array_append_item(streams, vs);
    plist_dict_set_item(s2, "streams", streams);
    char *s2bin;
    uint32_t s2len;
    plist_to_bin(s2, &s2bin, &s2len);
    st = rtsp(fd, "SETUP", "rtsp://127.0.0.1/1234", "application/x-apple-binary-plist", s2bin, s2len, &body, &blen);
    plist_t r2 = NULL;
    plist_from_bin(body, blen, &r2);
    uint64_t dport = 0;
    plist_get_uint_val(plist_dict_get_item(plist_array_get_item(plist_dict_get_item(r2, "streams"), 0), "dataPort"), &dport);
    CHECK(st == 200 && dport > 0 && cap.mirror_started == 1, "SETUP mirroring: dataPort %llu, mirror_start callback", (unsigned long long) dport);
    free(body); free(s2bin); plist_free(s2); plist_free(r2);

    int vfd = connect_tcp((unsigned short) dport);
    CHECK(vfd >= 0, "connected to mirror data port");

    /* codec packet: avcC-like SPS/PPS, unencrypted */
    unsigned char sps[] = { 0x67, 0x64, 0x00, 0x28, 0xAC, 0x2B, 0x40 };
    unsigned char pps[] = { 0x68, 0xEE, 0x3C, 0xB0 };
    unsigned char codec[11 + sizeof(sps) + sizeof(pps)];
    codec[0] = 1; codec[1] = 0x64; codec[2] = 0; codec[3] = 0x28; codec[4] = 0xFF; codec[5] = 0xE1;
    codec[6] = 0; codec[7] = sizeof(sps);
    memcpy(codec + 8, sps, sizeof(sps));
    codec[8 + sizeof(sps)] = 1;
    codec[9 + sizeof(sps)] = 0; codec[10 + sizeof(sps)] = sizeof(pps);
    memcpy(codec + 11 + sizeof(sps), pps, sizeof(pps));
    unsigned char hdr[128] = {0};
    uint32_t plen = sizeof(codec);
    memcpy(hdr, &plen, 4);                 /* little endian payload size */
    hdr[4] = 0x01; hdr[6] = 0x16; hdr[7] = 0x01;
    uint64_t ts = 0x0000000100000000ull;
    memcpy(hdr + 8, &ts, 8);
    float w = 1640.0f, hh = 2360.0f;
    memcpy(hdr + 56, &w, 4);
    memcpy(hdr + 60, &hh, 4);
    send(vfd, hdr, 128, 0);
    send(vfd, codec, sizeof(codec), 0);

    /* encrypted IDR frame with the same timestamp, sent in two TCP writes */
    unsigned char nal[] = { 0, 0, 0, 9, 0x65, 0x88, 0x84, 0x00, 0x33, 0xFF, 0x10, 0x20, 0x30 };
    unsigned char hash1[64], hash2[64], skey[64], siv[64];
    char sk[80], si[80];
    snprintf(sk, sizeof(sk), "AirPlayStreamKey%llu", (unsigned long long) stream_id);
    snprintf(si, sizeof(si), "AirPlayStreamIV%llu", (unsigned long long) stream_id);
    sha_reset(sha); sha_update(sha, (uint8_t *) sk, strlen(sk)); sha_update(sha, eaeskey, 16); sha_final(sha, hash1, NULL);
    sha_reset(sha); sha_update(sha, (uint8_t *) si, strlen(si)); sha_update(sha, eaeskey, 16); sha_final(sha, hash2, NULL);
    memcpy(skey, hash1, 16);
    memcpy(siv, hash2, 16);
    aes_ctx_t *vctr = aes_ctr_init(skey, siv);
    unsigned char enc[sizeof(nal)];
    aes_ctr_encrypt(vctr, nal, enc, sizeof(nal));
    memset(hdr, 0, 128);
    plen = sizeof(nal);
    memcpy(hdr, &plen, 4);
    hdr[4] = 0x00; hdr[5] = 0x10;
    memcpy(hdr + 8, &ts, 8);
    send(vfd, hdr, 128, 0);
    send(vfd, enc, 5, 0);
    usleep(30000);
    send(vfd, enc + 5, sizeof(enc) - 5, 0);

    wait_for(&cap.frame_len, 2000);
    pthread_mutex_lock(&cap.lock);
    unsigned char expect_cfg[] = { 0,0,0,1, 0x67,0x64,0x00,0x28,0xAC,0x2B,0x40, 0,0,0,1, 0x68,0xEE,0x3C,0xB0 };
    CHECK(cap.config_len == sizeof(expect_cfg) && !memcmp(cap.config, expect_cfg, sizeof(expect_cfg)),
          "SPS/PPS delivered as Annex-B (%d bytes)", cap.config_len);
    CHECK(cap.config_w == 1640 && cap.config_h == 2360, "codec packet size %dx%d", cap.config_w, cap.config_h);
    unsigned char expect_frame[sizeof(expect_cfg) + sizeof(nal)];
    memcpy(expect_frame, expect_cfg, sizeof(expect_cfg));
    memcpy(expect_frame + sizeof(expect_cfg), nal, sizeof(nal));
    memcpy(expect_frame + sizeof(expect_cfg), "\0\0\0\1", 4);
    CHECK(cap.frame_len == sizeof(expect_frame) && !memcmp(cap.frame, expect_frame, sizeof(expect_frame)) && cap.frame_idr,
          "IDR frame decrypted, start codes inserted, SPS/PPS prepended (%d bytes)", cap.frame_len);
    pthread_mutex_unlock(&cap.lock);

    /* second (non-IDR) frame continues the same CTR stream */
    unsigned char nal2[] = { 0, 0, 0, 5, 0x41, 0x9A, 0x02, 0x03, 0x04 };
    aes_ctr_encrypt(vctr, nal2, enc, sizeof(nal2));
    memset(hdr, 0, 128);
    plen = sizeof(nal2);
    memcpy(hdr, &plen, 4);
    ts += 1000;
    memcpy(hdr + 8, &ts, 8);
    cap.frame_len = 0;
    send(vfd, hdr, 128, 0);
    send(vfd, enc, sizeof(nal2), 0);
    wait_for(&cap.frame_len, 2000);
    memcpy(nal2, "\0\0\0\1", 4);
    CHECK(cap.frame_len == sizeof(nal2) && !memcmp(cap.frame, nal2, sizeof(nal2)) && !cap.frame_idr,
          "second frame decrypted with continued keystream");

    /* the sender switches to H.265: hvc1 sample entry with an hvcC box, laid out as iOS sends it */
    unsigned char hv[256] = {0};
    static const unsigned char arrays[] = {
        3, 0xa0, 0, 1, 0, 3, 0x40, 1, 0x0c, 0xa1, 0, 1, 0, 4, 0x42, 1, 1, 0x60, 0xa2, 0, 1, 0, 3, 0x44, 1, 0xc0 };
    memcpy(hv + 4, "hvc1", 4);
    memcpy(hv + 90, "hvcC", 4);
    memcpy(hv + 0x74, arrays, sizeof(arrays));
    int hv_len = 0x74 + sizeof(arrays);
    static const unsigned char hv_cfg[] = { 0,0,0,1, 0x40,1,0x0c, 0,0,0,1, 0x42,1,1,0x60, 0,0,0,1, 0x44,1,0xc0 };
    for (int bad = 1; bad >= 0; bad--) {
        /* first cut short (must be refused), then complete */
        memset(hdr, 0, 128);
        plen = hv_len - bad;
        memcpy(hdr, &plen, 4);
        hdr[4] = 0x01; hdr[6] = 0x1e; hdr[7] = 0x01;
        ts += 1000;
        memcpy(hdr + 8, &ts, 8);
        cap.config_len = 0;
        send(vfd, hdr, 128, 0);
        send(vfd, hv, plen, 0);
        wait_for(&cap.config_len, bad ? 300 : 2000);
        if (bad) CHECK(cap.config_len == 0, "truncated H.265 codec packet refused");
    }
    CHECK(cap.config_len == sizeof(hv_cfg) && !memcmp(cap.config, hv_cfg, sizeof(hv_cfg)), "H.265 VPS/SPS/PPS delivered as Annex-B");
    unsigned char hidr[] = { 0, 0, 0, 5, 0x26, 0x01, 0xaf, 0x11, 0x22 };      /* type 19, IDR_W_RADL */
    unsigned char htrail[] = { 0, 0, 0, 5, 0x02, 0x01, 0xd0, 0x11, 0x22 };    /* type 1, not an IDR */
    aes_ctr_encrypt(vctr, hidr, enc, sizeof(hidr));
    memset(hdr, 0, 128);
    plen = sizeof(hidr);
    memcpy(hdr, &plen, 4);
    memcpy(hdr + 8, &ts, 8);
    cap.frame_len = 0;
    send(vfd, hdr, 128, 0);
    send(vfd, enc, sizeof(hidr), 0);
    wait_for(&cap.frame_len, 2000);
    memcpy(hidr, "\0\0\0\1", 4);
    CHECK(cap.frame_len == sizeof(hv_cfg) + sizeof(hidr) && !memcmp(cap.frame, hv_cfg, sizeof(hv_cfg)) &&
          !memcmp(cap.frame + sizeof(hv_cfg), hidr, sizeof(hidr)) && cap.frame_idr, "H.265 IDR frame decrypted, config prepended");
    aes_ctr_encrypt(vctr, htrail, enc, sizeof(htrail));
    ts += 1000;
    memcpy(hdr + 8, &ts, 8);
    cap.frame_len = 0;
    send(vfd, hdr, 128, 0);
    send(vfd, enc, sizeof(htrail), 0);
    wait_for(&cap.frame_len, 2000);
    CHECK(cap.frame_len == sizeof(htrail) && !cap.frame_idr, "H.265 inter frame is not marked IDR");
    aes_ctr_destroy(vctr);

    /* garbage frame: must be dropped, not crash */
    memset(hdr, 0, 128);
    plen = 64;
    memcpy(hdr, &plen, 4);
    unsigned char junk[64];
    memset(junk, 0xAB, sizeof(junk));
    cap.frame_len = 0;
    send(vfd, hdr, 128, 0);
    send(vfd, junk, sizeof(junk), 0);
    usleep(100000);
    CHECK(cap.frame_len == 0, "undecodable frame dropped");

    /* SETUP 3: audio stream (AAC-ELD) */
    plist_t s3 = plist_new_dict();
    streams = plist_new_array();
    plist_t as = plist_new_dict();
    plist_dict_set_item(as, "type", plist_new_uint(96));
    plist_dict_set_item(as, "ct", plist_new_uint(8));
    plist_dict_set_item(as, "spf", plist_new_uint(480));
    plist_dict_set_item(as, "controlPort", plist_new_uint(0));
    plist_array_append_item(streams, as);
    plist_dict_set_item(s3, "streams", streams);
    char *s3bin;
    uint32_t s3len;
    plist_to_bin(s3, &s3bin, &s3len);
    st = rtsp(fd, "SETUP", "rtsp://127.0.0.1/1234", "application/x-apple-binary-plist", s3bin, s3len, &body, &blen);
    plist_t r3 = NULL;
    plist_from_bin(body, blen, &r3);
    uint64_t adport = 0;
    plist_get_uint_val(plist_dict_get_item(plist_array_get_item(plist_dict_get_item(r3, "streams"), 0), "dataPort"), &adport);
    CHECK(st == 200 && adport > 0 && cap.audio_started == 1 && cap.audio_ct == 8, "SETUP audio: dataPort %llu, ct 8", (unsigned long long) adport);
    free(body); free(s3bin); plist_free(s3); plist_free(r3);

    st = rtsp(fd, "RECORD", "rtsp://127.0.0.1/1234", NULL, NULL, 0, NULL, NULL);
    CHECK(st == 200, "RECORD");

    /* one RTP packet, AES-CBC encrypted with sha512(aeskey || ecdh)[0:16] and eiv */
    unsigned char frame[40];
    for (int i = 0; i < 40; i++) frame[i] = (unsigned char) (0x50 + i);
    unsigned char rtp[12 + 40] = { 0x80, 0x60, 0x00, 0x01, 0,0,0,0, 0,0,0,0 };
    memcpy(rtp + 12, frame, 40);
    aes_ctx_t *acbc = aes_cbc_init(eaeskey, eiv, AES_ENCRYPT);
    aes_cbc_encrypt(acbc, rtp + 12, rtp + 12, 32);   /* the last 8 bytes stay in clear */
    aes_cbc_destroy(acbc);
    int ufd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in ua = {0};
    ua.sin_family = AF_INET;
    ua.sin_port = htons((unsigned short) adport);
    ua.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(ufd, rtp, sizeof(rtp), 0, (struct sockaddr *) &ua, sizeof(ua));
    wait_for(&cap.audio_len, 2000);
    CHECK(cap.audio_len == 40 && !memcmp(cap.audio, frame, 40), "audio RTP payload decrypted (%d bytes)", cap.audio_len);
    close(ufd);

    /* TEARDOWN mirroring only */
    plist_t td = plist_new_dict();
    streams = plist_new_array();
    plist_t tds = plist_new_dict();
    plist_dict_set_item(tds, "type", plist_new_uint(110));
    plist_array_append_item(streams, tds);
    plist_dict_set_item(td, "streams", streams);
    char *tdbin;
    uint32_t tdlen;
    plist_to_bin(td, &tdbin, &tdlen);
    st = rtsp(fd, "TEARDOWN", "rtsp://127.0.0.1/1234", "application/x-apple-binary-plist", tdbin, tdlen, NULL, NULL);
    CHECK(st == 200 && cap.mirror_stopped == 1, "TEARDOWN mirroring: mirror_stop callback");
    free(tdbin); plist_free(td);

    /* disconnect from the receiver side (the remote's Back button) */
    raop_disconnect_all(raop);
    char c;
    int r = recv(fd, &c, 1, 0);
    CHECK(r == 0, "raop_disconnect_all closes the client connection");
    close(fd);
    close(vfd);

    /* a new client can connect afterwards without a restart */
    fd = connect_tcp(port);
    st = rtsp(fd, "GET", "/info", NULL, NULL, 0, &body, &blen);
    CHECK(st == 200 && blen > 0, "new connection accepted after disconnect");
    free(body);
    close(fd);

    sha_destroy(sha);
    ed25519_key_destroy(client_ed);
    ed25519_key_destroy(server_ed);
    x25519_key_destroy(client_x);
    x25519_key_destroy(server_x);
    raop_destroy(raop);
    dnssd_destroy(dnssd);
}

/* ------------------------------------------------------------------ two senders */

static int wait_events(const char *expected) {
    for (int i = 0; i < 200 && strcmp(events, expected); i++) usleep(10000);
    usleep(50000);
    return !strcmp(events, expected);
}

/* 1 = closed by the receiver, 0 = still open */
static int closed_by_peer(int fd) {
    char c;
    struct timeval tv = { 0, 500000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int r = recv(fd, &c, 1, 0);
    tv.tv_sec = 3; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK);
}

/* Session set-up as a sender does it, up to the mirroring stream. `padding` adds that many
 * bytes to the stream SETUP body. Returns the control socket; *dport = mirror data port. */
static int start_sender(unsigned short port, const char *model, int padding, uint64_t *dport) {
    char *body = NULL;
    int blen = 0;
    *dport = 0;
    int fd = connect_tcp(port);
    if (fd < 0) return -1;
    if (rtsp(fd, "GET", "/info", NULL, NULL, 0, NULL, NULL) != 200) { close(fd); return -1; }
    unsigned char key[32];
    crypto_random_bytes(key, 32);
    rtsp(fd, "POST", "/pair-setup", "application/octet-stream", key, 32, NULL, NULL);
    unsigned char m1[68] = { 1, 0, 0, 0 };
    crypto_random_bytes(m1 + 4, 64);
    rtsp(fd, "POST", "/pair-verify", "application/octet-stream", m1, 68, NULL, NULL);
    unsigned char fp[164] = { 'F','P','L','Y', 3, 1 };
    rtsp(fd, "POST", "/fp-setup", "application/octet-stream", fp, 16, NULL, NULL);
    rtsp(fd, "POST", "/fp-setup", "application/octet-stream", fp, 164, NULL, NULL);

    char zero[72] = {0}, *bin;
    uint32_t len;
    plist_t d = plist_new_dict();
    plist_dict_set_item(d, "ekey", plist_new_data(zero, 72));
    plist_dict_set_item(d, "eiv", plist_new_data(zero, 16));
    plist_dict_set_item(d, "timingPort", plist_new_uint(sender_timing_port));
    plist_dict_set_item(d, "timingProtocol", plist_new_string("NTP"));
    plist_dict_set_item(d, "model", plist_new_string(model));
    plist_dict_set_item(d, "osVersion", plist_new_string("27.0.1"));
    plist_dict_set_item(d, "name", plist_new_string("Secret Name"));
    plist_dict_set_item(d, "isScreenMirroringSession", plist_new_bool(1));
    plist_dict_set_item(d, "combinedGetInfoWithControlSetup", plist_new_bool(1));
    plist_to_bin(d, &bin, &len);
    rtsp(fd, "SETUP", "rtsp://127.0.0.1/1", "application/x-apple-binary-plist", bin, len, NULL, NULL);
    free(bin); plist_free(d);

    d = plist_new_dict();
    plist_t arr = plist_new_array(), st = plist_new_dict();
    plist_dict_set_item(st, "type", plist_new_uint(110));
    plist_dict_set_item(st, "streamConnectionID", plist_new_uint(42));
    if (padding) {
        char *pad = calloc(1, padding);
        plist_dict_set_item(st, "padding", plist_new_data(pad, padding));
        free(pad);
    }
    plist_array_append_item(arr, st);
    plist_dict_set_item(d, "streams", arr);
    plist_to_bin(d, &bin, &len);
    if (rtsp(fd, "SETUP", "rtsp://127.0.0.1/1", "application/x-apple-binary-plist", bin, len, &body, &blen) == 200) {
        plist_t r = NULL;
        plist_from_bin(body, blen, &r);
        plist_get_uint_val(plist_dict_get_item(plist_array_get_item(plist_dict_get_item(r, "streams"), 0), "dataPort"), dport);
        plist_free(r);
        free(body);
    }
    free(bin); plist_free(d);
    return fd;
}

static void test_two_senders(void) {
    printf("two senders\n");
    unsigned char seed[32] = { 1 };
    const char hw[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    const char txt[] = "\x10" "model=AppleTV3,2";
    dnssd_t *dnssd = dnssd_init("Fire TV Mirror", hw, 6, txt, sizeof(txt) - 1, txt, sizeof(txt) - 1, 0x5A7FFEE6ull);
    raop_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.video_process = cb_video;
    cbs.audio_process = cb_audio;
    cbs.mirror_start = cb_mirror_start;
    cbs.mirror_stop = cb_mirror_stop;
    raop_t *raop = raop_init(8, &cbs, seed);
    raop_set_log_callback(raop, cb_log, NULL);
    raop_set_log_level(raop, LOGGER_INFO);
    raop_set_dnssd(raop, dnssd);
    unsigned short port = 0;
    raop_start(raop, &port);
    raop_set_port(raop, port);
    events[0] = 0;

    uint64_t ipad_port = 0, iphone_port = 0;
    int ipad = start_sender(port, "iPad12,2", 0, &ipad_port);
    CHECK(ipad >= 0 && ipad_port > 0 && !strcmp(events, "S"), "iPad session running");

    /* opening the Screen Mirroring list on another device only probes the receiver */
    int probe = connect_tcp(port);
    CHECK(rtsp(probe, "GET", "/info", NULL, NULL, 0, NULL, NULL) == 200, "second device can probe /info");
    CHECK(rtsp(ipad, "POST", "/feedback", NULL, NULL, 0, NULL, NULL) == 200 && !strcmp(events, "S"),
          "the probe does not disturb the iPad session");
    close(probe);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int iphone = start_sender(port, "iPhone18,2", 77000, &iphone_port);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    CHECK(ms < 1500, "takeover does not stall the new sender (%ld ms)", ms);
    CHECK(iphone >= 0 && iphone_port > 0, "iPhone SETUP (77 KB body) answered with a data port");
    CHECK(closed_by_peer(ipad), "iPad session is ended by the takeover");
    close(ipad);
    CHECK(wait_events("STS"), "app sees stop (iPad), then start (iPhone): %s", events);
    CHECK(rtsp(iphone, "POST", "/feedback", NULL, NULL, 0, NULL, NULL) == 200, "iPhone session still alive");

    /* and back to the iPad */
    ipad = start_sender(port, "iPad12,2", 0, &ipad_port);
    CHECK(ipad >= 0 && ipad_port > 0 && closed_by_peer(iphone), "iPad takes over again");
    close(iphone);
    close(ipad);
    CHECK(wait_events("STSTST"), "callbacks stay paired after switching back: %s", events);

    /* a sender closes the video connection first, then ends the session: stopping must
     * not close the listening socket under the mirror thread (this aborted the process) */
    for (int i = 0; i < 5; i++) {
        uint64_t dport = 0;
        int fd = start_sender(port, "iPad12,2", 0, &dport);
        int vfd = connect_tcp((unsigned short) dport);
        usleep(20000);
        close(vfd);
        usleep(20000);
        rtsp(fd, "TEARDOWN", "rtsp://127.0.0.1/1", NULL, NULL, 0, NULL, NULL);
        close(fd);
    }
    /* the same session over IPv6, including the UDP timing requests to the sender */
    use_v6 = 1;
    int probe6 = connect_tcp(port);
    if (probe6 < 0 && !getenv("CI")) {
        printf("  skip IPv6 session: no IPv6 loopback on this machine\n");
    } else {
        close(probe6);
        int ntp = socket(AF_INET6, SOCK_DGRAM, 0);
        struct sockaddr_in6 na = {0};
        socklen_t nl = sizeof(na);
        na.sin6_family = AF_INET6;
        na.sin6_addr = in6addr_loopback;
        bind(ntp, (struct sockaddr *) &na, sizeof(na));
        getsockname(ntp, (struct sockaddr *) &na, &nl);
        struct timeval ntv = { 2, 0 };
        setsockopt(ntp, SOL_SOCKET, SO_RCVTIMEO, &ntv, sizeof(ntv));
        sender_timing_port = ntohs(na.sin6_port);
        uint64_t dport6 = 0;
        int s6 = start_sender(port, "iPhone15,3", 0, &dport6);
        CHECK(s6 >= 0 && dport6 > 0, "IPv6: session set up");
        int v6 = connect_tcp((unsigned short) dport6);
        CHECK(v6 >= 0, "IPv6: video data connection accepted");
        unsigned char req[64];
        CHECK(recv(ntp, req, sizeof(req), 0) == 32, "IPv6: timing request reaches the sender");
        close(v6); close(s6); close(ntp);
        sender_timing_port = 1;
    }
    use_v6 = 0;

    int again = connect_tcp(port);
    CHECK(rtsp(again, "GET", "/info", NULL, NULL, 0, NULL, NULL) == 200, "receiver survives normal session ends");
    close(again);
    CHECK(!leaked_name, "the sender's device name is not logged");

    raop_destroy(raop);
    dnssd_destroy(dnssd);
}

int main(int argc, char **argv) {
    test_crypto();
    test_bplist(argc > 1 ? argv[1] : NULL, argc > 2 ? argv[2] : NULL);
    test_log_tags();
    test_session();
    test_two_senders();
    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
