/* Driver for differential traces and standalone recompiled-image boot.
 *
 * Differential mode seeds the entry state from a PPSSPP trace. Standalone mode maps a
 * pre-relocated image and creates the module_start thread with the state BOOT.BIN and the PSP
 * kernel would provide.
 *
 * Usage: driver <elf> <ref-trace> <out-trace>
 *        driver --image <image.bin> <base-hex> <entry-hex> <ref-trace> <out-trace>
 *        driver --boot <image.bin> <base-hex> <entry-hex> <out-trace>
 *
 * Any mode also takes --game <iso>, --data-dir <folder>, --log <file> and --fullscreen (see
 * take_player_options).
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "graphics_config.h"
#include "checkpoint.h"
#include "texrep.h"
#include "graphics_settings.h"
#include "input_config.h"
#include "input_settings.h"
#include "log_file.h"
#include "platform.h"
#include "recomp.h"
#include "save_host.h"
#include "settings_path.h"
#include "startup_check.h"
#include "pointer_input.h"
#include "ui_layout.h"
#include "widescreen.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include "macos_app.h"
#elif defined(__linux__)
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#endif

#ifndef SR_GAME_TITLE
#define SR_GAME_TITLE "PSP Recomp"
#endif
#ifndef SR_BOOT_ARG
#define SR_BOOT_ARG "modulename"
#endif
#ifndef SR_BOOT_NEXT_UID
#define SR_BOOT_NEXT_UID 0x11cu
#endif
#if defined(SR_CONFIG_BOOT_IMAGE) && \
    (!defined(SR_CONFIG_BOOT_BASE) || !defined(SR_CONFIG_BOOT_ENTRY))
#error SR_CONFIG_BOOT_IMAGE requires SR_CONFIG_BOOT_BASE and SR_CONFIG_BOOT_ENTRY
#endif

void sr_register_all(void);
#ifdef SR_MODULE_POLICY_INIT
void SR_MODULE_POLICY_INIT(void);
#endif

/* Last-resort crash reporter: a silent host fault (access violation etc.) otherwise kills
 * the process with nothing in the log. Maps a faulting address inside the guest arena back
 * to its guest address. */
#ifdef _WIN32
static LONG WINAPI sr_crash_filter(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    fprintf(stderr, "HOST CRASH: exception 0x%08lx at host %p\n",
            er->ExceptionCode, er->ExceptionAddress);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        const uint8_t *fa = (const uint8_t *)er->ExceptionInformation[1];
        fprintf(stderr, "  %s of host %p", er->ExceptionInformation[0] ? "write" : "read", fa);
        if (g_mem && fa >= g_mem - 0x04000000 && fa < g_mem + 0x04000000)
            fprintf(stderr, " (guest 0x%08x)", (uint32_t)(fa - g_mem) + 0x08000000u);
        fprintf(stderr, "\n");
    }
    fflush(stderr);
    sr_log_flush();
    return EXCEPTION_CONTINUE_SEARCH;   /* still crash (after reporting) */
}
#elif defined(__linux__) && !defined(__SANITIZE_ADDRESS__)
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SR_HAVE_ASAN 1
#endif
#endif
#ifndef SR_HAVE_ASAN
static void sr_write_str(const char *s) {
    if (!s) return;
    size_t n = strlen(s);
    (void)!write(STDERR_FILENO, s, n);
}

static void sr_write_hex(uintptr_t v) {
    static const char digits[] = "0123456789abcdef";
    char buf[2 + sizeof(uintptr_t) * 2 + 1];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = (int)(sizeof(uintptr_t) * 2) - 1; i >= 0; i--) {
        buf[2 + i] = digits[v & 0xfu];
        v >>= 4;
    }
    buf[2 + sizeof(uintptr_t) * 2] = '\0';
    sr_write_str(buf);
}

static void sr_crash_sigaction(int sig, siginfo_t *info, void *ctx) {
    const uint8_t *fa = info ? (const uint8_t *)info->si_addr : NULL;
    uintptr_t pc = 0;
#if defined(__x86_64__)
    if (ctx) {
        const ucontext_t *uc = (const ucontext_t *)ctx;
        pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    }
#elif defined(__aarch64__)
    if (ctx) {
        const ucontext_t *uc = (const ucontext_t *)ctx;
        pc = (uintptr_t)uc->uc_mcontext.pc;
    }
#else
    (void)ctx;
#endif
    sr_write_str("HOST CRASH: signal ");
    sr_write_hex((uintptr_t)sig);
    sr_write_str(" at host ");
    sr_write_hex(pc);
    sr_write_str("\n  fault addr ");
    sr_write_hex((uintptr_t)fa);
    if (g_mem && fa >= g_mem - 0x04000000 && fa < g_mem + 0x04000000) {
        sr_write_str(" (guest ");
        sr_write_hex((uintptr_t)((uint32_t)(fa - g_mem) + 0x08000000u));
        sr_write_str(")");
    }
    sr_write_str("\n");
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif
#endif

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

static uint8_t *read_file(const char *path, long *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc(n);
    if (fread(d, 1, n, f) != (size_t)n) { fprintf(stderr, "short read\n"); exit(2); }
    fclose(f);
    *out_len = n;
    return d;
}

static uint32_t load_elf(const uint8_t *elf) {
    if (memcmp(elf, "\x7f""ELF", 4) != 0) { fprintf(stderr, "not an ELF\n"); exit(2); }
    uint32_t e_entry = rd32(elf + 24);
    uint32_t e_phoff = rd32(elf + 28);
    uint16_t phentsize = rd16(elf + 42);
    uint16_t phnum = rd16(elf + 44);
    sr_mem_init();
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = elf + e_phoff + (uint32_t)i * phentsize;
        uint32_t p_type = rd32(ph + 0), p_off = rd32(ph + 4), p_vaddr = rd32(ph + 8);
        uint32_t p_filesz = rd32(ph + 16), p_memsz = rd32(ph + 20);
        if (p_type == 1 && p_filesz)  /* PT_LOAD */
            sr_load_segment(p_vaddr, elf + p_off, p_filesz);
        if (p_type == 1 && p_memsz)   /* BSS is part of the module's memory block */
            sr_note_loaded(p_vaddr, p_memsz);
    }
    return e_entry;
}

static int hexval(int c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Reads the reference trace's header: "# init" (register state at the first traced step: r, hi,
 * lo, f, fcr31, fpcond, v, vc) and any "# mem <addr> <hex bytes>" lines (guest memory the oracle's
 * kernel prepared, e.g. the start thread's stack and argp copy). Must run after the image is
 * loaded, since the memory lines are written into guest RAM. Stops at the first step line. */
static void seed_from_init(const char *trace_path, CpuState *s) {
    FILE *f = fopen(trace_path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", trace_path); exit(2); }
    static char buf[16384];
    int found = 0, mem_lines = 0;
    while (fgets(buf, sizeof(buf), f)) {
        if (buf[0] != '#')
            break;
        if (strncmp(buf, "# mem ", 6) == 0) {
            char *p = buf + 6;
            uint32_t addr = (uint32_t)strtoul(p, &p, 16);
            while (*p == ' ') p++;
            for (; hexval(p[0]) >= 0 && hexval(p[1]) >= 0; p += 2, addr++)
                sr_w8(addr, (uint8_t)(hexval(p[0]) * 16 + hexval(p[1])));
            mem_lines++;
            continue;
        }
        if (strncmp(buf, "# kernel next_uid=", 18) == 0) {
            sr_set_next_uid((uint32_t)strtoul(buf + 18, NULL, 16));
            continue;
        }
        if (strncmp(buf, "# ge next_list_id=", 18) == 0) {
            sr_ge_set_next_list_id((uint32_t)strtoul(buf + 18, NULL, 0));
            continue;
        }
        if (strncmp(buf, "# init", 6) != 0 || found)
            continue;
        found = 1;
        char *tok = strtok(buf + 6, " \t\r\n");
        while (tok) {
            char *eq = strchr(tok, '=');
            if (eq) {
                *eq = 0;
                uint32_t val = (uint32_t)strtoul(eq + 1, NULL, 16);
                if (tok[0] == 'r') s->r[atoi(tok + 1) & 31] = val;
                else if (tok[0] == 'f' && tok[1] >= '0' && tok[1] <= '9') s->fi[atoi(tok + 1) & 31] = val;
                else if (tok[0] == 'v' && tok[1] == 'c') s->vfpuCtrl[atoi(tok + 2) & 15] = val;
                else if (tok[0] == 'v' && tok[1] >= '0' && tok[1] <= '9') s->vi[atoi(tok + 1) & 127] = val;
                else if (strcmp(tok, "hi") == 0) s->hi = val;
                else if (strcmp(tok, "lo") == 0) s->lo = val;
                else if (strcmp(tok, "fcr31") == 0) s->fcr31 = val;
                else if (strcmp(tok, "fpcond") == 0) s->fpcond = val;
            }
            tok = strtok(NULL, " \t\r\n");
        }
    }
    fclose(f);
    if (!found) { fprintf(stderr, "no '# init' in %s\n", trace_path); exit(2); }
    if (mem_lines) fprintf(stderr, "seed: %d memory lines from %s\n", mem_lines, trace_path);
}

static void launch_error(const char *message) {
#ifdef _WIN32
    MessageBoxA(
        NULL, message, "Cannot Launch Game",
        MB_OK | MB_ICONERROR);
#elif defined(__APPLE__)
    sr_macos_show_error("Cannot Launch Game", message);
#else
    fprintf(stderr, "Cannot Launch Game: %s\n", message);
#endif
}

static int has_suffix(const char *text, const char *suffix) {
    size_t length = strlen(text), suffix_length = strlen(suffix);
    return length >= suffix_length &&
           _stricmp(text + length - suffix_length, suffix) == 0;
}

static void set_environment(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* Options for players and launchers, accepted anywhere on the command line and removed before
 * the positional modes below parse argv:
 *   --game <disc.iso>    the disc image (sets PSP_ISO)
 *   --data-dir <folder>  settings, saves and logs (sets SR_DATA_DIR)
 *   --log <file>         log file (default <data-dir>/logs/<exe>.log; SR_LOG=0 turns it off)
 *   --fullscreen         start full screen (sets SR_FULLSCREEN=1)
 *   --texdump <dir>      dump each unique texture once as PNG + index.tsv (SR_TEXDUMP_DIR)
 *   --texpack <dir>      hash-keyed texture replacement pack (SR_TEXPACK_DIR)
 *   --texrep-allow-vram  also key/replace VRAM-sourced textures (SR_TEXREP_ALLOW_VRAM=1)
 *   --post-chain <list>  comma-separated Vulkan post-processing passes (SR_POST_CHAIN)
 *   --post-shader-dir <d> directory searched first for custom post *.spv shaders (SR_POST_SHADER_DIR)
 *   --aspect <mode>      aspect ratio: native|16:9|16:10|21:9|4:3|stretch (SR_ASPECT_MODE)
 *   --ui-layout <path>   UI region anchor TOML (SR_UI_LAYOUT)
 *   --ui-scale <float>   UI scale multiplier 0.50..4.00 (SR_UI_SCALE)
 *   --ui-scale-mode <m>  UI scaling mode: auto|integer|sharp_bilinear (SR_UI_SCALE_MODE)
 *   --ui-layer <policy>  split UI layer: auto|on|off (SR_UI_LAYER)
 *   --mouse <file>       deterministic mouse script, see pointer_input.h
 *   --mouse-control <m>  mouse drives the game's cursors: on|off (SR_POINTER)
 *   --turn-speed <n>     enemy turns and unit actions at n times normal speed, 1 to 8 (SR_TURN_SPEED)
 *   --pace <factors>     shorten parts of an action 1 to 4 times: 3, or move=2,cutin=4,camera=2,wait=3 (SR_PACE)
 *   --overlay            open the Dear ImGui settings overlay on start (SR_OVERLAY_OPEN=1)
 *   --saves <command>    list, back up, restore, export or import saves instead of running the
 *                        game; everything after it belongs to the command (save_host.h)
 * Returns the new argc, or -1 after printing an error. */
static int take_player_options(
    int argc, char **argv, const char **log_path,
    int *headless, const char **renderer) {
    int kept = 1;
    for (int i = 1; i < argc; i++) {
        const char *name = argv[i];
        int takes_value = strcmp(name, "--game") == 0 ||
                          strcmp(name, "--data-dir") == 0 ||
                          strcmp(name, "--log") == 0 ||
                          strcmp(name, "--renderer") == 0 ||
                          strcmp(name, "--max-presents") == 0 ||
                          strcmp(name, "--pad") == 0 ||
                          strcmp(name, "--checkpoints") == 0 ||
                          strcmp(name, "--checkpoint-json") == 0 ||
                          strcmp(name, "--warp") == 0 ||
                          strcmp(name, "--seed") == 0 ||
                          strcmp(name, "--texdump") == 0 ||
                          strcmp(name, "--texpack") == 0 ||
                          strcmp(name, "--post-chain") == 0 ||
                          strcmp(name, "--post-shader-dir") == 0 ||
                          strcmp(name, "--aspect") == 0 ||
                          strcmp(name, "--ui-layout") == 0 ||
                          strcmp(name, "--ui-scale") == 0 ||
                          strcmp(name, "--ui-scale-mode") == 0 ||
                          strcmp(name, "--ui-layer") == 0 ||
                          strcmp(name, "--mouse") == 0 ||
                          strcmp(name, "--mouse-control") == 0 ||
                          strcmp(name, "--turn-speed") == 0 ||
                          strcmp(name, "--pace") == 0;
        if (takes_value) {
            const char *value = i + 1 < argc ? argv[i + 1] : NULL;
            if (!value || !value[0]) {
                fprintf(stderr, "%s needs a value\n", name);
                return -1;
            }
            i++;
            if (strcmp(name, "--game") == 0) {
                if (has_suffix(value, ".cso") || has_suffix(value, ".chd")) {
                    fprintf(stderr,
                            "%s: %s is compressed. Run setup with it once; setup converts it "
                            "to an ISO, and the launcher starts the game from that.\n",
                            SR_GAME_TITLE, value);
                    return -1;
                }
                set_environment("PSP_ISO", value);
            } else if (strcmp(name, "--data-dir") == 0) {
                set_environment("SR_DATA_DIR", value);
            } else if (strcmp(name, "--log") == 0) {
                *log_path = value;
            } else if (strcmp(name, "--renderer") == 0) {
                if (strcmp(value, "software") == 0 || strcmp(value, "sw") == 0) {
                    set_environment("SR_GPU", "sw");
                    if (renderer) *renderer = "sw";
                } else if (strcmp(value, "vulkan") == 0 || strcmp(value, "vk") == 0) {
                    set_environment("SR_GPU", "vk");
                    if (renderer) *renderer = "vk";
                } else {
                    fprintf(stderr, "invalid --renderer value '%s' (expected software|sw|vulkan|vk)\n", value);
                    return -1;
                }
            } else if (strcmp(name, "--max-presents") == 0) {
                set_environment("SR_EXIT_AFTER_PRESENT", value);
                if (!getenv("SR_FAST_FORWARD_PRESENT"))
                    set_environment("SR_FAST_FORWARD_PRESENT", value);
            } else if (strcmp(name, "--pad") == 0) {
                set_environment("SR_PADSCRIPT", value);
            } else if (strcmp(name, "--checkpoints") == 0) {
                set_environment("SR_CHECKPOINT_PRESENTS", value);
            } else if (strcmp(name, "--checkpoint-json") == 0) {
                set_environment("SR_CHECKPOINT_JSON", value);
            } else if (strcmp(name, "--warp") == 0) {
                set_environment("SR_WARP_STAGE", value);
            } else if (strcmp(name, "--seed") == 0) {
                set_environment("SR_SEED", value);
            } else if (strcmp(name, "--texdump") == 0) {
                set_environment("SR_TEXDUMP_DIR", value);
            } else if (strcmp(name, "--texpack") == 0) {
                set_environment("SR_TEXPACK_DIR", value);
            } else if (strcmp(name, "--post-chain") == 0) {
                set_environment("SR_POST_CHAIN", value);
            } else if (strcmp(name, "--post-shader-dir") == 0) {
                set_environment("SR_POST_SHADER_DIR", value);
            } else if (strcmp(name, "--aspect") == 0) {
                if (sr_graphics_aspect_from_name(value) < 0) {
                    fprintf(stderr,
                            "invalid --aspect value '%s' "
                            "(expected native|16:9|16:10|21:9|4:3|stretch)\n",
                            value);
                    return -1;
                }
                set_environment("SR_ASPECT_MODE", value);
            } else if (strcmp(name, "--ui-layout") == 0) {
                set_environment("SR_UI_LAYOUT", value);
            } else if (strcmp(name, "--ui-scale") == 0) {
                char *end = NULL;
                double parsed;
                errno = 0;
                parsed = strtod(value, &end);
                if (errno || !end || *end != '\0' || !isfinite(parsed) ||
                    parsed < (double)SR_GRAPHICS_UI_SCALE_MIN ||
                    parsed > (double)SR_GRAPHICS_UI_SCALE_MAX) {
                    fprintf(stderr,
                            "invalid --ui-scale value '%s' "
                            "(expected float from 0.50 to 4.00)\n",
                            value);
                    return -1;
                }
                set_environment("SR_UI_SCALE", value);
            } else if (strcmp(name, "--ui-scale-mode") == 0) {
                if (sr_graphics_ui_scale_mode_from_name(value) < 0) {
                    fprintf(stderr,
                            "invalid --ui-scale-mode value '%s' "
                            "(expected auto|integer|sharp_bilinear)\n",
                            value);
                    return -1;
                }
                set_environment("SR_UI_SCALE_MODE", value);
            } else if (strcmp(name, "--ui-layer") == 0) {
                if (sr_ui_layout_policy_from_name(value) < 0) {
                    fprintf(stderr,
                            "invalid --ui-layer value '%s' "
                            "(expected auto|on|off)\n",
                            value);
                    return -1;
                }
                set_environment("SR_UI_LAYER", value);
            } else if (strcmp(name, "--mouse") == 0) {
                char error[256];
                if (!sr_pointer_script_load(value, error, sizeof(error))) {
                    fprintf(stderr, "--mouse %s: %s\n", value, error);
                    return -1;
                }
            } else if (strcmp(name, "--mouse-control") == 0) {
                if (strcmp(value, "on") != 0 && strcmp(value, "off") != 0) {
                    fprintf(stderr, "invalid --mouse-control value '%s' (expected on|off)\n", value);
                    return -1;
                }
                set_environment("SR_POINTER", value[1] == 'n' ? "1" : "0");
            } else if (strcmp(name, "--turn-speed") == 0) {
                if (!sr_graphics_turn_speed_from_text(value)) {
                    fprintf(stderr, "invalid --turn-speed value '%s' (expected 1 to 8)\n", value);
                    return -1;
                }
                set_environment("SR_TURN_SPEED", value);
            } else if (strcmp(name, "--pace") == 0) {
                uint32_t pace[SR_PACE_COUNT] = {0};
                if (!sr_graphics_pace_from_text(value, pace)) {
                    fprintf(stderr, "invalid --pace value '%s' (expected 1 to 4, or move=2,cutin=4,"
                            "camera=2,wait=3)\n", value);
                    return -1;
                }
                set_environment("SR_PACE", value);
            }
            continue;
        }
        if (strcmp(name, "--texrep-allow-vram") == 0) {
            set_environment("SR_TEXREP_ALLOW_VRAM", "1");
            continue;
        }
        if (strcmp(name, "--saves") == 0)
            exit(sr_save_host_command(argc - i - 1, argv + i + 1));
        if (strcmp(name, "--fullscreen") == 0) {
            set_environment("SR_FULLSCREEN", "1");
            continue;
        }
        if (strcmp(name, "--overlay") == 0) {
            set_environment("SR_OVERLAY_OPEN", "1");
            continue;
        }
        if (strcmp(name, "--headless") == 0) {
            set_environment("SR_HEADLESS", "1");
            set_environment("SR_NO_DIALOGS", "1");
            if (!getenv("SR_NOAUDIO") && !getenv("SR_AUDIO_LOG"))
                set_environment("SR_NOAUDIO", "1");
            if (headless) *headless = 1;
            continue;
        }
        argv[kept++] = argv[i];
    }
    argv[kept] = NULL;
    return kept;
}

static void start_log(const char *requested) {
    char module[SR_PATH_MAX];
    char name[64] = "game";
    const char *path = requested;
    if (sr_executable_path(module, sizeof(module))) {
        const char *base = strrchr(module, '/');
        const char *back = strrchr(module, '\\');
        char *dot;
        if (back && (!base || back > base)) base = back;
        snprintf(name, sizeof(name), "%s", base ? base + 1 : module);
        dot = strrchr(name, '.');
        if (dot) *dot = 0;
    }
    if (!path) path = sr_log_default_path(name);
    if (path) sr_log_start(path);
}

int main(int argc, char **argv) {
    uint32_t entry;
    uint32_t boot_arglen = 0, boot_argp = 0;
    const char *ref_trace = NULL, *out;
    const char *log_path = NULL;
    int standalone = 0;
    int launch_from_config = 0;
    int configured_launch = 0;
    int iso_ready = 0;
    int headless = 0;
    const char *renderer = "sw";

#ifdef _WIN32
    SetUnhandledExceptionFilter(sr_crash_filter);
#elif defined(__APPLE__)
    sr_macos_prepare_runtime();
#elif defined(__linux__) && !defined(__SANITIZE_ADDRESS__) && !defined(SR_HAVE_ASAN)
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = sr_crash_sigaction;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
    }
#endif

    argc = take_player_options(argc, argv, &log_path, &headless, &renderer);
    if (argc < 0) return 2;
    sr_checkpoint_init();
    sr_texrep_init();
    sr_widescreen_init();
    sr_ui_layout_init();
    if (headless && strcmp(renderer, "vk") != 0 && !getenv("SDL_VIDEODRIVER")) {
        set_environment("SDL_VIDEODRIVER", "dummy");
    }

#ifdef __APPLE__
    if (argc == 1) {
        int result;
        if (!sr_graphics_config_init() || !sr_input_init()) return 2;
        result = sr_macos_ensure_iso(SR_GAME_TITLE);
        if (result <= 0) return result < 0 ? 2 : 0;
        iso_ready = 1;
        if (sr_graphics_config_first_run()) {
            result = sr_graphics_settings_show(
                SR_GAME_TITLE " Graphics");
            if (result <= 0) return result < 0 ? 2 : 0;
            result = sr_input_settings_show(
                SR_GAME_TITLE " Controller", 1);
            if (result < 0) return 2;
            if (result != SR_INPUT_SETTINGS_LAUNCH) return 0;
        }
        configured_launch = 1;
    }
#endif

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--configure-input") == 0) {
            int result;
            if (!sr_input_init()) return 2;
            result = sr_input_settings_show(
                SR_GAME_TITLE " Controller", 0);
            return result < 0 ? 2 : 0;
        }
        if (strcmp(argv[i], "--configure") == 0) {
            int result;
            if (!sr_graphics_config_init() || !sr_input_init()) return 2;
            result = sr_graphics_settings_show(
                SR_GAME_TITLE " Graphics");
            if (result <= 0) return result < 0 ? 2 : 0;
            result = sr_input_settings_show(
                SR_GAME_TITLE " Controller", 1);
            if (result < 0) return 2;
            if (result != SR_INPUT_SETTINGS_LAUNCH) return 0;
            configured_launch = 1;
#ifdef __APPLE__
            result = sr_macos_ensure_iso(SR_GAME_TITLE);
            if (result <= 0) return result < 0 ? 2 : 0;
            iso_ready = 1;
#endif
            break;
        }
    }

    if (headless && argc == 1) {
#ifdef SR_CONFIG_BOOT_IMAGE
        char image_path[MAX_PATH];
        char path_error[256];
        long len;
        uint8_t *img;
        const char *open_path = image_path;
        start_log(log_path);
        if (!sr_resource_path(
                SR_CONFIG_BOOT_IMAGE,
                image_path,
                sizeof(image_path),
                path_error,
                sizeof(path_error))) {
            FILE *probe = fopen(SR_CONFIG_BOOT_IMAGE, "rb");
            if (!probe) {
                fprintf(stderr, "headless: %s\n", path_error);
                launch_error(
                    "Cannot locate the game image in the application resources.");
                return 2;
            }
            fclose(probe);
            open_path = SR_CONFIG_BOOT_IMAGE;
        } else {
            FILE *probe = fopen(image_path, "rb");
            if (!probe) {
                probe = fopen(SR_CONFIG_BOOT_IMAGE, "rb");
                if (probe) {
                    fclose(probe);
                    open_path = SR_CONFIG_BOOT_IMAGE;
                }
            } else {
                fclose(probe);
            }
        }
        if (!sr_startup_validate()) return 2;
        img = read_file(open_path, &len);
        entry = SR_CONFIG_BOOT_ENTRY;
        out = "none";
        standalone = 1;
        launch_from_config = (strcmp(renderer, "vk") == 0);
        sr_mem_init();
        sr_load_segment(SR_CONFIG_BOOT_BASE, img, (uint32_t)len);
        goto have_image;
#else
        launch_error(
            "This build does not define a game image for headless launch.");
        return 2;
#endif
    }

    if (configured_launch) {
#ifdef SR_CONFIG_BOOT_IMAGE
            char image_path[MAX_PATH];
            char path_error[256];
            long len;
            uint8_t *img;
            start_log(log_path);
            if (!sr_resource_path(
                    SR_CONFIG_BOOT_IMAGE,
                    image_path,
                    sizeof(image_path),
                    path_error,
                    sizeof(path_error))) {
                fprintf(stderr, "launcher: %s\n", path_error);
                launch_error(
                    "Cannot locate the game image in the application resources.");
                return 2;
            }
            if (!iso_ready && !sr_startup_validate()) {
                launch_error(
                    "The supported game ISO could not be validated. "
                    "Choose it in the launcher or set PSP_ISO and try again.");
                return 2;
            }
            img = read_file(image_path, &len);
            entry = SR_CONFIG_BOOT_ENTRY;
            out = "none";
            standalone = 1;
            launch_from_config = 1;
            sr_mem_init();
            sr_load_segment(SR_CONFIG_BOOT_BASE, img, (uint32_t)len);
            goto have_image;
#else
            launch_error(
                "This build does not define a game image for the launcher.");
            return 2;
#endif
    }

    /* Normal runtime path: the generated image is already rebased and relocated by prxload.py. */
    if (argc >= 6 && strcmp(argv[1], "--boot") == 0) {
        start_log(log_path);
        if (!sr_startup_validate()) return 2;
        long len;
        uint8_t *img = read_file(argv[2], &len);
        uint32_t base = (uint32_t)strtoul(argv[3], NULL, 16);
        entry = (uint32_t)strtoul(argv[4], NULL, 16);
        out = argv[5];
        standalone = 1;
        sr_mem_init();
        sr_load_segment(base, img, (uint32_t)len);
        goto have_image;
    }

    /* Image mode: a pre-relocated flat image (e.g. a rebased PRX from tools/prxload.py) is
     * loaded at <base> and run from <entry>. Required for relocatable PRXs, which must be
     * rebased + relocated before they have concrete addresses.
     *   driver --image <image.bin> <base-hex> <entry-hex> <ref-trace> <out-trace>  */
    if (argc >= 7 && strcmp(argv[1], "--image") == 0) {
        long len;
        uint8_t *img = read_file(argv[2], &len);
        uint32_t base = (uint32_t)strtoul(argv[3], NULL, 16);
        entry = (uint32_t)strtoul(argv[4], NULL, 16);
        ref_trace = argv[5];
        out = argv[6];
        sr_mem_init();
        sr_load_segment(base, img, (uint32_t)len);
        goto have_image;
    }
    if (argc < 4) {
        fprintf(stderr, "usage: driver <elf> <ref-trace> <out-trace>\n"
                        "       driver --image <image.bin> <base-hex> <entry-hex> <ref-trace> <out-trace>\n"
                        "       driver --boot <image.bin> <base-hex> <entry-hex> <out-trace>\n"
                        "       driver --configure\n");
        return 2;
    }
    {
        long len;
        uint8_t *elf = read_file(argv[1], &len);
        entry = load_elf(elf);
    }
    ref_trace = argv[2];
    out = argv[3];
have_image:;

    CpuState s;
    memset(&s, 0, sizeof(s));
    s.vfpuCtrl[0] = 0xe4;  /* SPREFIX = identity */
    s.vfpuCtrl[1] = 0xe4;  /* TPREFIX = identity */
    s.vfpuCtrl[2] = 0;     /* DPREFIX = none */
    if (standalone) {
        static const char boot_arg[] = SR_BOOT_ARG;
        boot_arglen = (uint32_t)sizeof(boot_arg);
        boot_argp = 0x08800000u;  /* reserved usersystemlib range; copied before guest code runs */
        for (uint32_t i = 0; i < boot_arglen; i++) sr_w8(boot_argp + i, (uint8_t)boot_arg[i]);
        sr_set_next_uid(SR_BOOT_NEXT_UID);
#ifdef SR_INITIAL_GE_LIST_ID
        sr_ge_set_next_list_id(SR_INITIAL_GE_LIST_ID);
#endif
    } else {
#ifdef SR_INITIAL_GE_LIST_ID
        sr_ge_set_next_list_id(SR_INITIAL_GE_LIST_ID);
#endif
        seed_from_init(ref_trace, &s);
        boot_arglen = s.r[4];
        boot_argp = s.r[5];
    }
    s.pc = entry;

#ifdef SR_MODULE_POLICY_INIT
    SR_MODULE_POLICY_INIT();
#endif
    sr_register_all();
    /* "none" as the out path disables tracing -- much faster for HLE bring-up, where the goal
     * is to reach the next unimplemented import rather than diff a trace. */
    uint32_t trace_start = entry;
    for (int i = 1; i < argc; i++)
        if (strncmp(argv[i], "--trace-start=", 14) == 0)
            trace_start = (uint32_t)strtoul(argv[i] + 14, NULL, 16);
    if (strcmp(out, "none") != 0 &&
        sr_trace_open(out, "cgtest", trace_start) != 0) {
        fprintf(stderr, "cannot open out trace %s\n", out);
        return 2;
    }
    RecompFn fn = sr_lookup(entry);
    if (!fn) { fprintf(stderr, "no recompiled function at entry 0x%08x\n", entry); return 2; }

    int use_sched = standalone;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--sched") == 0) use_sched = 1;
#ifdef SR_BOOT_UID_GAP_ENTRY
    if (use_sched && entry == SR_BOOT_UID_GAP_ENTRY)
        sr_set_boot_uid_gap(SR_BOOT_UID_GAP_COUNT);
#endif
    if (launch_from_config) {
        if (!gui_init(SR_GAME_TITLE)) return 2;
        use_sched = 1;
    }
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--gui") == 0) {
        if (!gui_init(SR_GAME_TITLE)) return 2;
        use_sched = 1;
    }

    if (use_sched) {
        /* Run with the cooperative scheduler so the game's threads interleave (the boot busy-
         * waits on a sibling). sched_run uses s as the live register file for whichever thread
         * runs; it returns when no thread is runnable, or the process exits at an unimplemented
         * import inside a thread fiber. */
        sched_init(&s);
        sched_run(entry, boot_arglen, boot_argp, standalone);
    } else if (setjmp(g_hle_jmp) == 0) {
        fn(&s);
    }
    sr_trace_close();
    sr_texrep_flush_index();
    sr_checkpoint_write(0, 0);
    fprintf(stderr, "done (hit_hle=%d)\n", sr_hit_hle);
    return 0;
}
