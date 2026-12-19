#ifndef PSP_RECOMP_POST_CHAIN_H
#define PSP_RECOMP_POST_CHAIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SR_POST_MAX_PASSES 16
#define SR_POST_CHAIN_MAX 256
#define SR_POST_NAME_MAX 64
#define SR_POST_SPV_MAX_BYTES (4u * 1024u * 1024u)

enum SrPostPassKind {
    SR_POST_PASS_SMAA = 1,
    SR_POST_PASS_CAS,
    SR_POST_PASS_BLOOM,
    SR_POST_PASS_CRT,
    SR_POST_PASS_LCD,
    SR_POST_PASS_CUSTOM,
};

typedef struct SrPostPassSpec {
    int kind;
    char name[SR_POST_NAME_MAX];
} SrPostPassSpec;

typedef struct SrPostChainPlan {
    SrPostPassSpec passes[SR_POST_MAX_PASSES];
    size_t count;
    int uses_smaa;
    int has_non_smaa;
    int uses_bloom;
    float cas_sharpness;
    float bloom_threshold;
    float bloom_strength;
    float crt_strength;
    float lcd_strength;
} SrPostChainPlan;

int sr_post_parse_chain(
    const char *spec, int include_smaa, SrPostChainPlan *plan,
    char *error, size_t error_size);
int sr_post_validate_chain_text(
    const char *spec, char *error, size_t error_size);
int sr_post_validate_spirv(
    const uint8_t *bytes, size_t size,
    char *error, size_t error_size);
const char *sr_post_pass_kind_name(int kind);

#ifdef __cplusplus
}
#endif

#endif
