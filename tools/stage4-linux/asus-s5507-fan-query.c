// SPDX-License-Identifier: MIT
/*
 * Read the two ASUS Vivobook S 15 S5507 fan tachometers over the Hamoa EC.
 *
 * The ASUS ACPI DSDT routes I2C6 (QUP0 SE5, 0x00b94000) to EC address 0x76.
 * A fan speed query writes {0x22, fan_id}, has no STOP between messages, and
 * reads {byte_count=2, rpm_lsb, rpm_msb}.  This helper only performs that
 * read query; it never changes the EC fan mode or cooling curve.
 */

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define ASUS_EC_ADDRESS 0x76
#define ASUS_EC_FAN_QUERY 0x22
#define ASUS_EC_FAN_COUNT 2
#define ASUS_EC_REPLY_LEN 3

enum output_mode {
    OUTPUT_ALL,
    OUTPUT_FAN1,
    OUTPUT_FAN2,
    OUTPUT_JSON,
};

static int open_ec(void)
{
    static const char *const paths[] = {
        "/dev/asus-ec",
        "/dev/i2c-7",
    };
    int last_error = ENOENT;

    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        int fd = open(paths[i], O_RDWR | O_CLOEXEC);
        if (fd >= 0)
            return fd;
        last_error = errno;
    }

    errno = last_error;
    return -1;
}

static int query_fan(int fd, uint8_t fan_id, uint16_t *rpm)
{
    uint8_t request[2] = {ASUS_EC_FAN_QUERY, fan_id};
    uint8_t reply[ASUS_EC_REPLY_LEN] = {0};
    struct i2c_msg messages[2] = {
        {
            .addr = ASUS_EC_ADDRESS,
            .flags = 0,
            .len = sizeof(request),
            .buf = request,
        },
        {
            .addr = ASUS_EC_ADDRESS,
            .flags = I2C_M_RD,
            .len = sizeof(reply),
            .buf = reply,
        },
    };
    struct i2c_rdwr_ioctl_data transfer = {
        .msgs = messages,
        .nmsgs = 2,
    };

    if (ioctl(fd, I2C_RDWR, &transfer) != 2)
        return -1;
    if (reply[0] != 2u) {
        errno = EPROTO;
        return -1;
    }

    *rpm = (uint16_t)reply[1] | ((uint16_t)reply[2] << 8);
    return 0;
}

static void usage(FILE *stream)
{
    fputs("usage: asus-s5507-fan-query [--json] [all|1|2]\n", stream);
}

int main(int argc, char **argv)
{
    static const struct option options[] = {
        {"json", no_argument, NULL, 'j'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0},
    };
    enum output_mode mode = OUTPUT_ALL;
    int option;

    while ((option = getopt_long(argc, argv, "jh", options, NULL)) != -1) {
        switch (option) {
        case 'j':
            mode = OUTPUT_JSON;
            break;
        case 'h':
            usage(stdout);
            return 0;
        default:
            usage(stderr);
            return 2;
        }
    }

    if (optind < argc) {
        if (mode == OUTPUT_JSON) {
            usage(stderr);
            return 2;
        }
        if (strcmp(argv[optind], "all") == 0)
            mode = OUTPUT_ALL;
        else if (strcmp(argv[optind], "1") == 0)
            mode = OUTPUT_FAN1;
        else if (strcmp(argv[optind], "2") == 0)
            mode = OUTPUT_FAN2;
        else {
            usage(stderr);
            return 2;
        }
        if (optind + 1 != argc) {
            usage(stderr);
            return 2;
        }
    }

    int fd = open_ec();
    if (fd < 0) {
        if (mode == OUTPUT_JSON)
            puts("{\"fan1\":null,\"fan2\":null}");
        else
            puts(mode == OUTPUT_FAN1 || mode == OUTPUT_FAN2 ? "--" : "--/-- RPM");
        return 1;
    }

    uint16_t rpm[ASUS_EC_FAN_COUNT] = {0};
    int valid[ASUS_EC_FAN_COUNT] = {0};
    int failures = 0;

    for (unsigned i = 0; i < ASUS_EC_FAN_COUNT; i++) {
        if (query_fan(fd, (uint8_t)(i + 1u), &rpm[i]) == 0)
            valid[i] = 1;
        else
            failures++;
    }
    close(fd);

    if (mode == OUTPUT_FAN1) {
        if (valid[0])
            printf("%u RPM\n", rpm[0]);
        else
            puts("--");
        return valid[0] ? 0 : 1;
    }
    if (mode == OUTPUT_FAN2) {
        if (valid[1])
            printf("%u RPM\n", rpm[1]);
        else
            puts("--");
        return valid[1] ? 0 : 1;
    }
    if (mode == OUTPUT_JSON) {
        fputs("{\"fan1\":", stdout);
        if (valid[0])
            printf("%u", rpm[0]);
        else
            fputs("null", stdout);
        fputs(",\"fan2\":", stdout);
        if (valid[1])
            printf("%u", rpm[1]);
        else
            fputs("null", stdout);
        puts("}");
        return failures == ASUS_EC_FAN_COUNT ? 1 : 0;
    }

    if (valid[0])
        printf("%u", rpm[0]);
    else
        fputs("--", stdout);
    putchar('/');
    if (valid[1])
        printf("%u", rpm[1]);
    else
        fputs("--", stdout);
    puts(" RPM");
    return failures == ASUS_EC_FAN_COUNT ? 1 : 0;
}
