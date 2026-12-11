/*
 * deps.c - Debian 依赖解析核心
 * 移植自 Program.cs 的 ParseDependencyGroups / CompareVersions /
 * PackageSatisfies / VersionSatisfies / WildcardMatch 等。
 */
#include "dpm.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ============ Debian 版本比较 ============ */
static bool is_digits(const char *s) {
    if (!s || !*s) return false;
    for (const char *p = s; *p; p++) if (!isdigit((unsigned char)*p)) return false;
    return true;
}

static int cmp_numeric_strings(const char *a, const char *b) {
    while (*a == '0') a++;
    while (*b == '0') b++;
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb) return la < lb ? -1 : 1;
    return strcmp(a, b);
}

static int version_char_order(char c) {
    if (c == '~') return -1;
    if (c == '\0') return 0;
    if (isalpha((unsigned char)c)) return (unsigned char)c;
    return (unsigned char)c + 256;
}

static int cmp_version_part(const char *a, const char *b) {
    size_t ai = 0, bi = 0;
    size_t alen = strlen(a), blen = strlen(b);
    while (ai < alen || bi < blen) {
        /* 跳过非数字部分并逐字符比较 */
        while ((ai < alen && !isdigit((unsigned char)a[ai])) ||
               (bi < blen && !isdigit((unsigned char)b[bi]))) {
            bool an = ai < alen && !isdigit((unsigned char)a[ai]);
            bool bn = bi < blen && !isdigit((unsigned char)b[bi]);
            int ao = an ? version_char_order(a[ai]) : 0;
            int bo = bn ? version_char_order(b[bi]) : 0;
            if (ao != bo) return ao < bo ? -1 : 1;
            if (an) ai++;
            if (bn) bi++;
        }
        /* 跳过前导零 */
        while (ai < alen && a[ai] == '0') ai++;
        while (bi < blen && b[bi] == '0') bi++;
        size_t ads = ai, bds = bi;
        while (ai < alen && isdigit((unsigned char)a[ai])) ai++;
        while (bi < blen && isdigit((unsigned char)b[bi])) bi++;
        size_t adl = ai - ads, bdl = bi - bds;
        if (adl != bdl) return adl < bdl ? -1 : 1;
        if (adl > 0) {
            int c = strncmp(a + ads, b + bds, adl);
            if (c != 0) return c;
        }
    }
    return 0;
}

int compare_versions(const char *left, const char *right) {
    if (!left || !right) return 0;
    /* epoch */
    const char *lc = strchr(left, ':'), *rc = strchr(right, ':');
    char *le = lc ? dpm_strndup(left, (size_t)(lc - left)) : dpm_strdup("0");
    char *re = rc ? dpm_strndup(right, (size_t)(rc - right)) : dpm_strdup("0");
    if (!is_digits(le) || !is_digits(re)) { free(le); free(re); return strcmp(left, right); }
    int ec = cmp_numeric_strings(le, re);
    free(le); free(re);
    if (ec != 0) return ec;

    const char *lu = lc ? lc + 1 : left;
    const char *ru = rc ? rc + 1 : right;
    /* revision: 最后一个 '-' */
    const char *ld = strrchr(lu, '-'), *rd = strrchr(ru, '-');
    char *lr = ld ? dpm_strdup(ld + 1) : dpm_strdup("0");
    char *rr = rd ? dpm_strdup(rd + 1) : dpm_strdup("0");
    char *lv = ld ? dpm_strndup(lu, (size_t)(ld - lu)) : dpm_strdup(lu);
    char *rv = rd ? dpm_strndup(ru, (size_t)(rd - ru)) : dpm_strdup(ru);
    int uc = cmp_version_part(lv, rv);
    int result = uc != 0 ? uc : cmp_version_part(lr, rr);
    free(lr); free(rr); free(lv); free(rv);
    return result;
}

/* ============ 依赖表达式解析 ============ */
/* 带括号深度感知的切分 */
static char **split_dep_expr(const char *expr, char sep, size_t *out_count) {
    size_t cap = 4, count = 0;
    char **arr = calloc(cap, sizeof(char *));
    size_t start = 0, depth = 0;
    for (size_t i = 0; expr[i]; i++) {
        if (expr[i] == '(') depth++;
        else if (expr[i] == ')') { if (depth) depth--; }
        else if (expr[i] == sep && depth == 0) {
            char *part = dpm_strndup(expr + start, i - start);
            char *t = dpm_trim(part); free(part);
            if (count == cap) { cap *= 2; arr = realloc(arr, cap * sizeof(char *)); }
            arr[count++] = t;
            start = i + 1;
        }
    }
    if (start < strlen(expr)) {
        char *part = dpm_strndup(expr + start, strlen(expr) - start);
        char *t = dpm_trim(part); free(part);
        if (count == cap) { cap *= 2; arr = realloc(arr, cap * sizeof(char *)); }
        arr[count++] = t;
    }
    *out_count = count;
    return arr;
}

/* 解析单个候选项 "name (>= 1.0)" 或 "name" */
static bool parse_alternative(const char *expr, DependencyAlt *out) {
    char *value = dpm_trim(expr);
    if (!*value) { free(value); return false; }
    char *vp = strchr(value, '(');
    char *relation = NULL, *version = NULL;
    if (vp) {
        char *ve = strchr(vp + 1, ')');
        if (!ve) { free(value); return false; }
        char *tail = dpm_trim(ve + 1);
        if (*tail) { free(tail); free(value); return false; }
        free(tail);
        char *inside = dpm_strndup(vp + 1, (size_t)(ve - vp - 1));
        size_t fc;
        char **fields = dpm_split_ws(inside, &fc);
        if (fc == 2) { relation = dpm_strdup(fields[0]); version = dpm_strdup(fields[1]); }
        else if (fc == 1) {
            const char *rels[] = {"<<", "<=", ">>", ">=", "==", "=", "<", ">"};
            for (size_t i = 0; i < 8; i++) {
                size_t rl = strlen(rels[i]);
                if (strncmp(fields[0], rels[i], rl) == 0 && strlen(fields[0]) > rl) {
                    relation = dpm_strdup(rels[i]);
                    version = dpm_strdup(fields[0] + rl);
                    break;
                }
            }
        }
        dpm_free_strv(fields, fc);
        free(inside);
        if (!relation || !version ||
            !(dpm_streq(relation,"=")||dpm_streq(relation,"==")||dpm_streq(relation,"<<")||
              dpm_streq(relation,"<")||dpm_streq(relation,"<=")||dpm_streq(relation,">>")||
              dpm_streq(relation,">")||dpm_streq(relation,">="))) {
            free(relation); free(version); free(value); return false;
        }
        *vp = '\0';  /* 截断括号及之后 */
    }
    char *namepart = dpm_trim(value);
    const char *colon = strchr(namepart, ':');
    char *name = colon ? dpm_strndup(namepart, (size_t)(colon - namepart)) : dpm_strdup(namepart);
    /* 校验名字 */
    bool valid = *name != '\0';
    for (const char *p = name; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p=='+' || *p=='-' || *p=='.')) { valid = false; break; }
    }
    if (!valid) { free(name); free(relation); free(version); free(value); return false; }
    out->name = name;
    out->relation = relation;
    out->version = version;
    free(value);
    return true;
}

DepGroup *parse_dep_groups(const char *expr, size_t *out_count) {
    *out_count = 0;
    if (!expr || !*expr) return NULL;
    size_t gc;
    char **groups = split_dep_expr(expr, ',', &gc);
    DepGroup *result = calloc(gc, sizeof(DepGroup));
    size_t rc = 0;
    for (size_t i = 0; i < gc; i++) {
        size_t ac;
        char **or_parts = split_dep_expr(groups[i], '|', &ac);
        DependencyAlt *alts = calloc(ac, sizeof(DependencyAlt));
        size_t alc = 0;
        for (size_t j = 0; j < ac; j++) {
            DependencyAlt alt = {0};
            if (parse_alternative(or_parts[j], &alt)) alts[alc++] = alt;
        }
        dpm_free_strv(or_parts, ac);
        if (alc > 0) { result[rc].alts = alts; result[rc].alt_count = alc; rc++; }
        else free(alts);
    }
    dpm_free_strv(groups, gc);
    *out_count = rc;
    return result;
}

void free_dep_groups(DepGroup *groups, size_t count) {
    if (!groups) return;
    for (size_t i = 0; i < count; i++) {
        for (size_t j = 0; j < groups[i].alt_count; j++) {
            free(groups[i].alts[j].name);
            free(groups[i].alts[j].relation);
            free(groups[i].alts[j].version);
        }
        free(groups[i].alts);
    }
    free(groups);
}

bool version_satisfies(const char *version, const DependencyAlt *dep) {
    if (!dep->relation || !dep->version) return true;
    int c = compare_versions(version, dep->version);
    if (dpm_streq(dep->relation, "=") || dpm_streq(dep->relation, "==")) return c == 0;
    if (dpm_streq(dep->relation, "<<") || dpm_streq(dep->relation, "<")) return c < 0;
    if (dpm_streq(dep->relation, "<=")) return c <= 0;
    if (dpm_streq(dep->relation, ">>") || dpm_streq(dep->relation, ">")) return c > 0;
    if (dpm_streq(dep->relation, ">=")) return c >= 0;
    return false;
}

bool pkg_satisfies(const Package *p, const DependencyAlt *dep) {
    if (dpm_pattern_match(p->name, dep->name) && version_satisfies(p->version, dep)) return true;
    /* Provides */
    size_t pc;
    char **provides = split_dep_expr(p->provides ? p->provides : "", ',', &pc);
    for (size_t i = 0; i < pc; i++) {
        DependencyAlt provided = {0};
        if (!parse_alternative(provides[i], &provided)) continue;
        bool nameok = dpm_pattern_match(provided.name, dep->name);
        if (nameok) {
            if (!dep->relation) { 
                free(provided.name); free(provided.relation); free(provided.version);
                dpm_free_strv(provides, pc);
                return true;
            }
            if (provided.version && version_satisfies(provided.version, dep)) {
                free(provided.name); free(provided.relation); free(provided.version);
                dpm_free_strv(provides, pc);
                return true;
            }
        }
        free(provided.name); free(provided.relation); free(provided.version);
    }
    dpm_free_strv(provides, pc);
    return false;
}

bool installed_satisfies(const InstalledPkg *ip, const DependencyAlt *dep) {
    /* 通过构造一个临时 Package 视图复用 pkg_satisfies */
    Package p = {0};
    p.name = (char *)ip->version ? NULL : NULL; /* name 由调用方上下文提供，此处不用 */
    /* 直接实现 */
    if (!dep) return false;
    /* 名字匹配需要外部名字；本函数由调用方在已知 name 时使用 installed_name_satisfies */
    (void)p;
    return false;
}

const char *get_base_name(const char *name) {
    if (!name) return name;
    const char *c = strchr(name, ':');
    return c ? name : name; /* 由调用方用 dpm_strndup 截取 */
}

bool dep_group_satisfied_by_installed(const DepGroup *g, const InstalledMap *installed) {
    /* 遍历每个 OR 分支，看是否有已安装包满足 */
    for (size_t j = 0; j < g->alt_count; j++) {
        const DependencyAlt *alt = &g->alts[j];
        for (size_t i = 0; i < installed->count; i++) {
            const char *pname = installed->keys[i];
            const InstalledPkg *ip = &installed->vals[i];
            /* 名字匹配（基名或全名） */
            const char *colon = strchr(pname, ':');
            char *base = colon ? dpm_strndup(pname, (size_t)(colon - pname)) : dpm_strdup(pname);
            bool nameok = dpm_pattern_match(base, alt->name) || dpm_pattern_match(pname, alt->name);
            bool ok = false;
            if (nameok) ok = version_satisfies(ip->version, alt);
            /* Provides 匹配 */
            if (!ok && ip->provides && *ip->provides) {
                size_t pc;
                char **prs = split_dep_expr(ip->provides, ',', &pc);
                for (size_t k = 0; k < pc && !ok; k++) {
                    DependencyAlt provided = {0};
                    if (!parse_alternative(prs[k], &provided)) continue;
                    if (dpm_pattern_match(provided.name, alt->name)) {
                        if (!alt->relation || (provided.version && version_satisfies(provided.version, alt))) ok = true;
                    }
                    free(provided.name); free(provided.relation); free(provided.version);
                }
                dpm_free_strv(prs, pc);
            }
            free(base);
            if (ok) return true;
        }
    }
    return false;
}
