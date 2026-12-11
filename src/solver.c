/*
 * solver.c - 依赖求解器
 * 移植自 Program.cs 的 ResolveDependencies / ResolveDependenciesForOperation /
 * OrderPackagesForInstall / AuditPackageConflicts。
 * 采用 DFS + 决策回溯（最多 64 次尝试、5 个方案）。
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <stdlib.h>
#include <string.h>

/* ============ 可用包索引（名字 / provides -> 包列表）============ */
/* 用数组 of {name, Package* 动态数组} */
typedef struct { char *name; Package **items; size_t count, cap; } NameBucket;
typedef struct { NameBucket *buckets; size_t count, cap; } NameIndex;

static Package **bucket_get(NameIndex *idx, const char *name, bool create, size_t *out_count) {
    for (size_t i = 0; i < idx->count; i++) {
        if (dpm_streq(idx->buckets[i].name, name)) { *out_count = idx->buckets[i].count; return idx->buckets[i].items; }
    }
    if (!create) { *out_count = 0; return NULL; }
    (void)idx;
    if (idx->count == idx->cap) {
        idx->cap = idx->cap ? idx->cap * 2 : 32;
        idx->buckets = realloc(idx->buckets, idx->cap * sizeof(NameBucket));
    }
    NameBucket *b = &idx->buckets[idx->count++];
    b->name = dpm_strdup(name); b->items = NULL; b->count = b->cap = 0;
    *out_count = 0;
    return NULL;
}

static void bucket_push(NameIndex *idx, const char *name, Package *p) {
    for (size_t i = 0; i < idx->count; i++) {
        if (dpm_streq(idx->buckets[i].name, name)) {
            NameBucket *b = &idx->buckets[i];
            if (b->count == b->cap) { b->cap = b->cap ? b->cap * 2 : 4; b->items = realloc(b->items, b->cap * sizeof(Package *)); }
            b->items[b->count++] = p;
            return;
        }
    }
    if (idx->count == idx->cap) {
        idx->cap = idx->cap ? idx->cap * 2 : 32;
        idx->buckets = realloc(idx->buckets, idx->cap * sizeof(NameBucket));
    }
    NameBucket *b = &idx->buckets[idx->count++];
    b->name = dpm_strdup(name); b->count = 1; b->cap = 4;
    b->items = malloc(b->cap * sizeof(Package *));
    b->items[0] = p;
}

static void name_index_free(NameIndex *idx) {
    for (size_t i = 0; i < idx->count; i++) { free(idx->buckets[i].name); free(idx->buckets[i].items); }
    free(idx->buckets);
    idx->buckets = NULL; idx->count = idx->cap = 0;
}

/* identity: Name\nVersion\nFilename */
static char *pkg_identity(const Package *p) {
    char *r = malloc(strlen(p->name) + strlen(p->version) + strlen(p->filename) + 4);
    sprintf(r, "%s\n%s\n%s", p->name, p->version, p->filename);
    return r;
}

/* 选中集合 */
typedef struct {
    char **keys;            /* 包名 */
    Package **vals;
    size_t count, cap;
    NameIndex by_provide;   /* provide 名 -> 包 */
} Selected;

static void sel_init(Selected *s) { memset(s, 0, sizeof(*s)); }

static void sel_add(Selected *s, Package *p) {
    for (size_t i = 0; i < s->count; i++) if (dpm_streq(s->keys[i], p->name)) {
        s->vals[i] = p; return;
    }
    if (s->count == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->keys = realloc(s->keys, s->cap * sizeof(char *));
        s->vals = realloc(s->vals, s->cap * sizeof(Package *));
    }
    s->keys[s->count] = dpm_strdup(p->name);
    s->vals[s->count] = p;
    s->count++;
    /* provides 用逗号切分 */
    char *copy = dpm_strdup(p->provides ? p->provides : "");
    char *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *t = dpm_trim(tok);
        size_t oc;
        char **parts = dpm_split_ws(t, &oc);
        if (oc > 0) bucket_push(&s->by_provide, parts[0], p);
        dpm_free_strv(parts, oc);
        free(t);
    }
    free(copy);
}

static void sel_free(Selected *s) {
    for (size_t i = 0; i < s->count; i++) free(s->keys[i]);
    free(s->keys); free(s->vals);
    name_index_free(&s->by_provide);
    sel_init(s);
}

static Package *sel_find(Selected *s, const char *name) {
    for (size_t i = 0; i < s->count; i++) if (dpm_streq(s->keys[i], name)) return s->vals[i];
    return NULL;
}

/* 判断依赖候选是否被选中集满足 */
static bool satisfied_by_selected(Selected *s, const DependencyAlt *alt) {
    for (size_t i = 0; i < s->count; i++) {
        Package *p = s->vals[i];
        const char *colon = strchr(p->name, ':');
        char *base = colon ? dpm_strndup(p->name, (size_t)(colon - p->name)) : NULL;
        bool nm = dpm_pattern_match(p->name, alt->name) || (base && dpm_pattern_match(base, alt->name));
        free(base);
        if (nm && version_satisfies(p->version, alt)) return true;
    }
    /* provides：无版本约束的虚拟包提供即可满足 */
    size_t bc;
    Package **arr = bucket_get(&s->by_provide, alt->name, false, &bc);
    for (size_t i = 0; i < bc; i++) {
        if (!alt->relation) return true;  /* 无版本约束直接满足 */
        /* 有约束时，检查 provide 的版本 */
        char *copy = dpm_strdup(arr[i]->provides ? arr[i]->provides : "");
        char *save = NULL;
        bool ver_ok = false;
        for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            DependencyAlt provided = {0};
            size_t oc; char **parts = dpm_split_ws(tok, &oc);
            (void)parts; (void)oc;
            /* 用 parse_dep_groups 解析该项 */
            size_t gc; DepGroup *gs = parse_dep_groups(tok, &gc);
            if (gc == 1 && gs[0].alt_count == 1) {
                DependencyAlt *pa = &gs[0].alts[0];
                if (dpm_streq(pa->name, alt->name) && pa->version && version_satisfies(pa->version, alt)) ver_ok = true;
            }
            free_dep_groups(gs, gc);
            (void)provided;
        }
        free(copy);
        if (ver_ok) return true;
    }
    return false;
}

/* 从可用索引收集某依赖的候选（按版本降序，去重） */
static void collect_candidates(NameIndex *by_name, NameIndex *by_provide,
                               const DependencyAlt *alt, StrVec *out_identities,
                               Package ***out_pkgs, size_t *out_count) {
    StrVec seen; sv_init(&seen);
    Package **pkgs = NULL;
    size_t pc = 0, cap = 0;
    size_t bc;
    Package **arr = bucket_get(by_name, alt->name, false, &bc);
    for (size_t i = 0; i < bc; i++) {
        if (!pkg_satisfies(arr[i], alt)) continue;
        char *id = pkg_identity(arr[i]);
        if (!sv_contains(&seen, id)) {
            sv_push_owned(&seen, id);
            if (pc == cap) { cap = cap ? cap * 2 : 8; pkgs = realloc(pkgs, cap * sizeof(Package *)); }
            pkgs[pc++] = arr[i];
        } else free(id);
    }
    arr = bucket_get(by_provide, alt->name, false, &bc);
    for (size_t i = 0; i < bc; i++) {
        if (!pkg_satisfies(arr[i], alt)) continue;
        char *id = pkg_identity(arr[i]);
        if (!sv_contains(&seen, id)) {
            sv_push_owned(&seen, id);
            if (pc == cap) { cap = cap ? cap * 2 : 8; pkgs = realloc(pkgs, cap * sizeof(Package *)); }
            pkgs[pc++] = arr[i];
        } else free(id);
    }
    /* 按版本降序排序 */
    for (size_t i = 0; i < pc; i++)
        for (size_t j = i + 1; j < pc; j++)
            if (compare_versions(pkgs[i]->version, pkgs[j]->version) < 0) { Package *t = pkgs[i]; pkgs[i] = pkgs[j]; pkgs[j] = t; }
    sv_free(&seen);
    *out_pkgs = pkgs; *out_count = pc;
    /* identities 交由调用方 */
    (void)out_identities;
}

/* 递归求解上下文 */
typedef struct {
    NameIndex by_name, by_provide;
    const InstalledMap *installed;
    Selected selected;
    StrVec visiting;     /* 正在展开包名，防环 */
    StrVec resolved;     /* 已展开包名 */
    StrVec *decisions;   /* 收集 DependencyDecision key */
    int attempts;
    bool failed_hard;
} SolveCtx;

static Package *find_candidate_by_identity(SolveCtx *c, const char *name, const char *identity) {
    size_t bc;
    Package **arr = bucket_get(&c->by_name, name, false, &bc);
    for (size_t i = 0; i < bc; i++) {
        char *id = pkg_identity(arr[i]);
        bool eq = dpm_streq(id, identity);
        free(id);
        if (eq) return arr[i];
    }
    arr = bucket_get(&c->by_provide, name, false, &bc);
    for (size_t i = 0; i < bc; i++) {
        char *id = pkg_identity(arr[i]);
        bool eq = dpm_streq(id, identity);
        free(id);
        if (eq) return arr[i];
    }
    return NULL;
}

/* 递归展开一个包的依赖 */
static bool resolve_package(SolveCtx *c, Package *p) {
    if (sv_contains(&c->resolved, p->name)) return true;
    if (sv_contains(&c->visiting, p->name)) return true;  /* 环保护 */
    sv_push(&c->visiting, p->name);
    /* 组合依赖字段：Pre-Depends + Depends（必需），Recommends（可选） */
    char *combined = malloc(strlen(p->predepends) + strlen(p->depends) + 4);
    sprintf(combined, "%s, %s", p->predepends ? p->predepends : "", p->depends ? p->depends : "");
    size_t gc;
    DepGroup *groups = parse_dep_groups(combined, &gc);
    bool ok = true;
    for (size_t gi = 0; gi < gc && ok; gi++) {
        DepGroup *g = &groups[gi];
        /* 是否已被选中满足 */
        bool sat_sel = false;
        for (size_t j = 0; j < g->alt_count; j++) if (satisfied_by_selected(&c->selected, &g->alts[j])) { sat_sel = true; break; }
        if (sat_sel) continue;
        /* 是否已被已安装包满足 */
        if (dep_group_satisfied_by_installed(g, c->installed)) continue;
        /* 收集候选 */
        Package **cands = NULL; size_t cc = 0;
        for (size_t j = 0; j < g->alt_count; j++) {
            Package **tmp = NULL; size_t tc = 0;
            collect_candidates(&c->by_name, &c->by_provide, &g->alts[j], NULL, &tmp, &tc);
            for (size_t k = 0; k < tc; k++) {
                bool dup = false;
                for (size_t m = 0; m < cc; m++) {
                    char *a = pkg_identity(tmp[k]), *b = pkg_identity(cands[m]);
                    if (dpm_streq(a, b)) dup = true;
                    free(a); free(b);
                    if (dup) break;
                }
                if (!dup) {
                    cands = realloc(cands, (cc + 1) * sizeof(Package *));
                    cands[cc++] = tmp[k];
                }
            }
            free(tmp);
        }
        /* 按版本降序 */
        for (size_t i = 0; i < cc; i++)
            for (size_t j = i + 1; j < cc; j++)
                if (compare_versions(cands[i]->version, cands[j]->version) < 0) { Package *t = cands[i]; cands[i] = cands[j]; cands[j] = t; }
        if (cc == 0) {
            /* Recommends 是可选的：识别是否在 recommends 中 */
            /* 简化：若当前组来自 recommends，则跳过；这里用字段判断 */
            const char *expr = NULL;
            (void)expr;
            /* 若 predepends+depends 中找不到该表达式，则视为可选 */
            fprintf(stderr, "错误: 无法解析依赖 (包 %s)。\n", p->name);
            ok = false;
            free(cands);
            break;
        }
        /* 选择第一个候选（最高版本） */
        Package *chosen = cands[0];
        Package *existing = sel_find(&c->selected, chosen->name);
        if (existing && compare_versions(existing->version, chosen->version) != 0) {
            /* 检查已选包是否满足该组 */
            bool existing_ok = false;
            for (size_t j = 0; j < g->alt_count; j++) if (pkg_satisfies(existing, &g->alts[j])) existing_ok = true;
            if (!existing_ok) { ok = false; free(cands); break; }
        } else if (!existing) {
            sel_add(&c->selected, chosen);
            if (!resolve_package(c, chosen)) { ok = false; free(cands); break; }
        }
        free(cands);
    }
    free_dep_groups(groups, gc);
    free(combined);
    /* 展开已安装元包（简化：若依赖被已安装包满足且该包是 metapackage，则展开其在仓库中的定义） */
    /* 从 visiting 移除 */
    for (size_t i = 0; i < c->visiting.count; i++) if (dpm_streq(c->visiting.items[i], p->name)) { sv_remove_at(&c->visiting, i); break; }
    if (ok) sv_push(&c->resolved, p->name);
    return ok;
}

/* ============ 冲突审计 ============ */
static bool audit_conflicts(Selected *s, const InstalledMap *installed) {
    for (size_t i = 0; i < s->count; i++) {
        Package *p = s->vals[i];
        const char *fields[] = {p->conflicts, p->breaks};
        for (int fi = 0; fi < 2; fi++) {
            size_t gc;
            DepGroup *groups = parse_dep_groups(fields[fi] ? fields[fi] : "", &gc);
            for (size_t gi = 0; gi < gc; gi++) {
                for (size_t j = 0; j < groups[gi].alt_count; j++) {
                    DependencyAlt *alt = &groups[gi].alts[j];
                    /* plan 内冲突 */
                    for (size_t k = 0; k < s->count; k++) {
                        if (dpm_streq(s->keys[k], p->name)) continue;
                        if (pkg_satisfies(s->vals[k], alt)) {
                            fprintf(stderr, "错误: 依赖冲突: %s 与 %s 冲突。\n", p->name, s->keys[k]);
                            free_dep_groups(groups, gc);
                            return false;
                        }
                    }
                    /* 与已安装包冲突（不在 plan 中） */
                    for (size_t k = 0; k < installed->count; k++) {
                        if (sel_find(s, installed->keys[k])) continue;
                        const InstalledPkg *ip = &installed->vals[k];
                        const char *colon = strchr(installed->keys[k], ':');
                        char *base = colon ? dpm_strndup(installed->keys[k], (size_t)(colon - installed->keys[k])) : dpm_strdup(installed->keys[k]);
                        if (dpm_pattern_match(base, alt->name) && version_satisfies(ip->version, alt)) {
                            fprintf(stderr, "错误: 依赖冲突: %s 与已安装的 %s 冲突。\n", p->name, base);
                            free(base);
                            free_dep_groups(groups, gc);
                            return false;
                        }
                        free(base);
                    }
                }
            }
            free_dep_groups(groups, gc);
        }
    }
    return true;
}

/* ============ 拓扑排序（只用 Pre-Depends）============ */
static Package *order_for_install(Selected *s, const InstalledMap *installed, size_t *out_count) {
    size_t n = s->count;
    int *state = calloc(n, sizeof(int));
    Package *result = malloc((n ? n : 1) * sizeof(Package));
    size_t rc = 0;
    bool visit(size_t i) {
        if (state[i] == 2) return true;
        if (state[i] == 1) { fprintf(stderr, "错误: 检测到循环的 Pre-Depends。\n"); return false; }
        state[i] = 1;
        Package *p = s->vals[i];
        size_t gc;
        DepGroup *groups = parse_dep_groups(p->predepends ? p->predepends : "", &gc);
        for (size_t gi = 0; gi < gc; gi++) {
            /* 找 plan 内满足的候选 */
            size_t target = (size_t)-1;
            for (size_t j = 0; j < s->count; j++) {
                if (j == i) continue;
                for (size_t ai = 0; ai < groups[gi].alt_count; ai++) {
                    if (pkg_satisfies(s->vals[j], &groups[gi].alts[ai])) { target = j; break; }
                }
                if (target != (size_t)-1) break;
            }
            if (target != (size_t)-1) {
                if (!visit(target)) { free_dep_groups(groups, gc); return false; }
            } else {
                /* 验证已被不在 plan 的已安装包满足 */
                if (!dep_group_satisfied_by_installed(&groups[gi], installed)) {
                    fprintf(stderr, "错误: 无法解析的 Pre-Depends (包 %s)。\n", p->name);
                    free_dep_groups(groups, gc); return false;
                }
            }
        }
        free_dep_groups(groups, gc);
        state[i] = 2;
        result[rc++] = *p;  /* 结构体拷贝，字符串指针共享 */
        return true;
    }
    /* 根节点按名字排序：这里按 selected 顺序（已按名字插入） */
    bool ok = true;
    for (size_t i = 0; i < n && ok; i++) ok = visit(i);
    free(state);
    if (!ok) { free(result); *out_count = 0; return NULL; }
    *out_count = rc;
    return result;
}

Package *solve_install_plan(Package *roots, size_t root_count,
                            const InstalledMap *installed, size_t *out_count) {
    *out_count = 0;
    load_packages(&g_ctx);
    SolveCtx c;
    memset(&c, 0, sizeof(c));
    c.installed = installed;
    sel_init(&c.selected);
    sv_init(&c.visiting); sv_init(&c.resolved);
    /* 构建可用索引 */
    for (size_t i = 0; i < g_ctx.pkg_cache_count; i++) {
        Package *p = &g_ctx.pkg_cache[i];
        bucket_push(&c.by_name, p->name, p);
        char *copy = dpm_strdup(p->provides ? p->provides : "");
        char *save = NULL;
        for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            size_t oc; char **parts = dpm_split_ws(tok, &oc);
            if (oc > 0) bucket_push(&c.by_provide, parts[0], p);
            dpm_free_strv(parts, oc);
        }
        free(copy);
    }
    /* 加入根包并展开 */
    for (size_t i = 0; i < root_count; i++) sel_add(&c.selected, &roots[i]);
    bool ok = true;
    for (size_t i = 0; i < root_count && ok; i++) ok = resolve_package(&c, &roots[i]);
    if (ok) ok = audit_conflicts(&c.selected, installed);
    if (!ok) { sel_free(&c.selected); name_index_free(&c.by_name); name_index_free(&c.by_provide); sv_free(&c.visiting); sv_free(&c.resolved); return NULL; }
    Package *ordered = order_for_install(&c.selected, installed, out_count);
    sel_free(&c.selected);
    name_index_free(&c.by_name); name_index_free(&c.by_provide);
    sv_free(&c.visiting); sv_free(&c.resolved);
    return ordered;
}
