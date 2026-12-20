/*
 * FireMirror Personal - minimal binary property list (bplist00) support.
 * GNU General Public License version 3 or later.
 */

#include "bplist.h"

#include <stdlib.h>
#include <string.h>

#define BPLIST_MAX_DEPTH 32
#define BPLIST_MAX_OBJECTS (1u << 20)

struct plist_node_s {
    plist_type type;
    union {
        uint8_t b;
        uint64_t u;
        double r;
    } v;
    char *buf;          /* string (NUL terminated) or data */
    uint64_t len;
    /* array / dict */
    plist_t *items;
    char **keys;        /* dict only */
    uint32_t count;
    uint32_t cap;
};

static plist_t node_new(plist_type t) {
    plist_t n = calloc(1, sizeof(struct plist_node_s));
    if (n) n->type = t;
    return n;
}

plist_t plist_new_dict(void) { return node_new(PLIST_DICT); }
plist_t plist_new_array(void) { return node_new(PLIST_ARRAY); }

plist_t plist_new_string(const char *val) {
    plist_t n = node_new(PLIST_STRING);
    if (!n) return NULL;
    n->len = strlen(val ? val : "");
    n->buf = malloc(n->len + 1);
    if (!n->buf) { free(n); return NULL; }
    memcpy(n->buf, val ? val : "", n->len + 1);
    return n;
}

plist_t plist_new_data(const char *val, uint64_t length) {
    plist_t n = node_new(PLIST_DATA);
    if (!n) return NULL;
    n->len = length;
    n->buf = malloc(length ? length : 1);
    if (!n->buf) { free(n); return NULL; }
    if (length) memcpy(n->buf, val, length);
    return n;
}

plist_t plist_new_uint(uint64_t val) {
    plist_t n = node_new(PLIST_UINT);
    if (n) n->v.u = val;
    return n;
}

plist_t plist_new_bool(uint8_t val) {
    plist_t n = node_new(PLIST_BOOLEAN);
    if (n) n->v.b = val ? 1 : 0;
    return n;
}

plist_t plist_new_real(double val) {
    plist_t n = node_new(PLIST_REAL);
    if (n) n->v.r = val;
    return n;
}

void plist_free(plist_t node) {
    if (!node) return;
    for (uint32_t i = 0; i < node->count; i++) {
        plist_free(node->items[i]);
        if (node->keys) free(node->keys[i]);
    }
    free(node->items);
    free(node->keys);
    free(node->buf);
    free(node);
}

plist_type plist_get_node_type(plist_t node) {
    return node ? node->type : PLIST_NONE;
}

static int container_grow(plist_t node) {
    if (node->count < node->cap) return 0;
    uint32_t cap = node->cap ? node->cap * 2 : 8;
    plist_t *items = realloc(node->items, cap * sizeof(plist_t));
    if (!items) return -1;
    node->items = items;
    if (node->type == PLIST_DICT) {
        char **keys = realloc(node->keys, cap * sizeof(char *));
        if (!keys) return -1;
        node->keys = keys;
    }
    node->cap = cap;
    return 0;
}

void plist_dict_set_item(plist_t node, const char *key, plist_t item) {
    if (!node || node->type != PLIST_DICT || !key || !item) {
        plist_free(item);
        return;
    }
    for (uint32_t i = 0; i < node->count; i++) {
        if (!strcmp(node->keys[i], key)) {
            plist_free(node->items[i]);
            node->items[i] = item;
            return;
        }
    }
    if (container_grow(node) < 0) { plist_free(item); return; }
    node->keys[node->count] = strdup(key);
    if (!node->keys[node->count]) { plist_free(item); return; }
    node->items[node->count++] = item;
}

plist_t plist_dict_get_item(plist_t node, const char *key) {
    if (!node || node->type != PLIST_DICT || !key) return NULL;
    for (uint32_t i = 0; i < node->count; i++) {
        if (!strcmp(node->keys[i], key)) return node->items[i];
    }
    return NULL;
}

uint32_t plist_dict_get_size(plist_t node) {
    return (node && node->type == PLIST_DICT) ? node->count : 0;
}

void plist_array_append_item(plist_t node, plist_t item) {
    if (!node || node->type != PLIST_ARRAY || !item) {
        plist_free(item);
        return;
    }
    if (container_grow(node) < 0) { plist_free(item); return; }
    node->items[node->count++] = item;
}

uint32_t plist_array_get_size(plist_t node) {
    return (node && node->type == PLIST_ARRAY) ? node->count : 0;
}

plist_t plist_array_get_item(plist_t node, uint32_t n) {
    if (!node || node->type != PLIST_ARRAY || n >= node->count) return NULL;
    return node->items[n];
}

void plist_get_data_val(plist_t node, char **val, uint64_t *length) {
    *val = NULL;
    *length = 0;
    if (!node || node->type != PLIST_DATA) return;
    *val = malloc(node->len ? node->len : 1);
    if (!*val) return;
    memcpy(*val, node->buf, node->len);
    *length = node->len;
}

void plist_get_string_val(plist_t node, char **val) {
    *val = NULL;
    if (!node || node->type != PLIST_STRING) return;
    *val = strdup(node->buf);
}

void plist_get_uint_val(plist_t node, uint64_t *val) {
    if (node && node->type == PLIST_UINT) *val = node->v.u;
    else if (node && node->type == PLIST_BOOLEAN) *val = node->v.b;
    else *val = 0;
}

void plist_get_bool_val(plist_t node, uint8_t *val) {
    if (node && node->type == PLIST_BOOLEAN) *val = node->v.b;
    else if (node && node->type == PLIST_UINT) *val = node->v.u ? 1 : 0;
    else *val = 0;
}

void plist_get_real_val(plist_t node, double *val) {
    if (node && node->type == PLIST_REAL) *val = node->v.r;
    else if (node && node->type == PLIST_UINT) *val = (double) node->v.u;
    else *val = 0.0;
}

void plist_mem_free(void *ptr) {
    free(ptr);
}

/* ------------------------------------------------------------------ reader */

typedef struct {
    const uint8_t *data;
    uint64_t length;
    uint8_t offset_size;
    uint8_t ref_size;
    uint64_t num_objects;
    uint64_t offset_table;
} bplist_reader_t;

static uint64_t read_be(const uint8_t *p, int size) {
    uint64_t v = 0;
    for (int i = 0; i < size; i++) v = (v << 8) | p[i];
    return v;
}

static int object_offset(bplist_reader_t *r, uint64_t index, uint64_t *offset) {
    if (index >= r->num_objects) return -1;
    uint64_t pos = r->offset_table + index * r->offset_size;
    if (pos + r->offset_size > r->length) return -1;
    *offset = read_be(r->data + pos, r->offset_size);
    /* objects live between the 8-byte header and the offset table */
    if (*offset < 8 || *offset >= r->offset_table) return -1;
    return 0;
}

/* reads the object count that follows a 0xn marker with n == 0xF */
static int read_length(bplist_reader_t *r, uint64_t *pos, uint8_t low, uint64_t *count) {
    if (low != 0x0F) {
        *count = low;
        return 0;
    }
    if (*pos >= r->offset_table) return -1;
    uint8_t marker = r->data[*pos];
    if ((marker & 0xF0) != 0x10) return -1;
    int size = 1 << (marker & 0x0F);
    if (size > 8 || *pos + 1 + size > r->offset_table) return -1;
    *count = read_be(r->data + *pos + 1, size);
    *pos += 1 + size;
    return 0;
}

static void utf8_put(char **out, uint32_t cp) {
    char *o = *out;
    if (cp < 0x80) {
        *o++ = (char) cp;
    } else if (cp < 0x800) {
        *o++ = (char) (0xC0 | (cp >> 6));
        *o++ = (char) (0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        *o++ = (char) (0xE0 | (cp >> 12));
        *o++ = (char) (0x80 | ((cp >> 6) & 0x3F));
        *o++ = (char) (0x80 | (cp & 0x3F));
    } else {
        *o++ = (char) (0xF0 | (cp >> 18));
        *o++ = (char) (0x80 | ((cp >> 12) & 0x3F));
        *o++ = (char) (0x80 | ((cp >> 6) & 0x3F));
        *o++ = (char) (0x80 | (cp & 0x3F));
    }
    *out = o;
}

static plist_t parse_object(bplist_reader_t *r, uint64_t index, int depth);

static plist_t parse_string_utf16(const uint8_t *p, uint64_t chars) {
    char *buf = malloc(chars * 4 + 1);
    if (!buf) return NULL;
    char *o = buf;
    for (uint64_t i = 0; i < chars; i++) {
        uint32_t cp = (uint32_t) read_be(p + 2 * i, 2);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < chars) {
            uint32_t lo = (uint32_t) read_be(p + 2 * (i + 1), 2);
            if (lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        utf8_put(&o, cp);
    }
    *o = 0;
    plist_t n = plist_new_string(buf);
    free(buf);
    return n;
}

static plist_t parse_object(bplist_reader_t *r, uint64_t index, int depth) {
    uint64_t pos;
    if (depth > BPLIST_MAX_DEPTH) return NULL;
    if (object_offset(r, index, &pos) < 0) return NULL;

    uint8_t marker = r->data[pos++];
    uint8_t high = marker & 0xF0, low = marker & 0x0F;
    uint64_t end = r->offset_table;

    switch (high) {
    case 0x00:
        if (marker == 0x08) return plist_new_bool(0);
        if (marker == 0x09) return plist_new_bool(1);
        return NULL;
    case 0x10: {
        int size = 1 << low;
        if (pos + size > end) return NULL;
        if (size <= 8) return plist_new_uint(read_be(r->data + pos, size));
        if (size == 16) return plist_new_uint(read_be(r->data + pos + 8, 8));
        return NULL;
    }
    case 0x20: {
        int size = 1 << low;
        if (pos + size > end) return NULL;
        if (size == 4) {
            uint32_t bits = (uint32_t) read_be(r->data + pos, 4);
            float f;
            memcpy(&f, &bits, 4);
            return plist_new_real(f);
        }
        if (size == 8) {
            uint64_t bits = read_be(r->data + pos, 8);
            double d;
            memcpy(&d, &bits, 8);
            return plist_new_real(d);
        }
        return NULL;
    }
    case 0x30: /* date: expose as real */
        if (marker != 0x33 || pos + 8 > end) return NULL;
        {
            uint64_t bits = read_be(r->data + pos, 8);
            double d;
            memcpy(&d, &bits, 8);
            return plist_new_real(d);
        }
    case 0x40: {
        uint64_t len;
        if (read_length(r, &pos, low, &len) < 0) return NULL;
        if (len > end - pos) return NULL;
        return plist_new_data((const char *) r->data + pos, len);
    }
    case 0x50: {
        uint64_t len;
        if (read_length(r, &pos, low, &len) < 0) return NULL;
        if (len > end - pos) return NULL;
        char *s = malloc(len + 1);
        if (!s) return NULL;
        memcpy(s, r->data + pos, len);
        s[len] = 0;
        plist_t n = plist_new_string(s);
        free(s);
        return n;
    }
    case 0x60: {
        uint64_t chars;
        if (read_length(r, &pos, low, &chars) < 0) return NULL;
        if (chars > (end - pos) / 2) return NULL;
        return parse_string_utf16(r->data + pos, chars);
    }
    case 0x80: { /* UID: expose as uint */
        int size = low + 1;
        if (size > 8 || pos + size > end) return NULL;
        return plist_new_uint(read_be(r->data + pos, size));
    }
    case 0xA0: {
        uint64_t count;
        if (read_length(r, &pos, low, &count) < 0) return NULL;
        if (count > (end - pos) / r->ref_size) return NULL;
        plist_t arr = plist_new_array();
        if (!arr) return NULL;
        for (uint64_t i = 0; i < count; i++) {
            uint64_t ref = read_be(r->data + pos + i * r->ref_size, r->ref_size);
            plist_t item = parse_object(r, ref, depth + 1);
            if (!item) { plist_free(arr); return NULL; }
            plist_array_append_item(arr, item);
        }
        return arr;
    }
    case 0xD0: {
        uint64_t count;
        if (read_length(r, &pos, low, &count) < 0) return NULL;
        if (count > (end - pos) / (2 * (uint64_t) r->ref_size)) return NULL;
        plist_t dict = plist_new_dict();
        if (!dict) return NULL;
        for (uint64_t i = 0; i < count; i++) {
            uint64_t kref = read_be(r->data + pos + i * r->ref_size, r->ref_size);
            uint64_t vref = read_be(r->data + pos + (count + i) * r->ref_size, r->ref_size);
            plist_t key = parse_object(r, kref, depth + 1);
            if (!key || key->type != PLIST_STRING) { plist_free(key); plist_free(dict); return NULL; }
            plist_t val = parse_object(r, vref, depth + 1);
            if (!val) { plist_free(key); plist_free(dict); return NULL; }
            plist_dict_set_item(dict, key->buf, val);
            plist_free(key);
        }
        return dict;
    }
    default:
        return NULL;
    }
}

void plist_from_bin(const char *data, uint32_t length, plist_t *plist) {
    *plist = NULL;
    if (!data || length < 8 + 32) return;
    if (memcmp(data, "bplist00", 8) != 0) return;
    const uint8_t *trailer = (const uint8_t *) data + length - 32;
    bplist_reader_t r;
    r.data = (const uint8_t *) data;
    r.length = length;
    r.offset_size = trailer[6];
    r.ref_size = trailer[7];
    r.num_objects = read_be(trailer + 8, 8);
    uint64_t top = read_be(trailer + 16, 8);
    r.offset_table = read_be(trailer + 24, 8);
    if (r.offset_size < 1 || r.offset_size > 8 || r.ref_size < 1 || r.ref_size > 8) return;
    if (r.num_objects == 0 || r.num_objects > BPLIST_MAX_OBJECTS) return;
    if (r.offset_table < 8 || r.offset_table >= length - 32) return;
    if (r.num_objects > (length - 32 - r.offset_table) / r.offset_size) return;
    *plist = parse_object(&r, top, 0);
}

/* ------------------------------------------------------------------ writer */

typedef struct {
    uint8_t *buf;
    uint64_t len;
    uint64_t cap;
    int failed;
} bytebuf_t;

static void bb_put(bytebuf_t *b, const void *p, uint64_t n) {
    if (b->failed) return;
    if (b->len + n > b->cap) {
        uint64_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n) cap *= 2;
        uint8_t *nb = realloc(b->buf, cap);
        if (!nb) { b->failed = 1; return; }
        b->buf = nb;
        b->cap = cap;
    }
    memcpy(b->buf + b->len, p, n);
    b->len += n;
}

static void bb_put_be(bytebuf_t *b, uint64_t v, int size) {
    uint8_t tmp[8];
    for (int i = size - 1; i >= 0; i--) { tmp[i] = (uint8_t) (v & 0xFF); v >>= 8; }
    bb_put(b, tmp, size);
}

static void put_marker_len(bytebuf_t *b, uint8_t high, uint64_t len) {
    if (len < 15) {
        uint8_t m = (uint8_t) (high | len);
        bb_put(b, &m, 1);
    } else {
        uint8_t m = (uint8_t) (high | 0x0F);
        bb_put(b, &m, 1);
        if (len <= 0xFF) { m = 0x10; bb_put(b, &m, 1); bb_put_be(b, len, 1); }
        else if (len <= 0xFFFF) { m = 0x11; bb_put(b, &m, 1); bb_put_be(b, len, 2); }
        else if (len <= 0xFFFFFFFFull) { m = 0x12; bb_put(b, &m, 1); bb_put_be(b, len, 4); }
        else { m = 0x13; bb_put(b, &m, 1); bb_put_be(b, len, 8); }
    }
}

/* number of objects (including dict keys) in the flattened tree */
static uint64_t count_objects(plist_t n) {
    uint64_t c = 1;
    if (n->type == PLIST_ARRAY || n->type == PLIST_DICT) {
        for (uint32_t i = 0; i < n->count; i++) {
            c += count_objects(n->items[i]);
            if (n->type == PLIST_DICT) c += 1;
        }
    }
    return c;
}

typedef struct {
    bytebuf_t out;
    uint64_t *offsets;
    uint64_t next_index;
    int ref_size;
} bplist_writer_t;

static uint64_t write_object(bplist_writer_t *w, plist_t n);

static uint64_t write_string(bplist_writer_t *w, const char *s, uint64_t len) {
    uint64_t index = w->next_index++;
    w->offsets[index] = w->out.len;
    /* non-ASCII strings are written as UTF-16BE */
    int ascii = 1;
    for (uint64_t i = 0; i < len; i++) if ((uint8_t) s[i] & 0x80) { ascii = 0; break; }
    if (ascii) {
        put_marker_len(&w->out, 0x50, len);
        bb_put(&w->out, s, len);
        return index;
    }
    uint16_t *u = malloc((len + 1) * 2 * sizeof(uint16_t));
    uint64_t units = 0;
    if (!u) { w->out.failed = 1; return index; }
    const uint8_t *p = (const uint8_t *) s, *e = p + len;
    while (p < e) {
        uint32_t cp;
        if (*p < 0x80) cp = *p++;
        else if ((*p & 0xE0) == 0xC0 && p + 1 < e) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p + 2 < e) { cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
        else if ((*p & 0xF8) == 0xF0 && p + 3 < e) { cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); p += 4; }
        else { cp = 0xFFFD; p++; }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            u[units++] = (uint16_t) (0xD800 + (cp >> 10));
            u[units++] = (uint16_t) (0xDC00 + (cp & 0x3FF));
        } else {
            u[units++] = (uint16_t) cp;
        }
    }
    put_marker_len(&w->out, 0x60, units);
    for (uint64_t i = 0; i < units; i++) bb_put_be(&w->out, u[i], 2);
    free(u);
    return index;
}

static uint64_t write_object(bplist_writer_t *w, plist_t n) {
    uint8_t m;
    switch (n->type) {
    case PLIST_STRING:
        return write_string(w, n->buf, n->len);
    case PLIST_ARRAY:
    case PLIST_DICT: {
        uint64_t index = w->next_index++;
        uint32_t count = n->count;
        uint64_t *refs = malloc(sizeof(uint64_t) * (count ? count : 1) * 2);
        if (!refs) { w->out.failed = 1; return index; }
        if (n->type == PLIST_DICT) {
            for (uint32_t i = 0; i < count; i++) refs[i] = write_string(w, n->keys[i], strlen(n->keys[i]));
            for (uint32_t i = 0; i < count; i++) refs[count + i] = write_object(w, n->items[i]);
        } else {
            for (uint32_t i = 0; i < count; i++) refs[i] = write_object(w, n->items[i]);
        }
        w->offsets[index] = w->out.len;
        put_marker_len(&w->out, n->type == PLIST_DICT ? 0xD0 : 0xA0, count);
        uint32_t nrefs = (n->type == PLIST_DICT) ? count * 2 : count;
        for (uint32_t i = 0; i < nrefs; i++) bb_put_be(&w->out, refs[i], w->ref_size);
        free(refs);
        return index;
    }
    default:
        break;
    }

    uint64_t index = w->next_index++;
    w->offsets[index] = w->out.len;
    switch (n->type) {
    case PLIST_BOOLEAN:
        m = n->v.b ? 0x09 : 0x08;
        bb_put(&w->out, &m, 1);
        break;
    case PLIST_UINT: {
        uint64_t v = n->v.u;
        if (v <= 0xFF) { m = 0x10; bb_put(&w->out, &m, 1); bb_put_be(&w->out, v, 1); }
        else if (v <= 0xFFFF) { m = 0x11; bb_put(&w->out, &m, 1); bb_put_be(&w->out, v, 2); }
        else if (v <= 0xFFFFFFFFull) { m = 0x12; bb_put(&w->out, &m, 1); bb_put_be(&w->out, v, 4); }
        else if (v <= 0x7FFFFFFFFFFFFFFFull) { m = 0x13; bb_put(&w->out, &m, 1); bb_put_be(&w->out, v, 8); }
        else { m = 0x14; bb_put(&w->out, &m, 1); bb_put_be(&w->out, 0, 8); bb_put_be(&w->out, v, 8); }
        break;
    }
    case PLIST_REAL: {
        uint64_t bits;
        memcpy(&bits, &n->v.r, 8);
        m = 0x23;
        bb_put(&w->out, &m, 1);
        bb_put_be(&w->out, bits, 8);
        break;
    }
    case PLIST_DATA:
        put_marker_len(&w->out, 0x40, n->len);
        bb_put(&w->out, n->buf, n->len);
        break;
    default:
        m = 0x00;
        bb_put(&w->out, &m, 1);
        break;
    }
    return index;
}

void plist_to_bin(plist_t plist, char **data, uint32_t *length) {
    *data = NULL;
    *length = 0;
    if (!plist) return;

    uint64_t num = count_objects(plist);
    bplist_writer_t w;
    memset(&w, 0, sizeof(w));
    w.ref_size = num <= 0xFF ? 1 : (num <= 0xFFFF ? 2 : 4);
    w.offsets = calloc(num, sizeof(uint64_t));
    if (!w.offsets) return;

    bb_put(&w.out, "bplist00", 8);
    uint64_t top = write_object(&w, plist);

    uint64_t table = w.out.len;
    int osize = table <= 0xFF ? 1 : (table <= 0xFFFF ? 2 : (table <= 0xFFFFFFFFull ? 4 : 8));
    for (uint64_t i = 0; i < num; i++) bb_put_be(&w.out, w.offsets[i], osize);

    uint8_t trailer[32] = {0};
    trailer[6] = (uint8_t) osize;
    trailer[7] = (uint8_t) w.ref_size;
    for (int i = 0; i < 8; i++) {
        trailer[8 + i] = (uint8_t) (num >> (56 - 8 * i));
        trailer[16 + i] = (uint8_t) (top >> (56 - 8 * i));
        trailer[24 + i] = (uint8_t) (table >> (56 - 8 * i));
    }
    bb_put(&w.out, trailer, 32);
    free(w.offsets);

    if (w.out.failed || w.next_index != num || w.out.len > 0xFFFFFFFFull) {
        free(w.out.buf);
        return;
    }
    *data = (char *) w.out.buf;
    *length = (uint32_t) w.out.len;
}
