/* config.c — 极简 TOML 子集解析（key = value） */
#include "tp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void tp_config_defaults(tp_config *c)
{
    c->bpm          = 68.0f;
    c->root         = 2;      /* D */
    c->minor        = 0;

    c->attack_time  = 0.08f;
    c->release_time = 12.0f;
    c->key_gain     = 0.07f;

    c->breath_after = 2.0f;
    c->fade_after   = 15.0f;
    c->fade_out_time = 6.0f;
    c->adaptive     = 1;

    c->pad_layer    = 0.15f;
    c->bass_layer   = 0.30f;
    c->bell_layer   = 0.70f;
    c->chord_min    = 8.0f;
    c->chord_max    = 14.0f;

    c->volume       = 0.70f;
    c->reverb_wet   = 0.55f;
    c->delay_wet    = 0.28f;
    c->bell_density = 2.0f;
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) e--;
    *e = 0;
    return s;
}

/* 去掉行尾注释 */
static void strip_comment(char *s)
{
    int q = 0;
    for (char *p = s; *p; p++) {
        if (*p == '"') q = !q;
        if (*p == '#' && !q) { *p = 0; return; }
    }
}


static int setf(const char *k, const char *v, const char *name, float *dst)
{
    if (strcmp(k, name)) return 0;
    *dst = strtof(v, NULL);
    return 1;
}

static int seti(const char *k, const char *v, const char *name, int *dst)
{
    if (strcmp(k, name)) return 0;
    *dst = atoi(v);
    return 1;
}

static int pitch_class(const char *s)
{
    static const char *names[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    if (!s || !*s) return -1;

    /* 1) 先在自然音里定位字母（C D E F G A B），拿到基准半音 */
    char letter = (char)toupper((unsigned char)*s);
    int   pc    = -1;
    for (int i = 0; i < 12; i++) {
        if (names[i][0] == letter && names[i][1] == '\0') { pc = i; break; }
    }
    if (pc < 0) return -1;

    /* 2) 再逐个吃掉升降号：# 升半音，b 降半音，支持重升重降 */
    for (const char *p = s + 1; *p; p++) {
        if      (*p == '#')                pc++;
        else if (*p == 'b')                pc--;
        else if (!strncmp(p, "\xe2\x99\xaf", 3)) { pc++; p += 2; }   /* U+266F \u266f ♯ 避免到处复制获得奇葩字符*/
        else if (!strncmp(p, "\xe2\x99\xad", 3)) { pc--; p += 2; }   /* U+266D \u266d ♭*/
        else break;                        /* 尾随无关字符 */
    }
    pc %= 12;
    if (pc < 0) pc += 12;
    return pc;
}

int tp_config_load(tp_config *c, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[512];
    while (fgets(line, sizeof line, f)) {
        strip_comment(line);
        char *s = trim(line);
        if (!*s || *s == '[' || *s == '#') continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim(s);
        char *v = trim(eq + 1);

        /* 去掉引号 */
        if (*v == '"') {
            v++;
            char *q = strchr(v, '"');
            if (q) *q = 0;
        }

        if (!strcmp(k, "key")) {
            int pc = pitch_class(v);
            if (pc >= 0) c->root = pc;
            else fprintf(stderr, "typepad: 配置里的 key = \"%s\" 无法识别，用默认主音 %s\n",
                         v, "D");
            continue;
        }
        if (!strcmp(k, "mode")) {
            if (!strcasecmp(v, "minor") || !strcasecmp(v, "min") || !strcasecmp(v, "aeolian"))
                c->minor = 1;
            else
                c->minor = 0;
            continue;
        }
        if (!strcmp(k, "adaptive")) {
            c->adaptive = (!strcasecmp(v, "true") || !strcasecmp(v, "yes") ||
                           !strcasecmp(v, "on") || atoi(v) == 1);
            continue;
        }

        if (setf(k, v, "bpm",           &c->bpm))           continue;
        if (setf(k, v, "attack_time",   &c->attack_time))   continue;
        if (setf(k, v, "release_time",  &c->release_time))  continue;
        if (setf(k, v, "key_gain",      &c->key_gain))      continue;
        if (setf(k, v, "breath_after",  &c->breath_after))  continue;
        if (setf(k, v, "fade_after",    &c->fade_after))    continue;
        if (setf(k, v, "fade_out_time", &c->fade_out_time)) continue;
        if (setf(k, v, "pad_layer",     &c->pad_layer))     continue;
        if (setf(k, v, "bass_layer",    &c->bass_layer))    continue;
        if (setf(k, v, "bell_layer",    &c->bell_layer))    continue;
        if (setf(k, v, "chord_min",     &c->chord_min))     continue;
        if (setf(k, v, "chord_max",     &c->chord_max))     continue;
        if (setf(k, v, "volume",        &c->volume))        continue;
        if (setf(k, v, "reverb_wet",    &c->reverb_wet))    continue;
        if (setf(k, v, "delay_wet",     &c->delay_wet))     continue;
        if (setf(k, v, "bell_density",  &c->bell_density))  continue;
        if (seti(k, v, "root",          &c->root))          continue;
    }
    fclose(f);

    /* 合理性收敛 */
    if (c->bpm < 30.0f) c->bpm = 30.0f;
    if (c->bpm > 140.0f) c->bpm = 140.0f;
    if (c->attack_time  < 0.005f) c->attack_time  = 0.005f;
    if (c->release_time < 1.0f)   c->release_time = 1.0f;
    if (c->breath_after < 0.2f)   c->breath_after = 0.2f;
    if (c->fade_after < c->breath_after + 1.0f)
        c->fade_after = c->breath_after + 1.0f;
    if (c->volume < 0.0f) c->volume = 0.0f;
    if (c->volume > 1.0f) c->volume = 1.0f;
    if (c->root < 0 || c->root > 11) c->root = 2;
    return 0;
}

