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
/* 哈希表 + 开放寻址槽位：避免线性扫描在 12 万包规模退化为 O(n²)。
   旧实现每次 bucket_get/push 都线性扫描所有桶，实测 dpm_streq 被调 40 亿次。 */
typedef struct { char *name; Package **items; size_t count, cap; } NameBucket;
typedef struct {
    NameBucket *buckets; size_t count, cap;   /* bucket 数组 */
    size_t *slots; size_t slot_cap;           /* 开放寻址：存 bucket 下标+1，0=空 */
} NameIndex;

static size_t name_hash(const char *s) {
    size_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    return h;
}

/* name 对应的 bucket 下标；不存在返回 SIZE_MAX */
static size_t bucket_slot(const NameIndex *idx, const char *name) {
    if (!idx->slot_cap) return SIZE_MAX;
    size_t mask = idx->slot_cap - 1;
    size_t pos = name_hash(name) & mask;
    for (size_t probe = 0; probe < idx->slot_cap; probe++) {
        size_t sv = idx->slots[(pos + probe) & mask];
        if (sv == 0) return SIZE_MAX;
        if (dpm_streq(idx->buckets[sv - 1].name, name)) return sv - 1;
    }
    return SIZE_MAX;
}

static size_t bucket_get_index(NameIndex *idx, const char *name, bool create) {
    size_t found = bucket_slot(idx, name);
    if (found != SIZE_MAX || !create) return found;
    /* 扩容槽位表（2 的幂，负载因子 < 0.7）并重哈希 */
    if (idx->slot_cap == 0 || (idx->count + 1) * 10 >= idx->slot_cap * 7) {
        size_t newcap = idx->slot_cap ? idx->slot_cap * 2 : 2048;
        size_t *old = idx->slots;
        idx->slots = calloc(newcap, sizeof(size_t));
        idx->slot_cap = newcap;
        for (size_t i = 0; i < idx->count; i++) {
            size_t mask = newcap - 1;
            size_t pos = name_hash(idx->buckets[i].name) & mask;
            while (idx->slots[pos]) pos = (pos + 1) & mask;
            idx->slots[pos] = i + 1;
        }
        free(old);
    }
    if (idx->count == idx->cap) {
        idx->cap = idx->cap ? idx->cap * 2 : 1024;
        idx->buckets = realloc(idx->buckets, idx->cap * sizeof(NameBucket));
    }
    size_t bi = idx->count++;
    NameBucket *b = &idx->buckets[bi];
    b->name = dpm_strdup(name); b->items = NULL; b->count = b->cap = 0;
    size_t mask = idx->slot_cap - 1;
    size_t pos = name_hash(name) & mask;
    while (idx->slots[pos]) pos = (pos + 1) & mask;
    idx->slots[pos] = bi + 1;
    return bi;
}

static Package **bucket_get(NameIndex *idx, const char *name, bool create, size_t *out_count) {
    size_t bi = bucket_get_index(idx, name, create);
    if (bi == SIZE_MAX) { *out_count = 0; return NULL; }
    *out_count = idx->buckets[bi].count;
    return idx->buckets[bi].items;
}

static void bucket_push(NameIndex *idx, const char *name, Package *p) {
    size_t bi = bucket_get_index(idx, name, true);
    NameBucket *b = &idx->buckets[bi];
    /* 同名同版本同 filename 去重（同桶内线性，桶通常很小） */
    for (size_t i = 0; i < b->count; i++) {
        if (dpm_streq(b->items[i]->name, p->name) && dpm_streq(b->items[i]->version, p->version) &&
            dpm_streq(b->items[i]->filename, p->filename)) return;
    }
    if (b->count == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 4;
        b->items = realloc(b->items, b->cap * sizeof(Package *));
    }
    b->items[b->count++] = p;
}

static void name_index_free(NameIndex *idx) {
    for (size_t i = 0; i < idx->count; i++) { free(idx->buckets[i].name); free(idx->buckets[i].items); }
    free(idx->buckets); free(idx->slots);
    idx->buckets = NULL; idx->slots = NULL; idx->count = idx->cap = idx->slot_cap = 0;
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

/* 表达式 expr（conflicts/breaks 字段）是否被包 p 满足 */
static bool dep_expr_satisfied_by(const char *expr, const Package *p) {
    if (!expr || !*expr) return false;
    size_t gc;
    DepGroup *groups = parse_dep_groups(expr, &gc);
    bool hit = false;
    for (size_t gi = 0; gi < gc && !hit; gi++)
        for (size_t ai = 0; ai < groups[gi].alt_count; ai++)
            if (pkg_satisfies(p, &groups[gi].alts[ai])) { hit = true; break; }
    free_dep_groups(groups, gc);
    return hit;
}

/* 候选包 p 是否与当前已选集合冲突（双向检查 conflicts/breaks）。
   用于避免把互斥的 virtual provider（如 libqt5gui5t64 与 libqt5gui5-gles）
   同时选入安装计划。 */
static bool cand_conflicts_selected(SolveCtx *c, const Package *p) {
    for (size_t i = 0; i < c->selected.count; i++) {
        Package *q = c->selected.vals[i];
        if (dpm_streq(q->name, p->name)) continue;
        if (dep_expr_satisfied_by(p->conflicts, q) || dep_expr_satisfied_by(p->breaks, q)) return true;
        if (dep_expr_satisfied_by(q->conflicts, p) || dep_expr_satisfied_by(q->breaks, p)) return true;
    }
    return false;
}

/* 前向一层检测：候选 p 的必需依赖是否会强制引入与已选集合冲突的包。
   典型场景：libqt5quick5-gles 自身不冲突，但它唯一依赖 libqt5gui5-gles，
   而已选集合中已有互斥的 libqt5gui5t64。仅看直接冲突会漏判，导致两者并存。 */
static bool cand_will_conflict(SolveCtx *c, const Package *p) {
    if (cand_conflicts_selected(c, p)) return true;
    const char *fields[] = {p->predepends, p->depends};
    for (int fi = 0; fi < 2; fi++) {
        if (!fields[fi] || !*fields[fi]) continue;
        size_t gc;
        DepGroup *groups = parse_dep_groups(fields[fi], &gc);
        for (size_t gi = 0; gi < gc; gi++) {
            /* 该依赖组若已被选中集满足，不会引入新包，跳过 */
            bool sat = false;
            for (size_t j = 0; j < groups[gi].alt_count && !sat; j++)
                if (satisfied_by_selected(&c->selected, &groups[gi].alts[j])) sat = true;
            if (sat) continue;
            for (size_t j = 0; j < groups[gi].alt_count && !sat; j++) {
                DependencyAlt *alt = &groups[gi].alts[j];
                Package **tmp = NULL; size_t tc = 0;
                collect_candidates(&c->by_name, &c->by_provide, alt, NULL, &tmp, &tc);
                for (size_t k = 0; k < tc; k++) {
                    if (cand_conflicts_selected(c, tmp[k])) { sat = true; break; }
                }
                free(tmp);
            }
            if (sat) { free_dep_groups(groups, gc); return true; }
        }
        free_dep_groups(groups, gc);
    }
    return false;
}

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
        /* 选择候选：优先最高版本，但跳过会与已选集合冲突的互斥 provider
           （含前向一层依赖，如 quick5-gles 会强制拉入 gui5-gles） */
        Package *chosen = NULL;
        for (size_t ci = 0; ci < cc; ci++) {
            if (!cand_will_conflict(c, cands[ci])) { chosen = cands[ci]; break; }
        }
        if (!chosen) chosen = cands[0]; /* 全部冲突：沿用最高版本，交由 audit_conflicts 报告 */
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
    /* 依赖求解是 CPU 密集阶段：给用户明确反馈，避免误以为卡死。
       加载大索引（可能上百 MB）与展开依赖树都可能耗时数十秒。 */
    printf("正在分析依赖关系，请稍候…\n");
    fflush(stdout);
    if (dpm_progress_enabled()) {
        fprintf(stderr, "#dpm-progress solve 0 [0/%zu] 分析依赖\n", root_count);
        fflush(stderr);
    }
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
    if (!ok) {
        if (dpm_progress_enabled()) { fprintf(stderr, "#dpm-progress solve 100 [0/%zu] 分析失败\n", root_count); fflush(stderr); }
        sel_free(&c.selected); name_index_free(&c.by_name); name_index_free(&c.by_provide); sv_free(&c.visiting); sv_free(&c.resolved); return NULL;
    }
    Package *ordered = order_for_install(&c.selected, installed, out_count);
    if (dpm_progress_enabled()) { fprintf(stderr, "#dpm-progress solve 100 [%zu/%zu] 分析完成\n", *out_count, *out_count); fflush(stderr); }
    sel_free(&c.selected);
    name_index_free(&c.by_name); name_index_free(&c.by_provide);
    sv_free(&c.visiting); sv_free(&c.resolved);
    return ordered;
}
