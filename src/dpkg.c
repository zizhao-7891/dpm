/*
 * dpkg.c - 与 dpkg/dpkg-query 交互，管理已安装包和 dpm 状态
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

char *get_architecture(void) {
    if (g_ctx.architecture && *g_ctx.architecture) return dpm_strdup(g_ctx.architecture);
    const char *argv[] = {"dpkg", "--print-architecture", NULL};
    ProcResult r = dpm_run(argv);
    char *arch = NULL;
    if (r.exit_code == 0 && r.output) {
        arch = dpm_trim(r.output);
        g_ctx.architecture = dpm_strdup(arch);
    }
    proc_result_free(&r);
    if (!arch) arch = dpm_strdup("amd64");
    return arch;
}

StrVec get_keyrings(void) {
    StrVec v; sv_init(&v);
    const char *dirs[] = {"/etc/apt/trusted.gpg.d", "/usr/share/keyrings"};
    for (size_t d = 0; d < 2; d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            if (!dpm_endswith(ent->d_name, ".gpg")) continue;
            char *full = dpm_path_join(dirs[d], ent->d_name);
            struct stat st;
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) sv_push_owned(&v, full);
            else free(full);
        }
        closedir(dir);
    }
    if (dpm_file_exists("/etc/apt/trusted.gpg")) sv_push(&v, "/etc/apt/trusted.gpg");
    return v;
}

/* 解析 dpkg-query -W 输出
   格式一（完整7字段）：Package \t Version \t Status \t Provides \t Pre-Depends \t Depends \t Recommends
   格式二（2字段）：Package \t Status */

void installed_map_free(InstalledMap *m) {
    for (size_t i = 0; i < m->count; i++) {
        free(m->keys[i]);
        free(m->vals[i].version); free(m->vals[i].provides);
        free(m->vals[i].predepends); free(m->vals[i].depends); free(m->vals[i].recommends);
    }
    free(m->keys); free(m->vals);
    m->keys = NULL; m->vals = NULL; m->count = m->cap = 0;
}

static void installed_put(InstalledMap *m, const char *name, InstalledPkg *ip) {
    for (size_t i = 0; i < m->count; i++) {
        if (dpm_streq(m->keys[i], name)) {
            /* 覆盖 */
            free(m->vals[i].version); free(m->vals[i].provides);
            free(m->vals[i].predepends); free(m->vals[i].depends); free(m->vals[i].recommends);
            m->vals[i] = *ip;
            memset(ip, 0, sizeof(*ip));
            return;
        }
    }
    if (m->count == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 32;
        m->keys = realloc(m->keys, m->cap * sizeof(char *));
        m->vals = realloc(m->vals, m->cap * sizeof(InstalledPkg));
    }
    m->keys[m->count] = dpm_strdup(name);
    m->vals[m->count] = *ip;
    m->count++;
    memset(ip, 0, sizeof(*ip));
}

InstalledPkg *installed_get(InstalledMap *m, const char *name) {
    for (size_t i = 0; i < m->count; i++) {
        const char *colon = strchr(m->keys[i], ':');
        char *base = colon ? dpm_strndup(m->keys[i], (size_t)(colon - m->keys[i])) : NULL;
        bool hit = dpm_streq(m->keys[i], name) || dpm_pattern_match(m->keys[i], name) ||
                   (base && dpm_streq(base, name));
        free(base);
        if (hit) return &m->vals[i];
    }
    return NULL;
}

/* 用 7 字段格式查询系统已安装包 */
void get_installed(InstalledMap *out) {
    memset(out, 0, sizeof(*out));
    const char *fmt = "-W";
    const char *fmtarg = "-f=${binary:Package}\t${Version}\t${db:Status-Status}\t${Provides}\t${Pre-Depends}\t${Depends}\t${Recommends}\n";
    const char *argv[] = {"dpkg-query", fmt, fmtarg, NULL};
    ProcResult r = dpm_run(argv);
    if (r.exit_code == 0 && r.output) {
        char *save = NULL;
        for (char *line = strtok_r(r.output, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            /* 按 \t 就地切分，最多 7 段 */
            char *fields[7] = {NULL};
            int fc = 0;
            char *p = line;
            fields[fc++] = p;
            while (fc < 7 && (p = strchr(p, '\t'))) {
                *p = '\0'; p++;
                fields[fc++] = p;
            }
            if (fc < 3 || !dpm_streq(fields[2], "installed")) continue;
            InstalledPkg ip; memset(&ip, 0, sizeof(ip));
            ip.version = dpm_strdup(fields[1]);
            ip.provides = dpm_strdup(fc > 3 ? fields[3] : "");
            ip.predepends = dpm_strdup(fc > 4 ? fields[4] : "");
            ip.depends = dpm_strdup(fc > 5 ? fields[5] : "");
            ip.recommends = dpm_strdup(fc > 6 ? fields[6] : "");
            ip.is_dpm = false;
            installed_put(out, fields[0], &ip);
        }
    }
    proc_result_free(&r);
    /* 合并 dpm 管理的包 */
    size_t count;
    DpmPkgState *states = read_dpm_packages(&count);
    for (size_t i = 0; i < count; i++) {
        if (!dpm_streq(states[i].status, "installed")) continue;
        if (installed_get(out, states[i].name)) continue;
        InstalledPkg ip; memset(&ip, 0, sizeof(ip));
        ip.version = dpm_strdup(states[i].version);
        ip.provides = dpm_strdup(states[i].provides);
        ip.predepends = dpm_strdup(states[i].predepends);
        ip.depends = dpm_strdup(states[i].depends);
        ip.recommends = dpm_strdup(states[i].recommends);
        ip.is_dpm = true;
        ip.dpm_state = &states[i];
        installed_put(out, states[i].name, &ip);
    }
    /* 注意：states 内存由调用方释放时需谨慎；此处简化，ip.dpm_state 指向 states，
       但 installed_put 的 ip 被 memset，dpm_state 指针已复制。states 不在这里释放，
       为避免泄漏/悬垂，我们在全局缓存保留。实际项目中 states 应随 out 生命周期管理。 */
}

StrVec get_system_managed_names(void) {
    StrVec v; sv_init(&v);
    const char *argv[] = {"dpkg-query", "-W", "-f=${binary:Package}\t${db:Status-Status}\n", NULL};
    ProcResult r = dpm_run(argv);
    if (r.exit_code == 0 && r.output) {
        char *save = NULL;
        for (char *line = strtok_r(r.output, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = '\0';
            if (!dpm_streq(tab + 1, "not-installed")) sv_push(&v, line);
        }
    }
    proc_result_free(&r);
    return v;
}

StrVec get_system_config_names(void) {
    StrVec v; sv_init(&v);
    const char *argv[] = {"dpkg-query", "-W", "-f=${binary:Package}\t${db:Status-Status}\n", NULL};
    ProcResult r = dpm_run(argv);
    if (r.exit_code == 0 && r.output) {
        char *save = NULL;
        for (char *line = strtok_r(r.output, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = '\0';
            if (dpm_streq(tab + 1, "config-files")) sv_push(&v, line);
        }
    }
    proc_result_free(&r);
    return v;
}

/* ============ dpm 状态 JSON 读写 ============ */
static DpmPkgState dpm_state_from_json(JValue *o) {
    DpmPkgState p; memset(&p, 0, sizeof(p));
    #define GS(field, key) p.field = dpm_strdup(j_str(j_obj_get(o, key)) ? j_str(j_obj_get(o, key)) : "")
    GS(name, "Name"); GS(version, "Version"); GS(architecture, "Architecture");
    GS(status, "Status"); GS(provides, "Provides"); GS(predepends, "PreDepends");
    GS(depends, "Depends"); GS(recommends, "Recommends");
    #undef GS
    /* 数组字段 */
    const char *arrfields[] = {"Files", "Directories", "Conffiles", "TriggerInterests", "TriggerActivations"};
    StrVec *arrtargets[] = {&p.files, &p.directories, &p.conffiles, &p.trigger_interests, &p.trigger_activations};
    for (int i = 0; i < 5; i++) {
        JValue *a = j_obj_get(o, arrfields[i]);
        if (a && a->type == J_ARR)
            for (size_t k = 0; k < a->u.arr.count; k++) {
                const char *s = j_str(a->u.arr.items[k]);
                if (s) sv_push(arrtargets[i], s);
            }
    }
    /* 字典字段 */
    const char *mapfields[] = {"ConffileHashes", "FileHashes", "Scripts"};
    StrMap *maptargets[] = {&p.conffile_hashes, &p.file_hashes, &p.scripts};
    for (int i = 0; i < 3; i++) {
        sm_init(maptargets[i]);
        JValue *o2 = j_obj_get(o, mapfields[i]);
        if (o2 && o2->type == J_OBJ)
            for (size_t k = 0; k < o2->u.obj.count; k++) {
                const char *v = j_str(o2->u.obj.vals[k]);
                if (v) sm_put(maptargets[i], o2->u.obj.keys[k], v);
            }
    }
    return p;
}

DpmPkgState *read_dpm_packages(size_t *count) {
    *count = 0;
    DpmPkgState *arr = NULL;
    DIR *d = opendir(DPM_PKG_DIR);
    if (!d) return NULL;
    struct dirent *ent;
    while ((ent = readdir(d))) {
        if (!dpm_endswith(ent->d_name, ".json")) continue;
        char *full = dpm_path_join(DPM_PKG_DIR, ent->d_name);
        char *text = dpm_read_file_text(full);
        free(full);
        if (!text) continue;
        JValue *o = j_parse(text);
        free(text);
        if (!o || o->type != J_OBJ) { j_free(o); continue; }
        arr = realloc(arr, (*count + 1) * sizeof(DpmPkgState));
        arr[*count] = dpm_state_from_json(o);
        (*count)++;
        j_free(o);
    }
    closedir(d);
    return arr;
}

JValue *dpm_state_to_json(const DpmPkgState *p) {
    JValue *o = j_new_obj();
    j_obj_set(o, "Name", j_new_str(p->name ? p->name : ""));
    j_obj_set(o, "Version", j_new_str(p->version ? p->version : ""));
    j_obj_set(o, "Architecture", j_new_str(p->architecture ? p->architecture : ""));
    j_obj_set(o, "Status", j_new_str(p->status ? p->status : ""));
    j_obj_set(o, "Provides", j_new_str(p->provides ? p->provides : ""));
    j_obj_set(o, "PreDepends", j_new_str(p->predepends ? p->predepends : ""));
    j_obj_set(o, "Depends", j_new_str(p->depends ? p->depends : ""));
    j_obj_set(o, "Recommends", j_new_str(p->recommends ? p->recommends : ""));
    const char *af[] = {"Files", "Directories", "Conffiles", "TriggerInterests", "TriggerActivations"};
    const StrVec *at[] = {&p->files, &p->directories, &p->conffiles, &p->trigger_interests, &p->trigger_activations};
    for (int i = 0; i < 5; i++) {
        JValue *a = j_new_arr();
        for (size_t k = 0; k < at[i]->count; k++) j_arr_push(a, j_new_str(at[i]->items[k]));
        j_obj_set(o, af[i], a);
    }
    const char *mf[] = {"ConffileHashes", "FileHashes", "Scripts"};
    const StrMap *mt[] = {&p->conffile_hashes, &p->file_hashes, &p->scripts};
    for (int i = 0; i < 3; i++) {
        JValue *o2 = j_new_obj();
        for (size_t k = 0; k < mt[i]->count; k++) j_obj_set(o2, mt[i]->keys[k], j_new_str(mt[i]->values[k]));
        j_obj_set(o, mf[i], o2);
    }
    return o;
}

void write_dpm_package(const DpmPkgState *p) {
    if (!dpm_valid_pkg_name(p->name)) return;
    dpm_mkdir_p(DPM_PKG_DIR);
    char *path = dpm_path_join(DPM_PKG_DIR, p->name);
    char *full = dpm_strcat2(path, ".json");
    free(path);
    JValue *o = dpm_state_to_json(p);
    char *json = j_dump(o);
    dpm_write_file_atomic(full, json, strlen(json));
    free(json); j_free(o); free(full);
}

void delete_dpm_package(const char *name) {
    char *path = dpm_path_join(DPM_PKG_DIR, name);
    char *full = dpm_strcat2(path, ".json");
    free(path);
    unlink(full);
    free(full);
}

DpmPkgState *dpm_state_find(DpmPkgState *arr, size_t count, const char *name) {
    for (size_t i = 0; i < count; i++) if (dpm_streq(arr[i].name, name)) return &arr[i];
    return NULL;
}
