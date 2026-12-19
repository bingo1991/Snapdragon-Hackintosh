/*
 * cpu_mem_bw_win_nocrt.c - Zero-CRT native ARM64 Windows PE memory bandwidth benchmark.
 * Exact same kernel logic & accounting as cpu_mem_bw.c (256 MiB per array, Read/Write/Copy/Triad).
 *
 * Cross-compile on Linux:
 *   llvm-dlltool -m arm64 -d kernel32.def -l kernel32.lib
 *   clang --target=aarch64-windows-msvc -O3 -ffreestanding -fno-builtin \
 *         -fno-stack-protector -mno-stack-arg-probe -c cpu_mem_bw_win_nocrt.c -o cpu_mem_bw_win.obj
 *   lld-link /entry:mainCRTStartup /subsystem:console /nodefaultlib \
 *            /out:cpu_mem_bw_win.exe cpu_mem_bw_win.obj kernel32.lib
 */
#include <stdint.h>
#include <stddef.h>

typedef void *HANDLE;
typedef uint32_t DWORD;
typedef int BOOL;
typedef void *LPVOID;
typedef uint64_t SIZE_T;

#define MEM_COMMIT  0x00001000u
#define MEM_RESERVE 0x00002000u
#define MEM_RELEASE 0x00008000u
#define PAGE_READWRITE 0x04u
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define INFINITE 0xFFFFFFFFu

__declspec(dllimport) LPVOID __stdcall VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect);
__declspec(dllimport) BOOL   __stdcall VirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD dwFreeType);
__declspec(dllimport) HANDLE __stdcall CreateThread(LPVOID lpSec, SIZE_T dwStack, DWORD (__stdcall *lpStart)(LPVOID), LPVOID lpParam, DWORD dwFlags, DWORD *lpTid);
__declspec(dllimport) DWORD  __stdcall WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds);
__declspec(dllimport) BOOL   __stdcall CloseHandle(HANDLE hObject);
__declspec(dllimport) BOOL   __stdcall QueryPerformanceCounter(int64_t *lpCount);
__declspec(dllimport) BOOL   __stdcall QueryPerformanceFrequency(int64_t *lpFreq);
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD nStdHandle);
__declspec(dllimport) BOOL   __stdcall WriteFile(HANDLE hFile, const void *lpBuf, DWORD nBytes, DWORD *lpWritten, LPVOID lpOverlapped);
__declspec(dllimport) void   __stdcall ExitProcess(DWORD uExitCode);
__declspec(dllimport) void   __stdcall Sleep(DWORD dwMilliseconds);

static HANDLE g_stdout;
static int64_t g_qpf;

static void puts_raw(const char *s)
{
    DWORD n = 0;
    while (s[n]) n++;
    DWORD w = 0;
    WriteFile(g_stdout, s, n, &w, NULL);
}

static void put_u64(uint64_t v)
{
    char buf[32];
    int i = 0;
    if (v == 0) { puts_raw("0"); return; }
    while (v) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    char out[32];
    for (int j = 0; j < i; ++j) out[j] = buf[i - 1 - j];
    out[i] = 0;
    puts_raw(out);
}

static void put_fixed2(double x)
{
    if (x < 0) { puts_raw("-"); x = -x; }
    uint64_t scaled = (uint64_t)(x * 100.0 + 0.5);
    uint64_t ip = scaled / 100ULL;
    uint64_t fp = scaled % 100ULL;
    put_u64(ip);
    puts_raw(".");
    char f[3] = { (char)('0' + (fp / 10)), (char)('0' + (fp % 10)), 0 };
    puts_raw(f);
}

static double now_sec(void)
{
    int64_t c = 0;
    QueryPerformanceCounter(&c);
    return (double)c / (double)g_qpf;
}

typedef enum {
    OP_READ = 0,
    OP_WRITE = 1,
    OP_COPY = 2,
    OP_TRIAD = 3
} op_t;

typedef struct {
    uint64_t *a;
    uint64_t *b;
    uint64_t *c;
    size_t start_idx;
    size_t end_idx;
    int iters;
    op_t op;
    uint64_t sink;
    volatile int32_t *bar_arrived;
    volatile int32_t *bar_gen;
    int32_t bar_total;
} worker_arg_t;

static void spin_barrier(volatile int32_t *arrived, volatile int32_t *gen, int32_t total)
{
    int32_t g = __atomic_load_n(gen, __ATOMIC_ACQUIRE);
    if (__atomic_add_fetch(arrived, 1, __ATOMIC_ACQ_REL) == total) {
        __atomic_store_n(arrived, 0, __ATOMIC_RELAXED);
        __atomic_store_n(gen, g + 1, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(gen, __ATOMIC_ACQUIRE) == g) {
            __asm__ volatile("yield" ::: "memory");
        }
    }
}

static void run_kernel(worker_arg_t *w)
{
    uint64_t *a = w->a;
    uint64_t *b = w->b;
    uint64_t *c = w->c;
    size_t s = w->start_idx;
    size_t e = w->end_idx & ~(size_t)7;
    uint64_t acc0 = 0, acc1 = 0, acc2 = 0, acc3 = 0;

    if (w->op == OP_READ) {
        for (int it = 0; it < w->iters; ++it) {
            for (size_t i = s; i < e; i += 8) {
                acc0 += a[i + 0] + a[i + 4];
                acc1 += a[i + 1] + a[i + 5];
                acc2 += a[i + 2] + a[i + 6];
                acc3 += a[i + 3] + a[i + 7];
            }
        }
        w->sink = acc0 + acc1 + acc2 + acc3;
    } else if (w->op == OP_WRITE) {
        for (int it = 0; it < w->iters; ++it) {
            uint64_t v = (uint64_t)it + 0x123456789abcdef0ULL;
            for (size_t i = s; i < e; i += 8) {
                a[i + 0] = v; a[i + 1] = v; a[i + 2] = v; a[i + 3] = v;
                a[i + 4] = v; a[i + 5] = v; a[i + 6] = v; a[i + 7] = v;
            }
        }
        w->sink = a[s];
    } else if (w->op == OP_COPY) {
        for (int it = 0; it < w->iters; ++it) {
            for (size_t i = s; i < e; i += 8) {
                a[i + 0] = b[i + 0]; a[i + 1] = b[i + 1];
                a[i + 2] = b[i + 2]; a[i + 3] = b[i + 3];
                a[i + 4] = b[i + 4]; a[i + 5] = b[i + 5];
                a[i + 6] = b[i + 6]; a[i + 7] = b[i + 7];
            }
        }
        w->sink = a[s];
    } else {
        const uint64_t k = 3ULL;
        for (int it = 0; it < w->iters; ++it) {
            for (size_t i = s; i < e; i += 8) {
                a[i + 0] = b[i + 0] + k * c[i + 0];
                a[i + 1] = b[i + 1] + k * c[i + 1];
                a[i + 2] = b[i + 2] + k * c[i + 2];
                a[i + 3] = b[i + 3] + k * c[i + 3];
                a[i + 4] = b[i + 4] + k * c[i + 4];
                a[i + 5] = b[i + 5] + k * c[i + 5];
                a[i + 6] = b[i + 6] + k * c[i + 6];
                a[i + 7] = b[i + 7] + k * c[i + 7];
            }
        }
        w->sink = a[s];
    }
}

static DWORD __stdcall worker_fn(LPVOID p)
{
    worker_arg_t *w = (worker_arg_t *)p;
    spin_barrier(w->bar_arrived, w->bar_gen, w->bar_total);
    run_kernel(w);
    spin_barrier(w->bar_arrived, w->bar_gen, w->bar_total);
    return 0;
}

static void sort_doubles(double *arr, int n)
{
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (arr[j] < arr[i]) {
                double t = arr[i]; arr[i] = arr[j]; arr[j] = t;
            }
        }
    }
}

static void bench_op(op_t op, const char *name, uint64_t *a, uint64_t *b, uint64_t *c,
                     size_t n_u64, int nthreads, int iters, int reps)
{
    double bytes_factor = (op == OP_READ || op == OP_WRITE) ? 1.0 :
                          (op == OP_COPY ? 2.0 : 3.0);
    double total_bytes = bytes_factor * (double)(n_u64 * sizeof(uint64_t)) * (double)iters;
    double samples[16];
    worker_arg_t args[32];
    HANDLE th[32];
    volatile int32_t bar_arrived = 0;
    volatile int32_t bar_gen = 0;
    volatile uint64_t anti_opt = 0;

    size_t chunk = (n_u64 / (size_t)nthreads) & ~(size_t)7;

    for (int r = -1; r < reps; ++r) {
        bar_arrived = 0;
        bar_gen = 0;
        for (int t = 1; t < nthreads; ++t) {
            args[t].a = a;
            args[t].b = b;
            args[t].c = c;
            args[t].start_idx = (size_t)t * chunk;
            args[t].end_idx = (t == nthreads - 1) ? (n_u64 & ~(size_t)7) : ((size_t)(t + 1) * chunk);
            args[t].iters = (r < 0) ? 1 : iters;
            args[t].op = op;
            args[t].sink = 0;
            args[t].bar_arrived = &bar_arrived;
            args[t].bar_gen = &bar_gen;
            args[t].bar_total = nthreads;
            th[t] = CreateThread(NULL, 0, worker_fn, &args[t], 0, NULL);
        }
        args[0].a = a;
        args[0].b = b;
        args[0].c = c;
        args[0].start_idx = 0;
        args[0].end_idx = (nthreads == 1) ? (n_u64 & ~(size_t)7) : chunk;
        args[0].iters = (r < 0) ? 1 : iters;
        args[0].op = op;
        args[0].sink = 0;
        args[0].bar_arrived = &bar_arrived;
        args[0].bar_gen = &bar_gen;
        args[0].bar_total = nthreads;

        spin_barrier(&bar_arrived, &bar_gen, nthreads);
        double t0 = now_sec();
        run_kernel(&args[0]);
        spin_barrier(&bar_arrived, &bar_gen, nthreads);
        double dt = now_sec() - t0;

        anti_opt ^= args[0].sink;
        for (int t = 1; t < nthreads; ++t) {
            WaitForSingleObject(th[t], INFINITE);
            CloseHandle(th[t]);
            anti_opt ^= args[t].sink;
        }
        if (r >= 0) {
            samples[r] = total_bytes / dt / 1e9;
        }
    }

    sort_doubles(samples, reps);
    puts_raw("  "); puts_raw(name); puts_raw(" ("); put_u64((uint64_t)nthreads); puts_raw("T): best = ");
    put_fixed2(samples[reps - 1]); puts_raw(" GB/s | med = ");
    put_fixed2(samples[reps / 2]); puts_raw(" GB/s | min = ");
    put_fixed2(samples[0]); puts_raw(" GB/s  (");
    put_fixed2(samples[reps - 1] * (1e9 / (1024.0 * 1024.0 * 1024.0)));
    puts_raw(" GiB/s best)\r\n");
    if (anti_opt == 0xdeadbeefcafebabeULL) puts_raw(".");
}

void mainCRTStartup(void)
{
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    QueryPerformanceFrequency(&g_qpf);

    const size_t mb = 256;
    const size_t bytes = mb * 1024ULL * 1024ULL;
    const size_t n_u64 = bytes / sizeof(uint64_t);

    uint64_t *a = (uint64_t *)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint64_t *b = (uint64_t *)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint64_t *c = (uint64_t *)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!a || !b || !c) {
        puts_raw("VirtualAlloc failed\r\n");
        ExitProcess(1);
    }

    for (size_t i = 0; i < n_u64; i += 512) {
        a[i] = i + 1;
        b[i] = i + 2;
        c[i] = i + 3;
    }

    puts_raw("cpu_mem_bw: OS=Windows11-ARM64 pagesize=4096 array=256 MiB (Triad=3x=768 MiB) iters=4 reps=5\r\n");
    const int tlist[4] = { 1, 4, 8, 12 };
    for (int i = 0; i < 4; ++i) {
        int t = tlist[i];
        puts_raw("=== "); put_u64((uint64_t)t); puts_raw(" thread(s) ===\r\n");
        bench_op(OP_READ,  "Read ", a, b, c, n_u64, t, 4, 5);
        bench_op(OP_WRITE, "Write", a, b, c, n_u64, t, 4, 5);
        bench_op(OP_COPY,  "Copy ", a, b, c, n_u64, t, 4, 5);
        bench_op(OP_TRIAD, "Triad", a, b, c, n_u64, t, 4, 5);
    }

    VirtualFree(a, 0, MEM_RELEASE);
    VirtualFree(b, 0, MEM_RELEASE);
    VirtualFree(c, 0, MEM_RELEASE);
    ExitProcess(0);
}
