#include "post_chain.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_true(const char *name, int value) {
    if (!value) {
        fprintf(stderr, "FAIL: %s\n", name);
        failures++;
    }
}

static void check_u32(const char *name, uint32_t got, uint32_t expected) {
    if (got != expected) {
        fprintf(stderr, "FAIL: %s: got %u, expected %u\n", name, got, expected);
        failures++;
    }
}

int main(void) {
    SrPostChainPlan plan;
    char error[256];

    check_true("null spec", sr_post_parse_chain(NULL, 0, &plan, error, sizeof(error)));
    check_u32("null count", (uint32_t)plan.count, 0);
    check_u32("null uses_smaa", (uint32_t)plan.uses_smaa, 0);
    check_u32("null has_non_smaa", (uint32_t)plan.has_non_smaa, 0);

    check_true("off spec", sr_post_parse_chain("off", 0, &plan, error, sizeof(error)));
    check_u32("off count", (uint32_t)plan.count, 0);
    check_true("none spec", sr_post_parse_chain("NONE", 0, &plan, error, sizeof(error)));
    check_u32("none count", (uint32_t)plan.count, 0);

    check_true("off with include_smaa", sr_post_parse_chain("off", 1, &plan, error, sizeof(error)));
    check_u32("smaa-only count", (uint32_t)plan.count, 1);
    check_u32("smaa-only kind", (uint32_t)plan.passes[0].kind, SR_POST_PASS_SMAA);
    check_u32("smaa-only uses_smaa", (uint32_t)plan.uses_smaa, 1);
    check_u32("smaa-only has_non_smaa", (uint32_t)plan.has_non_smaa, 0);

    check_true(
        "multi-pass ci",
        sr_post_parse_chain(" Bloom , CAS , CrT , LcD , my_Custom-01 ", 1, &plan, error, sizeof(error)));
    check_u32("multi count", (uint32_t)plan.count, 6);
    check_u32("multi 0 smaa", (uint32_t)plan.passes[0].kind, SR_POST_PASS_SMAA);
    check_u32("multi 1 bloom", (uint32_t)plan.passes[1].kind, SR_POST_PASS_BLOOM);
    check_u32("multi 2 cas", (uint32_t)plan.passes[2].kind, SR_POST_PASS_CAS);
    check_u32("multi 3 crt", (uint32_t)plan.passes[3].kind, SR_POST_PASS_CRT);
    check_u32("multi 4 lcd", (uint32_t)plan.passes[4].kind, SR_POST_PASS_LCD);
    check_u32("multi 5 custom", (uint32_t)plan.passes[5].kind, SR_POST_PASS_CUSTOM);
    check_true("multi custom name preserved", strcmp(plan.passes[5].name, "my_Custom-01") == 0);
    check_u32("multi uses_bloom", (uint32_t)plan.uses_bloom, 1);
    check_u32("multi has_non_smaa", (uint32_t)plan.has_non_smaa, 1);

    check_true(
        "explicit smaa not duplicated",
        sr_post_parse_chain("cas,smaa,crt", 1, &plan, error, sizeof(error)));
    check_u32("explicit smaa count", (uint32_t)plan.count, 3);
    check_u32("explicit smaa pos", (uint32_t)plan.passes[1].kind, SR_POST_PASS_SMAA);

    check_true("reject duplicate smaa", !sr_post_parse_chain("smaa,cas,SMAA", 0, &plan, error, sizeof(error)));
    check_true("reject empty token", !sr_post_parse_chain("cas,,crt", 0, &plan, error, sizeof(error)));
    check_true("reject trailing comma", !sr_post_parse_chain("cas,", 0, &plan, error, sizeof(error)));
    check_true("reject leading comma", !sr_post_parse_chain(",cas", 0, &plan, error, sizeof(error)));
    check_true("reject off in list", !sr_post_parse_chain("cas,off", 0, &plan, error, sizeof(error)));
    check_true("reject path traversal", !sr_post_parse_chain("../x", 0, &plan, error, sizeof(error)));
    check_true("reject slash in name", !sr_post_parse_chain("a/b", 0, &plan, error, sizeof(error)));
    check_true("reject backslash in name", !sr_post_parse_chain("a\\b", 0, &plan, error, sizeof(error)));
    check_true("reject dot in name", !sr_post_parse_chain("a.spv", 0, &plan, error, sizeof(error)));

    {
        char too_many[256] = "cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas";
        check_true("reject 17 passes", !sr_post_parse_chain(too_many, 0, &plan, error, sizeof(error)));
        char exact_16[256] = "cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas,cas";
        check_true("accept 16 passes", sr_post_parse_chain(exact_16, 0, &plan, error, sizeof(error)));
        check_u32("exact 16 count", (uint32_t)plan.count, 16);
        check_true("reject 16 + auto smaa", !sr_post_parse_chain(exact_16, 1, &plan, error, sizeof(error)));
    }

    {
        uint8_t valid_spv[20] = {0x03, 0x02, 0x23, 0x07};
        uint8_t bad_magic[20] = {0x00, 0x00, 0x00, 0x00};
        check_true("valid spirv header", sr_post_validate_spirv(valid_spv, sizeof(valid_spv), error, sizeof(error)));
        check_true("reject null spirv", !sr_post_validate_spirv(NULL, 20, error, sizeof(error)));
        check_true("reject bad magic", !sr_post_validate_spirv(bad_magic, sizeof(bad_magic), error, sizeof(error)));
        check_true("reject too small", !sr_post_validate_spirv(valid_spv, 16, error, sizeof(error)));
        check_true("reject unaligned", !sr_post_validate_spirv(valid_spv, 22, error, sizeof(error)));
        check_true("reject too large", !sr_post_validate_spirv(valid_spv, SR_POST_SPV_MAX_BYTES + 4u, error, sizeof(error)));
    }

    if (failures) {
        fprintf(stderr, "post chain tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("post chain tests passed\n");
    return 0;
}
