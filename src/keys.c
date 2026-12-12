/* keys.c — evdev 被动监听
 *
 * Wayland 下 compositor 不给全局键盘钩子，只能走内核 evdev
 * 用 listen 模式，不 EVIOCGRAB —— grab 会把事件从 compositor
 * 手里抢走，打的字就打不进编辑器
 */
#include "keys.h"
#include <libevdev/libevdev.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <stdlib.h>

#define MAX_DEV 8

struct kdev {
    int fd;
    struct libevdev *dev;
    char path[64];
};

static struct {
    struct kdev d[MAX_DEV];
    int n;
} g_devs;

static int is_keyboard(struct libevdev *dev)
{
    return libevdev_has_event_code(dev, EV_KEY, KEY_A)   &&
           libevdev_has_event_code(dev, EV_KEY, KEY_Z)   &&
           libevdev_has_event_code(dev, EV_KEY, KEY_SPACE);
}

/* 只有*产生内容*的按键才算数；修饰键、功能键不计入 */
static int is_typing_key(int code)
{
    switch (code) {
    case KEY_ESC: case KEY_CAPSLOCK:
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT:
    case KEY_LEFTCTRL:  case KEY_RIGHTCTRL:
    case KEY_LEFTALT:   case KEY_RIGHTALT:
    case KEY_LEFTMETA:  case KEY_RIGHTMETA:
    case KEY_NUMLOCK:   case KEY_SCROLLLOCK:
    case KEY_SYSRQ:     case KEY_PAUSE:
    case KEY_INSERT: case KEY_DELETE: case KEY_HOME: case KEY_END:
    case KEY_PAGEUP: case KEY_PAGEDOWN:
    case KEY_UP: case KEY_DOWN: case KEY_LEFT: case KEY_RIGHT:
    case KEY_F1: case KEY_F2: case KEY_F3: case KEY_F4:
    case KEY_F5: case KEY_F6: case KEY_F7: case KEY_F8:
    case KEY_F9: case KEY_F10: case KEY_F11: case KEY_F12:
        return 0;
    default:
        break;
    }
    if (code >= KEY_1 && code <= KEY_0)        return 1;  /* 数字行 */
    if (code >= KEY_A && code <= KEY_Z)        return 1;
    if (code >= KEY_F13 && code <= KEY_F24)    return 0;
    switch (code) {
    case KEY_SPACE: case KEY_ENTER: case KEY_BACKSPACE: case KEY_TAB:
    case KEY_MINUS: case KEY_EQUAL: case KEY_LEFTBRACE: case KEY_RIGHTBRACE:
    case KEY_SEMICOLON: case KEY_APOSTROPHE: case KEY_GRAVE: case KEY_BACKSLASH:
    case KEY_COMMA: case KEY_DOT: case KEY_SLASH:
    case KEY_KP0: case KEY_KP1: case KEY_KP2: case KEY_KP3: case KEY_KP4:
    case KEY_KP5: case KEY_KP6: case KEY_KP7: case KEY_KP8: case KEY_KP9:
    case KEY_KPENTER: case KEY_KPDOT: case KEY_KPPLUS: case KEY_KPMINUS:
    case KEY_KPASTERISK: case KEY_KPSLASH:
        return 1;
    default:
        return 0;
    }
}

static int already_open(const char *p)
{
    for (int i = 0; i < g_devs.n; i++)
        if (!strcmp(g_devs.d[i].path, p)) return 1;
    return 0;
}

static void scan_devices(void)
{
    for (int i = 0; i < 32; i++) {
        if (g_devs.n >= MAX_DEV) break;
        char path[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        if (already_open(path)) continue;

        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        struct libevdev *dev = NULL;
        if (libevdev_new_from_fd(fd, &dev) < 0) { close(fd); continue; }
        if (!is_keyboard(dev)) { libevdev_free(dev); close(fd); continue; }

        int k = g_devs.n++;
        g_devs.d[k].fd  = fd;
        g_devs.d[k].dev = dev;
        snprintf(g_devs.d[k].path, sizeof g_devs.d[k].path, "%s", path);
        fprintf(stderr, "typepad: 监听键盘 %s (%s)\n", path, libevdev_get_name(dev));
    }
}

int tp_keys_list_devices(void)
{
    printf("检测到的键盘设备：\n");
    int found = 0;
    for (int i = 0; i < 32; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct libevdev *dev = NULL;
        if (libevdev_new_from_fd(fd, &dev) < 0) { close(fd); continue; }
        printf("  %-22s %s%s\n", path, libevdev_get_name(dev),
               is_keyboard(dev) ? "   [键盘]" : "");
        found++;
        libevdev_free(dev);
        close(fd);
    }
    if (!found) printf("  (无 —— 检查是否在 input 组：sudo usermod -aG input $USER)\n");
    return 0;
}

static void *keys_thread(void *arg)
{
    tp_keys *k = arg;
    struct pollfd pfd[MAX_DEV];

    scan_devices();
    if (g_devs.n == 0) {
        fprintf(stderr,
                "typepad: 没有读到任何键盘。请执行：\n"
                "  sudo usermod -aG input $USER   （然后重新登录）\n"
                "  typepad --list-devices          （确认设备）\n");
        return NULL;
    }

    while (atomic_load_explicit(&k->running, memory_order_relaxed)) {
        int n = 0;
        for (int i = 0; i < g_devs.n; i++) {
            pfd[n].fd = g_devs.d[i].fd;
            pfd[n].events = POLLIN;
            pfd[n].revents = 0;
            n++;
        }
        int r = poll(pfd, n, 3000);        /* 3s 超时：顺便做热插拔重扫 */
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) { scan_devices(); continue; }

        for (int i = 0; i < g_devs.n; i++) {
            if (!(pfd[i].revents & POLLIN)) continue;
            struct input_event ev;
            int rc;
            while ((rc = libevdev_next_event(g_devs.d[i].dev,
                                             LIBEVDEV_READ_FLAG_NORMAL, &ev)) ==
                   LIBEVDEV_READ_STATUS_SUCCESS) {
                if (ev.type != EV_KEY) continue;
                if (ev.value != 1) continue;          /* 只算按下，忽略长按重复 */
                if (!is_typing_key(ev.code)) continue;

                double t = tp_now();
                if (k->last > 0.0) {
                    float iv = (float)(t - k->last);
                    if (iv < 90.0f) tp_rb_push(&k->rb, iv);
                }
                k->last = t;
                atomic_fetch_add_explicit(&k->keystrokes, 1, memory_order_relaxed);
            }
            if (rc == -ENODEV) {                       /* 键盘被拔掉 */
                close(g_devs.d[i].fd);
                libevdev_free(g_devs.d[i].dev);
                for (int j = i; j < g_devs.n - 1; j++) g_devs.d[j] = g_devs.d[j + 1];
                g_devs.n--;
                i--;
            }
        }
    }

    for (int i = 0; i < g_devs.n; i++) {
        close(g_devs.d[i].fd);
        libevdev_free(g_devs.d[i].dev);
    }
    g_devs.n = 0;
    return NULL;
}

int tp_keys_start(tp_keys *k)
{
    memset(k, 0, sizeof *k);
    tp_rb_reset(&k->rb);
    atomic_store_explicit(&k->running, 1, memory_order_relaxed);
    if (pthread_create(&k->th, NULL, keys_thread, k) != 0) return -1;
    return 0;
}

void tp_keys_stop(tp_keys *k)
{
    atomic_store_explicit(&k->running, 0, memory_order_relaxed);
    pthread_join(k->th, NULL);
}
