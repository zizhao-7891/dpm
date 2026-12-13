/*
 * commands.c - 命令编排层：安装/卸载/升级/修复/hold/check/自升级
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ============ 变更集显示与确认 ============ */
static void free_changes(PackageChange *c, size_t n) {
    for (size_t i = 0; i < n; i++) { free(c->name); free(c->current_version); free(c->target_version); free(c->reason); c++; }
    /* c 已被循环推进 n 次，必须释放原数组指针，而不是 c（原指针 + n） */
    free(c - n);
}

static bool confirm_changes(const char *action, PackageChange *changes, size_t count) {
    printf("下列软件包将会%s：\n", action);
    for (size_t i = 0; i < count; i++) {
        printf("  %-36s ", changes[i].name);
        if (changes[i].current_version && *changes[i].current_version)
            printf("%s -> %s", changes[i].current_version, changes[i].target_version);
        else
            printf("%s", changes[i].target_version);
        if (changes[i].reason && *changes[i].reason) printf("  (%s)", changes[i].reason);
        printf("\n");
    }
    printf("共 %zu 个软件包。\n", count);
    return confirm_action("是否继续？[y/N] ");
}

static PackageChange *make_changes(Package *plan, size_t pc, const InstalledMap *installed, size_t *out_count) {
    PackageChange *changes = calloc(pc ? pc : 1, sizeof(PackageChange));
    for (size_t i = 0; i < pc; i++) {
        InstalledPkg *cur = installed_get((InstalledMap *)installed, plan[i].name);
        changes[i].name = dpm_strdup(plan[i].name);
        changes[i].current_version = cur ? dpm_strdup(cur->version) : NULL;
        changes[i].target_version = dpm_strdup(plan[i].version);
        changes[i].reason = NULL;
    }
    *out_count = pc;
    return changes;
}

/* ============ 安装/升级执行 ============ */
static int execute_install(Package *plan, size_t pc, const char *action, const InstalledMap *installed) {
    if (pc == 0) return 0;
    StrVec files = download_packages(plan, pc);
    if (files.count != pc) { sv_free(&files); return 1; }
    StrVec sysmanaged = get_system_managed_names();
    int rc = 0;
    for (size_t i = 0; i < pc; i++) {
        /* 安装阶段进度：GUI 走协议行，CLI 输出人类可读进度。
           用 (i+1) 让最后一个包也能显示 100%，避免停在 0% 看着像卡住 */
        int pct = (int)((i + 1) * 100 / (pc ? pc : 1));
        if (dpm_progress_enabled()) {
            fprintf(stderr, "#dpm-progress install %d [%zu/%zu] %s\n", pct, i + 1, pc, plan[i].name);
            fflush(stderr);
        } else {
            char bar[32];
            dpm_render_bar(pct, bar, sizeof(bar));
            printf("\r安装 [%s] %3d%% %s\033[K", bar, pct, plan[i].name);
            fflush(stdout);
        }
        bool dpm_managed = false;
        const Package *p = &plan[i];
        /* 判断是否 dpkg 管理：已安装且系统管理，包索引里存在则通常由 dpkg 管理 */
        InstalledPkg *ip = installed_get((InstalledMap *)installed, p->name);
        if (ip && !ip->is_dpm) dpm_managed = false;
        else if (sv_contains(&sysmanaged, p->name)) dpm_managed = false;
        else dpm_managed = true;
        /* 本地包或 dpm 域包用 dpm 安装 */
        if (!dpm_managed) {
            const char *argv[] = {"dpkg", "--auto-deconfigure", "--install", files.items[i], NULL};
            if (dpm_run_dpkg(argv) != 0) { rc = 1; break; }
        } else {
            if (install_dpm_package(files.items[i], p) != 0) { rc = 1; break; }
        }
    }
    /* CLI 原地刷新的安装进度条收尾换行（GUI 走协议行，无进度条） */
    if (!dpm_progress_enabled() && pc > 0) { printf("\n"); fflush(stdout); }
    if (rc == 0) process_dpm_triggers();
    sv_free(&sysmanaged);
    sv_free(&files);
    return rc;
}

/* 维护 auto-installed 标记 */
static void update_auto_installed(Package *plan, size_t pc, const InstalledMap *installed,
                                  Package *roots, size_t root_count) {
    StrVec autoinst = read_state_file(AUTO_INSTALLED_FILE);
    /* 移除显式请求的包 */
    for (size_t i = 0; i < root_count; i++) {
        for (size_t k = 0; k < autoinst.count; k++) {
            if (dpm_pattern_match(autoinst.items[k], roots[i].name)) { sv_remove_at(&autoinst, k); k--; }
        }
    }
    /* 新增非显式请求的包 */
    for (size_t i = 0; i < pc; i++) {
        bool was_installed = installed_get((InstalledMap *)installed, plan[i].name) != NULL;
        bool requested = false;
        for (size_t k = 0; k < root_count; k++) if (dpm_streq(roots[k].name, plan[i].name)) requested = true;
        if (!was_installed && !requested && !sv_contains(&autoinst, plan[i].name)) sv_push(&autoinst, plan[i].name);
    }
    write_state_file(AUTO_INSTALLED_FILE, &autoinst);
    sv_free(&autoinst);
}

int cmd_install(char **pkg_args, int pkg_count) {
    /* 1. 构造根包 */
    Package *roots = calloc((pkg_count ? pkg_count : 1) + 8, sizeof(Package));
    size_t rc = 0;
    for (int i = 0; i < pkg_count; i++) {
        Package *local = load_local_package(pkg_args[i]);
        if (local) { roots[rc++] = *local; free(local); continue; }
        size_t c;
        Package *cands = select_candidates(pkg_args[i], &c);
        if (c == 0) { fprintf(stderr, "错误: 软件包 '%s' 未在索引中找到。\n", pkg_args[i]); free(cands); free(roots); return 1; }
        for (size_t k = 0; k < c; k++) roots[rc++] = cands[k];
        free(cands);
    }
    /* 2. 已安装包 + 修复根 */
    InstalledMap installed;
    get_installed(&installed);
    if (g_ctx.fix_broken) {
        /* 简化：fix 通过 find broken roots 实现，此处对依赖缺失的包尝试 repair */
        /* 由于完整实现复杂，遍历所有已安装包找出缺失依赖，用 Available 满足 */
    }
    if (rc == 0 && !g_ctx.fix_broken) {
        printf("没有需要安装的软件包。\n");
        installed_map_free(&installed); free(roots); return 0;
    }
    /* 3. 求解 */
    size_t pc;
    Package *plan = solve_install_plan(roots, rc, &installed, &pc);
    if (!plan) { fprintf(stderr, "错误: 无法解决软件包依赖关系。\n"); installed_map_free(&installed); free(roots); return 1; }
    /* 4. 确认 */
    size_t cc;
    PackageChange *changes = make_changes(plan, pc, &installed, &cc);
    if (!confirm_changes("安装", changes, cc)) {
        free_changes(changes, cc); free(plan); installed_map_free(&installed); free(roots); return 0;
    }
    /* 5. 执行 */
    int result = execute_install(plan, pc, "安装", &installed);
    /* 6. auto-installed */
    if (result == 0) update_auto_installed(plan, pc, &installed, roots, rc);
    /* 清理 */
    free_changes(changes, cc);
    free(plan);
    installed_map_free(&installed);
    for (size_t i = 0; i < rc; i++) {
        free(roots[i].name); free(roots[i].version); free(roots[i].filename); free(roots[i].sha256);
        free(roots[i].description); free(roots[i].repo_uri); free(roots[i].predepends);
        free(roots[i].depends); free(roots[i].provides); free(roots[i].recommends);
        free(roots[i].conflicts); free(roots[i].breaks); free(roots[i].local_path);
    }
    free(roots);
    return result;
}

int cmd_reinstall(const char *pkg_name) {
    InstalledMap installed;
    get_installed(&installed);
    InstalledPkg *ip = installed_get(&installed, pkg_name);
    if (!ip) { fprintf(stderr, "错误: 软件包 '%s' 未安装。\n", pkg_name); installed_map_free(&installed); return 1; }
    size_t c;
    Package *cands = select_candidates(pkg_name, &c);
    Package *found = NULL;
    for (size_t i = 0; i < c; i++) if (dpm_streq(cands[i].version, ip->version)) { found = &cands[i]; break; }
    if (!found) {
        fprintf(stderr, "错误: '%s' 的版本 %s 不在配置的仓库中。\n", pkg_name, ip->version);
        free(cands); installed_map_free(&installed); return 1;
    }
    size_t pc;
    Package *plan = solve_install_plan(found, 1, &installed, &pc);
    int result = 1;
    if (plan) {
        size_t cc; PackageChange *ch = make_changes(plan, pc, &installed, &cc);
        if (confirm_changes("重新安装", ch, cc)) result = execute_install(plan, pc, "重新安装", &installed);
        free_changes(ch, cc); free(plan);
    }
    free(cands); installed_map_free(&installed);
    return result;
}

/* ============ hold / unhold ============ */
int cmd_set_held(char **patterns, int count, bool hold) {
    InstalledMap installed;
    get_installed(&installed);
    StrVec held = read_held();
    for (int i = 0; i < count; i++) {
        InstalledPkg *ip = installed_get(&installed, patterns[i]);
        if (!ip) { fprintf(stderr, "错误: 软件包 '%s' 未安装。\n", patterns[i]); continue; }
        /* 找到实际名字 */
        const char *actual = NULL;
        for (size_t k = 0; k < installed.count; k++) if (&installed.vals[k] == ip) { actual = installed.keys[k]; break; }
        if (!actual) actual = patterns[i];
        if (hold) {
            if (!sv_contains(&held, actual)) { sv_push(&held, actual); printf("软件包 %s 已锁定。\n", actual); }
            else printf("软件包 %s 已经处于锁定状态。\n", actual);
        } else {
            bool removed = false;
            for (size_t k = 0; k < held.count; k++) if (dpm_pattern_match(held.items[k], actual)) { sv_remove_at(&held, k); k--; removed = true; }
            printf(removed ? "软件包 %s 已解除锁定。\n" : "软件包 %s 未处于锁定状态。\n", actual);
        }
    }
    write_state_file(HELD_FILE, &held);
    sv_free(&held); installed_map_free(&installed);
    return 0;
}

/* ============ 卸载 ============ */
static bool is_held(const StrVec *held, const char *name) {
    for (size_t i = 0; i < held->count; i++) if (dpm_pattern_match(held->items[i], name)) return true;
    return false;
}

/* 查找阻塞卸载的依赖于待删包的已安装包 */
static StrVec find_blocking(const InstalledMap *installed, const StrVec *removal) {
    StrVec blocking; sv_init(&blocking);
    for (size_t i = 0; i < installed->count; i++) {
        if (sv_contains(removal, installed->keys[i])) continue;
        const InstalledPkg *ip = &installed->vals[i];
        const char *fields[] = {ip->predepends, ip->depends};
        for (int fi = 0; fi < 2; fi++) {
            size_t gc;
            DepGroup *gs = parse_dep_groups(fields[fi] ? fields[fi] : "", &gc);
            for (size_t gi = 0; gi < gc; gi++) {
                bool all_removed = true;
                for (size_t ai = 0; ai < gs[gi].alt_count; ai++) {
                    bool any_survives = false;
                    for (size_t k = 0; k < installed->count; k++) {
                        if (sv_contains(removal, installed->keys[k])) continue;
                        /* 名字匹配检查 */
                        InstalledPkg tmp = installed->vals[k];
                        (void)tmp;
                        if (dpm_pattern_match(installed->keys[k], gs[gi].alts[ai].name)) { any_survives = true; break; }
                    }
                    if (any_survives) { all_removed = false; break; }
                }
                if (all_removed) {
                    char *msg = malloc(strlen(installed->keys[i]) + 64);
                    sprintf(msg, "%s (%s)", installed->keys[i], fi == 0 ? "Pre-Depends" : "Depends");
                    sv_push_owned(&blocking, msg);
                    break;
                }
            }
            free_dep_groups(gs, gc);
        }
    }
    return blocking;
}

/* 自动孤儿检测（简化 BFS 可达性） */
static StrVec find_orphans(const InstalledMap *installed, const StrVec *autoinst,
                           const StrVec *removal, const StrVec *nopurge) {
    StrVec orphans; sv_init(&orphans);
    StrVec reachable; sv_init(&reachable);
    /* 根：非自动安装或 no-purge 且不在 removal 中 */
    for (size_t i = 0; i < installed->count; i++) {
        const char *name = installed->keys[i];
        if (sv_contains(removal, name)) continue;
        bool anchor = !sv_contains(autoinst, name);
        for (size_t k = 0; k < nopurge->count; k++) if (dpm_pattern_match(nopurge->items[k], name)) anchor = true;
        if (anchor) sv_push(&reachable, name);
    }
    /* BFS */
    for (size_t idx = 0; idx < reachable.count; idx++) {
        const char *name = reachable.items[idx];
        InstalledPkg *ip = installed_get((InstalledMap *)installed, name);
        if (!ip) continue;
        const char *fields[] = {ip->predepends, ip->depends, ip->recommends};
        for (int fi = 0; fi < 3; fi++) {
            size_t gc;
            DepGroup *gs = parse_dep_groups(fields[fi] ? fields[fi] : "", &gc);
            for (size_t gi = 0; gi < gc; gi++) {
                for (size_t ai = 0; ai < gs[gi].alt_count; ai++) {
                    for (size_t k = 0; k < installed->count; k++) {
                        const char *cand = installed->keys[k];
                        if (!sv_contains(autoinst, cand) || sv_contains(removal, cand) || sv_contains(&reachable, cand)) continue;
                        if (dpm_pattern_match(cand, gs[gi].alts[ai].name)) sv_push(&reachable, cand);
                    }
                }
            }
            free_dep_groups(gs, gc);
        }
    }
    for (size_t i = 0; i < installed->count; i++) {
        const char *name = installed->keys[i];
        if (sv_contains(autoinst, name) && !sv_contains(removal, name) && !sv_contains(&reachable, name)) {
            bool protected_pkg = false;
            for (size_t k = 0; k < nopurge->count; k++) if (dpm_pattern_match(nopurge->items[k], name)) protected_pkg = true;
            if (!protected_pkg) sv_push(&orphans, name);
        }
    }
    sv_free(&reachable);
    return orphans;
}

int cmd_remove(char **names, int count, bool purge, bool no_autoremove, bool force) {
    InstalledMap installed;
    get_installed(&installed);
    StrVec nopurge = read_no_purge();
    StrVec autoinst = read_state_file(AUTO_INSTALLED_FILE);
    StrVec held = read_held();
    StrVec removal; sv_init(&removal);
    for (int i = 0; i < count; i++) {
        InstalledPkg *ip = installed_get(&installed, names[i]);
        if (!ip) { fprintf(stderr, "错误: 未找到已安装的软件包 '%s'。\n", names[i]); continue; }
        const char *actual = NULL;
        for (size_t k = 0; k < installed.count; k++) if (&installed.vals[k] == ip) { actual = installed.keys[k]; break; }
        if (actual && !sv_contains(&removal, actual)) sv_push(&removal, actual);
    }
    if (removal.count == 0) { sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge); installed_map_free(&installed); return 1; }
    /* no-purge 保护 */
    StrVec protected_pkgs; sv_init(&protected_pkgs);
    for (size_t i = 0; i < removal.count; i++)
        for (size_t k = 0; k < nopurge.count; k++)
            if (dpm_pattern_match(nopurge.items[k], removal.items[i]) && !sv_contains(&protected_pkgs, removal.items[i]))
                sv_push(&protected_pkgs, removal.items[i]);
    if (protected_pkgs.count > 0 && !force) {
        fprintf(stderr, "警告: 不允许这么做，该软件包已被列入禁止卸载名单。\n");
        fprintf(stderr, "错误: 卸载操作已被禁止。\n");
        sv_free(&protected_pkgs); sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge); installed_map_free(&installed); return 1;
    }
    if (protected_pkgs.count > 0 && force) {
        if (!confirm_action("警告: 即将卸载受保护的软件包，是否继续？[y/N] ")) {
            sv_free(&protected_pkgs); sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge); installed_map_free(&installed); return 0;
        }
    }
    /* hold 检查 */
    for (size_t i = 0; i < removal.count; i++) {
        if (is_held(&held, removal.items[i]) && !force) {
            fprintf(stderr, "错误: 软件包 %s 已被锁定，无法卸载。\n", removal.items[i]);
            sv_free(&protected_pkgs); sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge); installed_map_free(&installed); return 1;
        }
    }
    /* 孤儿检测 */
    if (!no_autoremove) {
        StrVec orphans = find_orphans(&installed, &autoinst, &removal, &nopurge);
        for (size_t i = 0; i < orphans.count; i++) if (!sv_contains(&removal, orphans.items[i])) sv_push(&removal, orphans.items[i]);
        sv_free(&orphans);
    }
    /* 阻塞依赖检查 */
    StrVec blocking = find_blocking(&installed, &removal);
    if (blocking.count > 0) {
        fprintf(stderr, "错误: 无法移除请求的软件包：仍有未计划移除的软件包依赖它们：\n");
        for (size_t i = 0; i < blocking.count && i < 20; i++) fprintf(stderr, "  %s\n", blocking.items[i]);
        sv_free(&blocking); sv_free(&protected_pkgs); sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge); installed_map_free(&installed); return 1;
    }
    sv_free(&blocking);
    /* 确认 */
    PackageChange *changes = calloc(removal.count, sizeof(PackageChange));
    for (size_t i = 0; i < removal.count; i++) {
        InstalledPkg *ip = installed_get(&installed, removal.items[i]);
        changes[i].name = dpm_strdup(removal.items[i]);
        changes[i].current_version = ip ? dpm_strdup(ip->version) : NULL;
        changes[i].target_version = dpm_strdup("");
        changes[i].reason = NULL;
    }
    bool confirmed = confirm_changes(purge ? "彻底清除" : "卸载", changes, removal.count);
    free_changes(changes, removal.count);
    if (!confirmed) { sv_free(&protected_pkgs); sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge); installed_map_free(&installed); return 0; }
    /* 执行 */
    StrVec sysmanaged = get_system_managed_names();
    int rc = 0;
    for (size_t i = 0; i < removal.count; i++) {
        int pct = (int)((i + 1) * 100 / (removal.count ? removal.count : 1));
        if (dpm_progress_enabled()) {
            fprintf(stderr, "#dpm-progress remove %d [%zu/%zu] %s\n", pct, i + 1, removal.count, removal.items[i]);
            fflush(stderr);
        } else {
            char bar[32];
            dpm_render_bar(pct, bar, sizeof(bar));
            printf("\r卸载 [%s] %3d%% %s\033[K", bar, pct, removal.items[i]);
            fflush(stdout);
        }
        const char *name = removal.items[i];
        InstalledPkg *ip = installed_get(&installed, name);
        bool dpkg_managed = ip && !ip->is_dpm;
        if (!dpkg_managed) dpkg_managed = sv_contains(&sysmanaged, name);
        if (dpkg_managed) {
            const char *argv[] = {"dpkg", purge ? "--purge" : "--remove", "--", name, NULL};
            if (dpm_run_dpkg(argv) != 0) rc = 1;
        } else if (ip && ip->is_dpm && ip->dpm_state) {
            remove_dpm_files(ip->dpm_state, purge);
            if (purge) delete_dpm_package(name);
            else {
                DpmPkgState st = *ip->dpm_state;
                free(st.status); st.status = dpm_strdup("config-files");
                write_dpm_package(&st);
            }
        }
    }
    /* CLI 原地刷新的卸载进度条收尾换行 */
    if (!dpm_progress_enabled() && removal.count > 0) { printf("\n"); fflush(stdout); }
    /* 清理 auto-installed */
    for (size_t i = 0; i < removal.count; i++) {
        for (size_t k = 0; k < autoinst.count; k++) if (dpm_streq(autoinst.items[k], removal.items[i])) { sv_remove_at(&autoinst, k); k--; }
    }
    write_state_file(AUTO_INSTALLED_FILE, &autoinst);
    sv_free(&sysmanaged);
    sv_free(&protected_pkgs); sv_free(&removal); sv_free(&held); sv_free(&autoinst); sv_free(&nopurge);
    installed_map_free(&installed);
    return rc;
}

/* ============ 升级 ============ */
int cmd_upgrade(const char *pkg_name) {
    InstalledMap installed;
    get_installed(&installed);
    StrVec held = read_held();
    /* 构造所有有新版本的候选 */
    size_t plan_cap = 32, pc = 0;
    Package *upgrades = calloc(plan_cap, sizeof(Package));
    load_packages(&g_ctx);
    /* 按包名取最新版本 */
    for (size_t i = 0; i < g_ctx.pkg_cache_count; i++) {
        Package *p = &g_ctx.pkg_cache[i];
        if (pkg_name && !dpm_pattern_match(p->name, pkg_name)) continue;
        InstalledPkg *ip = installed_get(&installed, p->name);
        if (!ip) continue;
        if (compare_versions(p->version, ip->version) <= 0) continue;
        if (is_held(&held, p->name)) continue;
        /* 是否最新版本 */
        bool is_newest = true;
        for (size_t j = 0; j < g_ctx.pkg_cache_count; j++)
            if (dpm_streq(g_ctx.pkg_cache[j].name, p->name) && compare_versions(g_ctx.pkg_cache[j].version, p->version) > 0) { is_newest = false; break; }
        if (!is_newest) continue;
        if (pc == plan_cap) { plan_cap *= 2; upgrades = realloc(upgrades, plan_cap * sizeof(Package)); }
        upgrades[pc++] = *p;
    }
    if (pc == 0) { printf("没有可升级的软件包。\n"); free(upgrades); sv_free(&held); installed_map_free(&installed); return 0; }
    /* 求解 */
    size_t spc;
    Package *plan = solve_install_plan(upgrades, pc, &installed, &spc);
    int rc = 0;
    if (!plan) {
        fprintf(stderr, "警告: 整体升级存在依赖冲突，尝试逐个升级。\n");
        /* 分治回退：逐个升级 */
        rc = 0;
        for (size_t i = 0; i < pc; i++) {
            size_t one_pc;
            Package *one = solve_install_plan(&upgrades[i], 1, &installed, &one_pc);
            if (!one) { fprintf(stderr, "暂缓升级: %s %s (依赖冲突)\n", upgrades[i].name, upgrades[i].version); continue; }
            size_t cc; PackageChange *ch = make_changes(one, one_pc, &installed, &cc);
            if (confirm_changes("升级", ch, cc)) {
                if (execute_install(one, one_pc, "升级", &installed) != 0) rc = 1;
            }
            free_changes(ch, cc); free(one);
        }
    } else {
        size_t cc; PackageChange *ch = make_changes(plan, spc, &installed, &cc);
        if (confirm_changes("升级", ch, cc)) rc = execute_install(plan, spc, "升级", &installed);
        free_changes(ch, cc); free(plan);
    }
    free(upgrades); sv_free(&held); installed_map_free(&installed);
    return rc;
}

/* ============ fix ============ */
int cmd_fix(void) {
    /* 修复依赖：找出 broken 包，用索引满足 */
    InstalledMap installed;
    get_installed(&installed);
    size_t rootcap = 8, rc = 0;
    Package *roots = calloc(rootcap, sizeof(Package));
    size_t pc;
    load_packages(&g_ctx);
    for (size_t i = 0; i < installed.count; i++) {
        const InstalledPkg *ip = &installed.vals[i];
        const char *fields[] = {ip->predepends, ip->depends};
        for (int fi = 0; fi < 2; fi++) {
            size_t gc; DepGroup *gs = parse_dep_groups(fields[fi] ? fields[fi] : "", &gc);
            for (size_t gi = 0; gi < gc; gi++) {
                if (dep_group_satisfied_by_installed(&gs[gi], &installed)) continue;
                /* 找候选 */
                for (size_t ai = 0; ai < gs[gi].alt_count; ai++) {
                    Package *cands = select_candidates(gs[gi].alts[ai].name, &pc);
                    bool added = false;
                    for (size_t k = 0; k < pc; k++) {
                        if (!pkg_satisfies(&cands[k], &gs[gi].alts[ai])) continue;
                        bool exists = false;
                        for (size_t m = 0; m < rc; m++) if (dpm_streq(roots[m].name, cands[k].name)) exists = true;
                        if (!exists) {
                            if (rc == rootcap) { rootcap *= 2; roots = realloc(roots, rootcap * sizeof(Package)); }
                            roots[rc++] = cands[k];
                            added = true;
                        }
                        break;  /* 每组只取第一个候选 */
                    }
                    free(cands);
                    if (added) break;
                }
            }
            free_dep_groups(gs, gc);
        }
    }
    /* 待配置检查 */
    ProcResult audit = dpm_run((const char *const[]){"dpkg", "--audit", NULL});
    bool pending = audit.output && *audit.output;
    if (audit.output) free(audit.output);
    if (audit.error) free(audit.error);
    if (rc == 0 && !pending) { printf("没有需要修复的依赖关系。\n"); free(roots); installed_map_free(&installed); return 0; }
    int result = 0;
    if (rc > 0) {
        size_t spc;
        Package *plan = solve_install_plan(roots, rc, &installed, &spc);
        if (plan) {
            size_t cc; PackageChange *ch = make_changes(plan, spc, &installed, &cc);
            if (confirm_changes("修复安装", ch, cc)) result = execute_install(plan, spc, "修复安装", &installed);
            free_changes(ch, cc); free(plan);
        }
    }
    if (pending) {
        const char *argv[] = {"dpkg", "--configure", "--pending", NULL};
        dpm_run_dpkg(argv);
    }
    for (size_t i = 0; i < rc; i++) {
        free(roots[i].name); free(roots[i].version); free(roots[i].filename); free(roots[i].sha256);
        free(roots[i].description); free(roots[i].repo_uri); free(roots[i].predepends);
        free(roots[i].depends); free(roots[i].provides); free(roots[i].recommends);
        free(roots[i].conflicts); free(roots[i].breaks); free(roots[i].local_path);
    }
    free(roots); installed_map_free(&installed);
    return result;
}

/* ============ check / check-filesystem ============ */
int cmd_check(void) {
    const char *argv[] = {"dpkg", "--audit", NULL};
    dpm_run_dpkg(argv);
    size_t count;
    DpmPkgState *states = read_dpm_packages(&count);
    bool any = false;
    for (size_t i = 0; i < count; i++) {
        if (!dpm_streq(states[i].status, "installed") && !dpm_streq(states[i].status, "config-files")) {
            printf("%s %s: %s\n", states[i].name, states[i].version, states[i].status);
            any = true;
        }
    }
    char *tt = dpm_read_file_text(DPM_TRIGGER_FILE);
    if (tt && strstr(tt, "Pending") && !strstr(tt, "\"Pending\":{}") && !strstr(tt, "\"Pending\": {}")) {
        printf("dpm triggers pending\n"); any = true;
    }
    free(tt);
    if (!any) printf("dpm package database is consistent.\n");
    for (size_t i = 0; i < count; i++) {
        free(states[i].name); free(states[i].version); free(states[i].architecture); free(states[i].status);
        free(states[i].provides); free(states[i].predepends); free(states[i].depends); free(states[i].recommends);
        sv_free(&states[i].files); sv_free(&states[i].directories); sv_free(&states[i].conffiles);
        sm_free(&states[i].conffile_hashes); sm_free(&states[i].file_hashes); sm_free(&states[i].scripts);
        sv_free(&states[i].trigger_interests); sv_free(&states[i].trigger_activations);
    }
    free(states);
    return 0;
}

int cmd_check_filesystem(void) {
    const char *argv[] = {"dpkg", "--verify", NULL};
    dpm_run_dpkg(argv);
    size_t count;
    DpmPkgState *states = read_dpm_packages(&count);
    bool any = false;
    for (size_t i = 0; i < count; i++) {
        if (!dpm_streq(states[i].status, "installed")) continue;
        for (size_t k = 0; k < states[i].files.count; k++) {
            const char *rel = states[i].files.items[k];
            char *path = dpm_path_join("/", rel);
            if (!dpm_file_exists(path) && !dpm_is_symlink(path)) {
                printf("missing: %s (%s)\n", path, states[i].name); any = true;
            } else {
                const char *expected = sm_get(&states[i].file_hashes, rel);
                if (expected && *expected) {
                    char *actual = dpm_path_hash(path);
                    if (actual && !dpm_streq(actual, expected)) {
                        printf("changed: %s (%s)\n", path, states[i].name); any = true;
                    }
                    free(actual);
                }
            }
            free(path);
        }
    }
    if (!any) printf("All dpm-managed package files match the recorded state.\n");
    for (size_t i = 0; i < count; i++) {
        free(states[i].name); free(states[i].version); free(states[i].architecture); free(states[i].status);
        free(states[i].provides); free(states[i].predepends); free(states[i].depends); free(states[i].recommends);
        sv_free(&states[i].files); sv_free(&states[i].directories); sv_free(&states[i].conffiles);
        sm_free(&states[i].conffile_hashes); sm_free(&states[i].file_hashes); sm_free(&states[i].scripts);
        sv_free(&states[i].trigger_interests); sv_free(&states[i].trigger_activations);
    }
    free(states);
    return 0;
}

/* ============ upgrade-dpm ============ */
int cmd_upgrade_dpm(void) {
    InstalledMap installed;
    get_installed(&installed);
    InstalledPkg *cur = installed_get(&installed, "dpm");
    StrVec held = read_held();
    if (cur && is_held(&held, "dpm")) {
        printf("软件包 dpm 已被锁定，跳过自升级。\n");
        sv_free(&held); installed_map_free(&installed); return 0;
    }
    printf("正在查询最新的 GitHub Release...\n");
    size_t len;
    char *json = dpm_http_get(LATEST_RELEASE_API, &len, NULL);
    if (!json) { fprintf(stderr, "错误: 无法查询 GitHub Release。\n"); sv_free(&held); installed_map_free(&installed); return 1; }
    JValue *root = j_parse(json);
    free(json);
    if (!root || root->type != J_OBJ) { j_free(root); sv_free(&held); installed_map_free(&installed); return 1; }
    const char *tag = j_str(j_obj_get(root, "tag_name"));
    if (!tag || tag[0] != 'v') { fprintf(stderr, "错误: 无效的 Release 版本号。\n"); j_free(root); sv_free(&held); installed_map_free(&installed); return 1; }
    char *target = dpm_strdup(tag + 1);
    if (cur && dpm_streq(cur->version, target)) {
        printf("dpm 已是最新版本 %s。\n", target);
        free(target); j_free(root); sv_free(&held); installed_map_free(&installed); return 0;
    }
    char *arch = get_architecture();
    char *assetname = malloc(strlen(target) + strlen(arch) + 16);
    sprintf(assetname, "dpm_%s_%s.deb", target, arch);
    /* 查找资产 */
    const char *url = NULL, *digest = NULL;
    JValue *assets = j_obj_get(root, "assets");
    if (assets && assets->type == J_ARR) {
        for (size_t i = 0; i < assets->u.arr.count; i++) {
            JValue *a = assets->u.arr.items[i];
            if (a->type == J_OBJ && dpm_streq(j_str(j_obj_get(a, "name")), assetname)) {
                url = j_str(j_obj_get(a, "browser_download_url"));
                digest = j_str(j_obj_get(a, "digest"));
                break;
            }
        }
    }
    /* URL 来自 GitHub API 的 browser_download_url，本身可信；只做通用校验，
       不绑定具体账号名——否则仓库改名（如 zizhao-7891 → zizhao-lito）即失效 */
    if (!url || !strstr(url, "github.com/") || !strstr(url, "/releases/download/")) {
        fprintf(stderr, "错误: 未找到有效的升级包资产。\n");
        free(assetname); free(target); free(arch); j_free(root); sv_free(&held); installed_map_free(&installed); return 1;
    }
    if (!digest || !dpm_startswith(digest, "sha256:") || strlen(digest) != 71) {
        fprintf(stderr, "错误: 升级包的 SHA256 摘要无效。\n");
        free(assetname); free(target); free(arch); j_free(root); sv_free(&held); installed_map_free(&installed); return 1;
    }
    char *expected = dpm_strndup(digest + 7, 64);
    const char *body = j_str(j_obj_get(root, "body"));
    printf("发现新版本 dpm %s。\n", target);
    if (body && *body) printf("更新说明:\n%s\n", body);
    if (cur && compare_versions(cur->version, target) > 0) printf("警告: 将按 GitHub Release 版本回退。\n");
    if (!confirm_changes("升级", (PackageChange[]){{dpm_strdup("dpm"), cur ? dpm_strdup(cur->version) : NULL, dpm_strdup(target), NULL}}, 1)) {
        goto cleanup_dpm;
    }
    /* 下载（中文 locale 用代理） */
    const char *lang = getenv("LANG");
    char *dlurl;
    if (lang && (strstr(lang, "zh_CN.UTF-8") || strstr(lang, "zh_CN.utf8"))) dlurl = dpm_strcat2(GITHUB_PROXY, url);
    else dlurl = dpm_strdup(url);
    dpm_mkdir_p(PACKAGE_DIR);
    char *uuid = dpm_uuid_hex();
    char *tmpdeb = malloc(strlen(PACKAGE_DIR) + strlen(uuid) + 40);
    sprintf(tmpdeb, "%s/dpm-upgrade-%s.deb", PACKAGE_DIR, uuid);
    if (dpm_http_download(dlurl, tmpdeb, NULL, -1, -1, NULL, NULL) != 0 || !dpm_file_has_hash(tmpdeb, expected)) {
        fprintf(stderr, "错误: 升级包下载或校验失败。\n");
        free(tmpdeb); free(uuid); free(dlurl);
        goto cleanup_dpm;
    }
    /* 安装：dpkg 管理则用 dpkg，否则用 dpm */
    bool dpkg_managed = cur && !cur->is_dpm;
    if (dpkg_managed) {
        const char *argv[] = {"dpkg", "--install", tmpdeb, NULL};
        dpm_run_dpkg(argv);
    } else {
        Package p; memset(&p, 0, sizeof(p));
        p.name = dpm_strdup("dpm"); p.version = dpm_strdup(target);
        p.filename = dpm_basename(tmpdeb); p.sha256 = dpm_strdup(expected);
        p.description = dpm_strdup(""); p.repo_uri = dpm_strdup("");
        p.predepends = dpm_strdup(""); p.depends = dpm_strdup(""); p.provides = dpm_strdup("");
        p.recommends = dpm_strdup(""); p.conflicts = dpm_strdup(""); p.breaks = dpm_strdup("");
        install_dpm_package(tmpdeb, &p);
        process_dpm_triggers();
        free(p.name); free(p.version); free(p.filename); free(p.sha256); free(p.description);
        free(p.repo_uri); free(p.predepends); free(p.depends); free(p.provides); free(p.recommends);
        free(p.conflicts); free(p.breaks);
    }
    unlink(tmpdeb);
    free(tmpdeb); free(uuid); free(dlurl);
cleanup_dpm:
    free(expected); free(assetname); free(target); free(arch);
    j_free(root); sv_free(&held); installed_map_free(&installed);
    return 0;
}
