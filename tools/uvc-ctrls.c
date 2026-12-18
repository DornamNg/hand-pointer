// Enumerates every V4L2 control a UVC node exposes, so that "can we lock
// exposure / gain?" is answered by the device instead of by the datasheet.
//
// Build: aarch64-linux-android26-clang -O2 -o uvc-ctrls uvc-ctrls.c
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static const char *type_name(unsigned type) {
    switch (type) {
    case V4L2_CTRL_TYPE_INTEGER: return "int";
    case V4L2_CTRL_TYPE_BOOLEAN: return "bool";
    case V4L2_CTRL_TYPE_MENU: return "menu";
    case V4L2_CTRL_TYPE_BUTTON: return "button";
    case V4L2_CTRL_TYPE_INTEGER64: return "int64";
    case V4L2_CTRL_TYPE_CTRL_CLASS: return "class";
    case V4L2_CTRL_TYPE_STRING: return "string";
    case V4L2_CTRL_TYPE_BITMASK: return "bitmask";
    default: return "other";
    }
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "/dev/video2";
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        printf("open %s: %s\n", path, strerror(errno));
        return 1;
    }

    struct v4l2_queryctrl query;
    memset(&query, 0, sizeof(query));
    query.id = V4L2_CTRL_FLAG_NEXT_CTRL;

    int found = 0;
    while (ioctl(fd, VIDIOC_QUERYCTRL, &query) == 0) {
        ++found;
        printf("id=0x%08x type=%-7s min=%d max=%d step=%d default=%d flags=0x%x name=%s",
               query.id, type_name(query.type), query.minimum, query.maximum,
               query.step, query.default_value, query.flags, query.name);
        if (query.type == V4L2_CTRL_TYPE_INTEGER ||
            query.type == V4L2_CTRL_TYPE_BOOLEAN ||
            query.type == V4L2_CTRL_TYPE_MENU) {
            struct v4l2_control value;
            memset(&value, 0, sizeof(value));
            value.id = query.id;
            if (ioctl(fd, VIDIOC_G_CTRL, &value) == 0) {
                printf(" current=%d", value.value);
            }
        }
        printf("\n");
        query.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
    }

    printf("total=%d errno=%s\n", found, strerror(errno));
    close(fd);
    return found > 0 ? 0 : 2;
}
