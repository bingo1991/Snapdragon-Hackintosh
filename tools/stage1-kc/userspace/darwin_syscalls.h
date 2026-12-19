// Clean-room freestanding Darwin ARM64/ARM64e EL0 syscall helpers for Stage 1.3 verification.
#pragma once

typedef unsigned char uint8_t;
typedef unsigned int uint32_t;
typedef int int32_t;
typedef unsigned long uint64_t;
typedef long int64_t;
typedef unsigned long size_t;
typedef long ssize_t;

enum {
    SYS_exit   = 1,
    SYS_fork   = 2,
    SYS_read   = 3,
    SYS_write  = 4,
    SYS_open   = 5,
    SYS_close  = 6,
    SYS_wait4  = 7,
    SYS_getpid = 20,
    SYS_getuid = 24,
    SYS_getppid = 39,
    SYS_execve = 59,
    SYS_select = 93,
    SYS_sysctl = 202,
};

enum {
    O_RDONLY = 0x0000,
    O_WRONLY = 0x0001,
    O_RDWR   = 0x0002,
};

enum {
    CTL_KERN = 1,
    CTL_HW   = 6,
    KERN_OSTYPE    = 1,
    KERN_OSRELEASE = 2,
    KERN_VERSION   = 4,
    HW_MACHINE     = 1,
    HW_MODEL       = 2,
    HW_NCPU        = 3,
    HW_PAGESIZE    = 7,
    HW_MEMSIZE     = 24,
};

struct darwin_timeval {
    int64_t tv_sec;
    int32_t tv_usec;
    int32_t pad_;
};

static inline int64_t darwin_syscall6(uint64_t num, uint64_t a0, uint64_t a1,
                                      uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5,
                                      int *err_out) {
    register uint64_t x16 __asm__("x16") = num;
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x5 __asm__("x5") = a5;
    uint64_t carry = 0;

    __asm__ volatile(
        "svc #0x80\n\t"
        "cset %[c], cs\n\t"
        : "+r"(x0), "+r"(x1), [c] "=r"(carry)
        : "r"(x16), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
        : "memory", "cc"
    );
    if (carry) {
        if (err_out) *err_out = (int)x0;
        return -1;
    }
    if (err_out) *err_out = 0;
    return (int64_t)x0;
}

__attribute__((noreturn)) static inline void sys_exit(int code) {
    int err = 0;
    (void)darwin_syscall6(SYS_exit, (uint64_t)code, 0, 0, 0, 0, 0, &err);
    for (;;) {
        __asm__ volatile("wfe");
    }
}

static inline int sys_fork(void) {
    register uint64_t x16 __asm__("x16") = SYS_fork;
    register uint64_t x0 __asm__("x0") = 0;
    register uint64_t x1 __asm__("x1") = 0;
    uint64_t carry = 0;

    __asm__ volatile(
        "svc #0x80\n\t"
        "cset %[c], cs\n\t"
        : "+r"(x0), "+r"(x1), [c] "=r"(carry)
        : "r"(x16)
        : "memory", "cc"
    );
    if (carry) {
        return -1;
    }
    // On Darwin, x1 == 1 in child process, x1 == 0 in parent process (x0 = child pid).
    if (x1 != 0) {
        return 0;
    }
    return (int)x0;
}

static inline int sys_open(const char *path, int flags, int mode) {
    return (int)darwin_syscall6(SYS_open, (uint64_t)path, (uint64_t)flags, (uint64_t)mode, 0, 0, 0, 0);
}

static inline int sys_close(int fd) {
    return (int)darwin_syscall6(SYS_close, (uint64_t)fd, 0, 0, 0, 0, 0, 0);
}

static inline ssize_t sys_read(int fd, void *buf, size_t len) {
    return (ssize_t)darwin_syscall6(SYS_read, (uint64_t)fd, (uint64_t)buf, (uint64_t)len, 0, 0, 0, 0);
}

static inline ssize_t sys_write(int fd, const void *buf, size_t len) {
    return (ssize_t)darwin_syscall6(SYS_write, (uint64_t)fd, (uint64_t)buf, (uint64_t)len, 0, 0, 0, 0);
}

static inline int sys_getpid(void) {
    return (int)darwin_syscall6(SYS_getpid, 0, 0, 0, 0, 0, 0, 0);
}

static inline int sys_getppid(void) {
    return (int)darwin_syscall6(SYS_getppid, 0, 0, 0, 0, 0, 0, 0);
}

static inline int sys_getuid(void) {
    return (int)darwin_syscall6(SYS_getuid, 0, 0, 0, 0, 0, 0, 0);
}

static inline int sys_execve(const char *path, char *const argv[], char *const envp[]) {
    int err = 0;
    int64_t rc = darwin_syscall6(SYS_execve, (uint64_t)path, (uint64_t)argv, (uint64_t)envp, 0, 0, 0, &err);
    return (rc < 0) ? -err : 0;
}

static inline int sys_wait4(int pid, int *status, int options) {
    return (int)darwin_syscall6(SYS_wait4, (uint64_t)(uint32_t)pid, (uint64_t)status, (uint64_t)options, 0, 0, 0, 0);
}

static inline int sys_sysctl(int *mib, uint32_t miblen, void *oldp, size_t *oldlenp) {
    return (int)darwin_syscall6(SYS_sysctl, (uint64_t)mib, (uint64_t)miblen,
                                (uint64_t)oldp, (uint64_t)oldlenp, 0, 0, 0);
}

static inline void sys_sleep_seconds(int64_t sec) {
    struct darwin_timeval tv = { .tv_sec = sec, .tv_usec = 0, .pad_ = 0 };
    (void)darwin_syscall6(SYS_select, 0, 0, 0, 0, (uint64_t)&tv, 0, 0);
}

static inline size_t x1e_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

static inline void fd_puts(int fd, const char *s) {
    (void)sys_write(fd, s, x1e_strlen(s));
}

static inline void fd_put_u64(int fd, uint64_t val) {
    char buf[24];
    int pos = 23;
    buf[pos] = '\0';
    if (val == 0) {
        buf[--pos] = '0';
    } else {
        while (val > 0 && pos > 0) {
            buf[--pos] = (char)('0' + (val % 10));
            val /= 10;
        }
    }
    fd_puts(fd, &buf[pos]);
}

static inline void fd_put_hex64(int fd, uint64_t val) {
    static const char hex[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; ++i) {
        buf[2 + i] = hex[(val >> ((15 - i) * 4)) & 0xFu];
    }
    buf[18] = '\0';
    fd_puts(fd, buf);
}
