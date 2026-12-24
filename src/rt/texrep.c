/* Hash-keyed external texture, UI, and card-art replacement & dump pipeline. */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "texrep.h"
#include "recomp.h"

#define XXH_INLINE_ALL
#include "xxhash.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define texrep_mkdir(p) _mkdir(p)
#else
#include <dirent.h>
#include <sys/stat.h>
#define texrep_mkdir(p) mkdir((p), 0755)
#endif

int g_sr_texrep_active = 0;

static int s_initialized = 0;
static int s_dump_enabled = 0;
static int s_pack_enabled = 0;
static int s_allow_vram = 0;
static int s_prefer_bc = 0;
static int s_index_dirty = 0;
static uint32_t s_flush_epoch = 1;
static uint32_t s_next_image_id = 1;

static char s_dump_dir[1024];
static char s_pack_dir[1024];

static SrTexRepStats s_stats;

static const char *const k_fmt_names[16] = {
    "5650", "5551", "4444", "8888",
    "t4",   "t8",   "t16",  "t32",
    "dxt1", "dxt3", "dxt5", "unk",
    "unk",  "unk",  "unk",  "unk",
};

const char *sr_texrep_fmt_name(uint32_t fmt) {
    return k_fmt_names[fmt & 15u];
}

static int parse_fmt_name(const char *s, uint32_t *out_fmt) {
    for (uint32_t i = 0; i <= 10u; i++) {
        if (strcmp(s, k_fmt_names[i]) == 0) {
            *out_fmt = i;
            return 1;
        }
    }
    return 0;
}

static int mkdir_p(const char *path) {
    if (!path || !path[0]) return 0;
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    while (len > 1 && (tmp[len - 1] == '/' || tmp[len - 1] == '\\'))
        tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
            if (texrep_mkdir(tmp) != 0 && errno != EEXIST) {
                /* ignore intermediate failures if final exists */
            }
            *p = saved;
        }
    }
    if (texrep_mkdir(tmp) != 0 && errno != EEXIST) return 0;
    return 1;
}

/* "<dir>/<name><ext>" into out; 0 (and an empty string) when it would not fit. */
static int join_path(char *out, size_t size, const char *dir, const char *name, const char *ext) {
    int n = snprintf(out, size, "%s/%s%s", dir, name, ext ? ext : "");
    if (n < 0 || (size_t)n >= size) {
        if (size) out[0] = '\0';
        return 0;
    }
    return 1;
}

static int file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int parse_hex64(const char *s, size_t n, uint64_t *out) {
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        uint64_t d;
        if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
        else return 0;
        v = (v << 4) | d;
    }
    *out = v;
    return 1;
}

uint64_t sr_texrep_xxh3_64(const void *data, size_t len) {
    return (uint64_t)XXH3_64bits(data, len);
}

int sr_texrep_format_key(const SrTexRepKey *key, char *buf, size_t buf_size) {
    if (!key || !buf || buf_size < 48) return 0;
    int n = snprintf(
        buf, buf_size, "%016llx_%016llx_%s_%ux%u",
        (unsigned long long)key->tex_hash,
        (unsigned long long)key->clut_hash,
        sr_texrep_fmt_name(key->fmt),
        key->width, key->height);
    return n > 0 && (size_t)n < buf_size;
}

/* Parse "<texhash16>_<cluthash16>_<fmt>_<w>x<h>" (optionally followed by ".ext"). */
static int parse_key_string(
    const char *str, SrTexRepKey *out, int *out_priority, const char **out_ext) {
    if (!str || strlen(str) < 38) return 0;
    uint64_t th = 0, ch = 0;
    if (!parse_hex64(str, 16, &th)) return 0;
    if (str[16] != '_') return 0;
    if (!parse_hex64(str + 17, 16, &ch)) return 0;
    if (str[33] != '_') return 0;

    const char *p = str + 34;
    const char *u = strchr(p, '_');
    if (!u || u == p || (size_t)(u - p) >= 16) return 0;
    char fmt_buf[16];
    memcpy(fmt_buf, p, (size_t)(u - p));
    fmt_buf[u - p] = '\0';
    uint32_t fmt = 0;
    if (!parse_fmt_name(fmt_buf, &fmt)) return 0;

    p = u + 1;
    char *end = NULL;
    unsigned long w = strtoul(p, &end, 10);
    if (!end || end == p || *end != 'x' || w == 0 || w > 512) return 0;
    p = end + 1;
    unsigned long h = strtoul(p, &end, 10);
    if (!end || end == p || h == 0 || h > 512) return 0;

    int prio = 0;
    if (*end == '\0') {
        prio = 1;
    } else if (*end == '.') {
        if (strcmp(end, ".ktx2") == 0) prio = 3;
        else if (strcmp(end, ".dds") == 0) prio = 2;
        else if (strcmp(end, ".png") == 0) prio = 1;
        else return 0;
    } else {
        return 0;
    }

    memset(out, 0, sizeof(*out));
    out->tex_hash = th;
    out->clut_hash = ch;
    out->fmt = fmt;
    out->width = (uint32_t)w;
    out->height = (uint32_t)h;
    if (out_priority) *out_priority = prio;
    if (out_ext) *out_ext = end;
    return 1;
}

/* ---- VRAM allowlist (for optional opt-in VRAM keys) -------------------- */

typedef struct VramAllowNode {
    char key[96];
    struct VramAllowNode *next;
} VramAllowNode;

static VramAllowNode *s_vram_allow = NULL;

static int vram_key_allowed(const char *key_str) {
    if (s_allow_vram) return 1;
    for (const VramAllowNode *n = s_vram_allow; n; n = n->next) {
        if (strcmp(n->key, key_str) == 0) return 1;
    }
    return 0;
}

static void add_vram_allow(const char *key_str) {
    VramAllowNode *n = (VramAllowNode *)calloc(1, sizeof(*n));
    if (!n) return;
    size_t len = strlen(key_str);
    if (len >= sizeof(n->key)) {
        free(n);
        return;
    }
    memcpy(n->key, key_str, len + 1);
    n->next = s_vram_allow;
    s_vram_allow = n;
}

/* ---- Pack registry (exact + wildcard + optional CLUT-only alias) ------- */

typedef struct PackEntry {
    int used;
    SrTexRepKey key;
    int is_clut_alias;
    int priority;
    int loaded;
    int load_failed;
    int warned_aspect;
    char path[1024];
    SrTexRepImage image;
} PackEntry;

static PackEntry *s_pack_table = NULL;
static size_t s_pack_cap = 0;
static size_t s_pack_count = 0;

/* Distinct (fmt, w, h) of pack entries. A texture whose key was bounded by its sampled reach
 * only computes its full-size (pre-T9) key when the pack holds entries of the declared size. */
#define TEXREP_PACK_DIMS_MAX 256u
static uint32_t s_pack_dims[TEXREP_PACK_DIMS_MAX];
static uint32_t s_pack_dims_count = 0;
static int s_pack_dims_overflow = 0;

static uint32_t pack_dims_word(uint32_t fmt, uint32_t w, uint32_t h) {
    return ((fmt & 15u) << 20) | ((w & 0x3FFu) << 10) | (h & 0x3FFu);
}

static void pack_dims_note(const SrTexRepKey *k) {
    uint32_t d = pack_dims_word(k->fmt, k->width, k->height);
    for (uint32_t i = 0; i < s_pack_dims_count; i++)
        if (s_pack_dims[i] == d) return;
    if (s_pack_dims_count < TEXREP_PACK_DIMS_MAX) s_pack_dims[s_pack_dims_count++] = d;
    else s_pack_dims_overflow = 1;
}

static int pack_has_dims(uint32_t fmt, uint32_t w, uint32_t h) {
    if (s_pack_dims_overflow) return 1;
    uint32_t d = pack_dims_word(fmt, w, h);
    for (uint32_t i = 0; i < s_pack_dims_count; i++)
        if (s_pack_dims[i] == d) return 1;
    return 0;
}

static uint64_t pack_hash_exact(const SrTexRepKey *k) {
    uint64_t h = k->tex_hash ^ k->clut_hash;
    h ^= ((uint64_t)k->fmt << 32) ^ ((uint64_t)k->width << 16) ^ k->height;
    h *= 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 30);
}

static uint64_t pack_hash_clut_alias(const SrTexRepKey *k) {
    uint64_t h = k->clut_hash ^ 0xA5A55A5A5A5A5A5Aull;
    h ^= ((uint64_t)k->fmt << 32) ^ ((uint64_t)k->width << 16) ^ k->height;
    h *= 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 30);
}

static void pack_grow(void) {
    size_t new_cap = s_pack_cap ? s_pack_cap * 2u : 256u;
    PackEntry *nt = (PackEntry *)calloc(new_cap, sizeof(*nt));
    if (!nt) return;
    for (size_t i = 0; i < s_pack_cap; i++) {
        PackEntry *e = &s_pack_table[i];
        if (!e->used) continue;
        uint64_t h = e->is_clut_alias
            ? pack_hash_clut_alias(&e->key)
            : pack_hash_exact(&e->key);
        size_t idx = (size_t)(h & (new_cap - 1u));
        while (nt[idx].used) idx = (idx + 1u) & (new_cap - 1u);
        nt[idx] = *e;
    }
    free(s_pack_table);
    s_pack_table = nt;
    s_pack_cap = new_cap;
}

static void pack_insert(const SrTexRepKey *key, int is_clut_alias, int prio, const char *path) {
    if (!s_pack_cap || (s_pack_count + 1u) * 2u >= s_pack_cap)
        pack_grow();
    if (!s_pack_cap) return;
    uint64_t h = is_clut_alias ? pack_hash_clut_alias(key) : pack_hash_exact(key);
    size_t idx = (size_t)(h & (s_pack_cap - 1u));
    while (s_pack_table[idx].used) {
        PackEntry *e = &s_pack_table[idx];
        if (e->is_clut_alias == is_clut_alias &&
            e->key.fmt == key->fmt &&
            e->key.width == key->width &&
            e->key.height == key->height &&
            e->key.clut_hash == key->clut_hash &&
            (is_clut_alias || e->key.tex_hash == key->tex_hash)) {
            if (prio >= e->priority) {
                if (e->loaded) {
                    free(e->image.rgba);
                    free(e->image.bc_data);
                    memset(&e->image, 0, sizeof(e->image));
                    e->loaded = 0;
                }
                e->load_failed = 0;
                e->priority = prio;
                snprintf(e->path, sizeof(e->path), "%s", path);
            }
            return;
        }
        idx = (idx + 1u) & (s_pack_cap - 1u);
    }
    PackEntry *e = &s_pack_table[idx];
    e->used = 1;
    e->key = *key;
    pack_dims_note(key);
    e->is_clut_alias = is_clut_alias;
    e->priority = prio;
    snprintf(e->path, sizeof(e->path), "%s", path);
    s_pack_count++;
}

static PackEntry *pack_find(const SrTexRepKey *key, int is_clut_alias) {
    if (!s_pack_cap) return NULL;
    uint64_t h = is_clut_alias ? pack_hash_clut_alias(key) : pack_hash_exact(key);
    size_t idx = (size_t)(h & (s_pack_cap - 1u));
    while (s_pack_table[idx].used) {
        PackEntry *e = &s_pack_table[idx];
        if (e->is_clut_alias == is_clut_alias &&
            e->key.fmt == key->fmt &&
            e->key.width == key->width &&
            e->key.height == key->height &&
            e->key.clut_hash == key->clut_hash &&
            (is_clut_alias || e->key.tex_hash == key->tex_hash)) {
            return e;
        }
        idx = (idx + 1u) & (s_pack_cap - 1u);
    }
    return NULL;
}

static const SrTexRepImage *pack_load_entry(PackEntry *e, const SrTexRepKey *req_key) {
    if (e->load_failed) return NULL;
    if (!e->loaded) {
        SrTexRepDecoded dec;
        int strip_alpha = !req_key->orig_has_alpha;
        if (!sr_texrep_load_file(e->path, s_prefer_bc, strip_alpha, &dec)) {
            e->load_failed = 1;
            fprintf(stderr, "texrep: failed to load replacement %s\n", e->path);
            return NULL;
        }
        e->image.id = s_next_image_id++;
        e->image.width = dec.width;
        e->image.height = dec.height;
        e->image.key_width = e->key.width;
        e->image.key_height = e->key.height;
        e->image.rgba = dec.rgba;
        e->image.bc_data = dec.bc_data;
        e->image.bc_size = dec.bc_size;
        e->image.bc_format = dec.bc_format;
        e->loaded = 1;
    }
    if (!e->warned_aspect) {
        /* The image stands in for the entry's texel rectangle (e->key), which is the request's
         * reach-bounded size or, for a legacy full-size key, the declared size. */
        const SrTexRepKey *k = &e->key;
        uint64_t lhs = (uint64_t)e->image.width * (uint64_t)k->height;
        uint64_t rhs = (uint64_t)e->image.height * (uint64_t)k->width;
        int int_mult = (e->image.width % k->width == 0) &&
                       (e->image.height % k->height == 0) &&
                       (e->image.width / k->width == e->image.height / k->height);
        if (lhs != rhs || !int_mult) {
            char kstr[80];
            sr_texrep_format_key(k, kstr, sizeof(kstr));
            fprintf(stderr,
                    "texrep: warning: %s replacement %ux%u is not an integer multiple of %ux%u\n",
                    kstr, e->image.width, e->image.height, k->width, k->height);
            e->warned_aspect = 1;
        }
    }
    return &e->image;
}

const SrTexRepImage *texrep_lookup(const SrTexRepKey *key) {
    if (!key || !s_pack_count) return NULL;
    /* 1. Exact (tex_hash, clut_hash, fmt, w, h) */
    PackEntry *e = pack_find(key, 0);
    if (e) return pack_load_entry(e, key);
    /* 2. Wildcard CLUT (tex_hash, 0, fmt, w, h) */
    if (key->clut_hash != 0) {
        SrTexRepKey wc = *key;
        wc.clut_hash = 0;
        e = pack_find(&wc, 0);
        if (e) return pack_load_entry(e, key);
        /* 3. Optional CLUT-only alias (for card art with trailing RAM rows). */
        e = pack_find(key, 1);
        if (e) return pack_load_entry(e, key);
    }
    return NULL;
}

/* ---- Minimal JSON helpers for pack.json / card_map.json ---------------- */

static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len <= 0 || len > 16 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)len + 1u);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static const char *json_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *json_parse_string(const char *p, char *out, size_t out_size) {
    p = json_skip_ws(p);
    if (*p != '"') return NULL;
    p++;
    size_t i = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            c = *p++;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
        }
        if (i + 1u < out_size) out[i++] = c;
    }
    if (*p != '"') return NULL;
    out[i] = '\0';
    return p + 1;
}

static const char *json_skip_value(const char *p) {
    p = json_skip_ws(p);
    if (*p == '"') {
        char dummy[256];
        return json_parse_string(p, dummy, sizeof(dummy));
    }
    if (*p == '{' || *p == '[') {
        char open = *p++;
        char close = (open == '{') ? '}' : ']';
        int depth = 1;
        while (*p && depth > 0) {
            if (*p == '"') {
                char dummy[256];
                p = json_parse_string(p, dummy, sizeof(dummy));
                if (!p) return NULL;
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static void register_card_file_if_present(
    const char *card_id, const char *key_str, int is_clut_alias) {
    static const char *const exts[3] = { ".ktx2", ".dds", ".png" };
    static const int prios[3] = { 3, 2, 1 };
    SrTexRepKey key;
    if (!parse_key_string(key_str, &key, NULL, NULL)) return;
    for (int i = 0; i < 3; i++) {
        char cards_dir[1024], candidate[1024];
        if (!join_path(cards_dir, sizeof(cards_dir), s_pack_dir, "cards", NULL) ||
            !join_path(candidate, sizeof(candidate), cards_dir, card_id, exts[i]))
            continue;
        if (file_exists(candidate)) {
            pack_insert(&key, is_clut_alias, prios[i], candidate);
            break;
        }
    }
}

/* Parse {"cards": {"ac001": {"key": "...", "keys": [...], "clut_alias_key": "..."}, ...}}
 * or flat {"ac001": "<key>", ...} */
static void load_card_mappings_from_json(const char *json_path) {
    char *text = read_text_file(json_path);
    if (!text) return;
    const char *p = strstr(text, "\"cards\"");
    if (p) {
        p = strchr(p, '{');
    } else {
        p = json_skip_ws(text);
    }
    if (!p || *p != '{') {
        free(text);
        return;
    }
    p++;
    while (*(p = json_skip_ws(p))) {
        if (*p == '}') break;
        if (*p == ',') { p++; continue; }
        char card_id[64];
        p = json_parse_string(p, card_id, sizeof(card_id));
        if (!p) break;
        p = json_skip_ws(p);
        if (*p != ':') break;
        p = json_skip_ws(p + 1);
        if (*p == '"') {
            char key_str[96];
            p = json_parse_string(p, key_str, sizeof(key_str));
            if (!p) break;
            register_card_file_if_present(card_id, key_str, 0);
        } else if (*p == '{') {
            p++;
            while (*(p = json_skip_ws(p))) {
                if (*p == '}') { p++; break; }
                if (*p == ',') { p++; continue; }
                char field[64];
                p = json_parse_string(p, field, sizeof(field));
                if (!p) break;
                p = json_skip_ws(p);
                if (*p != ':') break;
                p = json_skip_ws(p + 1);
                if ((strcmp(field, "key") == 0 || strcmp(field, "runtime_key") == 0) &&
                    *p == '"') {
                    char key_str[96];
                    p = json_parse_string(p, key_str, sizeof(key_str));
                    if (!p) break;
                    register_card_file_if_present(card_id, key_str, 0);
                } else if (strcmp(field, "clut_alias_key") == 0 && *p == '"') {
                    char key_str[96];
                    p = json_parse_string(p, key_str, sizeof(key_str));
                    if (!p) break;
                    register_card_file_if_present(card_id, key_str, 1);
                } else if (strcmp(field, "keys") == 0 && *p == '[') {
                    p++;
                    while (*(p = json_skip_ws(p))) {
                        if (*p == ']') { p++; break; }
                        if (*p == ',') { p++; continue; }
                        if (*p == '"') {
                            char key_str[96];
                            p = json_parse_string(p, key_str, sizeof(key_str));
                            if (!p) break;
                            register_card_file_if_present(card_id, key_str, 0);
                        } else {
                            p = json_skip_value(p);
                            if (!p) break;
                        }
                    }
                } else {
                    p = json_skip_value(p);
                    if (!p) break;
                }
            }
        } else {
            p = json_skip_value(p);
            if (!p) break;
        }
    }
    free(text);
}

static void load_pack_manifest_entries(const char *json_path) {
    char *text = read_text_file(json_path);
    if (!text) return;
    const char *p = json_skip_ws(text);
    if (*p != '{') { free(text); return; }
    p++;
    while (*(p = json_skip_ws(p))) {
        if (*p == '}') break;
        if (*p == ',') { p++; continue; }
        char field[64];
        p = json_parse_string(p, field, sizeof(field));
        if (!p) break;
        p = json_skip_ws(p);
        if (*p != ':') break;
        p = json_skip_ws(p + 1);
        if (strcmp(field, "entries") == 0 && *p == '{') {
            p++;
            while (*(p = json_skip_ws(p))) {
                if (*p == '}') { p++; break; }
                if (*p == ',') { p++; continue; }
                char kstr[96], rel[512];
                p = json_parse_string(p, kstr, sizeof(kstr));
                if (!p) break;
                p = json_skip_ws(p);
                if (*p != ':') break;
                p = json_parse_string(p + 1, rel, sizeof(rel));
                if (!p) break;
                SrTexRepKey key;
                if (parse_key_string(kstr, &key, NULL, NULL)) {
                    char full[1024];
                    if (join_path(full, sizeof(full), s_pack_dir, rel, NULL) &&
                        file_exists(full)) {
                        int prio = 1;
                        size_t rlen = strlen(rel);
                        if (rlen > 5 && strcmp(rel + rlen - 5, ".ktx2") == 0) prio = 3;
                        else if (rlen > 4 && strcmp(rel + rlen - 4, ".dds") == 0) prio = 2;
                        pack_insert(&key, 0, prio, full);
                    }
                }
            }
        } else if (strcmp(field, "allow_vram") == 0) {
            if (strncmp(p, "true", 4) == 0) s_allow_vram = 1;
            p = json_skip_value(p);
        } else if (strcmp(field, "allow_vram_keys") == 0 && *p == '[') {
            p++;
            while (*(p = json_skip_ws(p))) {
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                char kstr[96];
                p = json_parse_string(p, kstr, sizeof(kstr));
                if (!p) break;
                add_vram_allow(kstr);
            }
        } else {
            p = json_skip_value(p);
        }
        if (!p) break;
    }
    free(text);
}

static void scan_pack_dir(const char *dir_path) {
    char manifest[1024];
    join_path(manifest, sizeof(manifest), dir_path, "pack.json", NULL);
    if (manifest[0] && file_exists(manifest)) {
        load_pack_manifest_entries(manifest);
    }

#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", dir_path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            SrTexRepKey key;
            int prio = 0;
            if (parse_key_string(fd.cFileName, &key, &prio, NULL)) {
                char full[1024];
                if (join_path(full, sizeof(full), dir_path, fd.cFileName, NULL))
                    pack_insert(&key, 0, prio, full);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir_path);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            SrTexRepKey key;
            int prio = 0;
            if (parse_key_string(ent->d_name, &key, &prio, NULL)) {
                char full[1024];
                if (join_path(full, sizeof(full), dir_path, ent->d_name, NULL))
                    pack_insert(&key, 0, prio, full);
            }
        }
        closedir(d);
    }
#endif

    char card_map[1024];
    join_path(card_map, sizeof(card_map), dir_path, "card_map.json", NULL);
    if (card_map[0] && file_exists(card_map)) {
        load_card_mappings_from_json(card_map);
    }
    if (manifest[0] && file_exists(manifest)) {
        load_card_mappings_from_json(manifest);
    }
}

/* ---- Dump tracking ----------------------------------------------------- */

typedef struct DumpEntry {
    int used;
    SrTexRepKey key;
    char key_str[80];
    uint32_t first_present;
    uint32_t last_present;
    uint32_t addr; /* where the texture was when first seen */
    uint64_t draw_count;
} DumpEntry;

static DumpEntry *s_dump_table = NULL;
static size_t s_dump_cap = 0;
static size_t s_dump_count = 0;
static uint32_t s_dump_scratch[512 * 512];

static void dump_grow(void) {
    size_t new_cap = s_dump_cap ? s_dump_cap * 2u : 512u;
    DumpEntry *nt = (DumpEntry *)calloc(new_cap, sizeof(*nt));
    if (!nt) return;
    for (size_t i = 0; i < s_dump_cap; i++) {
        DumpEntry *e = &s_dump_table[i];
        if (!e->used) continue;
        size_t idx = (size_t)(pack_hash_exact(&e->key) & (new_cap - 1u));
        while (nt[idx].used) idx = (idx + 1u) & (new_cap - 1u);
        nt[idx] = *e;
    }
    free(s_dump_table);
    s_dump_table = nt;
    s_dump_cap = new_cap;
}

static void dump_note(const SrTexRepKey *key, uint32_t addr, uint32_t present) {
    if (!s_dump_cap || (s_dump_count + 1u) * 2u >= s_dump_cap)
        dump_grow();
    if (!s_dump_cap) return;
    size_t idx = (size_t)(pack_hash_exact(key) & (s_dump_cap - 1u));
    while (s_dump_table[idx].used) {
        DumpEntry *e = &s_dump_table[idx];
        if (e->key.tex_hash == key->tex_hash &&
            e->key.clut_hash == key->clut_hash &&
            e->key.fmt == key->fmt &&
            e->key.width == key->width &&
            e->key.height == key->height) {
            e->draw_count++;
            if (present > e->last_present) e->last_present = present;
            s_index_dirty = 1;
            return;
        }
        idx = (idx + 1u) & (s_dump_cap - 1u);
    }

    DumpEntry *e = &s_dump_table[idx];
    e->used = 1;
    e->key = *key;
    e->first_present = present;
    e->last_present = present;
    e->addr = addr;
    e->draw_count = 1;
    sr_texrep_format_key(key, e->key_str, sizeof(e->key_str));
    s_dump_count++;
    s_index_dirty = 1;

    char png_path[1024];
    if (!join_path(png_path, sizeof(png_path), s_dump_dir, e->key_str, ".png")) return;
    ge_decode_tex_rgba(s_dump_scratch);
    /* Keep only the hashed rectangle (the top-left key->width x key->height texels): rows are
     * compacted in place, which is safe because the destination never passes the source. */
    uint32_t src_w = key->src_width ? key->src_width : key->width;
    if (src_w != key->width) {
        for (uint32_t y = 1; y < key->height; y++)
            memmove(s_dump_scratch + (size_t)y * key->width,
                    s_dump_scratch + (size_t)y * src_w,
                    (size_t)key->width * sizeof(uint32_t));
    }
    if (!key->orig_has_alpha) {
        sr_texrep_strip_alpha(s_dump_scratch, key->width, key->height);
    }
    if (sr_texrep_write_png(png_path, s_dump_scratch, key->width, key->height)) {
        s_stats.dumped++;
    } else {
        fprintf(stderr, "texrep: failed to write dump %s\n", png_path);
    }
}

static int dump_cmp(const void *a, const void *b) {
    const DumpEntry *da = *(const DumpEntry *const *)a;
    const DumpEntry *db = *(const DumpEntry *const *)b;
    if (da->first_present != db->first_present)
        return (da->first_present < db->first_present) ? -1 : 1;
    return strcmp(da->key_str, db->key_str);
}

void sr_texrep_flush_index(void) {
    if (!s_dump_enabled || !s_index_dirty) return;
    mkdir_p(s_dump_dir);
    char index_path[1024];
    if (!join_path(index_path, sizeof(index_path), s_dump_dir, "index.tsv", NULL)) return;
    FILE *f = fopen(index_path, "wb");
    if (!f) {
        fprintf(stderr, "texrep: cannot write %s\n", index_path);
        return;
    }
    /* addr and src_size name the place a texture was drawn from: several contents there mean that
     * the game rewrites it, a smaller and a larger key of one content that its reach grew. */
    fputs("key\tfirst_present\tdraw_count\tlast_present\tsrc_size\taddr\n", f);
    if (s_dump_count > 0) {
        const DumpEntry **list =
            (const DumpEntry **)malloc(s_dump_count * sizeof(*list));
        if (list) {
            size_t n = 0;
            for (size_t i = 0; i < s_dump_cap; i++) {
                if (s_dump_table[i].used) list[n++] = &s_dump_table[i];
            }
            qsort(list, n, sizeof(*list), dump_cmp);
            for (size_t i = 0; i < n; i++) {
                fprintf(
                    f, "%s\t%u\t%llu\t%u\t%ux%u\t%08x\n",
                    list[i]->key_str,
                    list[i]->first_present,
                    (unsigned long long)list[i]->draw_count,
                    list[i]->last_present,
                    list[i]->key.src_width,
                    list[i]->key.src_height,
                    list[i]->addr);
            }
            free(list);
        }
    }
    fclose(f);
    s_index_dirty = 0;
}

/* ---- Key computation --------------------------------------------------- */

/* Byte layout of the level-0 texels the sampler can actually reach. Only these bytes feed
 * the key, so atlas neighbours outside the bound rectangle (stride > width) cannot change it.
 * kw x kh (<= w x h) is the top-left rectangle that draws sample (see the reach table below);
 * when it equals the declared size the layout is exactly the pre-T9 one, so full-reach keys
 * are unchanged. */
typedef struct TexSpan {
    uint32_t row_bytes;   /* bytes hashed per row group                         */
    uint32_t pitch;       /* byte distance between row groups                   */
    uint32_t rows;        /* number of row groups                               */
    uint32_t extent;      /* bytes from base to end of the last hashed group    */
} TexSpan;

static int tex_span(const GeState *ge, uint32_t w, uint32_t h, uint32_t kw, uint32_t kh,
                    uint32_t fmt, TexSpan *out) {
    uint32_t bits = ge_texture_bits_per_pixel(fmt);
    uint32_t stride = ge_texture_buffer_width(fmt, ge->tex_bufw);
    if (!bits || !stride || !kw || !kh || kw > w || kh > h) return 0;
    int full = (kw == w && kh == h);
    /* Full-size keys keep the pre-T9 layout (pitch widened to the declared width) so existing
     * packs still match. Bounded keys use the real layout: the sampler addresses rows by the
     * buffer width, and games often set it to the image width (112 for 112x72 card art in a
     * 128x128 texture), so the hashed bytes are exactly the image's leading kw x kh texels. */
    if (full && stride < w) stride = w;
    memset(out, 0, sizeof(*out));
    if (fmt >= 8u) {
        uint32_t block = (fmt == 8u) ? 8u : 16u;
        out->row_bytes = ((kw + 3u) / 4u) * block;
        out->pitch = ((stride + 3u) / 4u) * block;
        out->rows = (kh + 3u) / 4u;
    } else if (ge->tex_swizzle) {
        /* Swizzled: 16-byte x 8-row blocks, laid out block-row by block-row. A bounded reach is
         * a whole number of blocks (reach_quantize), so it covers whole block rows. */
        uint32_t pitch_bytes = (stride * bits) / 8u;
        uint32_t w_bytes = (kw * bits + 7u) / 8u;
        uint32_t blocks = (w_bytes + 15u) / 16u;
        out->row_bytes = blocks * 128u;
        out->pitch = pitch_bytes * 8u;
        out->rows = (kh + 7u) / 8u;
        if (full && out->row_bytes > out->pitch) out->row_bytes = out->pitch;
    } else {
        out->row_bytes = (kw * bits + 7u) / 8u;
        out->pitch = (stride * bits) / 8u;
        out->rows = kh;
    }
    if (!out->row_bytes || !out->pitch || !out->rows) return 0;
    /* row_bytes > pitch (a bounded reach wider than the buffer) reads on into the following
     * rows: the extent below is then one contiguous range, hashed as such. */
    uint64_t extent = (uint64_t)(out->rows - 1u) * out->pitch + out->row_bytes;
    if (extent > 0x00800000u) return 0;
    out->extent = (uint32_t)extent;
    return 1;
}

static int tex_range_ok(uint32_t addr, uint32_t bytes) {
    uint64_t last = (uint64_t)addr + bytes - 1u;
    return addr && bytes && last <= UINT32_MAX &&
           sr_inrange(addr) && sr_inrange((uint32_t)last);
}

static int addr_is_vram(uint32_t addr) {
    return (SR_PHYS(addr) & 0x0F000000u) == 0x04000000u; /* eDRAM and its mirrors */
}

/* ---- Sampled-reach table (P1.2-T9) --------------------------------------
 * Games often declare a power-of-two texture larger than the image (112x72 card art in a
 * 128x128 texture, 480x272 screens in 512x512) and never sample the spare texels, which hold
 * whatever RAM follows the image. Hashing them makes keys depend on unrelated memory. Each
 * texture identity (address, format, declared size, buffer width, swizzle; the CLUT does not
 * matter) records the largest top-left rectangle any draw has sampled, and only that is hashed.
 * The reach only grows, so a stale entry can at worst fall back to the old full-size key.
 *
 * Reach is rounded up to whole 16-byte x 8-row blocks (4x4 for DXT). Every image on the disc
 * (9,096/9,096 TXP images) is a whole number of such blocks, so the rounding never takes in
 * foreign RAM, while it absorbs the game's habit of ending UVs one texel short (a 480x272
 * screen drawn with UVs up to 479,271) and makes swizzled spans whole block rows. */

typedef struct ReachEntry {
    uint8_t used;
    uint32_t addr; /* physical */
    uint32_t fmt;
    uint32_t w;
    uint32_t h;
    uint32_t bufw;
    uint32_t swizzle;
    uint32_t ru; /* reach in texels: 1..w */
    uint32_t rv; /* reach in texels: 1..h */
} ReachEntry;

static void cache_l1_reset(void);

static ReachEntry *s_reach_table = NULL;
static size_t s_reach_cap = 0;
static size_t s_reach_count = 0;
static ReachEntry *s_reach_memo = NULL;
static uint32_t s_reach_gen = 1;
static int s_reach_log = 0; /* SR_TEXREP_REACH_LOG=1: one stderr line per new/grown reach */

static uint64_t reach_hash(uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h,
                           uint32_t bufw, uint32_t swizzle) {
    uint64_t x = (uint64_t)addr ^ ((uint64_t)fmt << 32) ^ ((uint64_t)w << 36) ^
                 ((uint64_t)h << 46) ^ ((uint64_t)bufw << 20) ^ ((uint64_t)swizzle << 63);
    x *= 0x9e3779b97f4a7c15ull;
    return x ^ (x >> 31);
}

static int reach_matches(const ReachEntry *e, uint32_t addr, uint32_t fmt, uint32_t w,
                         uint32_t h, uint32_t bufw, uint32_t swizzle) {
    return e->used && e->addr == addr && e->fmt == fmt && e->w == w && e->h == h &&
           e->bufw == bufw && e->swizzle == swizzle;
}

static void reach_grow_table(void) {
    size_t new_cap = s_reach_cap ? s_reach_cap * 2u : 1024u;
    ReachEntry *nt = (ReachEntry *)calloc(new_cap, sizeof(*nt));
    if (!nt) return;
    for (size_t i = 0; i < s_reach_cap; i++) {
        const ReachEntry *e = &s_reach_table[i];
        if (!e->used) continue;
        size_t idx = (size_t)(reach_hash(e->addr, e->fmt, e->w, e->h, e->bufw, e->swizzle) &
                              (new_cap - 1u));
        while (nt[idx].used) idx = (idx + 1u) & (new_cap - 1u);
        nt[idx] = *e;
    }
    free(s_reach_table);
    s_reach_table = nt;
    s_reach_cap = new_cap;
    s_reach_memo = NULL;
}

static ReachEntry *reach_find(const GeState *ge, int create) {
    uint32_t addr = SR_PHYS(ge->tex_addr);
    uint32_t fmt = ge->tex_fmt & 15u;
    uint32_t w = (uint32_t)ge->tex_w;
    uint32_t h = (uint32_t)ge->tex_h;
    uint32_t bufw = ge->tex_bufw;
    uint32_t swizzle = ge->tex_swizzle ? 1u : 0u;
    ReachEntry *m = s_reach_memo;
    if (m && reach_matches(m, addr, fmt, w, h, bufw, swizzle)) return m;
    if (create && (!s_reach_cap || (s_reach_count + 1u) * 2u >= s_reach_cap))
        reach_grow_table();
    if (!s_reach_cap) return NULL;
    size_t idx = (size_t)(reach_hash(addr, fmt, w, h, bufw, swizzle) & (s_reach_cap - 1u));
    while (s_reach_table[idx].used) {
        ReachEntry *e = &s_reach_table[idx];
        if (reach_matches(e, addr, fmt, w, h, bufw, swizzle)) {
            s_reach_memo = e;
            return e;
        }
        idx = (idx + 1u) & (s_reach_cap - 1u);
    }
    if (!create) return NULL;
    ReachEntry *e = &s_reach_table[idx];
    e->used = 1;
    e->addr = addr;
    e->fmt = fmt;
    e->w = w;
    e->h = h;
    e->bufw = bufw;
    e->swizzle = swizzle;
    e->ru = w; /* no entry meant "full"; the caller sets the first real reach */
    e->rv = h;
    s_reach_count++;
    s_reach_memo = e;
    return e;
}

static void reach_changed(void) {
    /* Keys of every cached slot for this texture are stale: re-validate all of them. */
    s_reach_gen++;
    if (!s_reach_gen) s_reach_gen = 1;
    s_flush_epoch++;
    if (!s_flush_epoch) s_flush_epoch = 1;
    cache_l1_reset();
}

static uint32_t reach_quantize(uint32_t reach, uint32_t unit, uint32_t size) {
    if (reach < 1u) reach = 1u;
    reach = ((reach + unit - 1u) / unit) * unit;
    return reach > size ? size : reach;
}

void sr_texrep_note_reach(const GeState *ge, uint32_t reach_u, uint32_t reach_v) {
    if (!g_sr_texrep_active || !ge) return;
    uint32_t w = (uint32_t)ge->tex_w, h = (uint32_t)ge->tex_h;
    uint32_t fmt = ge->tex_fmt & 15u;
    if (!w || !h || w > 512u || h > 512u || fmt > 10u) return;
    /* VRAM textures are skipped before hashing unless a pack opts in: no reach needed. */
    if (addr_is_vram(ge->tex_addr) && !s_allow_vram && !s_vram_allow) return;
    if (fmt >= 8u) {
        reach_u = reach_quantize(reach_u, 4u, w);
        reach_v = reach_quantize(reach_v, 4u, h);
    } else {
        uint32_t bits = ge_texture_bits_per_pixel(fmt);
        if (!bits) return;
        reach_u = reach_quantize(reach_u, 128u / bits, w);
        reach_v = reach_quantize(reach_v, 8u, h);
    }
    size_t before = s_reach_count;
    ReachEntry *e = reach_find(ge, 1);
    if (!e) return;
    if (s_reach_count != before) {
        /* First sight: the effective reach was the full size until now. */
        e->ru = reach_u;
        e->rv = reach_v;
        if (s_reach_log)
            fprintf(stderr, "texrep: reach new  addr=%08x fmt=%s %ux%u bufw=%u swz=%u -> %ux%u\n",
                    e->addr, sr_texrep_fmt_name(fmt), w, h, e->bufw, e->swizzle, e->ru, e->rv);
        if (reach_u != w || reach_v != h) reach_changed();
        return;
    }
    if (reach_u <= e->ru && reach_v <= e->rv) return;
    if (s_reach_log)
        fprintf(stderr, "texrep: reach grow addr=%08x fmt=%s %ux%u bufw=%u swz=%u %ux%u -> %ux%u\n",
                e->addr, sr_texrep_fmt_name(fmt), w, h, e->bufw, e->swizzle, e->ru, e->rv,
                reach_u > e->ru ? reach_u : e->ru, reach_v > e->rv ? reach_v : e->rv);
    if (reach_u > e->ru) e->ru = reach_u;
    if (reach_v > e->rv) e->rv = reach_v;
    s_stats.reach_growths++;
    reach_changed();
}

int sr_texrep_reach_is_full(const GeState *ge) {
    if (!g_sr_texrep_active || !ge) return 1;
    if (addr_is_vram(ge->tex_addr) && !s_allow_vram && !s_vram_allow) return 1; /* not tracked */
    ReachEntry *e = reach_find(ge, 0);
    return e && e->ru >= (uint32_t)ge->tex_w && e->rv >= (uint32_t)ge->tex_h;
}

uint32_t sr_texrep_reach_generation(void) {
    return s_reach_gen;
}

static int compute_key_impl(const GeState *ge, SrTexRepKey *out, int use_reach) {
    if (!ge || !out) return 0;
    memset(out, 0, sizeof(*out)); /* keys are compared with memcmp: zero the padding */
    uint32_t w = (uint32_t)ge->tex_w;
    uint32_t h = (uint32_t)ge->tex_h;
    uint32_t fmt = ge->tex_fmt & 15u;
    if (!w || !h || w > 512u || h > 512u || fmt > 10u) return 0;

    uint32_t kw = w, kh = h;
    if (use_reach && s_reach_cap) {
        const ReachEntry *re = reach_find(ge, 0);
        if (re) {
            kw = re->ru;
            kh = re->rv;
        }
    }

    uint32_t addr = ge->tex_addr;
    TexSpan span;
    if (!tex_span(ge, w, h, kw, kh, fmt, &span) || !tex_range_ok(addr, span.extent)) return 0;

    uint32_t swizzle = ge->tex_swizzle ? 1u : 0u;
    uint64_t clut_hash = 0;
    uint32_t orig_has_alpha = 1u;

    if (fmt == 0u) {
        orig_has_alpha = 0u;
    } else if (fmt >= 4u && fmt <= 7u) {
        uint32_t clut_psm = ge->clut_fmt & 3u;
        if (clut_psm == 0u) orig_has_alpha = 0u;
        uint32_t entry_bytes = (clut_psm == 3u) ? 4u : 2u;
        uint32_t clut_mask = (ge->clut_fmt >> 8) & 0xFFu;
        uint32_t clut_start = ((ge->clut_fmt >> 16) & 0x1Fu) << 4;
        uint32_t entry_count = (fmt == 4u) ? 16u : (fmt == 5u) ? 256u : (clut_mask + 1u);
        uint32_t max_entries = 2048u / entry_bytes;
        if (entry_count > max_entries) entry_count = max_entries;

        uint8_t clut_buf[8 + 2048];
        /* psm/shift/mask/start all change which colours a texel maps to. */
        write_le32(clut_buf + 0, ge->clut_fmt & 0x001FFFFFu);
        write_le32(clut_buf + 4, entry_count);
        for (uint32_t i = 0; i < entry_count; i++) {
            uint32_t off = ((clut_start + i) * entry_bytes) & 2047u;
            memcpy(clut_buf + 8 + i * entry_bytes, ge->clutram + off, entry_bytes);
        }
        clut_hash = (uint64_t)XXH3_64bits(clut_buf, 8u + (size_t)entry_count * entry_bytes);
        if (!clut_hash) clut_hash = 1u; /* 0 is reserved for the "any CLUT" wildcard */
    }

    sr_prepare_read(addr, span.extent);
    const uint8_t *texels = (const uint8_t *)SR_HOST(addr);
    uint8_t hdr[16];
    write_le32(hdr + 0, kw);
    write_le32(hdr + 4, kh);
    write_le32(hdr + 8, fmt);
    write_le32(hdr + 12, swizzle);

    XXH3_state_t st;
    XXH3_64bits_reset(&st);
    XXH3_64bits_update(&st, hdr, sizeof(hdr));
    if (span.row_bytes >= span.pitch) {
        XXH3_64bits_update(&st, texels, (size_t)span.extent);
    } else {
        for (uint32_t r = 0; r < span.rows; r++)
            XXH3_64bits_update(&st, texels + (size_t)r * span.pitch, span.row_bytes);
    }
    uint64_t tex_hash = (uint64_t)XXH3_64bits_digest(&st);

    out->tex_hash = tex_hash;
    out->clut_hash = clut_hash;
    out->width = kw;
    out->height = kh;
    out->fmt = fmt;
    out->swizzle = swizzle;
    out->orig_has_alpha = orig_has_alpha;
    out->src_width = w;
    out->src_height = h;

    if (addr_is_vram(addr)) {
        char kstr[80];
        sr_texrep_format_key(out, kstr, sizeof(kstr));
        if (!vram_key_allowed(kstr)) {
            s_stats.vram_skipped++;
            return 0;
        }
    }
    return 1;
}

int sr_texrep_compute_key(const GeState *ge, SrTexRepKey *out) {
    return compute_key_impl(ge, out, 1);
}

int sr_texrep_compute_full_key(const GeState *ge, SrTexRepKey *out) {
    return compute_key_impl(ge, out, 0);
}

/* ---- Two-level low-overhead cache --------------------------------------
 * A slot is trusted for the rest of its epoch. The epoch advances on every GE TEXFLUSH and at
 * every display-list start (sr_texrep_on_texflush), and a slot is marked dirty when a known
 * writer (GE block transfer, DMA, file read) touches its range. Revalidation in a new epoch
 * re-hashes the whole texture (XXH3, ~20 GB/s), so partial in-place updates are caught. */

#define TEXREP_L2_SIZE 4096u
#define TEXREP_L2_MASK (TEXREP_L2_SIZE - 1u)

typedef struct CacheSlot {
    uint8_t valid;
    uint8_t dirty;
    uint8_t skipped;
    uint8_t vram;
    uint32_t addr;
    uint32_t extent;
    uint32_t fmt;
    uint32_t w;
    uint32_t h;
    uint32_t stride;
    uint32_t swizzle;
    uint32_t clut_gen;
    uint32_t clut_fmt;
    uint32_t flush_epoch;
    SrTexRepKey key;
    const SrTexRepImage *image;
} CacheSlot;

static CacheSlot s_l2[TEXREP_L2_SIZE];
static CacheSlot *s_l1 = NULL;

static void cache_l1_reset(void) {
    s_l1 = NULL;
}

static uint32_t cache_slot_index(
    uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride,
    uint32_t swizzle, uint32_t clut_gen, uint32_t clut_fmt) {
    uint64_t x = addr ^ ((uint64_t)clut_gen << 29) ^
                 ((uint64_t)clut_fmt << 7) ^ ((uint64_t)w << 20) ^
                 ((uint64_t)h << 40) ^ ((uint64_t)stride << 50) ^
                 ((uint64_t)fmt << 3) ^ ((uint64_t)swizzle << 1);
    x *= 0x9e3779b97f4a7c15ull;
    return (uint32_t)((x ^ (x >> 32)) & TEXREP_L2_MASK);
}

static int slot_matches(
    const CacheSlot *s, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h,
    uint32_t stride, uint32_t swizzle, uint32_t clut_gen, uint32_t clut_fmt) {
    return s->valid && s->addr == addr && s->fmt == fmt && s->w == w && s->h == h &&
           s->stride == stride && s->swizzle == swizzle &&
           s->clut_gen == clut_gen && s->clut_fmt == clut_fmt;
}

static const SrTexRepImage *slot_hit(CacheSlot *slot, uint32_t present) {
    s_l1 = slot;
    if (s_dump_enabled && !slot->skipped) dump_note(&slot->key, SR_PHYS(slot->addr), present);
    if (slot->image) s_stats.replacements++;
    return slot->image;
}

/* Whether the pack could have a picture for the texture: a key names the format and the size,
 * either the sampled reach or (packs made before it) the declared size. */
static int pack_may_have(const GeState *ge, uint32_t fmt, uint32_t w, uint32_t h) {
    if (!s_pack_enabled || !s_pack_count) return 0;
    if (pack_has_dims(fmt, w, h)) return 1;
    const ReachEntry *re = reach_find(ge, 0);
    return re && (re->ru != w || re->rv != h) && pack_has_dims(fmt, re->ru, re->rv);
}

const SrTexRepImage *sr_texrep_resolve(const GeState *ge, uint32_t present) {
    if (!g_sr_texrep_active || !ge || !ge->tex_enable || ge->clear || !ge->tex_addr)
        return NULL;
    s_stats.lookups++;

    uint32_t addr = ge->tex_addr;
    uint32_t fmt = ge->tex_fmt & 15u;
    uint32_t w = (uint32_t)ge->tex_w;
    uint32_t h = (uint32_t)ge->tex_h;
    uint32_t stride = ge->tex_bufw;
    uint32_t swizzle = ge->tex_swizzle ? 1u : 0u;
    int indexed = fmt >= 4u && fmt <= 7u;
    uint32_t clut_gen = indexed ? ge->clut_gen : 0u;
    uint32_t clut_fmt = indexed ? ge->clut_fmt : 0u;

    /* L1: the last slot used, still valid in this epoch (no hashing at all). */
    CacheSlot *l1 = s_l1;
    if (l1 && !l1->dirty && l1->flush_epoch == s_flush_epoch &&
        slot_matches(l1, addr, fmt, w, h, stride, swizzle, clut_gen, clut_fmt)) {
        s_stats.fast_hits++;
        return slot_hit(l1, present);
    }

    if (!w || !h || w > 512u || h > 512u || fmt > 10u) return NULL;

    /* Render targets and other VRAM textures change every frame: skip them before hashing
     * unless the pack opted in (allow_vram / allow_vram_keys). */
    int vram = addr_is_vram(addr);
    if (vram && !s_allow_vram && !s_vram_allow) {
        s_stats.vram_skipped++;
        return NULL;
    }

    if (!s_dump_enabled && !pack_may_have(ge, fmt, w, h)) {
        s_stats.size_skipped++;
        return NULL;
    }

    CacheSlot *slot = &s_l2[cache_slot_index(
        addr, fmt, w, h, stride, swizzle, clut_gen, clut_fmt)];
    if (!slot->dirty && slot->flush_epoch == s_flush_epoch && !slot->vram &&
        slot_matches(slot, addr, fmt, w, h, stride, swizzle, clut_gen, clut_fmt)) {
        s_stats.fast_hits++;
        return slot_hit(slot, present);
    }

    /* Full XXH3 key (new epoch, dirty, new state, or opted-in VRAM). */
    s_stats.full_hashes++;
    SrTexRepKey key;
    int have_key = sr_texrep_compute_key(ge, &key);
    if (have_key && slot->valid && !slot->skipped &&
        slot_matches(slot, addr, fmt, w, h, stride, swizzle, clut_gen, clut_fmt) &&
        memcmp(&slot->key, &key, sizeof(key)) == 0) {
        /* Same contents as before: keep the resolved image, just re-arm the epoch. */
        slot->flush_epoch = s_flush_epoch;
        slot->dirty = 0;
        s_stats.revalidated++;
        return slot_hit(slot, present);
    }

    memset(slot, 0, sizeof(*slot));
    slot->valid = 1;
    slot->vram = (uint8_t)vram;
    slot->addr = addr;
    slot->fmt = fmt;
    slot->w = w;
    slot->h = h;
    slot->stride = stride;
    slot->swizzle = swizzle;
    slot->clut_gen = clut_gen;
    slot->clut_fmt = clut_fmt;
    slot->flush_epoch = s_flush_epoch;
    {
        TexSpan span;
        slot->extent = tex_span(ge, w, h, w, h, fmt, &span) ? span.extent : w * h * 4u;
    }
    if (!have_key) {
        slot->skipped = 1;
        s_l1 = slot;
        return NULL;
    }
    slot->key = key;
    if (s_pack_enabled && s_pack_count > 0) {
        slot->image = texrep_lookup(&slot->key);
        /* Packs made before reach-bounded keys name the declared size (and card maps give CLUT
         * aliases at it): fall back to the full-size key when the pack has that size at all. */
        if (!slot->image && (key.width != w || key.height != h) && pack_has_dims(fmt, w, h)) {
            SrTexRepKey full;
            if (sr_texrep_compute_full_key(ge, &full)) {
                slot->image = texrep_lookup(&full);
                if (slot->image) s_stats.legacy_hits++;
            }
        }
    }
    return slot_hit(slot, present);
}

void sr_texrep_on_texflush(void) {
    if (!g_sr_texrep_active) return;
    s_flush_epoch++;
    if (!s_flush_epoch) s_flush_epoch = 1;
    s_l1 = NULL;
}

void sr_texrep_invalidate_range(uint32_t addr, uint32_t bytes) {
    if (!g_sr_texrep_active || !bytes) return;
    uint32_t p0 = SR_PHYS(addr);
    uint64_t p1 = (uint64_t)p0 + bytes;
    for (uint32_t i = 0; i < TEXREP_L2_SIZE; i++) {
        CacheSlot *slot = &s_l2[i];
        if (!slot->valid || slot->dirty) continue;
        uint32_t s0 = SR_PHYS(slot->addr);
        uint64_t s1 = (uint64_t)s0 + slot->extent;
        if (s0 < p1 && p0 < s1) slot->dirty = 1;
    }
}

/* ---- Lifecycle & stats ------------------------------------------------- */

void sr_texrep_set_prefer_bc(int prefer_bc) {
    s_prefer_bc = prefer_bc ? 1 : 0;
}

void sr_texrep_note_bc_upload(void) {
    s_stats.bc_uploads++;
}

void sr_texrep_get_stats(SrTexRepStats *out) {
    if (!out) return;
    *out = s_stats;
}

static void texrep_free_all(void) {
    for (size_t i = 0; i < s_pack_cap; i++) {
        if (s_pack_table[i].used) {
            free(s_pack_table[i].image.rgba);
            free(s_pack_table[i].image.bc_data);
        }
    }
    free(s_pack_table);
    s_pack_table = NULL;
    s_pack_cap = 0;
    s_pack_count = 0;

    free(s_dump_table);
    s_dump_table = NULL;
    s_dump_cap = 0;
    s_dump_count = 0;

    VramAllowNode *n = s_vram_allow;
    while (n) {
        VramAllowNode *next = n->next;
        free(n);
        n = next;
    }
    s_vram_allow = NULL;

    free(s_reach_table);
    s_reach_table = NULL;
    s_reach_cap = 0;
    s_reach_count = 0;
    s_reach_memo = NULL;
    s_pack_dims_count = 0;
    s_pack_dims_overflow = 0;

    memset(s_l2, 0, sizeof(s_l2));
    s_l1 = NULL;
    memset(&s_stats, 0, sizeof(s_stats));
    s_dump_enabled = 0;
    s_pack_enabled = 0;
    s_allow_vram = 0;
    s_index_dirty = 0;
    s_dump_dir[0] = '\0';
    s_pack_dir[0] = '\0';
    g_sr_texrep_active = 0;
}

static void texrep_init_paths(const char *dump_dir, const char *pack_dir, int allow_vram) {
    texrep_free_all();
    s_allow_vram = allow_vram ? 1 : 0;
    s_flush_epoch = 1;

    if (dump_dir && dump_dir[0]) {
        snprintf(s_dump_dir, sizeof(s_dump_dir), "%s", dump_dir);
        if (mkdir_p(s_dump_dir)) {
            s_dump_enabled = 1;
            s_index_dirty = 1;
        } else {
            fprintf(stderr, "texrep: cannot create dump directory %s\n", s_dump_dir);
        }
    }
    if (pack_dir && pack_dir[0]) {
        snprintf(s_pack_dir, sizeof(s_pack_dir), "%s", pack_dir);
        s_pack_enabled = 1;
        scan_pack_dir(s_pack_dir);
        fprintf(stderr, "texrep: loaded pack index from %s (%zu entries)\n",
                s_pack_dir, s_pack_count);
    }
    g_sr_texrep_active = (s_dump_enabled || s_pack_enabled) ? 1 : 0;
    s_initialized = 1;
}

void sr_texrep_init(void) {
    if (s_initialized) return;
    const char *dump_dir = getenv("SR_TEXDUMP_DIR");
    const char *pack_dir = getenv("SR_TEXPACK_DIR");
    const char *av = getenv("SR_TEXREP_ALLOW_VRAM");
    int allow_vram = (av && av[0] && strcmp(av, "0") != 0) ? 1 : 0;
    const char *rl = getenv("SR_TEXREP_REACH_LOG");
    s_reach_log = (rl && rl[0] && strcmp(rl, "0") != 0) ? 1 : 0;
    texrep_init_paths(dump_dir, pack_dir, allow_vram);
}

void sr_texrep_shutdown(void) {
    sr_texrep_flush_index();
    texrep_free_all();
    s_initialized = 0;
}

int sr_texrep_register_file_for_test(const SrTexRepKey *key, const char *path) {
    if (!key || !path) return 0;
    s_pack_enabled = 1;
    g_sr_texrep_active = 1;
    pack_insert(key, 0, 1, path);
    return 1;
}

void sr_texrep_reset_for_test(void) {
    texrep_free_all();
    s_prefer_bc = 0;
    s_initialized = 0;
}

int sr_texrep_configure_for_test(const char *dump_dir, const char *pack_dir, int allow_vram) {
    texrep_init_paths(dump_dir, pack_dir, allow_vram);
    return g_sr_texrep_active;
}
