// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * cpu_freq_probe.c: Measure effective ARM64 core clock frequency via a
 * serial-dependent ALU loop timed against CNTVCT_EL0 / CNTFRQ_EL0.
 *
 * Calibrate on Linux against /sys/devices/system/cpu/cpuN/cpufreq/scaling_cur_freq,
 * then run on bare-metal macOS (X1E80100) to observe real CPU clocks across QoS
 * tiers and cluster loads.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__linux__)
#include <sched.h>
#elif defined(__APPLE__)
#include <pthread/qos.h>
#endif

static inline uint64_t read_cntfrq(void)
{
    uint64_t val = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(val));
    return val;
}

static inline uint64_t read_cntvct(void)
{
    uint64_t val = 0;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(val) :: "memory");
    return val;
}

/* 64 serial-dependent ADD instructions per iteration (1 cycle/inst on Oryon). */
#define ADD8(x)  "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t" \
                 "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
#define ADD64(x) ADD8(x) ADD8(x) ADD8(x) ADD8(x) ADD8(x) ADD8(x) ADD8(x) ADD8(x)

__attribute__((noinline))
static uint64_t run_dep_adds(uint64_t iters)
{
    uint64_t v = 1;
    for (uint64_t i = 0; i < iters; i++) {
        __asm__ volatile(ADD64(v) : "+r"(v) :: "memory");
    }
    return v;
}

static sigjmp_buf g_pmu_jmp;
static void pmu_sigill_handler(int sig)
{
    (void)sig;
    siglongjmp(g_pmu_jmp, 1);
}

static void probe_pmu_el0(void)
{
    struct sigaction sa = {0}, old_ill = {0}, old_segv = {0};
    sa.sa_handler = pmu_sigill_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGILL, &sa, &old_ill);
    sigaction(SIGSEGV, &sa, &old_segv);

    if (sigsetjmp(g_pmu_jmp, 1) == 0) {
        uint64_t pmcr = 0, c1 = 0, c2 = 0;
        __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(c1));
        volatile uint64_t sink = run_dep_adds(10000);
        (void)sink;
        __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(c2));
        __asm__ volatile("mrs %0, pmcr_el0" : "=r"(pmcr));
        printf("PMU EL0: readable pmcr=0x%llx delta_cycles=%llu\n",
               (unsigned long long)pmcr, (unsigned long long)(c2 - c1));
    } else {
        printf("PMU EL0: trapped (SIGILL/SIGSEGV)\n");
    }

    sigaction(SIGILL, &old_ill, NULL);
    sigaction(SIGSEGV, &old_segv, NULL);
}

enum qos_mode {
    QOS_NONE = 0,
    QOS_INTERACTIVE,
    QOS_DEFAULT,
    QOS_BACKGROUND,
};

struct thread_arg {
    int tid;
    int pin_cpu;
    uint64_t iters;
    enum qos_mode qos;
    double cal_factor;
    double equiv_mhz;
    double elapsed_ms;
    uint64_t sink;
};

static pthread_mutex_t g_start_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_start_cv  = PTHREAD_COND_INITIALIZER;
static int g_ready_cnt = 0;
static int g_total_threads = 1;
static int g_go = 0;

static void sync_all_threads(void)
{
    pthread_mutex_lock(&g_start_mtx);
    g_ready_cnt++;
    if (g_ready_cnt >= g_total_threads) {
        g_go = 1;
        pthread_cond_broadcast(&g_start_cv);
    } else {
        while (!g_go)
            pthread_cond_wait(&g_start_cv, &g_start_mtx);
    }
    pthread_mutex_unlock(&g_start_mtx);
}

static void *worker_fn(void *argp)
{
    struct thread_arg *a = (struct thread_arg *)argp;

#if defined(__linux__)
    if (a->pin_cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(a->pin_cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) != 0) {
            fprintf(stderr, "sched_setaffinity(%d) failed: %s\n",
                    a->pin_cpu, strerror(errno));
        }
    }
#elif defined(__APPLE__)
    if (a->qos == QOS_INTERACTIVE) {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    } else if (a->qos == QOS_DEFAULT) {
        pthread_set_qos_class_self_np(QOS_CLASS_DEFAULT, 0);
    } else if (a->qos == QOS_BACKGROUND) {
        pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
    }
#endif

    /* Short warm-up so DVFS / scheduler settles onto the target core/cluster */
    a->sink = run_dep_adds(a->iters / 10 + 1);

    sync_all_threads();

    const uint64_t freq = read_cntfrq();
    const uint64_t t0 = read_cntvct();
    const uint64_t s = run_dep_adds(a->iters);
    const uint64_t t1 = read_cntvct();

    a->sink ^= s;
    const uint64_t dt_ticks = (t1 > t0) ? (t1 - t0) : 1;
    const double dt_sec = (double)dt_ticks / (double)freq;
    const double ops = (double)a->iters * 64.0;
    a->elapsed_ms = dt_sec * 1000.0;
    a->equiv_mhz = (ops / dt_sec) / 1e6 * a->cal_factor;
    return NULL;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "Usage: %s [--iters N] [--pin CPU] [--threads N] "
            "[--qos interactive|default|background] [--cal F] [--pmu]\n",
            argv0);
}

int main(int argc, char **argv)
{
    uint64_t iters = 3000000ULL; /* ~192M dep adds -> ~56-100 ms */
    int pin_cpu = -1;
    int threads = 1;
    enum qos_mode qos = QOS_NONE;
    double cal = 1.0;
    int do_pmu = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--pin") == 0 && i + 1 < argc) {
            pin_cpu = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) {
            threads = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--cal") == 0 && i + 1 < argc) {
            cal = atof(argv[++i]);
        } else if (strcmp(argv[i], "--pmu") == 0) {
            do_pmu = 1;
        } else if (strcmp(argv[i], "--qos") == 0 && i + 1 < argc) {
            const char *q = argv[++i];
            if (strcmp(q, "interactive") == 0) qos = QOS_INTERACTIVE;
            else if (strcmp(q, "default") == 0) qos = QOS_DEFAULT;
            else if (strcmp(q, "background") == 0) qos = QOS_BACKGROUND;
            else {
                usage(argv[0]);
                return 2;
            }
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (threads < 1 || threads > 64) {
        fprintf(stderr, "invalid --threads %d\n", threads);
        return 2;
    }

    printf("cntfrq=%llu Hz, iters=%llu (64 dep adds/iter), threads=%d, pin=%d, cal=%.6f\n",
           (unsigned long long)read_cntfrq(), (unsigned long long)iters,
           threads, pin_cpu, cal);

    if (do_pmu)
        probe_pmu_el0();

    g_ready_cnt = 0;
    g_total_threads = threads;
    g_go = 0;

    struct thread_arg args[64];
    pthread_t tids[64];
    for (int t = 0; t < threads; t++) {
        args[t].tid = t;
        args[t].pin_cpu = (threads == 1) ? pin_cpu : ((pin_cpu >= 0) ? t : -1);
        args[t].iters = iters;
        args[t].qos = qos;
        args[t].cal_factor = cal;
        args[t].equiv_mhz = 0.0;
        args[t].elapsed_ms = 0.0;
        args[t].sink = 0;
        if (pthread_create(&tids[t], NULL, worker_fn, &args[t]) != 0) {
            perror("pthread_create");
            return 1;
        }
    }

    double min_mhz = 1e9, max_mhz = 0.0, sum_mhz = 0.0;
    for (int t = 0; t < threads; t++) {
        pthread_join(tids[t], NULL);
        if (args[t].equiv_mhz < min_mhz) min_mhz = args[t].equiv_mhz;
        if (args[t].equiv_mhz > max_mhz) max_mhz = args[t].equiv_mhz;
        sum_mhz += args[t].equiv_mhz;
        printf("  thread[%02d] pin=%d: %.2f MHz (%.2f ms)\n",
               t, args[t].pin_cpu, args[t].equiv_mhz, args[t].elapsed_ms);
    }
    printf("SUMMARY: min=%.2f MHz avg=%.2f MHz max=%.2f MHz\n",
           min_mhz, sum_mhz / (double)threads, max_mhz);
    return 0;
}
