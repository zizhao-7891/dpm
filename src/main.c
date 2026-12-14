/*
 * main.c - CLI 入口
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>

void print_usage(void) {
    printf("dpm - Debian package manager (C port)\n"
           "Usage:\n"
           "  dpm [-y | -n] COMMAND [ARGS...]\n"
           "  dpm update | up                 (update package indexes)\n"
           "  dpm check-sources               (validate configured sources)\n"
           "  dpm change-all-mirrors          (benchmark and save fastest mirror)\n"
           "  dpm source list                 (list repository entries)\n"
           "  dpm source add URI SUITE COMPONENT [...] (add a repository)\n"
           "  dpm source remove URI SUITE [COMPONENT ...]  (remove a repository)\n"
           "  dpm install PACKAGE|PATTERN|FILE.deb [...]  (install packages)\n"
           "  dpm fix | -f                    (repair broken dependencies)\n"
           "  dpm reinstall PACKAGE|PATTERN\n"
           "  dpm remove|uninstall PACKAGE [...] [--no-autoremove] [--force]\n"
           "  dpm purge PACKAGE [...] [--no-autoremove] [--force]\n"
           "  dpm hold|unhold PACKAGE|PATTERN [...]\n"
           "  dpm upgrade [PACKAGE|PATTERN]\n"
           "  dpm upgrade-dpm                 (self-upgrade from GitHub release)\n"
           "  dpm check                       (dpkg consistency audit)\n"
           "  dpm check-filesystem            (verify installed package files)\n"
           "  dpm download PACKAGE|PATTERN\n"
           "  dpm clear                       (clear downloaded .deb cache)\n"
           "  dpm search TERM\n"
           "  dpm gui                         (launch the GTK graphical interface)\n"
           "Options:\n"
           "  -y, --yes                 automatically confirm changes\n"
           "  -n, --no                  automatically cancel changes\n"
           "  -f, -fix, --fix-broken    repair broken dependencies\n"
           "  --no-autoremove           keep automatic orphan dependencies\n"
           "  --force                   allow removing no-purge protected packages\n"
           "  --verbose, --all-log      show detailed diagnostic output\n");
}

int dpm_cli_main(int argc, char **argv) {
    /* 初始化全局上下文 */
    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.confirm = CONFIRM_PROMPT;
    translations_init();

    bool assume_yes = false, assume_no = false, fix_broken = false, no_autoremove = false, force = false;
    bool already_elevated = false;
    bool from_gui = false;  /* GUI 派生任务：允许自动 pkexec；终端 CLI 要求 sudo */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes")) assume_yes = true;
        else if (!strcmp(argv[i], "-n") || !strcmp(argv[i], "--no")) assume_no = true;
        else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "-fix") || !strcmp(argv[i], "--fix-broken")) fix_broken = true;
        else if (!strcmp(argv[i], "--no-autoremove")) no_autoremove = true;
        else if (!strcmp(argv[i], "--force")) force = true;
        else if (!strcmp(argv[i], "--verbose") || !strcmp(argv[i], "--all-log")) g_ctx.verbose = true;
        else if (!strcmp(argv[i], "--progress")) g_ctx.progress = true;
        else if (!strcmp(argv[i], "--from-gui")) from_gui = true;  /* GUI 派生的任务 */
        else if (!strcmp(argv[i], "--_pkexec")) already_elevated = true;  /* 提权重入标记 */
    }
    if (assume_yes && assume_no) { fprintf(stderr, "Error: -y and -n cannot be used together.\n"); return 2; }
    g_ctx.confirm = assume_yes ? CONFIRM_YES : assume_no ? CONFIRM_NO : CONFIRM_PROMPT;
    g_ctx.fix_broken = fix_broken;
    g_ctx.no_autoremove = no_autoremove;
    g_ctx.force = force;

    /* 过滤全局选项，保留命令与参数 */
    char **args = calloc(argc + 1, sizeof(char *));
    int ac = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes") || !strcmp(argv[i], "-n") ||
            !strcmp(argv[i], "--no") || !strcmp(argv[i], "-f") || !strcmp(argv[i], "-fix") ||
            !strcmp(argv[i], "--fix-broken") || !strcmp(argv[i], "--no-autoremove") ||
            !strcmp(argv[i], "--force") || !strcmp(argv[i], "--verbose") || !strcmp(argv[i], "--all-log") ||
            !strcmp(argv[i], "--progress") || !strcmp(argv[i], "--from-gui") || !strcmp(argv[i], "--_pkexec"))
            continue;
        args[ac++] = argv[i];
    }
    if (fix_broken && ac == 0) { args[ac++] = "fix"; }
    if (fix_broken && ac > 0 && strcmp(args[0], "install") && strcmp(args[0], "fix") && strcmp(args[0], "fix-broken")) {
        fprintf(stderr, "Error: -f/--fix-broken can only be used with install or fix.\n");
        free(args); return 2;
    }

    /* root 权限：
       - 终端 CLI：不自动提权，提示用 sudo（避免终端里突然弹图形授权框）
       - GUI 派生任务（--from-gui）：经 pkexec 弹 PolicyKit 授权框提权
       只读命令（search/check 等）与 gui 本身允许普通用户直接运行 */
    if (ac > 0 && geteuid() != 0 && strcmp(args[0], "gui") && dpm_cmd_needs_root((const char *const *)args, ac)) {
        /* 已带提权重入标记却仍非 root → 提权失败，直接报错防死循环 */
        if (already_elevated) {
            fprintf(stderr, "错误: 提权失败，dpm 特权命令需要 root 权限。\n");
            free(args); return 1;
        }
        if (!from_gui) {
            /* 纯 CLI：保持传统行为，要求显式 sudo */
            fprintf(stderr, "错误: 该命令需要 root 权限，请使用 sudo 运行:\n  sudo dpm");
            for (int i = 1; i < argc; i++) fprintf(stderr, " %s", argv[i]);
            fprintf(stderr, "\n");
            free(args); return 1;
        }
        char self[PATH_MAX + 1] = {0};
        ssize_t n = readlink("/proc/self/exe", self, PATH_MAX);
        if (n <= 0) snprintf(self, sizeof(self), "/usr/bin/dpm");
        /* pkexec 只接受绝对路径；--_pkexec 标记防止提权后再次套娃 */
        char **pargv = calloc((size_t)argc + 3, sizeof(char *));
        int pi = 0;
        pargv[pi++] = "pkexec";
        pargv[pi++] = self;
        pargv[pi++] = "--_pkexec";
        for (int i = 1; i < argc; i++) pargv[pi++] = argv[i];
        fprintf(stderr, "dpm: 需要管理员权限，正在通过 pkexec 提权…\n");
        execvp("pkexec", pargv);
        fprintf(stderr, "错误: 找不到 pkexec（请安装 policykit-1），或使用 sudo 运行。\n");
        free(pargv); free(args); return 1;
    }
    if (ac == 0 || !strcmp(args[0], "--help") || !strcmp(args[0], "-h")) {
        print_usage();
        int rc = (ac == 0) ? 2 : 0;
        free(args); return rc;
    }
    if (no_autoremove && strcmp(args[0], "remove") && strcmp(args[0], "uninstall") && strcmp(args[0], "purge")) {
        fprintf(stderr, "Error: --no-autoremove can only be used with remove/uninstall/purge.\n");
        free(args); return 2;
    }
    if (force && strcmp(args[0], "remove") && strcmp(args[0], "uninstall") && strcmp(args[0], "purge")) {
        fprintf(stderr, "Error: --force can only be used with remove/uninstall/purge.\n");
        free(args); return 2;
    }
    /* gui 命令单独处理，不需要锁（GUI 内部按操作加锁） */
    if (!strcmp(args[0], "gui")) {
#ifdef WITH_GUI
        if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) {
            fprintf(stderr, "错误: 图形界面需要一个显示环境 (DISPLAY/WAYLAND_DISPLAY)。\n"
                            "请在桌面会话中运行，或使用 CLI 子命令。\n");
            free(args); return 1;
        }
        free(args);
        return dpm_gui_main(argc, argv);
#else
        fprintf(stderr, "错误: 此构建未启用 GUI 支持。\n");
        free(args); return 1;
#endif
    }

    /* 获取排他锁（只读命令跳过：无需写锁，且 /run/lock 非 root 不可写） */
    int lockfd = -1;
    bool readonly = !dpm_cmd_needs_root((const char *const *)args, ac);
    if (!readonly) {
        /* 部分精简系统无 /run/lock 目录，先确保存在（此处已提权为 root，可写） */
        dpm_mkdir_p("/run/lock");
        lockfd = open(LOCK_FILE, O_RDWR | O_CREAT, 0666);
        if (lockfd < 0) { perror("无法打开锁文件"); free(args); return 1; }
        if (flock(lockfd, LOCK_EX | LOCK_NB) != 0) {
            fprintf(stderr, "错误: 另一个 dpm 进程正在运行，请等待其结束后重试。\n");
            close(lockfd); free(args); return 1;
        }
        dpm_mkdir_p(INDEX_DIR);
        dpm_mkdir_p(PACKAGE_DIR);
    }

    int result = 0;
    const char *cmd = args[0];
    if (!strcmp(cmd, "update") || !strcmp(cmd, "up")) {
        if (ac != 1) { fprintf(stderr, "用法: dpm update\n"); result = 2; }
        else result = cmd_update();
    } else if (!strcmp(cmd, "check-sources")) {
        result = cmd_check_sources();
    } else if (!strcmp(cmd, "change-all-mirrors")) {
        result = cmd_change_all_mirrors();
    } else if (!strcmp(cmd, "source")) {
        result = cmd_source((const char *const *)args, ac);
    } else if (!strcmp(cmd, "init-sources")) {
        result = cmd_init_sources();
    } else if (!strcmp(cmd, "install")) {
        if (ac < 2 && !fix_broken) { fprintf(stderr, "用法: dpm install PACKAGE [...]\n"); result = 2; }
        else {
            cmd_update();
            result = cmd_install(&args[1], ac - 1);
        }
    } else if (!strcmp(cmd, "fix") || !strcmp(cmd, "fix-broken")) {
        cmd_update();
        result = cmd_fix();
    } else if (!strcmp(cmd, "reinstall")) {
        if (ac != 2) { fprintf(stderr, "用法: dpm reinstall PACKAGE\n"); result = 2; }
        else { cmd_update(); result = cmd_reinstall(args[1]); }
    } else if (!strcmp(cmd, "remove") || !strcmp(cmd, "uninstall")) {
        if (ac < 2) { fprintf(stderr, "用法: dpm remove PACKAGE [...]\n"); result = 2; }
        else result = cmd_remove(&args[1], ac - 1, false, no_autoremove, force);
    } else if (!strcmp(cmd, "purge")) {
        if (ac < 2) { fprintf(stderr, "用法: dpm purge PACKAGE [...]\n"); result = 2; }
        else result = cmd_remove(&args[1], ac - 1, true, no_autoremove, force);
    } else if (!strcmp(cmd, "hold")) {
        if (ac < 2) { fprintf(stderr, "用法: dpm hold PACKAGE [...]\n"); result = 2; }
        else result = cmd_set_held(&args[1], ac - 1, true);
    } else if (!strcmp(cmd, "unhold")) {
        if (ac < 2) { fprintf(stderr, "用法: dpm unhold PACKAGE [...]\n"); result = 2; }
        else result = cmd_set_held(&args[1], ac - 1, false);
    } else if (!strcmp(cmd, "upgrade")) {
        if (ac > 2) { fprintf(stderr, "用法: dpm upgrade [PACKAGE]\n"); result = 2; }
        else result = cmd_upgrade(ac == 2 ? args[1] : NULL);
    } else if (!strcmp(cmd, "upgrade-dpm")) {
        result = cmd_upgrade_dpm();
    } else if (!strcmp(cmd, "check")) {
        result = cmd_check();
    } else if (!strcmp(cmd, "check-filesystem")) {
        result = cmd_check_filesystem();
    } else if (!strcmp(cmd, "download")) {
        if (ac != 2) { fprintf(stderr, "用法: dpm download PACKAGE\n"); result = 2; }
        else result = cmd_download(args[1]);
    } else if (!strcmp(cmd, "clear")) {
        result = cmd_clear();
    } else if (!strcmp(cmd, "search")) {
        if (ac != 2) { fprintf(stderr, "用法: dpm search TERM\n"); result = 2; }
        else result = cmd_search(args[1]);
    } else {
        print_usage();
        result = 2;
    }

    free(args);
    if (g_ctx.pkg_cache) free_packages(g_ctx.pkg_cache, g_ctx.pkg_cache_count);
    sv_free(&g_ctx.keyrings);
    free(g_ctx.architecture);
    if (lockfd >= 0) { flock(lockfd, LOCK_UN); close(lockfd); }
    return result;
}

int main(int argc, char **argv) {
    return dpm_cli_main(argc, argv);
}
