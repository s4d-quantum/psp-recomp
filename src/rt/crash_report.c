/* Last-resort crash notes: a host fault otherwise ends the process with nothing in the log.
 *
 * A fault address inside the guest's memory is given as the guest address. On Linux the notes
 * also have the call stack. Recompiled functions are named after their guest address, so the
 * names in it say where the game was. They come from the program's own symbol table; a stripped
 * program only gives offsets.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "crash_report.h"
#include "log_file.h"
#include "platform.h"
#include "recomp.h"

#include <stdio.h>
#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
#define SR_NO_CRASH_REPORT 1   /* the sanitizer has a better one */
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SR_NO_CRASH_REPORT 1
#endif
#endif

/* The guest address of a host address, or 0. */
static uint32_t guest_address(const void *host) {
    const uint8_t *address = (const uint8_t *)host;
    if (!g_mem || address < g_mem - 0x04000000 || address >= g_mem + 0x04000000) return 0;
    return (uint32_t)(address - g_mem) + 0x08000000u;
}

#ifdef _WIN32

static LONG WINAPI crash_filter(EXCEPTION_POINTERS *pointers) {
    EXCEPTION_RECORD *record = pointers->ExceptionRecord;
    fprintf(
        stderr, "HOST CRASH: exception 0x%08lx at host %p (program base %p), frame %u\n",
        record->ExceptionCode, record->ExceptionAddress, (void *)GetModuleHandleA(NULL),
        sr_present_count());
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2) {
        const void *address = (const void *)record->ExceptionInformation[1];
        uint32_t guest = guest_address(address);
        fprintf(stderr, "  %s of host %p", record->ExceptionInformation[0] ? "write" : "read",
                address);
        if (guest) fprintf(stderr, " (guest 0x%08x)", guest);
        fprintf(stderr, "\n");
    }
    fflush(stderr);
    sr_log_flush();
    return EXCEPTION_CONTINUE_SEARCH;   /* still crash (after reporting) */
}

void sr_crash_report_install(void) {
    SetUnhandledExceptionFilter(crash_filter);
}

#elif defined(__linux__) && !defined(SR_NO_CRASH_REPORT)

#include <elf.h>
#include <execinfo.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>

static uintptr_t s_base, s_end;      /* where the program is loaded */
static char s_program[SR_PATH_MAX];
static uint8_t s_stack[64 * 1024];   /* the handler's own: the fault may be a full stack */

static void put(const char *text) {
    (void)!write(STDERR_FILENO, text, strlen(text));
}

static void put_hex(uintptr_t value) {
    char text[2 + sizeof(value) * 2 + 1];
    size_t at = sizeof(text) - 1;
    text[at] = 0;
    do {
        text[--at] = "0123456789abcdef"[value & 15u];
        value >>= 4;
    } while (value);
    text[--at] = 'x';
    text[--at] = '0';
    put(text + at);
}

static void put_number(unsigned value) {
    char text[16];
    size_t at = sizeof(text) - 1;
    text[at] = 0;
    do {
        text[--at] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    put(text + at);
}

/* The program's file in memory, without malloc or stdio. */
typedef struct Image {
    const uint8_t *data;
    size_t size;
} Image;

static Image map_program(void) {
    Image image = {NULL, 0};
    struct stat info;
    int file = open(s_program, O_RDONLY | O_CLOEXEC);
    if (file < 0) return image;
    if (fstat(file, &info) == 0 && info.st_size > (off_t)sizeof(ElfW(Ehdr))) {
        void *data = mmap(NULL, (size_t)info.st_size, PROT_READ, MAP_PRIVATE, file, 0);
        if (data != MAP_FAILED) {
            image.data = (const uint8_t *)data;
            image.size = (size_t)info.st_size;
        }
    }
    close(file);
    return image;
}

static int in_image(const Image *image, uint64_t offset, uint64_t size) {
    return offset <= image->size && size <= image->size - offset;
}

/* The function that covers an offset from the load address. */
static const char *function_at(const Image *image, uintptr_t offset, uintptr_t *start) {
    const ElfW(Ehdr) *header = (const ElfW(Ehdr) *)image->data;
    if (!header || memcmp(header->e_ident, ELFMAG, SELFMAG) != 0 ||
        !in_image(image, header->e_shoff, (uint64_t)header->e_shnum * sizeof(ElfW(Shdr))))
        return NULL;
    const ElfW(Shdr) *sections = (const ElfW(Shdr) *)(image->data + header->e_shoff);
    for (int i = 0; i < header->e_shnum; i++) {
        const ElfW(Shdr) *table = &sections[i], *names;
        if (table->sh_type != SHT_SYMTAB || table->sh_link >= header->e_shnum) continue;
        names = &sections[table->sh_link];
        if (!in_image(image, table->sh_offset, table->sh_size) ||
            !in_image(image, names->sh_offset, names->sh_size) || !names->sh_size ||
            image->data[names->sh_offset + names->sh_size - 1])
            continue;
        const ElfW(Sym) *symbols = (const ElfW(Sym) *)(image->data + table->sh_offset);
        for (size_t n = 0; n < table->sh_size / sizeof(*symbols); n++) {
            if ((symbols[n].st_info & 15) != STT_FUNC || offset < symbols[n].st_value ||
                offset - symbols[n].st_value >= symbols[n].st_size ||
                symbols[n].st_name >= names->sh_size)
                continue;
            *start = symbols[n].st_value;
            return (const char *)image->data + names->sh_offset + symbols[n].st_name;
        }
    }
    return NULL;
}

static void put_place(const Image *image, uintptr_t address) {
    if (address < s_base || address >= s_end) {
        put_hex(address);
        put(" (outside the program)");
        return;
    }
    uintptr_t offset = address - s_base, start = 0;
    const char *name = function_at(image, offset, &start);
    put("program+");
    put_hex(offset);
    if (name) {
        put(" ");
        put(name);
        put("+");
        put_hex(offset - start);
    }
}

static const char *signal_name(int signal_number) {
    switch (signal_number) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    default: return "signal";
    }
}

static void crash_handler(int signal_number, siginfo_t *info, void *context) {
    static volatile sig_atomic_t running;
    void *frames[48];
    uintptr_t pc = 0;
    /* SA_RESETHAND gave this signal its default action back; a different one while the notes are
     * being written ends the program at once. */
    if (running++) _exit(128 + signal_number);
#if defined(__x86_64__)
    pc = (uintptr_t)((const ucontext_t *)context)->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    pc = (uintptr_t)((const ucontext_t *)context)->uc_mcontext.pc;
#else
    (void)context;
#endif
    put("HOST CRASH: ");
    put(signal_name(signal_number));
    put(" at host ");
    put_hex(pc);
    put(", frame ");
    put_number(sr_present_count());
    if (info && info->si_code > 0 && signal_number != SIGABRT) {   /* not sent by a program */
        uint32_t guest = guest_address(info->si_addr);
        put("\n  address ");
        put_hex((uintptr_t)info->si_addr);
        if (guest) {
            put(" (guest ");
            put_hex(guest);
            put(")");
        }
    }
    put("\n");
    sr_log_drain();   /* that much is safe whatever the rest does */

    const Image image = map_program();
    int count = backtrace(frames, (int)(sizeof(frames) / sizeof(frames[0])));
    int first = 0;
    for (int i = 0; i < count; i++)   /* leave out the handler itself */
        if ((uintptr_t)frames[i] == pc) first = i;
    for (int i = first; i < count; i++) {
        put("  ");
        put_place(&image, (uintptr_t)frames[i]);
        put("\n");
    }
    sr_log_drain();
    raise(signal_number);   /* delivered with the default action when this returns */
}

static int find_program(struct dl_phdr_info *info, size_t size, void *unused) {
    (void)size;
    (void)unused;
    s_base = info->dlpi_addr;   /* the first entry is the program */
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *part = &info->dlpi_phdr[i];
        if (part->p_type == PT_LOAD && s_base + part->p_vaddr + part->p_memsz > s_end)
            s_end = s_base + part->p_vaddr + part->p_memsz;
    }
    return 1;
}

void sr_crash_report_install(void) {
    static const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    struct sigaction action;
    stack_t stack;
    void *frame;
    dl_iterate_phdr(find_program, NULL);
    if (!sr_executable_path(s_program, sizeof(s_program))) s_program[0] = 0;
    (void)backtrace(&frame, 1);   /* its first call loads a library, too late in a handler */
    memset(&stack, 0, sizeof(stack));
    stack.ss_sp = s_stack;
    stack.ss_size = sizeof(s_stack);
    sigaltstack(&stack, NULL);
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = crash_handler;
    action.sa_flags = (int)(SA_SIGINFO | SA_ONSTACK | SA_RESETHAND);
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        sigaction(signals[i], &action, NULL);
}

#else

void sr_crash_report_install(void) {
    (void)guest_address;
}

#endif
