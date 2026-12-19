#include "post_chain.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void set_error(
    char *error, size_t error_size,
    const char *message, const char *detail) {
    if (!error || !error_size) return;
    if (detail && detail[0])
        snprintf(error, error_size, "%s: %s", message, detail);
    else
        snprintf(error, error_size, "%s", message);
}

static int text_equal_ci(const char *left, const char *right) {
    while (*left && *right) {
        if (tolower((unsigned char)*left) !=
            tolower((unsigned char)*right)) {
            return 0;
        }
        left++;
        right++;
    }
    return !*left && !*right;
}

static char *trim_span(char *text) {
    char *end;
    while (*text && isspace((unsigned char)*text)) text++;
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    return text;
}

static int valid_custom_name(const char *name) {
    size_t len = strlen(name);
    if (len == 0 || len >= SR_POST_NAME_MAX) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        int ok = (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') ||
                 c == '_' || c == '-';
        if (!ok) return 0;
    }
    return 1;
}

const char *sr_post_pass_kind_name(int kind) {
    switch (kind) {
        case SR_POST_PASS_SMAA: return "smaa";
        case SR_POST_PASS_CAS: return "cas";
        case SR_POST_PASS_BLOOM: return "bloom";
        case SR_POST_PASS_CRT: return "crt";
        case SR_POST_PASS_LCD: return "lcd";
        case SR_POST_PASS_CUSTOM: return "custom";
        default: return "unknown";
    }
}

int sr_post_parse_chain(
    const char *spec, int include_smaa, SrPostChainPlan *plan,
    char *error, size_t error_size) {
    char buffer[SR_POST_CHAIN_MAX];
    char *trimmed;
    char *cursor;
    int saw_smaa = 0;

    if (error && error_size) error[0] = '\0';
    if (!plan) {
        set_error(error, error_size, "invalid post chain plan", NULL);
        return 0;
    }

    memset(plan, 0, sizeof(*plan));
    plan->cas_sharpness = 0.50f;
    plan->bloom_threshold = 0.75f;
    plan->bloom_strength = 0.35f;
    plan->crt_strength = 0.50f;
    plan->lcd_strength = 0.50f;

    if (spec && spec[0]) {
        size_t len = strlen(spec);
        if (len >= sizeof(buffer)) {
            set_error(error, error_size, "post_chain is too long", NULL);
            return 0;
        }
        memcpy(buffer, spec, len + 1u);
        trimmed = trim_span(buffer);
    } else {
        trimmed = buffer;
        buffer[0] = '\0';
    }

    if (trimmed[0] &&
        !text_equal_ci(trimmed, "off") &&
        !text_equal_ci(trimmed, "none")) {
        cursor = trimmed;
        for (;;) {
            char *comma = strchr(cursor, ',');
            char *token;
            int has_more = (comma != NULL);
            SrPostPassSpec pass;

            if (comma) *comma = '\0';
            token = trim_span(cursor);
            if (!token[0]) {
                set_error(error, error_size, "empty pass in post_chain", spec);
                return 0;
            }
            if (text_equal_ci(token, "off") || text_equal_ci(token, "none")) {
                set_error(
                    error, error_size,
                    "off/none cannot be combined with other post passes", token);
                return 0;
            }
            if (plan->count >= SR_POST_MAX_PASSES) {
                set_error(
                    error, error_size,
                    "too many passes in post_chain (max 16)", token);
                return 0;
            }

            memset(&pass, 0, sizeof(pass));
            if (text_equal_ci(token, "smaa")) {
                if (saw_smaa) {
                    set_error(error, error_size, "duplicate smaa pass", token);
                    return 0;
                }
                saw_smaa = 1;
                pass.kind = SR_POST_PASS_SMAA;
                strcpy(pass.name, "smaa");
            } else if (text_equal_ci(token, "cas")) {
                pass.kind = SR_POST_PASS_CAS;
                strcpy(pass.name, "cas");
            } else if (text_equal_ci(token, "bloom")) {
                pass.kind = SR_POST_PASS_BLOOM;
                strcpy(pass.name, "bloom");
                plan->uses_bloom = 1;
            } else if (text_equal_ci(token, "crt")) {
                pass.kind = SR_POST_PASS_CRT;
                strcpy(pass.name, "crt");
            } else if (text_equal_ci(token, "lcd")) {
                pass.kind = SR_POST_PASS_LCD;
                strcpy(pass.name, "lcd");
            } else {
                if (!valid_custom_name(token)) {
                    set_error(
                        error, error_size,
                        "invalid custom post shader name", token);
                    return 0;
                }
                pass.kind = SR_POST_PASS_CUSTOM;
                strcpy(pass.name, token);
            }

            plan->passes[plan->count++] = pass;
            if (!has_more) break;
            cursor = comma + 1;
        }
    }

    if (include_smaa && !saw_smaa) {
        if (plan->count >= SR_POST_MAX_PASSES) {
            set_error(
                error, error_size,
                "too many passes in post_chain with anti_aliasing=smaa (max 16)",
                NULL);
            return 0;
        }
        memmove(
            &plan->passes[1], &plan->passes[0],
            plan->count * sizeof(plan->passes[0]));
        memset(&plan->passes[0], 0, sizeof(plan->passes[0]));
        plan->passes[0].kind = SR_POST_PASS_SMAA;
        strcpy(plan->passes[0].name, "smaa");
        plan->count++;
        saw_smaa = 1;
    }

    plan->uses_smaa = saw_smaa;
    for (size_t i = 0; i < plan->count; i++) {
        if (plan->passes[i].kind != SR_POST_PASS_SMAA) {
            plan->has_non_smaa = 1;
            break;
        }
    }
    return 1;
}

int sr_post_validate_chain_text(
    const char *spec, char *error, size_t error_size) {
    SrPostChainPlan plan;
    return sr_post_parse_chain(spec, 0, &plan, error, error_size);
}

int sr_post_validate_spirv(
    const uint8_t *bytes, size_t size,
    char *error, size_t error_size) {
    uint32_t magic;

    if (error && error_size) error[0] = '\0';
    if (!bytes) {
        set_error(error, error_size, "missing SPIR-V data", NULL);
        return 0;
    }
    if (size < 20u) {
        set_error(error, error_size, "SPIR-V binary is too small", NULL);
        return 0;
    }
    if (size > SR_POST_SPV_MAX_BYTES) {
        set_error(error, error_size, "SPIR-V binary is too large", NULL);
        return 0;
    }
    if ((size & 3u) != 0u) {
        set_error(error, error_size, "SPIR-V size is not 4-byte aligned", NULL);
        return 0;
    }
    magic = (uint32_t)bytes[0] |
            ((uint32_t)bytes[1] << 8) |
            ((uint32_t)bytes[2] << 16) |
            ((uint32_t)bytes[3] << 24);
    if (magic != 0x07230203u) {
        set_error(error, error_size, "invalid SPIR-V magic header", NULL);
        return 0;
    }
    return 1;
}
