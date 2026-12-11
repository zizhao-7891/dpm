/*
 * state.c - 简单状态文件读写（auto-installed / held-packages / no-purge）
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <stdlib.h>
#include <string.h>

StrVec read_state_file(const char *path) {
    StrVec v; sv_init(&v);
    char *text = dpm_read_file_text(path);
    if (!text) return v;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *t = dpm_trim(line);
        if (*t) sv_push_owned(&v, t);
        else free(t);
    }
    free(text);
    return v;
}

void write_state_file(const char *path, const StrVec *v) {
    dpm_mkdir_p(DPM_STATE_DIR);
    /* 排序 */
    size_t n = v->count;
    char **sorted = malloc((n ? n : 1) * sizeof(char *));
    for (size_t i = 0; i < n; i++) sorted[i] = v->items[i];
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++)
            if (strcmp(sorted[i], sorted[j]) > 0) { char *t = sorted[i]; sorted[i] = sorted[j]; sorted[j] = t; }
    size_t total = 1;
    for (size_t i = 0; i < n; i++) total += strlen(sorted[i]) + 1;
    char *buf = malloc(total);
    buf[0] = '\0';
    for (size_t i = 0; i < n; i++) { strcat(buf, sorted[i]); strcat(buf, "\n"); }
    dpm_write_file_atomic(path, buf, strlen(buf));
    free(buf); free(sorted);
}

StrVec read_held(void) { return read_state_file(HELD_FILE); }

StrVec read_no_purge(void) {
    StrVec v; sv_init(&v);
    sv_push(&v, "dpkg");
    sv_push(&v, "systemd");
    sv_push(&v, "systemd-sysv");
    sv_push(&v, "linux-image-*");
    char *text = dpm_read_file_text(NOPURGE_FILE);
    if (text) {
        char *save = NULL;
        for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *comment = strchr(line, '#');
            if (comment) *comment = '\0';
            char *t = dpm_trim(line);
            if (*t && !sv_contains(&v, t)) sv_push_owned(&v, t);
            else free(t);
        }
        free(text);
    }
    return v;
}
