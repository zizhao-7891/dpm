/*
 * gui.c - GTK3 图形界面（dpm 软件商店）
 *
 * Discover 风格：左侧分类导航栏 + 顶部 HeaderBar + 应用卡片网格 +
 * 右侧详情面板 + 底部任务进度；支持安装本地 .deb（按钮/双击打开）。
 * 通过 fork/exec 调用 dpm 自身的 CLI 子命令，解析 "#dpm-progress" 行驱动进度。
 */
#ifdef WITH_GUI

#define _GNU_SOURCE
#include "dpm.h"
#include "ratings.h"
#include <gtk/gtk.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* 前向声明 */
static void refresh_packages(const char *filter);
static void refresh_sources(void);

/* ============ 任务模型 ============ */
typedef enum { TASK_WAITING = 0, TASK_RUNNING, TASK_DONE, TASK_FAILED } TaskStatus;

typedef struct {
    char *desc;            /* 任务描述（如 "安装 gimp"） */
    char **argv;           /* 完整 argv（NULL 结尾，argv[0]=/proc/self/exe） */
    int argc;
    TaskStatus status;
    int progress;          /* 0-100 */
    char *detail;          /* 当前子项目 */
    gboolean refresh_after;/* 任务成功后自动重载包列表 */
    /* UI 元件 */
    GtkWidget *row;
    GtkWidget *spinner;
    GtkWidget *bar;
    GtkWidget *status_label;
} GuiTask;

typedef struct {
    GtkWidget *window;
    GtkWidget *header;
    GtkWidget *search_entry;

    /* 左侧导航 + 内容栈 */
    GtkWidget *nav_list;
    GtkWidget *stack;
    char *category;              /* home | software | installed | upgradable | cat:devel ... */

    /* 软件页 */
    GtkWidget *page_title;       /* 首页/分类标题 */
    GtkWidget *flow;             /* 卡片网格 */
    GtkWidget *detail_panel;     /* 右侧详情面板 */
    GtkWidget *detail_icon, *detail_name, *detail_ver, *detail_status;
    GtkWidget *detail_desc, *detail_deps, *detail_size;
    GtkWidget *detail_install, *detail_remove;
    GtkWidget *detail_rating_label;   /* 评分显示：★★★★☆ 4.2 (12人) */
    GtkWidget *detail_stars[5];       /* 5 个打分星按钮 */
    char *detail_pkg;            /* 当前详情的包名（仓库包） */
    gboolean detail_is_local;    /* 详情是否为本地包 */
    Package *local_pkg;          /* 双击/选择的本地包（含 local_path） */

    /* 软件源页 */
    GtkWidget *sources_view;
    GtkTextBuffer *sources_buffer;

    /* 任务页 */
    GtkWidget *task_list;
    GtkWidget *log_view;
    GtkTextBuffer *log_buffer;

    /* 底部 */
    GtkWidget *progress_bar;
    GtkWidget *statusbar;
    guint status_ctx;

    /* 数据 */
    char *selected_pkg;
    GPtrArray *tasks;
    GMutex task_lock;
    gboolean worker_busy;
} GuiApp;

static GuiApp g_app;

/* ============ CSS 主题（Discover 风格） ============ */
static const char *DPM_CSS =
"window { background: #f5f6f8; }"
"headerbar { background: #ffffff; color: #2c3e50; padding: 6px 10px; "
"            border-bottom: 1px solid #e4e8ee; }"
"headerbar .title { font-weight: bold; font-size: 16px; }"
"headerbar entry { border-radius: 16px; padding: 6px 14px; background: #f1f3f6; "
"                  border: 1px solid #dfe4ea; min-width: 280px; }"
".nav { background: #ffffff; border-right: 1px solid #e4e8ee; }"
".nav row { padding: 10px 14px; border-radius: 8px; margin: 2px 6px; color: #5a6673; }"
".nav row:checked { background: #e8f1fd; color: #1a73e8; }"
".nav row label { font-weight: 600; }"
".nav separator { background: #e4e8ee; min-height: 1px; }"
".page-title { font-size: 20px; color: #20262e; }"
".card { background: #ffffff; border-radius: 12px; padding: 12px; margin: 6px; "
"        border: 1px solid #e8ecf1; }"
".card:hover { border-color: #90caf9; box-shadow: 0 2px 10px rgba(26,115,232,0.16); }"
".card:selected, .card.selected { border-color: #1a73e8; box-shadow: 0 0 0 2px rgba(26,115,232,0.35); }"
".pkg-name { font-size: 14px; font-weight: 700; color: #20262e; }"
".pkg-ver  { font-size: 11px; color: #9aa4b1; }"
".pkg-desc { font-size: 12px; color: #66727f; }"
".badge { border-radius: 10px; padding: 2px 10px; font-size: 11px; font-weight: 600; }"
".badge-ok     { background: #e6f4ea; color: #2e7d32; }"
".badge-upgrade{ background: #fef0e0; color: #e65100; }"
".badge-none   { background: #eef1f5; color: #78828f; }"
".rating-label { font-size: 15px; color: #f5a623; }"
".card-rating  { font-size: 11px; color: #f5a623; font-weight: 600; }"
".star-btn { border: none; background: transparent; color: #f5a623; font-size: 20px; "
"            padding: 0 2px; box-shadow: none; min-width: 0; }"
".star-btn:hover { background: #fff5e0; }"
"button { border-radius: 7px; padding: 6px 14px; font-weight: 600; box-shadow: none; }"
"button.suggested-action { background: #1a73e8; color: #fff; border: none; }"
"button.destructive-action { background: #e53935; color: #fff; border: none; }"
"button.flat { background: #eff2f6; color: #37474f; border: none; }"
".detail { background: #ffffff; border-left: 1px solid #e4e8ee; padding: 18px; }"
".detail-title { font-size: 20px; font-weight: 700; color: #20262e; }"
".detail-sec { font-size: 13px; font-weight: 600; color: #5a6673; }"
".detail-body { font-size: 13px; color: #45525f; }"
".toolbar { background: #ffffff; border-bottom: 1px solid #e8ecf1; padding: 8px 12px; }"
"progressbar trough { background: #e3e8ef; border-radius: 8px; min-height: 8px; }"
"progressbar progress { background: linear-gradient(to bottom, #42a5f5, #1a73e8); border-radius: 8px; }"
".task-row { background: #ffffff; border-radius: 8px; padding: 8px 12px; margin: 4px 2px; "
"            border: 1px solid #e8ecf2; }"
"scrolledwindow { background: transparent; }"
"textview { font-family: monospace; font-size: 12px; background: #1e242c; color: #d5dbe3; "
"           border-radius: 8px; padding: 8px; }"
".statusbar { background: #ffffff; border-top: 1px solid #e4e8ee; }";

/* 系统主题模式（Breeze 等）：只做布局微调，配色交给系统主题 */
static const char *DPM_CSS_MIN =
".page-title { font-size: 18px; font-weight: bold; }"
".card { padding: 10px; margin: 4px; }"
".pkg-name { font-weight: bold; }"
".pkg-ver { font-size: 11px; opacity: 0.65; }"
".pkg-desc { font-size: 12px; opacity: 0.8; }"
".badge { padding: 2px 8px; font-weight: 600; }"
".detail-title { font-weight: bold; }"
".task-row { padding: 6px 8px; margin: 2px 0; }"
"textview { font-family: monospace; }";

static gboolean use_store_skin(int argc, char **argv) {
    const char *env = getenv("DPM_GUI_THEME");
    if (env && !g_ascii_strcasecmp(env, "store")) return TRUE;
    if (env && !g_ascii_strcasecmp(env, "system")) return FALSE;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--theme=store") || !strcmp(argv[i], "--store-skin")) return TRUE;
        if (!strcmp(argv[i], "--theme=system") || !strcmp(argv[i], "--system-theme")) return FALSE;
    }
    const char *xdg = getenv("XDG_CURRENT_DESKTOP");
    if (getenv("KDE_FULL_SESSION") || (xdg && strcasestr(xdg, "KDE")))
        return FALSE;
    if (g_file_test("/usr/share/themes/Breeze", G_FILE_TEST_IS_DIR) ||
        g_file_test("/usr/share/themes/Breeze-Dark", G_FILE_TEST_IS_DIR))
        return FALSE;
    GtkSettings *gs = gtk_settings_get_default();
    if (gs) {
        gchar *name = NULL;
        g_object_get(gs, "gtk-theme-name", &name, NULL);
        if (name && strcasestr(name, "breeze")) { g_free(name); return FALSE; }
        g_free(name);
    }
    return TRUE;
}

/* ============ 日志 ============ */
static void append_log(const char *text) {
    if (!g_app.log_buffer) return;
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g_app.log_buffer, &end);
    gtk_text_buffer_insert(g_app.log_buffer, &end, text, -1);
    GtkTextMark *mark = gtk_text_buffer_get_mark(g_app.log_buffer, "end-mark");
    if (!mark) {
        gtk_text_buffer_create_mark(g_app.log_buffer, "end-mark", &end, FALSE);
        mark = gtk_text_buffer_get_mark(g_app.log_buffer, "end-mark");
    }
    gtk_text_buffer_move_mark(g_app.log_buffer, mark, &end);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(g_app.log_view), mark, 0.0, TRUE, 0.0, 1.0);
}
static gboolean append_log_idle(gpointer data) {
    char *text = data;
    append_log(text);
    g_free(text);
    return G_SOURCE_REMOVE;
}
static void append_log_async(const char *text) {
    if (!text) return;
    g_idle_add(append_log_idle, g_strdup(text));
}
static void status_msg(const char *msg) {
    gtk_statusbar_pop(GTK_STATUSBAR(g_app.statusbar), g_app.status_ctx);
    gtk_statusbar_push(GTK_STATUSBAR(g_app.statusbar), g_app.status_ctx, msg);
}

/* ============ 任务队列 ============ */
static GuiTask *task_new(const char *desc, char **argv, int argc) {
    GuiTask *t = g_new0(GuiTask, 1);
    t->desc = g_strdup(desc);
    t->argc = argc;
    t->argv = g_new0(char *, argc + 1);
    for (int i = 0; i < argc; i++) t->argv[i] = g_strdup(argv[i]);
    t->status = TASK_WAITING;
    t->progress = 0;
    return t;
}

typedef struct { GuiTask *task; char *msg; int progress; } TaskUpdate;

static gboolean task_update_idle(gpointer data) {
    TaskUpdate *u = data;
    if (u->progress >= 0) {
        u->task->progress = u->progress;
        if (u->task->bar)
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(u->task->bar), u->progress / 100.0);
    }
    if (u->msg) {
        g_free(u->task->detail);
        u->task->detail = g_strdup(u->msg);
    }
    if (u->task->status == TASK_RUNNING) {
        gchar *t = g_strdup_printf("%s… %d%%", u->task->desc, u->task->progress);
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(g_app.progress_bar), t);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_app.progress_bar), u->task->progress / 100.0);
        g_free(t);
        gchar *s = g_strdup_printf("%s — %s", u->task->desc, u->task->detail ? u->task->detail : "");
        status_msg(s);
        g_free(s);
    }
    g_free(u->msg);
    g_free(u);
    return G_SOURCE_REMOVE;
}

static void task_post_update(GuiTask *t, int pct, const char *msg) {
    TaskUpdate *u = g_new(TaskUpdate, 1);
    u->task = t; u->progress = pct; u->msg = msg ? g_strdup(msg) : NULL;
    g_idle_add(task_update_idle, u);
}

static gboolean task_finish_idle(gpointer data) {
    GuiTask *t = data;
    if (t->spinner) gtk_spinner_stop(GTK_SPINNER(t->spinner));
    const char *icon = (t->status == TASK_DONE) ? "✔" : "✘";
    if (t->status_label) {
        gchar *s = g_strdup_printf("%s %s", icon, t->status == TASK_DONE ? "完成" : "失败");
        gtk_label_set_text(GTK_LABEL(t->status_label), s);
        g_free(s);
    }
    if (t->bar) {
        gboolean ok = (t->status == TASK_DONE);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(t->bar), ok ? 1.0 : t->progress / 100.0);
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(t->bar), ok ? "100%" : "失败");
    }
    gchar *line = g_strdup_printf("\n── %s：%s ──\n", t->desc, t->status == TASK_DONE ? "完成" : "失败");
    append_log(line);
    g_free(line);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_app.progress_bar), 0.0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(g_app.progress_bar), "就绪");
    if (t->status == TASK_DONE && t->refresh_after) {
        const char *text = gtk_entry_get_text(GTK_ENTRY(g_app.search_entry));
        refresh_packages(text && *text ? text : NULL);
        status_msg("包列表已自动更新");
    } else {
        status_msg("就绪");
    }
    return G_SOURCE_REMOVE;
}

/* 解析 CLI 输出行：#dpm-progress <stage> <pct> <detail> */
static void feed_output_line(GuiTask *t, const char *line) {
    if (strncmp(line, "#dpm-progress ", 14) == 0) {
        char stage[32] = {0}, detail[256] = {0};
        int pct = -1;
        if (sscanf(line + 14, "%31s %d %255[^\n]", stage, &pct, detail) >= 2) {
            const char *d = detail[0] ? detail : stage;
            task_post_update(t, pct >= 0 ? pct : t->progress, d);
            return;
        }
    }
    append_log_async(line);
    append_log_async("\n");
}

static gpointer task_worker(gpointer data) {
    GuiTask *t = data;
    t->status = TASK_RUNNING;
    task_post_update(t, 0, "启动中…");

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        t->status = TASK_FAILED;
        g_idle_add(task_finish_idle, t);
        return NULL;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]); close(pipefd[1]);
        t->status = TASK_FAILED;
        g_idle_add(task_finish_idle, t);
        return NULL;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        setenv("DPM_PROGRESS", "1", 1);
        execv(t->argv[0], t->argv);
        _exit(127);
    }
    close(pipefd[1]);
    char buf[4096], line[4096];
    size_t linelen = 0;
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n' || linelen >= sizeof(line) - 1) {
                line[linelen] = '\0';
                if (linelen) feed_output_line(t, line);
                linelen = 0;
            } else {
                line[linelen++] = buf[i];
            }
        }
    }
    if (linelen) { line[linelen] = '\0'; feed_output_line(t, line); }
    close(pipefd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    t->status = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? TASK_DONE : TASK_FAILED;
    g_idle_add(task_finish_idle, t);

    g_mutex_lock(&g_app.task_lock);
    g_app.worker_busy = FALSE;
    GuiTask *next = NULL;
    for (guint i = 0; i < g_app.tasks->len; i++) {
        GuiTask *c = g_ptr_array_index(g_app.tasks, i);
        if (c->status == TASK_WAITING) { next = c; break; }
    }
    if (next) {
        g_app.worker_busy = TRUE;
        g_thread_new("dpm-task", task_worker, next);
    }
    g_mutex_unlock(&g_app.task_lock);
    return NULL;
}

static void task_enqueue(const char *desc, char **argv, int argc, gboolean refresh_after) {
    GuiTask *t = task_new(desc, argv, argc);
    t->refresh_after = refresh_after;

    t->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(t->row), "task-row");
    t->spinner = gtk_spinner_new();
    gtk_box_pack_start(GTK_BOX(t->row), t->spinner, FALSE, FALSE, 0);
    GtkWidget *desc_l = gtk_label_new(desc);
    gtk_label_set_xalign(GTK_LABEL(desc_l), 0.0);
    gtk_widget_set_size_request(desc_l, 220, -1);
    gtk_box_pack_start(GTK_BOX(t->row), desc_l, FALSE, FALSE, 0);
    t->bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(t->bar), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(t->bar), "等待中");
    gtk_box_pack_start(GTK_BOX(t->row), t->bar, TRUE, TRUE, 0);
    t->status_label = gtk_label_new("…");
    gtk_box_pack_start(GTK_BOX(t->row), t->status_label, FALSE, FALSE, 0);
    gtk_widget_show_all(t->row);
    gtk_box_pack_start(GTK_BOX(g_app.task_list), t->row, FALSE, FALSE, 0);

    g_ptr_array_add(g_app.tasks, t);
    g_mutex_lock(&g_app.task_lock);
    if (!g_app.worker_busy) {
        g_app.worker_busy = TRUE;
        gtk_spinner_start(GTK_SPINNER(t->spinner));
        g_thread_new("dpm-task", task_worker, t);
    }
    g_mutex_unlock(&g_app.task_lock);
}

/* 以 -y/--progress/--from-gui 前缀执行 CLI 子命令 */
static void run_cmd(const char *desc, const char *const *args, int argc) {
    char **argv = g_new0(char *, argc + 5);
    argv[0] = g_strdup("/proc/self/exe");
    argv[1] = g_strdup("-y");
    argv[2] = g_strdup("--progress");
    argv[3] = g_strdup("--from-gui");
    for (int i = 0; i < argc; i++) argv[4 + i] = g_strdup(args[i]);
    gboolean refresh = FALSE;
    if (argc > 0) {
        const char *c = args[0];
        if (!strcmp(c, "update") || !strcmp(c, "install") || !strcmp(c, "remove") ||
            !strcmp(c, "uninstall") || !strcmp(c, "purge") || !strcmp(c, "reinstall") ||
            !strcmp(c, "upgrade") || !strcmp(c, "fix-broken") || !strcmp(c, "upgrade-dpm") ||
            !strcmp(c, "init-sources") || !strcmp(c, "hold") || !strcmp(c, "unhold"))
            refresh = TRUE;
    }
    task_enqueue(desc, argv, argc + 4, refresh);
    for (int i = 0; i < argc + 4; i++) g_free(argv[i]);
    g_free(argv);
}

/* ============ 详情面板 ============ */
/* 把连续的 5 星按钮显示更新为当前评分（是否高亮） */
static void update_rating_ui(const char *pkg) {
    if (!pkg) return;
    double avg; int count, user;
    ratings_get(pkg, &avg, &count, &user);
    gchar *txt;
    if (count > 0) {
        int full = (int)(avg + 0.5);
        gchar stars[32] = {0};
        for (int i = 0; i < 5; i++) strcat(stars, i < full ? "★" : "☆");
        txt = g_strdup_printf("%s  %.1f 分（%d 人评分）", stars, avg, count);
    } else {
        txt = g_strdup("☆☆☆☆☆  暂无评分，来打第一个分吧");
    }
    gtk_label_set_text(GTK_LABEL(g_app.detail_rating_label), txt);
    g_free(txt);
    /* 星按钮：当前用户打过分则高亮到 user */
    for (int i = 0; i < 5; i++) {
        if (g_app.detail_stars[i])
            gtk_button_set_label(GTK_BUTTON(g_app.detail_stars[i]), i < user ? "★" : "☆");
    }
}

/* 点击星按钮打分 */
static void on_rate_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    if (!g_app.detail_pkg) return;
    int stars = GPOINTER_TO_INT(data);
    if (ratings_set(g_app.detail_pkg, stars)) {
        update_rating_ui(g_app.detail_pkg);
        gchar *msg = g_strdup_printf("已为 %s 打分：%d 星", g_app.detail_pkg, stars);
        status_msg(msg);
        g_free(msg);
    }
}

static void show_detail_panel(const Package *p, const char *status, gboolean is_local) {
    g_free(g_app.detail_pkg);
    g_app.detail_pkg = g_strdup(p->name);
    g_app.detail_is_local = is_local;

    gtk_label_set_text(GTK_LABEL(g_app.detail_name), p->name);
    gtk_image_set_from_icon_name(GTK_IMAGE(g_app.detail_icon), "application-x-deb", GTK_ICON_SIZE_DIALOG);

    gchar *v = g_strdup_printf("版本 %s", p->version ? p->version : "-");
    gtk_label_set_text(GTK_LABEL(g_app.detail_ver), v);
    g_free(v);
    gtk_label_set_text(GTK_LABEL(g_app.detail_status), status);

    const char *desc = p->description ? p->description : "（无描述）";
    gtk_label_set_text(GTK_LABEL(g_app.detail_desc), desc);

    const char *deps = (p->depends && *p->depends) ? p->depends : "（无）";
    gchar *dt = g_strdup_printf("依赖: %s", deps);
    gtk_label_set_text(GTK_LABEL(g_app.detail_deps), dt);
    g_free(dt);

    if (p->size > 0) {
        gchar *sz = g_strdup_printf("大小: %.1f MB", p->size / 1024.0 / 1024.0);
        gtk_label_set_text(GTK_LABEL(g_app.detail_size), sz);
        g_free(sz);
    } else {
        gtk_label_set_text(GTK_LABEL(g_app.detail_size), "");
    }

    gtk_widget_set_visible(g_app.detail_remove, !is_local);
    update_rating_ui(g_app.detail_pkg);
    gtk_widget_set_visible(g_app.detail_panel, TRUE);
}

/* 打开本地 deb：解析元数据并在详情面板展示 */
static void open_local_package(const char *path) {
    Package *p = load_local_package(path);
    if (!p) {
        gchar *msg = g_strdup_printf("无法解析本地包：%s", path);
        status_msg(msg);
        g_free(msg);
        return;
    }
    if (g_app.local_pkg) {
        Package *old = g_app.local_pkg;
        g_free(old->name); g_free(old->version); g_free(old->filename); g_free(old->sha256);
        g_free(old->description); g_free(old->repo_uri); g_free(old->predepends); g_free(old->depends);
        g_free(old->provides); g_free(old->recommends); g_free(old->conflicts); g_free(old->breaks);
        g_free(old->local_path); free(old);
    }
    g_app.local_pkg = p;
    /* 切到“全部软件”页确保详情可见 */
    g_free(g_app.category); g_app.category = g_strdup("software");
    gtk_stack_set_visible_child_name(GTK_STACK(g_app.stack), "software");
    show_detail_panel(p, "本地包", TRUE);
    gchar *msg = g_strdup_printf("已载入本地包：%s %s", p->name, p->version);
    status_msg(msg);
    g_free(msg);
}

/* ============ 软件包卡片 ============ */
static void on_card_clicked(GtkButton *btn, gpointer data) {
    (void)data;
    const char *name = g_object_get_data(G_OBJECT(btn), "pkg-name");
    if (!name) return;
    g_free(g_app.selected_pkg);
    g_app.selected_pkg = g_strdup(name);
    /* 从缓存找到完整元数据填充详情 */
    for (size_t i = 0; i < g_ctx.pkg_cache_count; i++) {
        Package *p = &g_ctx.pkg_cache[i];
        if (!dpm_streq(p->name, name)) continue;
        InstalledMap installed; get_installed(&installed);
        InstalledPkg *ip = installed_get(&installed, p->name);
        const char *st = "未安装";
        if (ip) st = compare_versions(ip->version, p->version) >= 0 ? "已安装" : "可升级";
        show_detail_panel(p, st, FALSE);
        installed_map_free(&installed);
        break;
    }
}

static GtkWidget *make_card(const char *name, const char *ver, const char *desc, const char *status) {
    GtkWidget *card = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(card), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");
    gtk_widget_set_size_request(card, 230, -1);
    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(card), inner);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *icon = gtk_image_new_from_icon_name("application-x-deb", GTK_ICON_SIZE_DND);
    gtk_box_pack_start(GTK_BOX(top), icon, FALSE, FALSE, 0);
    GtkWidget *name_l = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(name_l), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(name_l), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(name_l), "pkg-name");
    gtk_box_pack_start(GTK_BOX(top), name_l, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(inner), top, FALSE, FALSE, 0);

    GtkWidget *ver_l = gtk_label_new(ver);
    gtk_label_set_xalign(GTK_LABEL(ver_l), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(ver_l), "pkg-ver");
    gtk_box_pack_start(GTK_BOX(inner), ver_l, FALSE, FALSE, 0);

    GtkWidget *desc_l = gtk_label_new(desc);
    gtk_label_set_xalign(GTK_LABEL(desc_l), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(desc_l), PANGO_ELLIPSIZE_END);
    gtk_label_set_lines(GTK_LABEL(desc_l), 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(desc_l), "pkg-desc");
    gtk_box_pack_start(GTK_BOX(inner), desc_l, FALSE, FALSE, 0);

    GtkWidget *badge = gtk_label_new(status);
    gtk_label_set_xalign(GTK_LABEL(badge), 0.0);
    GtkStyleContext *bc = gtk_widget_get_style_context(badge);
    gtk_style_context_add_class(bc, "badge");
    if (!strcmp(status, "已安装")) gtk_style_context_add_class(bc, "badge-ok");
    else if (!strcmp(status, "可升级")) gtk_style_context_add_class(bc, "badge-upgrade");
    else gtk_style_context_add_class(bc, "badge-none");
    GtkWidget *badge_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(badge_box), badge, FALSE, FALSE, 0);
    /* 卡片上显示平均分（若有） */
    double avg; int cnt, usr;
    ratings_get(name, &avg, &cnt, &usr);
    if (cnt > 0) {
        gchar *rt = g_strdup_printf("★ %.1f", avg);
        GtkWidget *rate_l = gtk_label_new(rt);
        gtk_style_context_add_class(gtk_widget_get_style_context(rate_l), "card-rating");
        gtk_box_pack_end(GTK_BOX(badge_box), rate_l, FALSE, FALSE, 0);
        g_free(rt);
    }
    gtk_box_pack_start(GTK_BOX(inner), badge_box, FALSE, FALSE, 2);

    g_object_set_data_full(G_OBJECT(card), "pkg-name", g_strdup(name), g_free);
    g_signal_connect(card, "clicked", G_CALLBACK(on_card_clicked), NULL);
    return card;
}

/* ============ 刷新包列表 ============ */
/* ============ 分类筛选 ============
   按 Debian 索引的 Section 字段归为若干大类，与 Discover 的分类浏览一致。 */
typedef struct { const char *key, *label; } CategoryDef;
static const CategoryDef CATEGORIES[] = {
    { "all",       "全部分类"     },
    { "devel",     "开发工具"     },
    { "office",    "办公与文本"   },
    { "net",       "网络与通信"   },
    { "graphics",  "图形与多媒体" },
    { "games",     "游戏"         },
    { "system",    "系统工具"     },
    { "libs",      "库文件"       },
    { "science",   "科学与教育"   },
    { "other",     "其他"         },
};
static const int NCATEGORIES = (int)(sizeof(CATEGORIES) / sizeof(CATEGORIES[0]));

static gboolean in_list(const char *s, const char *const *list) {
    for (int i = 0; list[i]; i++) if (!strcmp(s, list[i])) return TRUE;
    return FALSE;
}

/* 把 Section（可能形如 universe/devel）归一化到大类 key */
static const char *section_group(const char *sec) {
    if (!sec || !*sec) return "other";
    const char *slash = strrchr(sec, '/');
    const char *s = slash ? slash + 1 : sec;
    static const char *devel[]    = {"devel","libdevel","python","perl","ruby","java","rust",
                                     "haskell","ocaml","scheme","lisp","tcl","interpreters","debug",NULL};
    static const char *office[]   = {"editors","text","doc","office",NULL};
    static const char *net[]      = {"net","web","mail","news","comm","network",NULL};
    static const char *graphics[] = {"graphics","x11","sound","video","multimedia",NULL};
    static const char *games[]    = {"games",NULL};
    static const char *system[]   = {"admin","kernel","shells","utils","misc","otherosfs",NULL};
    static const char *libs[]     = {"libs","oldlibs",NULL};
    static const char *science[]  = {"science","education","math","biology","physics",NULL};
    if (in_list(s, devel))    return "devel";
    if (in_list(s, office))   return "office";
    if (in_list(s, net))      return "net";
    if (in_list(s, graphics)) return "graphics";
    if (in_list(s, games))    return "games";
    if (in_list(s, system))   return "system";
    if (in_list(s, libs))     return "libs";
    if (in_list(s, science))  return "science";
    return "other";
}

/* 首页推荐软件包白名单（Debian/Ubuntu 常见的桌面应用） */
static const char *const RECOMMENDED[] = {
    "firefox", "firefox-esr", "chromium", "chromium-browser",
    "libreoffice", "libreoffice-calc", "libreoffice-writer", "libreoffice-impress",
    "gimp", "inkscape", "vlc", "mpv", "audacity", "kdenlive",
    "code", "codium", "vim", "neovim", "emacs",
    "htop", "btop", "neofetch", "curl", "wget", "git",
    "thunderbird", "qbittorrent", "transmission-gtk", "flatpak",
    "gparted", "timeshift", "obs-studio", "blender", NULL
};

static gboolean is_recommended(const char *name) {
    return in_list(name, RECOMMENDED);
}

static void refresh_packages(const char *filter) {
    /* category 决定当前视图：home=推荐，cat:xxx=某分类，其余为 all/页面过滤 */
    gboolean is_home = g_app.category && !strcmp(g_app.category, "home");
    const char *sel_key = "all";
    if (g_app.category && g_str_has_prefix(g_app.category, "cat:"))
        sel_key = g_app.category + 4;
    GList *children = gtk_container_get_children(GTK_CONTAINER(g_app.flow));
    for (GList *l = children; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    load_packages(&g_ctx);
    InstalledMap installed;
    get_installed(&installed);
    int shown = 0;
    for (size_t i = 0; i < g_ctx.pkg_cache_count && shown < 80; i++) {
        Package *p = &g_ctx.pkg_cache[i];
        if (filter && *filter) {
            if (!strcasestr(p->name, filter) && !(p->description && strcasestr(p->description, filter))) continue;
        }
        /* 首页只显示推荐白名单；搜索时忽略白名单以便搜到任意包 */
        if (is_home && !(filter && *filter) && !is_recommended(p->name)) continue;
        if (strcmp(sel_key, "all") && strcmp(section_group(p->section), sel_key)) continue;
        bool newest = true;
        for (size_t j = 0; j < g_ctx.pkg_cache_count; j++)
            if (dpm_streq(g_ctx.pkg_cache[j].name, p->name) &&
                compare_versions(g_ctx.pkg_cache[j].version, p->version) > 0) { newest = false; break; }
        if (!newest) continue;

        InstalledPkg *ip = installed_get(&installed, p->name);
        bool is_installed = (ip != NULL);
        bool is_upgradable = ip && compare_versions(ip->version, p->version) < 0;
        if (g_app.category && !strcmp(g_app.category, "installed") && !is_installed) continue;
        if (g_app.category && !strcmp(g_app.category, "upgradable") && !is_upgradable) continue;

        const char *st = "未安装";
        if (is_installed) st = is_upgradable ? "可升级" : "已安装";
        const char *desc = p->description ? p->description : "";
        const char *nl = strchr(desc, '\n');
        gchar *shortdesc = nl ? g_strndup(desc, nl - desc) : g_strdup(desc);
        GtkWidget *card = make_card(p->name, p->version, shortdesc, st);
        gtk_container_add(GTK_CONTAINER(g_app.flow), card);
        gtk_widget_show_all(card);
        g_free(shortdesc);
        shown++;
    }
    installed_map_free(&installed);
    const char *view_label = "全部软件";
    if (is_home) view_label = "首页推荐";
    else {
        for (int k = 0; k < NCATEGORIES; k++)
            if (!strcmp(sel_key, CATEGORIES[k].key)) { view_label = CATEGORIES[k].label; break; }
        if (!strcmp(sel_key, "all")) {
            if (g_app.category && !strcmp(g_app.category, "installed")) view_label = "已安装";
            else if (g_app.category && !strcmp(g_app.category, "upgradable")) view_label = "可升级";
        }
    }
    gchar *msg = g_strdup_printf("%s：显示 %d 个软件包（索引共 %zu 个）", view_label, shown, g_ctx.pkg_cache_count);
    status_msg(msg);
    g_free(msg);

    if (g_app.page_title) {
        gchar *title = g_strdup_printf("<b>%s</b>", is_home ? "首页 · 精选推荐" : view_label);
        gtk_label_set_markup(GTK_LABEL(g_app.page_title), title);
        g_free(title);
    }
}

/* ============ 回调 ============ */
static void require_selection(const char *action) {
    if (!g_app.selected_pkg || !*g_app.selected_pkg) {
        gchar *s = g_strdup_printf("请先点击一个软件包卡片，再执行「%s」", action);
        status_msg(s);
        g_free(s);
    }
}
static void on_search(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *text = gtk_entry_get_text(GTK_ENTRY(g_app.search_entry));
    refresh_packages(text && *text ? text : NULL);
}
static void on_search_activate(GtkEntry *e, gpointer d) { on_search(NULL, d); (void)e; }

static void on_detail_install(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (g_app.detail_is_local && g_app.local_pkg && g_app.local_pkg->local_path) {
        const char *args[] = {"install", g_app.local_pkg->local_path};
        gchar *desc = g_strdup_printf("安装本地包 %s", g_app.local_pkg->name);
        run_cmd(desc, args, 2);
        g_free(desc);
        return;
    }
    if (!g_app.detail_pkg) { require_selection("安装"); return; }
    const char *args[] = {"install", g_app.detail_pkg};
    gchar *desc = g_strdup_printf("安装 %s", g_app.detail_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_detail_remove(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.detail_pkg) { require_selection("卸载"); return; }
    const char *args[] = {"remove", g_app.detail_pkg};
    gchar *desc = g_strdup_printf("卸载 %s", g_app.detail_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_upgrade(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"upgrade"};
    run_cmd("升级全部软件包", args, 1);
}
static void on_upgrade_dpm(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"upgrade-dpm"};
    run_cmd("升级 dpm 自身", args, 1);
}
static void on_fix(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"fix-broken"};
    run_cmd("修复依赖", args, 1);
}
static void on_update_idx(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"update"};
    run_cmd("更新索引", args, 1);
}
static void on_init_sources(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"init-sources"};
    run_cmd("初始化软件源", args, 1);
}
static void on_change_mirrors(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"change-all-mirrors"};
    run_cmd("测速并切换最快镜像", args, 1);
}
static void on_check(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"check"};
    run_cmd("一致性检查", args, 1);
}
static void on_check_fs(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"check-filesystem"};
    run_cmd("检查文件系统", args, 1);
}
static void on_clear_cache(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    const char *args[] = {"clear"};
    run_cmd("清理下载缓存", args, 1);
}
static void on_clear_log(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    gtk_text_buffer_set_text(g_app.log_buffer, "", 0);
}

/* 安装本地软件包：文件选择器 */
static void on_install_local(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    GtkWidget *dialog = gtk_file_chooser_dialog_new("选择本地软件包 (.deb)",
        GTK_WINDOW(g_app.window), GTK_FILE_CHOOSER_ACTION_OPEN,
        "_取消", GTK_RESPONSE_CANCEL, "_打开", GTK_RESPONSE_ACCEPT, NULL);
    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Debian 软件包 (*.deb)");
    gtk_file_filter_add_pattern(filter, "*.deb");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "所有文件");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (path) { open_local_package(path); g_free(path); }
    }
    gtk_widget_destroy(dialog);
}

/* ============ 软件源页 ============ */
static void refresh_sources(void) {
    GtkTextBuffer *buf = g_app.sources_buffer;
    StrVec lines; sv_init(&lines);
    size_t sc;
    RepositorySource *sources = read_sources(&sc);
    if (sc == 0)
        sv_push(&lines, "（未配置软件源 — 点击「初始化源」自动配置）");
    for (size_t i = 0; i < sc; i++) {
        char *line;
        if (sources[i].is_flat)
            line = g_strdup_printf("deb %s %s\n", sources[i].uri, sources[i].suite);
        else {
            char *comps = sv_join(&sources[i].components, " ");
            line = g_strdup_printf("deb %s %s %s\n", sources[i].uri, sources[i].suite, comps);
            g_free(comps);
        }
        sv_push_owned(&lines, line);
    }
    char *text = sv_join(&lines, "");
    gtk_text_buffer_set_text(buf, text, -1);
    free(text); sv_free(&lines);
    free_sources(sources, sc);
}

/* ============ 构建各页面 ============ */
static GtkWidget *build_detail_panel(void) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_style_context_add_class(gtk_widget_get_style_context(box), "detail");
    gtk_widget_set_size_request(box, 320, -1);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    g_app.detail_icon = gtk_image_new_from_icon_name("application-x-deb", GTK_ICON_SIZE_DIALOG);
    gtk_box_pack_start(GTK_BOX(head), g_app.detail_icon, FALSE, FALSE, 0);
    GtkWidget *headv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    g_app.detail_name = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_name), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_name), "detail-title");
    gtk_box_pack_start(GTK_BOX(headv), g_app.detail_name, FALSE, FALSE, 0);
    g_app.detail_ver = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_ver), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_ver), "pkg-ver");
    gtk_box_pack_start(GTK_BOX(headv), g_app.detail_ver, FALSE, FALSE, 0);
    g_app.detail_status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_status), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_status), "badge");
    gtk_box_pack_start(GTK_BOX(headv), g_app.detail_status, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(head), headv, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);

    g_app.detail_desc = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_desc), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(g_app.detail_desc), TRUE);
    gtk_label_set_lines(GTK_LABEL(g_app.detail_desc), 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_desc), "detail-body");
    gtk_box_pack_start(GTK_BOX(box), g_app.detail_desc, FALSE, FALSE, 0);

    g_app.detail_deps = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_deps), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(g_app.detail_deps), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_deps), "detail-body");
    gtk_box_pack_start(GTK_BOX(box), g_app.detail_deps, FALSE, FALSE, 0);

    g_app.detail_size = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_size), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_size), "pkg-ver");
    gtk_box_pack_start(GTK_BOX(box), g_app.detail_size, FALSE, FALSE, 0);

    /* 评分区：平均分 + 5 星打分按钮 */
    GtkWidget *rate_head = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(rate_head), "<b>评分</b>");
    gtk_label_set_xalign(GTK_LABEL(rate_head), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(rate_head), "detail-sec");
    gtk_box_pack_start(GTK_BOX(box), rate_head, FALSE, FALSE, 0);

    g_app.detail_rating_label = gtk_label_new("☆☆☆☆☆  暂无评分");
    gtk_label_set_xalign(GTK_LABEL(g_app.detail_rating_label), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_rating_label), "rating-label");
    gtk_box_pack_start(GTK_BOX(box), g_app.detail_rating_label, FALSE, FALSE, 0);

    GtkWidget *star_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    for (int i = 0; i < 5; i++) {
        g_app.detail_stars[i] = gtk_button_new_with_label("☆");
        gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_stars[i]), "star-btn");
        g_signal_connect(g_app.detail_stars[i], "clicked", G_CALLBACK(on_rate_clicked), GINT_TO_POINTER(i + 1));
        gtk_box_pack_start(GTK_BOX(star_box), g_app.detail_stars[i], FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(box), star_box, FALSE, FALSE, 0);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    g_app.detail_install = gtk_button_new_with_label("安装");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_install), "suggested-action");
    g_signal_connect(g_app.detail_install, "clicked", G_CALLBACK(on_detail_install), NULL);
    gtk_box_pack_start(GTK_BOX(actions), g_app.detail_install, TRUE, TRUE, 0);
    g_app.detail_remove = gtk_button_new_with_label("卸载");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.detail_remove), "destructive-action");
    g_signal_connect(g_app.detail_remove, "clicked", G_CALLBACK(on_detail_remove), NULL);
    gtk_box_pack_start(GTK_BOX(actions), g_app.detail_remove, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), actions, FALSE, FALSE, 0);

    g_app.detail_panel = box;
    return box;
}

static GtkWidget *build_software_page(void) {
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    /* 页内大标题（首页/分类动态变化） */
    g_app.page_title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(g_app.page_title), "<b>首页 · 精选推荐</b>");
    gtk_label_set_xalign(GTK_LABEL(g_app.page_title), 0.0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.page_title), "page-title");
    gtk_widget_set_margin_start(g_app.page_title, 16);
    gtk_widget_set_margin_end(g_app.page_title, 16);
    gtk_widget_set_margin_top(g_app.page_title, 12);
    gtk_widget_set_margin_bottom(g_app.page_title, 4);
    gtk_box_pack_start(GTK_BOX(root), g_app.page_title, FALSE, FALSE, 0);

    /* 页内工具栏：升级/修复/升级dpm */
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(toolbar), "toolbar");
    struct { const char *label; GCallback cb; const char *cls; } btns[] = {
        {"升级全部", G_CALLBACK(on_upgrade), "suggested-action"},
        {"修复依赖", G_CALLBACK(on_fix), "flat"},
        {"升级 dpm 自身", G_CALLBACK(on_upgrade_dpm), "flat"},
    };
    for (size_t i = 0; i < sizeof(btns)/sizeof(btns[0]); i++) {
        GtkWidget *btn = gtk_button_new_with_label(btns[i].label);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), btns[i].cls);
        g_signal_connect(btn, "clicked", btns[i].cb, NULL);
        gtk_box_pack_start(GTK_BOX(toolbar), btn, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(root), toolbar, FALSE, FALSE, 0);

    /* 主体：左卡片网格 + 右详情面板 */
    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    g_app.flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(g_app.flow), GTK_SELECTION_SINGLE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(g_app.flow), 3);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(g_app.flow), 1);
    gtk_container_add(GTK_CONTAINER(scroll), g_app.flow);
    gtk_paned_pack1(GTK_PANED(paned), scroll, TRUE, FALSE);
    GtkWidget *detail = build_detail_panel();
    gtk_paned_pack2(GTK_PANED(paned), detail, FALSE, TRUE);
    gtk_widget_set_visible(detail, FALSE);  /* 默认隐藏，选中包后显示 */
    gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);
    return root;
}

static GtkWidget *build_sources_page(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(toolbar), "toolbar");
    struct { const char *label; GCallback cb; const char *cls; } btns[] = {
        {"更新索引", G_CALLBACK(on_update_idx), "suggested-action"},
        {"初始化源", G_CALLBACK(on_init_sources), "flat"},
        {"测速切换最快镜像", G_CALLBACK(on_change_mirrors), "flat"},
        {"一致性检查", G_CALLBACK(on_check), "flat"},
        {"检查文件系统", G_CALLBACK(on_check_fs), "flat"},
        {"清理下载缓存", G_CALLBACK(on_clear_cache), "flat"},
    };
    for (size_t i = 0; i < sizeof(btns)/sizeof(btns[0]); i++) {
        GtkWidget *btn = gtk_button_new_with_label(btns[i].label);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), btns[i].cls);
        g_signal_connect(btn, "clicked", btns[i].cb, NULL);
        gtk_box_pack_start(GTK_BOX(toolbar), btn, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(vbox), toolbar, FALSE, FALSE, 0);

    g_app.sources_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(g_app.sources_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(g_app.sources_view), TRUE);
    g_app.sources_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_app.sources_view));
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), g_app.sources_view);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);
    return vbox;
}

static GtkWidget *build_tasks_page(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(vbox, 10);
    gtk_widget_set_margin_end(vbox, 10);
    gtk_widget_set_margin_top(vbox, 8);
    gtk_widget_set_margin_bottom(vbox, 8);

    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<b>正在进行的任务</b>");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    gtk_box_pack_start(GTK_BOX(vbox), title, FALSE, FALSE, 0);

    GtkWidget *scroll1 = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll1), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll1, -1, 160);
    g_app.task_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(scroll1), g_app.task_list);
    gtk_box_pack_start(GTK_BOX(vbox), scroll1, FALSE, FALSE, 0);

    GtkWidget *log_head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *log_title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(log_title), "<b>操作日志</b>");
    gtk_label_set_xalign(GTK_LABEL(log_title), 0.0);
    gtk_box_pack_start(GTK_BOX(log_head), log_title, TRUE, TRUE, 0);
    GtkWidget *clear_btn = gtk_button_new_with_label("清空日志");
    gtk_style_context_add_class(gtk_widget_get_style_context(clear_btn), "flat");
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(on_clear_log), NULL);
    gtk_box_pack_start(GTK_BOX(log_head), clear_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), log_head, FALSE, FALSE, 0);

    g_app.log_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(g_app.log_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(g_app.log_view), TRUE);
    g_app.log_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_app.log_view));
    GtkWidget *scroll2 = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll2), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll2), g_app.log_view);
    gtk_box_pack_start(GTK_BOX(vbox), scroll2, TRUE, TRUE, 0);
    return vbox;
}

/* 左侧导航点击 */
static void on_nav_activated(GtkListBox *box, GtkListBoxRow *row, gpointer d) {
    (void)box; (void)d;
    const char *page = g_object_get_data(G_OBJECT(row), "page");
    if (!page) return;
    if (!strcmp(page, "sources")) {
        refresh_sources();
        gtk_stack_set_visible_child_name(GTK_STACK(g_app.stack), "sources");
    } else if (!strcmp(page, "tasks")) {
        gtk_stack_set_visible_child_name(GTK_STACK(g_app.stack), "tasks");
    } else {
        g_free(g_app.category);
        g_app.category = g_strdup(page);  /* home | software | installed | upgradable | cat:xxx */
        /* 切分类/首页时清空搜索框，避免上一页的关键字干扰 */
        gtk_entry_set_text(GTK_ENTRY(g_app.search_entry), "");
        gtk_stack_set_visible_child_name(GTK_STACK(g_app.stack), "software");
        refresh_packages(NULL);
    }
}

/* 导航栏分组用的横线（不可选、不可点击） */
static GtkWidget *make_nav_separator(void) {
    GtkWidget *row = gtk_list_box_row_new();
    gtk_widget_set_sensitive(row, FALSE);
    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_margin_start(sep, 12);
    gtk_widget_set_margin_end(sep, 12);
    gtk_widget_set_margin_top(sep, 6);
    gtk_widget_set_margin_bottom(sep, 6);
    gtk_container_add(GTK_CONTAINER(row), sep);
    return row;
}

static GtkWidget *make_nav_row(const char *label, const char *icon, const char *page) {
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON), FALSE, FALSE, 0);
    GtkWidget *l = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(l), 0.0);
    gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(row), box);
    g_object_set_data_full(G_OBJECT(row), "page", g_strdup(page), g_free);
    return row;
}

static void on_destroy(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    gtk_main_quit();
}

/* 从 argv 中找出 .deb 路径（双击打开时由 desktop 传入） */
static char *find_deb_arg(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (g_str_has_suffix(argv[i], ".deb") && g_file_test(argv[i], G_FILE_TEST_IS_REGULAR))
            return g_strdup(argv[i]);
    }
    return NULL;
}

int dpm_gui_main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    memset(&g_app, 0, sizeof(g_app));
    g_mutex_init(&g_app.task_lock);
    g_app.tasks = g_ptr_array_new();

    gboolean store_skin = use_store_skin(argc, argv);
    if (!store_skin && !getenv("GTK_THEME")) {
        const char *pick = g_file_test("/usr/share/themes/Breeze", G_FILE_TEST_IS_DIR)
                           ? "Breeze" : NULL;
        if (pick) {
            GtkSettings *gs = gtk_settings_get_default();
            g_object_set(gs, "gtk-theme-name", pick, NULL);
        }
    }
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, store_skin ? DPM_CSS : DPM_CSS_MIN, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    g_app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(g_app.window), "dpm 软件商店");
    gtk_window_set_default_size(GTK_WINDOW(g_app.window), 1120, 720);
    gtk_window_set_position(GTK_WINDOW(g_app.window), GTK_WIN_POS_CENTER);
    g_signal_connect(g_app.window, "destroy", G_CALLBACK(on_destroy), NULL);

    /* ===== HeaderBar ===== */
    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), "dpm 软件商店");
    gtk_header_bar_set_subtitle(GTK_HEADER_BAR(header), "Debian / Ubuntu 软件包管理");
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), gtk_image_new_from_icon_name("system-software-install", GTK_ICON_SIZE_BUTTON));

    g_app.search_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.search_entry), "搜索软件包…");
    gtk_entry_set_width_chars(GTK_ENTRY(g_app.search_entry), 28);
    g_signal_connect(g_app.search_entry, "activate", G_CALLBACK(on_search_activate), NULL);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), g_app.search_entry);
    GtkWidget *search_btn = gtk_button_new_from_icon_name("system-search", GTK_ICON_SIZE_BUTTON);
    g_signal_connect(search_btn, "clicked", G_CALLBACK(on_search), NULL);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), search_btn);

    GtkWidget *local_btn = gtk_button_new_with_label("安装本地软件包");
    gtk_style_context_add_class(gtk_widget_get_style_context(local_btn), "suggested-action");
    g_signal_connect(local_btn, "clicked", G_CALLBACK(on_install_local), NULL);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), local_btn);
    gtk_window_set_titlebar(GTK_WINDOW(g_app.window), header);
    g_app.header = header;

    /* ===== 主体：左侧导航 + 右侧内容栈 ===== */
    GtkWidget *mainpaned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_position(GTK_PANED(mainpaned), 190);

    GtkWidget *navscroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(navscroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    g_app.nav_list = gtk_list_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.nav_list), "nav");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(g_app.nav_list), GTK_SELECTION_SINGLE);
    g_signal_connect(g_app.nav_list, "row-activated", G_CALLBACK(on_nav_activated), NULL);

    /* 首页 */
    GtkWidget *r_home = make_nav_row("首页", "user-home", "home");
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), r_home);
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_separator());

    /* 软件视图 */
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_row("全部软件", "system-software-install", "software"));
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_row("已安装", "applications-games", "installed"));
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_row("可升级", "software-update-available", "upgradable"));
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_separator());

    /* 分类（Debian Section 大类） */
    static const char *const CAT_ICONS[] = {
        "applications-development", "accessories-text-editor", "network-workgroup",
        "applications-graphics", "applications-games", "applications-system",
        "system-file-manager", "applications-science", "applications-other"
    };
    for (int i = 1; i < NCATEGORIES; i++) {
        char page[32];
        snprintf(page, sizeof(page), "cat:%s", CATEGORIES[i].key);
        gtk_container_add(GTK_CONTAINER(g_app.nav_list),
                          make_nav_row(CATEGORIES[i].label, CAT_ICONS[i - 1], page));
    }
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_separator());

    /* 系统功能 */
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_row("软件源", "network-workgroup", "sources"));
    gtk_container_add(GTK_CONTAINER(g_app.nav_list), make_nav_row("任务", "system-run", "tasks"));

    gtk_list_box_select_row(GTK_LIST_BOX(g_app.nav_list), GTK_LIST_BOX_ROW(r_home));
    gtk_container_add(GTK_CONTAINER(navscroll), g_app.nav_list);
    gtk_paned_pack1(GTK_PANED(mainpaned), navscroll, FALSE, TRUE);

    g_app.stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(g_app.stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
    gtk_stack_add_named(GTK_STACK(g_app.stack), build_software_page(), "software");
    gtk_stack_add_named(GTK_STACK(g_app.stack), build_sources_page(), "sources");
    gtk_stack_add_named(GTK_STACK(g_app.stack), build_tasks_page(), "tasks");
    gtk_paned_pack2(GTK_PANED(mainpaned), g_app.stack, TRUE, FALSE);

    GtkWidget *mainbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(mainbox), mainpaned, TRUE, TRUE, 0);

    g_app.progress_bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(g_app.progress_bar), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(g_app.progress_bar), "就绪");
    gtk_widget_set_margin_start(g_app.progress_bar, 10);
    gtk_widget_set_margin_end(g_app.progress_bar, 10);
    gtk_widget_set_margin_top(g_app.progress_bar, 4);
    gtk_box_pack_start(GTK_BOX(mainbox), g_app.progress_bar, FALSE, FALSE, 0);

    g_app.statusbar = gtk_statusbar_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(g_app.statusbar), "statusbar");
    g_app.status_ctx = gtk_statusbar_get_context_id(GTK_STATUSBAR(g_app.statusbar), "dpm");
    gtk_box_pack_start(GTK_BOX(mainbox), g_app.statusbar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_app.window), mainbox);

    gtk_widget_show_all(g_app.window);
    gtk_widget_set_visible(g_app.detail_panel, FALSE);
    append_log("dpm 软件商店已启动。\n提示：左侧可切换首页推荐 / 分类浏览，点击卡片查看详情，或用顶部「安装本地软件包」安装 .deb。\n");
    g_app.category = g_strdup("home");
    refresh_packages(NULL);
    refresh_sources();

    /* 双击 .deb 打开：解析路径并在详情面板展示 */
    char *deb = find_deb_arg(argc, argv);
    if (deb) {
        open_local_package(deb);
        g_free(deb);
    }

    gtk_main();
    return 0;
}

#endif /* WITH_GUI */
