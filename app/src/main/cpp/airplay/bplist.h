/*
 * FireMirror Personal - minimal binary property list (bplist00) support.
 *
 * Replaces libplist for the small subset the AirPlay handlers need. Function
 * names mirror libplist so the code ported from RPiPlay/UxPlay stays close to
 * the original.
 *
 * GNU General Public License version 3 or later.
 */

#ifndef FIREMIRROR_BPLIST_H
#define FIREMIRROR_BPLIST_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PLIST_BOOLEAN,
    PLIST_UINT,
    PLIST_REAL,
    PLIST_STRING,
    PLIST_ARRAY,
    PLIST_DICT,
    PLIST_DATA,
    PLIST_NONE
} plist_type;

typedef struct plist_node_s *plist_t;

plist_t plist_new_dict(void);
plist_t plist_new_array(void);
plist_t plist_new_string(const char *val);
plist_t plist_new_data(const char *val, uint64_t length);
plist_t plist_new_uint(uint64_t val);
plist_t plist_new_bool(uint8_t val);
plist_t plist_new_real(double val);
void plist_free(plist_t node);

plist_type plist_get_node_type(plist_t node);

/* dict: takes ownership of item; replaces an existing key */
void plist_dict_set_item(plist_t node, const char *key, plist_t item);
plist_t plist_dict_get_item(plist_t node, const char *key);
uint32_t plist_dict_get_size(plist_t node);

/* array: takes ownership of item */
void plist_array_append_item(plist_t node, plist_t item);
uint32_t plist_array_get_size(plist_t node);
plist_t plist_array_get_item(plist_t node, uint32_t n);

/* getters: data and string results are newly allocated (free with plist_mem_free) */
void plist_get_data_val(plist_t node, char **val, uint64_t *length);
void plist_get_string_val(plist_t node, char **val);
void plist_get_uint_val(plist_t node, uint64_t *val);
void plist_get_bool_val(plist_t node, uint8_t *val);
void plist_get_real_val(plist_t node, double *val);
void plist_mem_free(void *ptr);

/* binary serialisation; *plist is NULL on malformed input */
void plist_from_bin(const char *data, uint32_t length, plist_t *plist);
/* *data is malloc'ed (free it); *length 0 on failure */
void plist_to_bin(plist_t plist, char **data, uint32_t *length);

#define PLIST_IS_TYPE(n, t) ((n) && plist_get_node_type(n) == (t))
#define PLIST_IS_BOOLEAN(n) PLIST_IS_TYPE(n, PLIST_BOOLEAN)
#define PLIST_IS_UINT(n)    PLIST_IS_TYPE(n, PLIST_UINT)
#define PLIST_IS_REAL(n)    PLIST_IS_TYPE(n, PLIST_REAL)
#define PLIST_IS_STRING(n)  PLIST_IS_TYPE(n, PLIST_STRING)
#define PLIST_IS_ARRAY(n)   PLIST_IS_TYPE(n, PLIST_ARRAY)
#define PLIST_IS_DICT(n)    PLIST_IS_TYPE(n, PLIST_DICT)
#define PLIST_IS_DATA(n)    PLIST_IS_TYPE(n, PLIST_DATA)

#ifdef __cplusplus
}
#endif

#endif
