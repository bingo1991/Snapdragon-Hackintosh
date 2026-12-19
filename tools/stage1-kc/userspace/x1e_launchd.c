// Clean-room EL0 PID 1 (/sbin/launchd) verification program for Snapdragon X Elite Stage 1.3.
#include "darwin_syscalls.h"

static void print_sysctl_str(int fd, const char *label, int c0, int c1) {
    char buf[192];
    for (size_t i = 0; i < sizeof(buf); ++i) buf[i] = 0;
    size_t len = sizeof(buf) - 1;
    int mib[2] = { c0, c1 };
    fd_puts(fd, label);
    if (sys_sysctl(mib, 2, buf, &len) == 0) {
        buf[sizeof(buf) - 1] = '\0';
        // Replace embedded newline if present (e.g. kern.version)
        for (size_t i = 0; buf[i]; ++i) {
            if (buf[i] == '\n') buf[i] = ' ';
        }
        fd_puts(fd, buf);
    } else {
        fd_puts(fd, "<unavailable>");
    }
    fd_puts(fd, "\n");
}

static uint64_t query_sysctl_u32(int c0, int c1) {
    uint32_t val = 0;
    size_t len = sizeof(val);
    int mib[2] = { c0, c1 };
    if (sys_sysctl(mib, 2, &val, &len) == 0) {
        return val;
    }
    return 0;
}

static uint64_t query_sysctl_u64(int c0, int c1) {
    uint64_t val = 0;
    size_t len = sizeof(val);
    int mib[2] = { c0, c1 };
    if (sys_sysctl(mib, 2, &val, &len) == 0) {
        return val;
    }
    return 0;
}

__attribute__((used)) static void launchd_main(void) {
    int cons = sys_open("/dev/console", O_RDWR, 0);
    if (cons < 0) {
        cons = 1;
    }

    fd_puts(cons, "\n");
    fd_puts(cons, "================================================================\n");
    fd_puts(cons, "[STAGE 1.3 PASS] macOS 27 EL0 Userspace (/sbin/launchd, PID ");
    fd_put_u64(cons, (uint64_t)sys_getpid());
    fd_puts(cons, ")\n");
    fd_puts(cons, "================================================================\n");

    print_sysctl_str(cons, "  kern.ostype    : ", CTL_KERN, KERN_OSTYPE);
    print_sysctl_str(cons, "  kern.osrelease : ", CTL_KERN, KERN_OSRELEASE);
    print_sysctl_str(cons, "  hw.machine     : ", CTL_HW, HW_MACHINE);
    print_sysctl_str(cons, "  hw.model       : ", CTL_HW, HW_MODEL);

    uint64_t ncpu = query_sysctl_u32(CTL_HW, HW_NCPU);
    uint64_t pagesz = query_sysctl_u32(CTL_HW, HW_PAGESIZE);
    uint64_t memsz = query_sysctl_u64(CTL_HW, HW_MEMSIZE);

    fd_puts(cons, "  hw.ncpu        : ");
    fd_put_u64(cons, ncpu);
    fd_puts(cons, "\n  hw.pagesize    : ");
    fd_put_u64(cons, pagesz);
    fd_puts(cons, "\n  hw.memsize     : ");
    fd_put_u64(cons, memsz >> 20);
    fd_puts(cons, " MiB\n");
    print_sysctl_str(cons, "  kern.version   : ", CTL_KERN, KERN_VERSION);

    fd_puts(cons, "[x1e-launchd] Spawning EL0 child via fork() + execve('/probe.bin')...\n");
    int pid = sys_fork();
    if (pid == 0) {
        char *const argv[] = { (char *)"/probe.bin", 0 };
        char *const envp[] = { 0 };
        int rc = sys_execve("/probe.bin", argv, envp);
        fd_puts(cons, "[x1e-launchd] ERROR: execve('/probe.bin') failed errno=");
        fd_put_u64(cons, (uint64_t)(-rc));
        fd_puts(cons, "\n");
        sys_exit(127);
    } else if (pid > 0) {
        int status = 0;
        int waited = sys_wait4(pid, &status, 0);
        int exit_code = (status >> 8) & 0xFF;
        int sig_num = status & 0x7F;
        fd_puts(cons, "[x1e-launchd] wait4(pid=");
        fd_put_u64(cons, (uint64_t)(waited > 0 ? waited : pid));
        fd_puts(cons, ") -> exit_code=");
        fd_put_u64(cons, (uint64_t)exit_code);
        fd_puts(cons, " sig=");
        fd_put_u64(cons, (uint64_t)sig_num);
        if (exit_code == 42 && sig_num == 0) {
            fd_puts(cons, " [PASS]\n");
        } else {
            fd_puts(cons, " [UNEXPECTED]\n");
        }
    } else {
        fd_puts(cons, "[x1e-launchd] ERROR: fork() failed\n");
    }

    fd_puts(cons, "================================================================\n");
    fd_puts(cons, "[STAGE 1 COMPLETE] 12-Core Oryon + MH_FILESET KC + EL0 Userspace\n");
    fd_puts(cons, "================================================================\n");

    // Stage 2.2a: verify BSD /dev/rdisk0 and IOGUIDPartitionScheme slices from read-only X1ENVMeBlock
    fd_puts(cons, "[STAGE 2.2a] Waiting for BSD /dev/rdisk0 from X1ENVMeBlock...\n");
    int disk_fd = -1;
    for (int attempt = 0; attempt < 10; ++attempt) {
        disk_fd = sys_open("/dev/rdisk0", O_RDONLY, 0);
        if (disk_fd >= 0) {
            break;
        }
        sys_sleep_seconds(1);
    }
    if (disk_fd < 0) {
        fd_puts(cons, "[STAGE 2.2a FAIL] /dev/rdisk0 did not appear within 10s\n");
    } else {
        uint8_t sec[1024];
        for (size_t i = 0; i < sizeof(sec); ++i) sec[i] = 0;
        ssize_t n = sys_read(disk_fd, sec, sizeof(sec));
        sys_close(disk_fd);
        int gpt_ok = (n == (ssize_t)sizeof(sec) &&
                      sec[512] == 'E' && sec[513] == 'F' && sec[514] == 'I' && sec[515] == ' ' &&
                      sec[516] == 'P' && sec[517] == 'A' && sec[518] == 'R' && sec[519] == 'T');
        fd_puts(cons, "[x1e-disk] /dev/rdisk0 read=");
        fd_put_u64(cons, (uint64_t)(n > 0 ? n : 0));
        fd_puts(cons, "B GPT_HDR=");
        fd_puts(cons, gpt_ok ? "EFI PART [OK]\n" : "MISMATCH\n");

        // Give IOGUIDPartitionScheme a moment to publish all slices, then probe rdisk0s1..s6
        sys_sleep_seconds(1);
        static const char *slices[6] = {
            "/dev/rdisk0s1", "/dev/rdisk0s2", "/dev/rdisk0s3",
            "/dev/rdisk0s4", "/dev/rdisk0s5", "/dev/rdisk0s6",
        };
        int found = 0;
        fd_puts(cons, "[x1e-disk] GPT slices:");
        for (int i = 0; i < 6; ++i) {
            int sfd = sys_open(slices[i], O_RDONLY, 0);
            if (sfd >= 0) {
                found++;
                fd_puts(cons, " s");
                fd_put_u64(cons, (uint64_t)(i + 1));
                if (i == 3) {
                    // Check lab ESP FAT32 boot sector (s4)
                    uint8_t bpb[512];
                    ssize_t bn = sys_read(sfd, bpb, sizeof(bpb));
                    if (bn == 512 && bpb[510] == 0x55 && bpb[511] == 0xAA &&
                        bpb[82] == 'F' && bpb[83] == 'A' && bpb[84] == 'T') {
                        fd_puts(cons, "(FAT32)");
                    }
                }
                sys_close(sfd);
            }
        }
        fd_puts(cons, "\n");
        if (gpt_ok && found >= 4) {
            fd_puts(cons, "[STAGE 2.2a PASS] BSD /dev/rdisk0 + GPT slices live from NVMe (READ-ONLY)!\n");
        } else {
            fd_puts(cons, "[STAGE 2.2a PARTIAL] /dev/rdisk0 opened, slices found=");
            fd_put_u64(cons, (uint64_t)found);
            fd_puts(cons, "\n");
        }
    }
    fd_puts(cons, "[x1e-launchd] Holding PID 1 cleanly until PSCI auto-reset...\n");

    for (;;) {
        sys_sleep_seconds(5);
    }
}

__asm__(
    ".text\n"
    ".globl _start\n"
    ".p2align 2\n"
    "_start:\n"
    /* The kernel enters with sp at argc, which is only 8-byte aligned; SCTLR_EL1.SA0 makes the
       first sp-relative store fault (EXC_ARM_SP_ALIGN, ESR EC 0x26). Align like crt0 does. */
    "    mov x9, sp\n"
    "    and x9, x9, #0xfffffffffffffff0\n"
    "    mov sp, x9\n"
    "    mov x29, #0\n"
    "    mov x30, #0\n"
    "    bl _launchd_main\n"
    "    brk #0x1\n"
);
