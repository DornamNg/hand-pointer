// Sets one V4L2 control and reads it back. Used to answer "can we lock the
// exposure?" with the device rather than with the datasheet.
//
// Build: aarch64-linux-android26-clang -O2 -o uvc-set uvc-set.c
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        printf("usage: uvc-set <device> <ctrl-id-or-name> [value]\n");
        return 2;
    }
    int fd = open(argv[1], O_RDWR);
    if (fd < 0) {
        printf("open %s: %s\n", argv[1], strerror(errno));
        return 1;
    }

    unsigned id = 0;
    if (strncmp(argv[2], "0x", 2) == 0 || strncmp(argv[2], "0X", 2) == 0) {
        id = (unsigned)strtoul(argv[2], NULL, 16);
    } else if (argv[2][0] >= '0' && argv[2][0] <= '9') {
        id = (unsigned)strtoul(argv[2], NULL, 0);
    } else {
        struct v4l2_queryctrl query;
        memset(&query, 0, sizeof(query));
        query.id = V4L2_CTRL_FLAG_NEXT_CTRL;
        while (ioctl(fd, VIDIOC_QUERYCTRL, &query) == 0) {
            if (strcmp((const char *)query.name, argv[2]) == 0) {
                id = query.id;
                break;
            }
            query.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
        }
        if (id == 0) {
            printf("no control named %s\n", argv[2]);
            close(fd);
            return 1;
        }
    }

    if (argc >= 4) {
        struct v4l2_control set;
        memset(&set, 0, sizeof(set));
        set.id = id;
        set.value = atoi(argv[3]);
        if (ioctl(fd, VIDIOC_S_CTRL, &set) < 0) {
            printf("S_CTRL 0x%08x=%d failed: %s\n", id, set.value,
                   strerror(errno));
            close(fd);
            return 1;
        }
    }

    struct v4l2_control get;
    memset(&get, 0, sizeof(get));
    get.id = id;
    if (ioctl(fd, VIDIOC_G_CTRL, &get) < 0) {
        printf("G_CTRL 0x%08x failed: %s\n", id, strerror(errno));
        close(fd);
        return 1;
    }
    printf("id=0x%08x value=%d\n", id, get.value);
    close(fd);
    return 0;
}
