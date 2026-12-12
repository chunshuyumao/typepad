/* keys.h — Wayland 下的键盘监听 */
#ifndef KEYS_H
#define KEYS_H
#include "tp.h"
#include <pthread.h>

typedef struct {
    pthread_t  th;
    _Atomic int running;
    _Atomic unsigned long keystrokes;
    tp_rb      rb;                 /* 击键间隔 */
    double     last;               /* 上一次击键时刻 */
} tp_keys;

int  tp_keys_start(tp_keys *k);
void tp_keys_stop(tp_keys *k);
int  tp_keys_list_devices(void);   /* --list-devices */

#endif
