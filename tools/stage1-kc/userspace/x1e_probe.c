// Clean-room EL0 child verification binary (/probe.bin) for Snapdragon X Elite Stage 1.3.
#include "darwin_syscalls.h"

__attribute__((used)) static void probe_main(void) {
    int cons = sys_open("/dev/console", O_WRONLY, 0);
    if (cons < 0) {
        cons = 1;
    }

    fd_puts(cons, "[x1e-probe] EL0 child execve('/probe.bin') OK! pid=");
    fd_put_u64(cons, (uint64_t)sys_getpid());
    fd_puts(cons, " ppid=");
    fd_put_u64(cons, (uint64_t)sys_getppid());
    fd_puts(cons, " uid=");
    fd_put_u64(cons, (uint64_t)sys_getuid());

    int rnd_fd = sys_open("/dev/urandom", O_RDONLY, 0);
    if (rnd_fd >= 0) {
        uint64_t sample = 0;
        if (sys_read(rnd_fd, &sample, sizeof(sample)) == (ssize_t)sizeof(sample)) {
            fd_puts(cons, " urandom=");
            fd_put_hex64(cons, sample);
        }
        sys_close(rnd_fd);
    }
    fd_puts(cons, "\n");

    if (cons > 2) {
        sys_close(cons);
    }
    sys_exit(42);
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
    "    bl _probe_main\n"
    "    brk #0x1\n"
);
