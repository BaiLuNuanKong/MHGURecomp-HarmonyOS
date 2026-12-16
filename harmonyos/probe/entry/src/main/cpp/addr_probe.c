#define _GNU_SOURCE
#include "addr_probe.h"

#include <errno.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#include <unistd.h>

#define INFO(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "VkProbe", __VA_ARGS__)
#define ERROR(...) OH_LOG_Print(LOG_APP, LOG_ERROR, 0x0001, "VkProbe", __VA_ARGS__)

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define GUEST_SPACE_4G 0x100000000ull
#define BASE_64G       0x1000000000ull
#define BASE_1T        0x10000000000ull
#define COMMIT_CHUNK   0x10000ull
#define WT_BLOCK       0x4000ull
#define ALTSTACK_SIZE  (256u * 1024u)

#ifndef ESR_MAGIC
#define ESR_MAGIC 0x45535201u
#endif

struct probe_aarch64_ctx {
    uint32_t magic;
    uint32_t size;
};

struct probe_esr_context {
    struct probe_aarch64_ctx head;
    uint64_t esr;
};

enum {
    FAULT_MODE_NONE = 0,
    FAULT_MODE_LAZY_COMMIT = 1,
    FAULT_MODE_WRITE_TRACK = 2
};

static _Atomic uint64_t g_active_base;
static _Atomic int g_fault_expected;
static _Atomic int g_fault_mode;
static _Atomic int g_fault_seen;
static _Atomic int g_fault_sig;
static _Atomic uint64_t g_fault_addr;
static _Atomic int g_fault_esr_found;
static _Atomic int g_fault_wnr;
static _Atomic int g_fault_op_rc;
static _Atomic int g_fault_op_errno;

static bool g_probe_64g_ok;
static int g_probe_64g_errno;
static bool g_probe_1t_ok;
static int g_probe_1t_errno;

static struct sigaction g_prev_sigsegv;
static struct sigaction g_prev_sigbus;
static _Atomic int g_handler_installed;

static void parse_aarch64_esr(const ucontext_t *uc, int *found_out, int *wnr_out)
{
    *found_out = 0;
    *wnr_out = -1;
#if defined(__aarch64__)
    if (!uc) return;
    const uint8_t *p = (const uint8_t *)uc->uc_mcontext.__reserved;
    const uint8_t *end = p + sizeof(uc->uc_mcontext.__reserved);
    while (p + sizeof(struct probe_aarch64_ctx) <= end) {
        const struct probe_aarch64_ctx *hdr = (const struct probe_aarch64_ctx *)p;
        if (!hdr->magic || hdr->size < sizeof(*hdr) || p + hdr->size > end) break;
        if (hdr->magic == ESR_MAGIC && hdr->size >= sizeof(struct probe_esr_context)) {
            const struct probe_esr_context *esr = (const struct probe_esr_context *)p;
            *found_out = 1;
            *wnr_out = (int)((esr->esr >> 6) & 1u);
            return;
        }
        p += hdr->size;
    }
#else
    (void)uc;
#endif
}

static void fault_handler(int sig, siginfo_t *si, void *uc)
{
    int saved_errno = errno;
    uint64_t fa = (si && si->si_addr) ? (uint64_t)(uintptr_t)si->si_addr : 0;
    uint64_t base = atomic_load_explicit(&g_active_base, memory_order_acquire);

    if ((sig == SIGSEGV || sig == SIGBUS) && base != 0 &&
        fa >= base && fa < base + GUEST_SPACE_4G &&
        atomic_exchange_explicit(&g_fault_expected, 0, memory_order_acq_rel) == 1) {
        int mode = atomic_load_explicit(&g_fault_mode, memory_order_acquire);
        int esr_found = 0, wnr = -1;
        parse_aarch64_esr((const ucontext_t *)uc, &esr_found, &wnr);

        atomic_store_explicit(&g_fault_sig, sig, memory_order_relaxed);
        atomic_store_explicit(&g_fault_addr, fa, memory_order_relaxed);
        atomic_store_explicit(&g_fault_esr_found, esr_found, memory_order_relaxed);
        atomic_store_explicit(&g_fault_wnr, wnr, memory_order_relaxed);
        atomic_store_explicit(&g_fault_seen, 1, memory_order_release);

        if (mode == FAULT_MODE_LAZY_COMMIT) {
            uint64_t chunk = fa & ~(COMMIT_CHUNK - 1);
            void *p = mmap((void *)(uintptr_t)chunk, COMMIT_CHUNK, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
            if (p == (void *)(uintptr_t)chunk) {
                atomic_store_explicit(&g_fault_op_rc, 0, memory_order_release);
                atomic_store_explicit(&g_fault_op_errno, 0, memory_order_release);
                errno = saved_errno;
                return;
            }
            atomic_store_explicit(&g_fault_op_rc, -1, memory_order_release);
            atomic_store_explicit(&g_fault_op_errno, errno, memory_order_release);
        } else if (mode == FAULT_MODE_WRITE_TRACK) {
            uint64_t blk = fa & ~(WT_BLOCK - 1);
            if (mprotect((void *)(uintptr_t)blk, WT_BLOCK, PROT_READ | PROT_WRITE) == 0) {
                atomic_store_explicit(&g_fault_op_rc, 0, memory_order_release);
                atomic_store_explicit(&g_fault_op_errno, 0, memory_order_release);
                errno = saved_errno;
                return;
            }
            atomic_store_explicit(&g_fault_op_rc, -1, memory_order_release);
            atomic_store_explicit(&g_fault_op_errno, errno, memory_order_release);
        }
    }

    errno = saved_errno;
    const struct sigaction *prev = (sig == SIGSEGV) ? &g_prev_sigsegv : &g_prev_sigbus;
    if ((prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction && prev->sa_sigaction != fault_handler) {
        prev->sa_sigaction(sig, si, uc);
        return;
    }
    if (!(prev->sa_flags & SA_SIGINFO) && prev->sa_handler == SIG_IGN) {
        return;
    }
    if (!(prev->sa_flags & SA_SIGINFO) && prev->sa_handler &&
        prev->sa_handler != SIG_DFL) {
        prev->sa_handler(sig);
        return;
    }

    sigaction(sig, prev, NULL);
    raise(sig);
}

static void install_thread_altstack(const char *who)
{
    static __thread void *tls_altstack;
    if (tls_altstack) return;
    stack_t cur = {0};
    if (sigaltstack(NULL, &cur) == 0 && (cur.ss_flags & SS_ONSTACK)) return;
    void *p = mmap(NULL, ALTSTACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        ERROR("addr_probe %{public}s altstack mmap failed errno=%{public}d", who, errno);
        return;
    }
    stack_t ss = {.ss_sp = p, .ss_size = ALTSTACK_SIZE, .ss_flags = 0};
    if (sigaltstack(&ss, NULL) != 0) {
        ERROR("addr_probe %{public}s sigaltstack failed errno=%{public}d", who, errno);
        munmap(p, ALTSTACK_SIZE);
        return;
    }
    tls_altstack = p;
    INFO("addr_probe %{public}s altstack installed size=%{public}u", who, ALTSTACK_SIZE);
}

static void install_signal_handlers(bool is_ctor)
{
    struct sigaction sa = {0};
    sa.sa_sigaction = fault_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;

    struct sigaction prev_segv = {0}, prev_bus = {0};
    if (sigaction(SIGSEGV, &sa, &prev_segv) == 0) {
        if (is_ctor || prev_segv.sa_sigaction != fault_handler) {
            g_prev_sigsegv = prev_segv;
        }
    } else {
        ERROR("addr_probe sigaction(SIGSEGV) failed errno=%{public}d", errno);
    }
    if (sigaction(SIGBUS, &sa, &prev_bus) == 0) {
        if (is_ctor || prev_bus.sa_sigaction != fault_handler) {
            g_prev_sigbus = prev_bus;
        }
    } else {
        ERROR("addr_probe sigaction(SIGBUS) failed errno=%{public}d", errno);
    }
    atomic_store_explicit(&g_handler_installed, 1, memory_order_release);
}

static void log_proc_env_and_va(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    int max_map_count = -1, mmc_errno = 0;
    FILE *f = fopen("/proc/sys/vm/max_map_count", "r");
    if (f) {
        if (fscanf(f, "%d", &max_map_count) != 1) max_map_count = -1;
        fclose(f);
    } else {
        mmc_errno = errno;
    }

    uint64_t max_va = 0;
    int map_lines = 0;
    FILE *mf = fopen("/proc/self/maps", "r");
    if (mf) {
        char line[512];
        while (fgets(line, sizeof(line), mf)) {
            unsigned long long start = 0, end = 0;
            if (sscanf(line, "%llx-%llx", &start, &end) == 2) {
                ++map_lines;
                if ((uint64_t)end > max_va) max_va = (uint64_t)end;
            }
        }
        fclose(mf);
    }
    INFO("addr_probe env page_size=%{public}ld max_map_count=%{public}d (errno=%{public}d) maps_entries=%{public}d max_va=0x%{public}llx",
         pg, max_map_count, mmc_errno, map_lines, (unsigned long long)max_va);
}

static void log_map_conflicts(const char *label, uint64_t base, uint64_t size)
{
    FILE *mf = fopen("/proc/self/maps", "r");
    if (!mf) {
        ERROR("addr_probe %{public}s: cannot open /proc/self/maps errno=%{public}d", label, errno);
        return;
    }
    char line[512];
    int logged = 0;
    uint64_t hi = base + size;
    while (fgets(line, sizeof(line), mf)) {
        unsigned long long start = 0, end = 0;
        if (sscanf(line, "%llx-%llx", &start, &end) == 2) {
            if ((uint64_t)end > base && (uint64_t)start < hi) {
                line[strcspn(line, "\r\n")] = 0;
                ERROR("addr_probe %{public}s conflict: %{public}s", label, line);
                if (++logged >= 8) break;
            }
        }
    }
    if (!logged) {
        INFO("addr_probe %{public}s: no overlapping entries in /proc/self/maps", label);
    }
    fclose(mf);
}

static bool probe_reserve_once(const char *label, uint64_t base, int *err_out, bool keep)
{
    errno = 0;
    void *p = mmap((void *)(uintptr_t)base, GUEST_SPACE_4G, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
    int err = errno;
    if (p == (void *)(uintptr_t)base) {
        *err_out = 0;
        INFO("addr_probe reserve %{public}s base=0x%{public}llx ok (keep=%{public}d)",
             label, (unsigned long long)base, keep ? 1 : 0);
        if (!keep) munmap(p, GUEST_SPACE_4G);
        return true;
    }
    *err_out = err;
    ERROR("addr_probe reserve %{public}s base=0x%{public}llx failed ptr=%{public}p errno=%{public}d (%{public}s)",
          label, (unsigned long long)base, p, err, strerror(err));
    if (p != MAP_FAILED) munmap(p, GUEST_SPACE_4G);
    log_map_conflicts(label, base, GUEST_SPACE_4G);
    return false;
}

__attribute__((constructor(101))) static void addr_probe_ctor(void)
{
    log_proc_env_and_va();

    g_probe_64g_ok = probe_reserve_once("64G", BASE_64G, &g_probe_64g_errno, false);
    g_probe_1t_ok = probe_reserve_once("1T", BASE_1T, &g_probe_1t_errno, false);

    uint64_t chosen = 0;
    if (g_probe_64g_ok) {
        int err = 0;
        if (probe_reserve_once("64G-keep", BASE_64G, &err, true)) chosen = BASE_64G;
    } else if (g_probe_1t_ok) {
        int err = 0;
        if (probe_reserve_once("1T-keep", BASE_1T, &err, true)) chosen = BASE_1T;
    }
    atomic_store_explicit(&g_active_base, chosen, memory_order_release);

    install_thread_altstack("ctor");
    install_signal_handlers(true);
    INFO("addr_probe ctor done active_base=0x%{public}llx", (unsigned long long)chosen);
}

static void reset_fault_state(int mode)
{
    atomic_store_explicit(&g_fault_seen, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fault_sig, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fault_addr, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fault_esr_found, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fault_wnr, -1, memory_order_relaxed);
    atomic_store_explicit(&g_fault_op_rc, -1, memory_order_relaxed);
    atomic_store_explicit(&g_fault_op_errno, 0, memory_order_relaxed);
    atomic_store_explicit(&g_fault_mode, mode, memory_order_release);
    atomic_store_explicit(&g_fault_expected, 1, memory_order_release);
}

static bool test_lazy_read(uint64_t base, uint32_t offset)
{
    uint64_t target = base + offset;
    reset_fault_state(FAULT_MODE_LAZY_COMMIT);
    uint32_t val = *(volatile const uint32_t *)(uintptr_t)target;
    atomic_store_explicit(&g_fault_expected, 0, memory_order_release);

    int seen = atomic_load_explicit(&g_fault_seen, memory_order_acquire);
    int sig = atomic_load_explicit(&g_fault_sig, memory_order_relaxed);
    uint64_t fa = atomic_load_explicit(&g_fault_addr, memory_order_relaxed);
    int esr_found = atomic_load_explicit(&g_fault_esr_found, memory_order_relaxed);
    int wnr = atomic_load_explicit(&g_fault_wnr, memory_order_relaxed);
    int op_rc = atomic_load_explicit(&g_fault_op_rc, memory_order_acquire);

    bool ok = (seen == 1 && op_rc == 0 && val == 0 && fa == target && (!esr_found || wnr == 0));
    INFO("addr_probe lazy_read off=0x%{public}08x ok=%{public}d sig=%{public}d esr=%{public}d wnr=%{public}d val=0x%{public}x",
         offset, ok ? 1 : 0, sig, esr_found, wnr, val);
    return ok;
}

static bool test_lazy_write(uint64_t base, uint32_t offset, uint32_t sentinel)
{
    uint64_t target = base + offset;
    reset_fault_state(FAULT_MODE_LAZY_COMMIT);
    *(volatile uint32_t *)(uintptr_t)target = sentinel;
    atomic_store_explicit(&g_fault_expected, 0, memory_order_release);
    uint32_t readback = *(volatile const uint32_t *)(uintptr_t)target;

    int seen = atomic_load_explicit(&g_fault_seen, memory_order_acquire);
    int sig = atomic_load_explicit(&g_fault_sig, memory_order_relaxed);
    uint64_t fa = atomic_load_explicit(&g_fault_addr, memory_order_relaxed);
    int esr_found = atomic_load_explicit(&g_fault_esr_found, memory_order_relaxed);
    int wnr = atomic_load_explicit(&g_fault_wnr, memory_order_relaxed);
    int op_rc = atomic_load_explicit(&g_fault_op_rc, memory_order_acquire);

    bool ok = (seen == 1 && op_rc == 0 && readback == sentinel && fa == target && (!esr_found || wnr == 1));
    INFO("addr_probe lazy_write off=0x%{public}08x ok=%{public}d sig=%{public}d esr=%{public}d wnr=%{public}d readback=0x%{public}x",
         offset, ok ? 1 : 0, sig, esr_found, wnr, readback);
    return ok;
}

static bool test_write_tracking_16k(uint64_t base, uint32_t offset)
{
    uint64_t target = base + offset;
    uint64_t blk = target & ~(WT_BLOCK - 1);
    *(volatile uint32_t *)(uintptr_t)target = 0x11223344u;
    if (mprotect((void *)(uintptr_t)blk, WT_BLOCK, PROT_READ) != 0) {
        ERROR("addr_probe wt_16k mprotect(PROT_READ) failed errno=%{public}d", errno);
        return false;
    }

    const uint32_t sentinel = 0xA55AA55Au;
    reset_fault_state(FAULT_MODE_WRITE_TRACK);
    *(volatile uint32_t *)(uintptr_t)target = sentinel;
    atomic_store_explicit(&g_fault_expected, 0, memory_order_release);
    uint32_t readback = *(volatile const uint32_t *)(uintptr_t)target;

    int seen = atomic_load_explicit(&g_fault_seen, memory_order_acquire);
    int sig = atomic_load_explicit(&g_fault_sig, memory_order_relaxed);
    uint64_t fa = atomic_load_explicit(&g_fault_addr, memory_order_relaxed);
    int esr_found = atomic_load_explicit(&g_fault_esr_found, memory_order_relaxed);
    int wnr = atomic_load_explicit(&g_fault_wnr, memory_order_relaxed);
    int op_rc = atomic_load_explicit(&g_fault_op_rc, memory_order_acquire);

    bool ok = (seen == 1 && op_rc == 0 && readback == sentinel && fa == target && (!esr_found || wnr == 1));
    INFO("addr_probe wt_16k off=0x%{public}08x ok=%{public}d sig=%{public}d esr=%{public}d wnr=%{public}d readback=0x%{public}x",
         offset, ok ? 1 : 0, sig, esr_found, wnr, readback);
    return ok;
}

uint64_t addr_probe_active_base(void)
{
    return atomic_load_explicit(&g_active_base, memory_order_acquire);
}

void addr_probe_run_runtime_tests(void)
{
    install_thread_altstack("sdl_main");

    struct sigaction cur_segv = {0}, cur_bus = {0};
    bool ctor_sigsegv_intact = (sigaction(SIGSEGV, NULL, &cur_segv) == 0 &&
                                (cur_segv.sa_flags & SA_SIGINFO) &&
                                cur_segv.sa_sigaction == fault_handler);
    bool ctor_sigbus_intact = (sigaction(SIGBUS, NULL, &cur_bus) == 0 &&
                               (cur_bus.sa_flags & SA_SIGINFO) &&
                               cur_bus.sa_sigaction == fault_handler);
    INFO("addr_probe handler_check ctor_sigsegv_intact=%{public}d ctor_sigbus_intact=%{public}d",
         ctor_sigsegv_intact ? 1 : 0, ctor_sigbus_intact ? 1 : 0);
    if (!ctor_sigsegv_intact || !ctor_sigbus_intact) {
        INFO("addr_probe handler overwritten by runtime/SDL3, reinstalling with chaining");
        install_signal_handlers(false);
    }

    int uffd_rc = -1, uffd_errno = 0;
#ifdef __NR_userfaultfd
    errno = 0;
    uffd_rc = (int)syscall(__NR_userfaultfd, O_CLOEXEC | O_NONBLOCK);
    uffd_errno = (uffd_rc < 0) ? errno : 0;
    if (uffd_rc >= 0) close(uffd_rc);
#else
    uffd_errno = ENOSYS;
#endif
    INFO("addr_probe userfaultfd rc=%{public}d errno=%{public}d (%{public}s)",
         uffd_rc, uffd_errno, uffd_errno ? strerror(uffd_errno) : "ok");

    uint64_t base = addr_probe_active_base();
    bool r1 = false, r2 = false, w1 = false, w2 = false, w3 = false, wt = false;
    if (base != 0) {
        r1 = test_lazy_read(base, 0x00200000u);
        r2 = test_lazy_read(base, 0xA8000000u);
        w1 = test_lazy_write(base, 0x08000000u, 0xCAFEBABEu);
        w2 = test_lazy_write(base, 0xD0000000u, 0xDEADBEEFu);
        w3 = test_lazy_write(base, 0xFFFF0000u, 0x13572468u);
        wt = test_write_tracking_16k(base, 0x08000000u);
    } else {
        ERROR("addr_probe skipping lazy_commit/wt tests: no 4G window reserved");
    }

    bool all_ok = (base != 0 && r1 && r2 && w1 && w2 && w3 && wt);
    INFO("addr_probe summary base=0x%{public}llx 64g=%{public}d(%{public}d) 1t=%{public}d(%{public}d) "
         "intact=%{public}d/%{public}d lazy=%{public}d/%{public}d/%{public}d/%{public}d/%{public}d "
         "wt16k=%{public}d uffd=%{public}d(%{public}d) pass=%{public}d",
         (unsigned long long)base,
         g_probe_64g_ok ? 1 : 0, g_probe_64g_errno,
         g_probe_1t_ok ? 1 : 0, g_probe_1t_errno,
         ctor_sigsegv_intact ? 1 : 0, ctor_sigbus_intact ? 1 : 0,
         r1 ? 1 : 0, r2 ? 1 : 0, w1 ? 1 : 0, w2 ? 1 : 0, w3 ? 1 : 0,
         wt ? 1 : 0, uffd_rc, uffd_errno, all_ok ? 1 : 0);
}
