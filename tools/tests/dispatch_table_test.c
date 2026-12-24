#include "recomp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t *g_mem;
uint8_t g_scratchpad[SR_SCRATCHPAD_SIZE];

static void first(CpuState *state) {
    state->r[2] = 1;
}

static void middle(CpuState *state) {
    state->r[2] = 2;
}

static void last(CpuState *state) {
    state->r[2] = 3;
}

static void interpreted(CpuState *state) {
    state->r[2] = 4;
}

static void replacement(CpuState *state) {
    state->r[2] = 5;
}

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "dispatch_table_test:%d: %s\n", __LINE__, #condition); \
            return 1; \
        } \
    } while (0)

/* A module of four words: a plain one, a call inside the module, and an address in two halves. */
static int movable_table(void) {
    enum { BASE = 0x09000000u };
    static const uint32_t words[] = {
        0x27bdffe0u, 0x0c000000u | (BASE & 0x0fffffffu) >> 2, 0x3c020900u, 0x24420010u,
    };
    static const uint8_t kinds[] = {0, 4, 5, 6};
    static uint32_t delta;
    static const SrCodeImage code = {BASE, 4, words, kinds, &delta};
    static const SrDispatchEntry entries[] = {{BASE, first}, {BASE + 8, middle}};
    static const SrDispatchTable table = {"movable", entries, 2, &code};
    static const SrCodeRange all[] = {{BASE, BASE + 4}, {BASE + 4, BASE + 16}};
    static const SrCodeRange outside[] = {{BASE + 12, BASE + 20}};
    const uint32_t bases[] = {BASE, BASE + 0x28a00u, BASE - 0x7f00u};

    for (int i = 0; i < 3; i++) {
        const uint32_t base = bases[i];
        uint32_t *memory = (uint32_t *)SR_HOST(base);
        const uint32_t before = sr_code_epoch;
        CHECK(sr_activate_dispatch_table_at(&table, base));
        CHECK(sr_dispatch_table_active(&table));
        CHECK(sr_code_epoch != before);
        CHECK(sr_lookup(base) == first && sr_lookup(base + 8) == middle);
        CHECK(sr_lookup(base + 4) == NULL);
        CHECK(i == 0 || sr_lookup(BASE) == NULL);
        CHECK(!sr_activate_dispatch_table_at(&table, base + 0x100u));  /* one copy at a time */
        CHECK(sr_lookup(base) == first);

        memory[0] = words[0];
        memory[1] = 0x0c000000u | (base & 0x0fffffffu) >> 2;
        memory[2] = 0x3c020000u | (base + 0x10u + 0x8000u) >> 16;
        memory[3] = 0x24420000u | ((base + 0x10u) & 0xffffu);
        CHECK(sr_code_matches(&code, all, 2));
        CHECK(!sr_code_matches(&code, outside, 1));
        const uint32_t changes[][2] = {
            {0, 0x27bdffe1u}, {1, memory[1] + 1}, {1, 0x08000000u}, {2, 0x3c030900u},
            {3, 0x8c420010u},
        };
        for (size_t j = 0; j < sizeof(changes) / sizeof(changes[0]); j++) {
            const uint32_t saved = memory[changes[j][0]];
            memory[changes[j][0]] = changes[j][1];
            CHECK(!sr_code_matches(&code, all, 2));
            memory[changes[j][0]] = saved;
        }

        const uint32_t epoch = sr_code_epoch;
        sr_code_range_changed(base - 0x40u, 0x40u);
        sr_code_range_changed(base + 16, 0x40u);
        CHECK(sr_code_epoch == epoch);
        sr_code_range_changed((base + 12) | 0x40000000u, 4);
        CHECK(sr_code_epoch == epoch + 1);

        /* Interpreting a function ends with the module. */
        sr_disable_native_function(first);
        CHECK(sr_lookup(base) == NULL);
        CHECK(strcmp(sr_interpreter_module(base), "movable") == 0);
        CHECK(sr_deactivate_dispatch_table(&table));
        CHECK(!sr_dispatch_table_active(&table));
    }
    CHECK(sr_activate_dispatch_table_at(&table, BASE));
    CHECK(sr_lookup(BASE) == first);
    CHECK(sr_deactivate_dispatch_table(&table));

    static const SrDispatchTable fixed = {"fixed", entries, 2, NULL};
    CHECK(!sr_activate_dispatch_table_at(&fixed, BASE));
    sr_code_epoch = UINT32_MAX;
    sr_code_changed();
    CHECK(sr_code_epoch == 1);
    return 0;
}

int main(void) {
    g_mem = calloc(0x02000000u, 1);
    CHECK(g_mem != NULL);
    if (movable_table()) return 1;

    static const SrDispatchEntry entries[] = {
        {0x08804000u, first},
        {0x08812000u, middle},
        {0x089ffffcu, last},
    };
    CpuState state;
    memset(&state, 0, sizeof(state));

    CHECK(sr_lookup(0x08804000u) == NULL);
    sr_set_dispatch_table(entries, 3);
    CHECK(sr_lookup(0x08803ffcu) == NULL);
    CHECK(sr_lookup(0x08804000u) == first);
    CHECK(sr_lookup(0x08812000u) == middle);
    CHECK(sr_lookup(0x089ffffcu) == last);
    CHECK(sr_lookup(0x08a00000u) == NULL);
    sr_lookup(0x08812000u)(&state);
    CHECK(state.r[2] == 2);

    static const SrDispatchEntry module_entries[] = {
        {0x09af5800u, middle},
        {0x09af6000u, last},
    };
    static const SrDispatchTable module_table = {
        "module",
        module_entries,
        2,
        NULL,
    };
    CHECK(sr_activate_dispatch_table(&module_table));
    CHECK(sr_activate_dispatch_table(&module_table));
    CHECK(sr_lookup(0x08804000u) == first);
    CHECK(sr_lookup(0x09af5800u) == middle);

    static const SrDispatchEntry collision_entries[] = {
        {0x08812000u, last},
    };
    static const SrDispatchTable collision_table = {
        "collision",
        collision_entries,
        1,
        NULL,
    };
    CHECK(!sr_activate_dispatch_table(&collision_table));
    CHECK(sr_lookup(0x08812000u) == middle);

    CHECK(sr_deactivate_dispatch_table(&module_table));
    CHECK(!sr_deactivate_dispatch_table(&module_table));
    CHECK(sr_lookup(0x09af5800u) == NULL);
    CHECK(sr_lookup(0x08804000u) == first);

    static const SrDispatchEntry overlay_a_entries[] = {
        {0x09b43c00u, first},
    };
    static const SrDispatchEntry overlay_b_entries[] = {
        {0x09b43c00u, last},
    };
    static const SrDispatchTable overlay_a = {
        "overlay-a",
        overlay_a_entries,
        1,
        NULL,
    };
    static const SrDispatchTable overlay_b = {
        "overlay-b",
        overlay_b_entries,
        1,
        NULL,
    };
    CHECK(sr_activate_dispatch_table(&overlay_a));
    CHECK(!sr_activate_dispatch_table(&overlay_b));
    CHECK(sr_lookup(0x09b43c00u) == first);
    CHECK(sr_deactivate_dispatch_table(&overlay_a));
    CHECK(sr_activate_dispatch_table(&overlay_b));
    CHECK(sr_lookup(0x09b43c00u) == last);
    CHECK(sr_deactivate_dispatch_table(&overlay_b));

    sr_set_dispatch_table(NULL, 0);
    CHECK(sr_lookup(0x08804000u) == NULL);

    static const SrDispatchEntry interpreted_entries[] = {
        {0x09b43c00u, interpreted},
    };
    static const SrDispatchEntry replacement_entries[] = {
        {0x09b43c00u, replacement},
    };
    static const SrDispatchTable interpreted_table = {
        "interpreted",
        interpreted_entries,
        1,
        NULL,
    };
    static const SrDispatchTable replacement_table = {
        "replacement",
        replacement_entries,
        1,
        NULL,
    };
    CHECK(sr_activate_dispatch_table(&interpreted_table));
    CHECK(sr_lookup(0x09b43c00u) == interpreted);
    CHECK(sr_interpreter_module(0x09b43c00u) == NULL);
    sr_disable_native_function(interpreted);
    sr_disable_native_function(interpreted);
    CHECK(sr_lookup(0x09b43c00u) == NULL);
    CHECK(
        strcmp(
            sr_interpreter_module(0x09b43c00u),
            "interpreted") == 0);
    CHECK(sr_deactivate_dispatch_table(&interpreted_table));
    CHECK(sr_activate_dispatch_table(&replacement_table));
    CHECK(sr_lookup(0x09b43c00u) == replacement);
    CHECK(sr_interpreter_module(0x09b43c00u) == NULL);
    CHECK(sr_deactivate_dispatch_table(&replacement_table));

    const uint32_t large_count = 42600;
    SrDispatchEntry *large = malloc(sizeof(*large) * large_count);
    CHECK(large != NULL);
    for (uint32_t i = 0; i < large_count; i++) {
        large[i].address = 0x08800000u + i * 8;
        large[i].function = first;
    }
    sr_set_dispatch_table(large, large_count);
    for (uint32_t i = 0; i < large_count; i++) {
        CHECK(sr_lookup(large[i].address) == first);
        CHECK(sr_lookup(large[i].address + 4) == NULL);
    }
    sr_set_dispatch_table(NULL, 0);
    free(large);

    puts("dispatch table tests passed");
    return 0;
}
