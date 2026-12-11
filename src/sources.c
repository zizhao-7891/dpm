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

/* ============ init-sources：按当前发行版生成默认软件源 ============
 * 解决 Ubuntu/Debian 等 deb 系通用性：读 /etc/os-release，
 * 写 /etc/dpm/sources.list.d/repo.list（正确发行版+代号）。
 */
int cmd_init_sources(void) {
    char *text = dpm_read_file_text("/etc/os-release");
    if (!text) {
        fprintf(stderr, "错误: 无法读取 /etc/os-release。\n");
        return 1;
    }
    /* 解析字段 */
    char *id = NULL, *id_like = NULL, *codename = NULL, *ubuntu_codename = NULL, *pretty = NULL;
    for (char *line = text; *line; ) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            char *val = eq + 1;
            size_t len = strlen(val);
            if (len >= 2 && val[0] == '"' && val[len-1] == '"') { val[len-1] = '\0'; val++; }
            if (dpm_streq(line, "ID")) id = dpm_strdup(val);
            else if (dpm_streq(line, "ID_LIKE")) id_like = dpm_strdup(val);
            else if (dpm_streq(line, "VERSION_CODENAME")) codename = dpm_strdup(val);
            else if (dpm_streq(line, "UBUNTU_CODENAME")) ubuntu_codename = dpm_strdup(val);
            else if (dpm_streq(line, "PRETTY_NAME")) pretty = dpm_strdup(val);
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(text);
    if (!id) { fprintf(stderr, "错误: /etc/os-release 缺少 ID 字段。\n"); return 1; }

    /* 判定发行版家族 */
    bool is_ubuntu = dpm_streq(id, "ubuntu") ||
                     (id_like && (strcasestr(id_like, "ubuntu")));
    bool is_debian = !is_ubuntu && (dpm_streq(id, "debian") ||
                     (id_like && strcasestr(id_like, "debian")));
    if (!is_ubuntu && !is_debian) {
        /* 未知 deb 系也按 debian 处理，但给出警告 */
        fprintf(stderr, "警告: 未识别的发行版 '%s'，按 Debian 兼容模式配置。\n", id);
        is_debian = true;
    }

    /* 代号：Ubuntu 系优先 UBUNTU_CODENAME（Mint 等衍生版） */
    const char *suite = NULL;
    if (is_ubuntu) suite = ubuntu_codename ? ubuntu_codename : codename;
    else suite = codename;
    if (!suite || !*suite) {
        fprintf(stderr, "错误: 无法确定发行版代号 (VERSION_CODENAME)。\n");
        free(id); free(id_like); free(codename); free(ubuntu_codename); free(pretty);
        return 1;
    }

    /* 生成源内容：自动探测可用镜像（官方源国内常不可达，内置国内镜像候选） */
    typedef struct { const char *main_uri; const char *sec_uri; } SrcCand;
    static const SrcCand ubuntu_cands[] = {
        {"https://mirrors.aliyun.com/ubuntu/", "https://mirrors.aliyun.com/ubuntu/"},
        {"https://mirrors.tuna.tsinghua.edu.cn/ubuntu/", "https://mirrors.tuna.tsinghua.edu.cn/ubuntu/"},
        {"https://mirrors.ustc.edu.cn/ubuntu/", "https://mirrors.ustc.edu.cn/ubuntu/"},
        {"https://mirrors.huaweicloud.com/ubuntu/", "https://mirrors.huaweicloud.com/ubuntu/"},
        {"https://mirrors.cloud.tencent.com/ubuntu/", "https://mirrors.cloud.tencent.com/ubuntu/"},
        {"http://archive.ubuntu.com/ubuntu/", "http://archive.ubuntu.com/ubuntu/"},
        {NULL, NULL}
    };
    static const SrcCand debian_cands[] = {
        {"https://mirrors.aliyun.com/debian/", "https://mirrors.aliyun.com/debian-security/"},
        {"https://mirrors.tuna.tsinghua.edu.cn/debian/", "https://mirrors.tuna.tsinghua.edu.cn/debian-security/"},
        {"https://mirrors.ustc.edu.cn/debian/", "https://mirrors.ustc.edu.cn/debian-security/"},
        {"https://mirrors.huaweicloud.com/debian/", "https://mirrors.huaweicloud.com/debian-security/"},
        {"https://mirrors.cloud.tencent.com/debian/", "https://mirrors.cloud.tencent.com/debian-security/"},
        {"http://deb.debian.org/debian/", "http://deb.debian.org/debian-security/"},
        {NULL, NULL}
    };
    const SrcCand *cands = is_ubuntu ? ubuntu_cands : debian_cands;
    printf("正在探测可用镜像源...\n");
    const char *main_uri = NULL, *sec_uri = NULL;
    for (int i = 0; cands[i].main_uri; i++) {
        char *probe = NULL;
        if (asprintf(&probe, "%sdists/%s/InRelease", cands[i].main_uri, suite) < 0) continue;
        long code = dpm_http_probe(probe, 6);
        free(probe);
        if (code >= 200 && code < 400) {
            main_uri = cands[i].main_uri;
            sec_uri = cands[i].sec_uri;
            printf("  可用: %s (HTTP %ld)\n", main_uri, code);
            break;
        }
        printf("  不可用: %s\n", cands[i].main_uri);
    }
    if (!main_uri) {
        /* 全部探测失败则退回第一个候选（后续 update 会报具体错误） */
        main_uri = cands[0].main_uri;
        sec_uri = cands[0].sec_uri;
        fprintf(stderr, "警告: 所有镜像探测失败，使用默认镜像 %s。\n", main_uri);
    }

    char *content = NULL;
    if (is_ubuntu) {
        if (asprintf(&content,
            "# dpm 默认软件源 - 由 'dpm init-sources' 按 %s 生成\n"
            "deb %s %s main restricted universe multiverse\n"
            "deb %s %s-updates main restricted universe multiverse\n"
            "deb %s %s-security main restricted universe multiverse\n",
            pretty ? pretty : "Ubuntu",
            main_uri, suite, main_uri, suite, main_uri, suite) < 0) content = NULL;
    } else {
        /* Debian: bookworm+ 有 non-free-firmware 组件 */
        const char *comps = "main contrib non-free non-free-firmware";
        if (asprintf(&content,
            "# dpm 默认软件源 - 由 'dpm init-sources' 按 %s 生成\n"
            "deb %s %s %s\n"
            "deb %s %s-updates %s\n"
            "deb %s %s-security %s\n",
            pretty ? pretty : "Debian",
            main_uri, suite, comps, main_uri, suite, comps, sec_uri, suite, comps) < 0) content = NULL;
    }
    if (!content) {
        fprintf(stderr, "错误: 内存不足。\n");
        free(id); free(id_like); free(codename); free(ubuntu_codename); free(pretty);
        return 1;
    }

    /* 写入 repo.list */
    dpm_mkdir_p(SOURCE_DIR);
    char *dest = dpm_path_join(SOURCE_DIR, "repo.list");
    if (!dpm_write_file_atomic(dest, content, strlen(content))) {
        fprintf(stderr, "错误: 无法写入 %s。\n", dest);
        free(content); free(dest);
        free(id); free(id_like); free(codename); free(ubuntu_codename); free(pretty);
        return 1;
    }
    printf("已生成默认软件源: %s\n", dest);
    printf("  发行版: %s  代号: %s\n", is_ubuntu ? "Ubuntu" : "Debian", suite);
    free(content); free(dest);
    free(id); free(id_like); free(codename); free(ubuntu_codename); free(pretty);
    return 0;
}
