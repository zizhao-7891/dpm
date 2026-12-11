/*
 * sources.c - 软件源管理（source list/add/remove、ReadSources）
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <dirent.h>
#include <stdlib.h>
#include <string.h>

static void free_source(RepositorySource *s) {
    free(s->uri); free(s->suite);
    sv_free(&s->components);
    sv_free(&s->architectures);
}

void free_sources(RepositorySource *arr, size_t count) {
    if (!arr) return;
    for (size_t i = 0; i < count; i++) free_source(&arr[i]);
    free(arr);
}

/* 仅接受 http/https URI */
static bool valid_uri(const char *uri) {
    return uri && (dpm_startswith(uri, "http://") || dpm_startswith(uri, "https://"));
}

RepositorySource *read_sources(size_t *out_count) {
    *out_count = 0;
    RepositorySource *result = NULL;
    DIR *dir = opendir(SOURCE_DIR);
    if (!dir) return NULL;
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        if (!dpm_endswith(ent->d_name, ".list")) continue;
        char *full = dpm_path_join(SOURCE_DIR, ent->d_name);
        char *text = dpm_read_file_text(full);
        free(full);
        if (!text) continue;
        char *save = NULL;
        for (char *raw = strtok_r(text, "\n", &save); raw; raw = strtok_r(NULL, "\n", &save)) {
            char *line = dpm_trim(raw);
            if (!*line || line[0] == '#') { free(line); continue; }
            size_t pc;
            char **parts = dpm_split_ws(line, &pc);
            free(line);
            if (pc < 3 || !dpm_streq(parts[0], "deb")) { dpm_free_strv(parts, pc); continue; }
            size_t start = 1;
            char *arch = NULL;
            if (dpm_startswith(parts[start], "[")) {
                size_t end = start;
                while (end < pc && !strchr(parts[end], ']')) end++;
                if (end >= pc) { dpm_free_strv(parts, pc); continue; }
                for (size_t i = start; i <= end; i++) {
                    char *t = parts[i];
                    while (*t == '[' || *t == ']') t++;
                    if (dpm_startswith(t, "arch=")) { arch = dpm_strdup(t + 5); break; }
                }
                start = end + 1;
            }
            if (pc < (int)start + 2 || !valid_uri(parts[start])) {
                free(arch); dpm_free_strv(parts, pc); continue;
            }
            bool flat = dpm_streq(parts[start + 1], "./");
            if (!flat && pc < (int)start + 3) { free(arch); dpm_free_strv(parts, pc); continue; }
            result = realloc(result, (*out_count + 1) * sizeof(RepositorySource));
            RepositorySource *s = &result[*out_count];
            memset(s, 0, sizeof(*s));
            s->uri = dpm_strdup(parts[start]);
            s->suite = dpm_strdup(parts[start + 1]);
            s->is_flat = flat;
            sv_init(&s->components);
            sv_init(&s->architectures);
            if (!flat) for (size_t i = start + 2; i < pc; i++) sv_push(&s->components, parts[i]);
            if (arch) {
                size_t ac;
                char **as = dpm_split_ws(arch, &ac);
                /* arch 用逗号分隔 */
                if (ac == 1 && strchr(arch, ',')) {
                    char *save2 = NULL;
                    for (char *tok = strtok_r(arch, ",", &save2); tok; tok = strtok_r(NULL, ",", &save2))
                        sv_push(&s->architectures, tok);
                } else for (size_t i = 0; i < ac; i++) sv_push(&s->architectures, as[i]);
                dpm_free_strv(as, ac);
            }
            free(arch);
            (*out_count)++;
            dpm_free_strv(parts, pc);
        }
        free(text);
    }
    closedir(dir);
    return result;
}

/* source list/add/remove */
int cmd_source(const char *const *args, int argc) {
    if (argc < 2) { fprintf(stderr, "用法: dpm source list|add|remove ...\n"); return 2; }
    const char *sub = args[1];
    if (dpm_streq(sub, "list")) {
        DIR *dir = opendir(SOURCE_DIR);
        if (!dir) { printf("No repository sources configured.\n"); return 0; }
        bool any = false;
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            if (!dpm_endswith(ent->d_name, ".list")) continue;
            char *full = dpm_path_join(SOURCE_DIR, ent->d_name);
            char *text = dpm_read_file_text(full);
            free(full);
            if (!text) continue;
            char *save = NULL;
            for (char *raw = strtok_r(text, "\n", &save); raw; raw = strtok_r(NULL, "\n", &save)) {
                char *line = dpm_trim(raw);
                if (!*line || line[0] == '#') { free(line); continue; }
                printf("%s\n", line);
                any = true;
                free(line);
            }
            free(text);
        }
        closedir(dir);
        if (!any) printf("No repository sources configured.\n");
        return 0;
    }
    if (dpm_streq(sub, "add")) {
        if (argc < 5) { fprintf(stderr, "用法: dpm source add URI SUITE COMPONENT [COMPONENT ...]\n"); return 2; }
        const char *uri = args[2], *suite = args[3];
        if (!valid_uri(uri)) { fprintf(stderr, "错误: 无效的源 URI。\n"); return 1; }
        if (!*suite) { fprintf(stderr, "错误: suite 不能为空。\n"); return 1; }
        for (int i = 4; i < argc; i++) if (!*args[i]) { fprintf(stderr, "错误: component 不能为空。\n"); return 1; }
        dpm_mkdir_p(SOURCE_DIR);
        char *path = dpm_path_join(SOURCE_DIR, "dpm-managed.list");
        StrVec comps; sv_init(&comps);
        for (int i = 4; i < argc; i++) sv_push(&comps, args[i]);
        char *suffix = sv_join(&comps, " ");
        char *line = malloc(strlen(uri) + strlen(suite) + strlen(suffix) + 8);
        sprintf(line, "deb %s %s %s", uri, suite, suffix);
        char *existing = dpm_read_file_text(path);
        bool found = false;
        if (existing) {
            char *save = NULL;
            for (char *raw = strtok_r(existing, "\n", &save); raw; raw = strtok_r(NULL, "\n", &save)) {
                char *t = dpm_trim(raw);
                if (dpm_streq(t, line)) found = true;
                free(t);
            }
        }
        if (found) {
            printf("该软件源已存在。\n");
        } else {
            char *newcontent;
            if (existing && *existing) {
                size_t n = strlen(existing);
                newcontent = malloc(n + strlen(line) + 2);
                if (existing[n-1] == '\n') sprintf(newcontent, "%s%s\n", existing, line);
                else sprintf(newcontent, "%s\n%s\n", existing, line);
            } else newcontent = dpm_strcat2(line, "\n");
            dpm_write_file_atomic(path, newcontent, strlen(newcontent));
            printf("已添加软件源。\n");
            free(newcontent);
        }
        free(existing); free(line); free(suffix); sv_free(&comps); free(path);
        return 0;
    }
    if (dpm_streq(sub, "remove")) {
        if (argc < 4) { fprintf(stderr, "用法: dpm source remove URI SUITE [COMPONENT ...]\n"); return 2; }
        const char *uri = args[2], *suite = args[3];
        if (!valid_uri(uri)) { fprintf(stderr, "错误: 无效的源 URI。\n"); return 1; }
        DIR *dir = opendir(SOURCE_DIR);
        if (!dir) { printf("未找到匹配的软件源。\n"); return 0; }
        bool removed = false;
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            if (!dpm_endswith(ent->d_name, ".list")) continue;
            char *full = dpm_path_join(SOURCE_DIR, ent->d_name);
            char *text = dpm_read_file_text(full);
            if (!text) { free(full); continue; }
            StrVec keep; sv_init(&keep);
            char *save = NULL;
            for (char *raw = strtok_r(text, "\n", &save); raw; raw = strtok_r(NULL, "\n", &save)) {
                char *line = dpm_trim(raw);
                size_t pc;
                char **f = dpm_split_ws(line, &pc);
                bool match = false;
                if (pc >= 4 && dpm_streq(f[0], "deb") && dpm_streq(f[1], uri) && dpm_streq(f[2], suite)) {
                    /* 若指定了 components 则必须完全匹配，否则只要 URI+SUITE 匹配即删除 */
                    bool comp_ok = true;
                    if (argc > 4) {
                        int want = argc - 4;
                        if ((int)(pc - 3) != want) comp_ok = false;
                        else for (int i = 0; i < want; i++) if (!dpm_streq(f[3 + i], args[4 + i])) comp_ok = false;
                    }
                    match = comp_ok;
                }
                dpm_free_strv(f, pc);
                if (match) removed = true;
                else sv_push_owned(&keep, line);
            }
            char *newcontent = sv_join(&keep, "\n");
            if (keep.count) {
                char *withnl = dpm_strcat2(newcontent, "\n");
                free(newcontent); newcontent = withnl;
            }
            dpm_write_file_atomic(full, newcontent, strlen(newcontent));
            free(newcontent); free(text); sv_free(&keep); free(full);
        }
        closedir(dir);
        printf(removed ? "已删除匹配的软件源。\n" : "未找到匹配的软件源。\n");
        return 0;
    }
    fprintf(stderr, "错误: 未知的 source 子命令 '%s'。\n", sub);
    return 2;
}
