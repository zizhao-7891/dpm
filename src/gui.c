/*
 * gui.c - GTK3 图形界面（dpm 软件商店）
 *
 * spark-store 风格：HeaderBar + 卡片网格 + 彩色徽标 + 任务队列进度条。
 * 通过 fork/exec 调用 dpm 自身的 CLI 子命令，解析 "#dpm-progress" 行驱动进度。
 */
#ifdef WITH_GUI

#define _GNU_SOURCE
#include "dpm.h"
#include <gtk/gtk.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* 前向声明：任务完成后需重载包列表（定义见下方） */
static void refresh_packages(const char *filter);

/* ============ 任务模型 ============ */
typedef enum { TASK_WAITING = 0, TASK_RUNNING, TASK_DONE, TASK_FAILED } TaskStatus;

typedef struct {
    char *desc;            /* 任务描述（如 "安装 gimp"） */
    char **argv;           /* 完整 argv（NULL 结尾，argv[0]=/proc/self/exe） */
    int argc;
    TaskStatus status;
    int progress;          /* 0-100 */
    char *detail;          /* 当前子项目 */
    gboolean refresh_after;/* 任务成功后自动重载包列表（install/remove/upgrade/update 等） */
    /* UI 元件 */
    GtkWidget *row;
    GtkWidget *spinner;
    GtkWidget *bar;
    GtkWidget *status_label;
} GuiTask;

typedef struct {
    GtkWidget *window;
    /* 软件包页 */
    GtkWidget *flow;               /* 卡片网格 */
    GtkWidget *search_entry;
    GtkWidget *btn_install, *btn_remove, *btn_purge, *btn_reinstall;
    GtkWidget *btn_download, *btn_hold, *btn_unhold, *btn_upgrade, *btn_fix;
    /* 软件源页 */
    GtkWidget *sources_view;
    GtkTextBuffer *sources_buffer;
    /* 任务页 */
    GtkWidget *task_list;          /* 任务队列容器 */
    GtkWidget *log_view;
    GtkTextBuffer *log_buffer;
    /* 进度 */
    GtkWidget *progress_bar;
    GtkWidget *statusbar;
    guint status_ctx;
    /* 数据 */
    char *selected_pkg;
    GPtrArray *tasks;              /* GuiTask* */
    GMutex task_lock;
    gboolean worker_busy;
} GuiApp;

static GuiApp g_app;

/* ============ CSS 主题（spark-store 风格） ============ */
static const char *DPM_CSS =
"window { background: #f2f4f8; }"
"headerbar { background: linear-gradient(to bottom, #2196f3, #1976d2); color: #fff; padding: 6px 10px; }"
"headerbar .title { font-weight: bold; font-size: 17px; color: #fff; }"
"headerbar entry { border-radius: 14px; padding: 5px 12px; background: rgba(255,255,255,0.92); border: none; min-width: 260px; }"
"notebook > header { background: #ffffff; border-bottom: 1px solid #e0e4ea; padding: 2px 8px; }"
"notebook tab { padding: 8px 18px; font-weight: 600; color: #5f6b7a; border-radius: 6px 6px 0 0; }"
"notebook tab:checked { color: #1976d2; box-shadow: inset 0 -3px 0 #1976d2; }"
".card { background: #ffffff; border-radius: 10px; padding: 12px 14px; margin: 6px; "
"        border: 1px solid #e6eaf0; }"
".card:hover { border-color: #90caf9; box-shadow: 0 2px 10px rgba(25,118,210,0.16); }"
".card:selected, .card.selected { border-color: #1976d2; box-shadow: 0 0 0 2px rgba(25,118,210,0.35); }"
".pkg-name { font-size: 14px; font-weight: 700; color: #20262e; }"
".pkg-ver  { font-size: 11px; color: #8a94a2; }"
".pkg-desc { font-size: 12px; color: #5f6b7a; }"
".badge { border-radius: 10px; padding: 2px 10px; font-size: 11px; font-weight: 600; }"
".badge-ok     { background: #e3f2e6; color: #2e7d32; }"
".badge-upgrade{ background: #fff3e0; color: #e65100; }"
".badge-none   { background: #eef1f5; color: #77828f; }"
"button { border-radius: 7px; padding: 6px 14px; font-weight: 600; box-shadow: none; }"
"button:hover { box-shadow: 0 1px 4px rgba(0,0,0,0.12); }"
"button.suggested-action { background: #1976d2; color: #fff; border: none; }"
"button.destructive-action { background: #e53935; color: #fff; border: none; }"
"button.flat { background: #eef2f7; color: #37474f; border: none; }"
".toolbar { background: #ffffff; border-bottom: 1px solid #e6eaf0; padding: 8px 10px; }"
"progressbar trough { background: #e3e8ef; border-radius: 8px; min-height: 8px; }"
"progressbar progress { background: linear-gradient(to bottom, #42a5f5, #1976d2); border-radius: 8px; }"
".task-row { background: #ffffff; border-radius: 8px; padding: 8px 12px; margin: 4px 2px; border: 1px solid #e8ecf2; }"
"scrolledwindow { background: transparent; }"
"textview { font-family: monospace; font-size: 12px; background: #1e242c; color: #d5dbe3; border-radius: 8px; padding: 8px; }"
".statusbar { background: #ffffff; border-top: 1px solid #e0e4ea; }";

/* 系统主题模式（Breeze 等）：只做布局微调，配色完全交给系统主题 */
static const char *DPM_CSS_MIN =
".card { padding: 10px; margin: 4px; }"
".pkg-name { font-weight: bold; }"
".pkg-ver { font-size: 11px; opacity: 0.65; }"
".pkg-desc { font-size: 12px; opacity: 0.8; }"
".badge { padding: 2px 8px; font-weight: 600; }"
".task-row { padding: 6px 8px; margin: 2px 0; }"
"textview { font-family: monospace; }";

/* 主题模式判定：--theme=store|system 或 DPM_GUI_THEME 覆盖；
 * 自动规则：KDE Plasma 或当前 GTK 主题名含 breeze → 跟随系统（Breeze），否则商店皮肤 */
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
    /* breeze-gtk-theme 已作为依赖安装：只要 Breeze 主题存在就用它 */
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

/* 工作线程 → 主线程写日志（GTK 不允许跨线程操作 TextBuffer） */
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

/* 线程 → UI 更新（经 g_idle_add） */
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
    /* 总进度条复位 */
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_app.progress_bar), 0.0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(g_app.progress_bar), "就绪");
    /* 改变了索引/包状态的任务成功后，自动重载包列表——无需用户重启 GUI。
       保留当前搜索关键字作为过滤条件。 */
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
    /* 普通输出 → 日志（工作线程，必须经 g_idle_add 回主线程） */
    append_log_async(line);
    append_log_async("\n");
}

/* 工作线程：执行一个任务 */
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
        setenv("DPM_PROGRESS", "1", 1);  /* 启用 #dpm-progress 进度协议行 */
        execv(t->argv[0], t->argv);
        _exit(127);
    }
    close(pipefd[1]);
    /* 按行读取并解析 */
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

    /* 执行完毕，处理下一个任务 */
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

/* 入队执行（串行，避免并发冲突） */
static void task_enqueue(const char *desc, char **argv, int argc, gboolean refresh_after) {
    GuiTask *t = task_new(desc, argv, argc);
    t->refresh_after = refresh_after;

    /* 任务面板行 */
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

/* 便捷封装：以 -y 前缀执行 dpm 子命令；--progress 走 argv（pkexec 会清洗环境变量）；
   --from-gui 标记让 CLI 入口知道这是 GUI 派生任务、允许 pkexec 提权（纯终端则要求 sudo） */
static void run_cmd(const char *desc, const char *const *args, int argc) {
    char **argv = g_new0(char *, argc + 5);
    argv[0] = g_strdup("/proc/self/exe");
    argv[1] = g_strdup("-y");
    argv[2] = g_strdup("--progress");
    argv[3] = g_strdup("--from-gui");
    for (int i = 0; i < argc; i++) argv[4 + i] = g_strdup(args[i]);
    /* 会改变索引/已装状态的子命令，完成后自动重载包列表 */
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

/* ============ 软件包卡片 ============ */
static void on_card_clicked(GtkButton *btn, gpointer data) {
    (void)data;
    const char *name = g_object_get_data(G_OBJECT(btn), "pkg-name");
    if (!name) return;
    g_free(g_app.selected_pkg);
    g_app.selected_pkg = g_strdup(name);
    gchar *s = g_strdup_printf("已选择：%s", name);
    status_msg(s);
    g_free(s);
}

static GtkWidget *make_card(const char *name, const char *ver, const char *desc, const char *status) {
    /* 用 GtkButton 做卡片：点击事件可靠，样式由 CSS .card 控制 */
    GtkWidget *card = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(card), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");
    gtk_widget_set_size_request(card, 240, -1);
    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(card), inner);

    GtkWidget *name_l = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(name_l), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(name_l), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(name_l), "pkg-name");
    gtk_box_pack_start(GTK_BOX(inner), name_l, FALSE, FALSE, 0);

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
    /* 包一层盒子让徽标收缩为胶囊宽度 */
    GtkWidget *badge_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(badge_box), badge, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(inner), badge_box, FALSE, FALSE, 2);

    g_object_set_data_full(G_OBJECT(card), "pkg-name", g_strdup(name), g_free);
    g_signal_connect(card, "clicked", G_CALLBACK(on_card_clicked), NULL);
    return card;
}


/* FlowBox 选择变化 → 更新选中包 */
static void on_flow_selection(GtkFlowBox *box, gpointer data) {
    (void)data;
    GList *sel = gtk_flow_box_get_selected_children(box);
    if (!sel) return;
    const char *name = g_object_get_data(G_OBJECT(sel->data), "pkg-name");
    if (name) {
        g_free(g_app.selected_pkg);
        g_app.selected_pkg = g_strdup(name);
        gchar *s = g_strdup_printf("已选择：%s", name);
        status_msg(s);
        g_free(s);
    }
    g_list_free(sel);
}

/* ============ 刷新包列表 ============ */
static void refresh_packages(const char *filter) {
    /* 清空旧卡片（释放回调数据） */
    GList *children = gtk_container_get_children(GTK_CONTAINER(g_app.flow));
    for (GList *l = children; l; l = l->next) {
        GList *gc = gtk_container_get_children(GTK_CONTAINER(l->data));
        for (GList *k = gc; k; k = k->next) {
            GList *deep = gtk_container_get_children(GTK_CONTAINER(k->data));
            for (GList *m = deep; m; m = m->next) {
                if (GTK_IS_LABEL(m->data)) {
                    /* 释放 on_card_clicked 的 name 副本 */
                }
            }
            g_list_free(deep);
        }
        g_list_free(gc);
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);

    load_packages(&g_ctx);
    InstalledMap installed;
    get_installed(&installed);
    int shown = 0;
    for (size_t i = 0; i < g_ctx.pkg_cache_count && shown < 60; i++) {
        Package *p = &g_ctx.pkg_cache[i];
        if (filter && *filter) {
            if (!strcasestr(p->name, filter) && !(p->description && strcasestr(p->description, filter))) continue;
        }
        /* 同名只显示最新版本 */
        bool newest = true;
        for (size_t j = 0; j < g_ctx.pkg_cache_count; j++)
            if (dpm_streq(g_ctx.pkg_cache[j].name, p->name) &&
                compare_versions(g_ctx.pkg_cache[j].version, p->version) > 0) { newest = false; break; }
        if (!newest) continue;

        const char *desc = p->description ? p->description : "";
        const char *nl = strchr(desc, '\n');
        gchar *shortdesc = nl ? g_strndup(desc, nl - desc) : g_strdup(desc);
        InstalledPkg *ip = installed_get(&installed, p->name);
        const char *st = "未安装";
        if (ip) st = compare_versions(ip->version, p->version) >= 0 ? "已安装" : "可升级";

        GtkWidget *card = make_card(p->name, p->version, shortdesc, st);
        gtk_container_add(GTK_CONTAINER(g_app.flow), card);
        gtk_widget_show_all(card);
        g_free(shortdesc);
        shown++;
    }
    installed_map_free(&installed);
    gchar *msg = g_strdup_printf("共显示 %d 个软件包（共 %zu 个）", shown, g_ctx.pkg_cache_count);
    status_msg(msg);
    g_free(msg);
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

static void on_install(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("安装"); return; }
    const char *args[] = {"install", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("安装 %s", g_app.selected_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_remove(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("卸载"); return; }
    const char *args[] = {"remove", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("卸载 %s", g_app.selected_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_purge(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("彻底清除"); return; }
    const char *args[] = {"purge", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("彻底清除 %s", g_app.selected_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_reinstall(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("重装"); return; }
    const char *args[] = {"reinstall", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("重装 %s", g_app.selected_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_download(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("下载"); return; }
    const char *args[] = {"download", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("下载 %s", g_app.selected_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_hold(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("锁定"); return; }
    const char *args[] = {"hold", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("锁定 %s", g_app.selected_pkg);
    run_cmd(desc, args, 2);
    g_free(desc);
}
static void on_unhold(GtkButton *b, gpointer d) {
    (void)b; (void)d;
    if (!g_app.selected_pkg) { require_selection("解锁"); return; }
    const char *args[] = {"unhold", g_app.selected_pkg};
    gchar *desc = g_strdup_printf("解锁 %s", g_app.selected_pkg);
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
    /* 从 GitHub Release 自更新 dpm 本体；完成后会随其它任务一起重载包列表 */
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

/* ============ 软件源页 ============ */
static void refresh_sources(void) {
    GtkTextBuffer *buf = g_app.sources_buffer;
    StrVec lines; sv_init(&lines);
    size_t sc;
    RepositorySource *sources = read_sources(&sc);
    if (sc == 0) {
        sv_push(&lines, "（未配置软件源 — 点击「初始化源」自动配置）");
    }
    for (size_t i = 0; i < sc; i++) {
        char *line;
        if (sources[i].is_flat) {
            line = g_strdup_printf("deb %s %s\n", sources[i].uri, sources[i].suite);
        } else {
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

/* ============ 构建界面 ============ */
static GtkWidget *build_packages_tab(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    /* 工具栏 */
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(toolbar), "toolbar");
    gtk_widget_set_margin_start(toolbar, 10);
    gtk_widget_set_margin_end(toolbar, 10);
    gtk_widget_set_margin_top(toolbar, 8);
    gtk_widget_set_margin_bottom(toolbar, 8);

    struct { const char *label; GCallback cb; const char *cls; } btns[] = {
        {"安装", G_CALLBACK(on_install), "suggested-action"},
        {"卸载", G_CALLBACK(on_remove), "destructive-action"},
        {"彻底清除", G_CALLBACK(on_purge), "destructive-action"},
        {"重装", G_CALLBACK(on_reinstall), "flat"},
        {"下载", G_CALLBACK(on_download), "flat"},
        {"锁定", G_CALLBACK(on_hold), "flat"},
        {"解锁", G_CALLBACK(on_unhold), "flat"},
        {"升级全部", G_CALLBACK(on_upgrade), "suggested-action"},
        {"升级 dpm 自身", G_CALLBACK(on_upgrade_dpm), "flat"},
        {"修复依赖", G_CALLBACK(on_fix), "flat"},
    };
    for (size_t i = 0; i < sizeof(btns)/sizeof(btns[0]); i++) {
        GtkWidget *btn = gtk_button_new_with_label(btns[i].label);
        gtk_style_context_add_class(gtk_widget_get_style_context(btn), btns[i].cls);
        g_signal_connect(btn, "clicked", btns[i].cb, NULL);
        gtk_box_pack_start(GTK_BOX(toolbar), btn, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(vbox), toolbar, FALSE, FALSE, 0);

    /* 卡片网格 */
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    g_app.flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(g_app.flow), GTK_SELECTION_SINGLE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(g_app.flow), 4);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(g_app.flow), 1);
    g_signal_connect(g_app.flow, "selected-children-changed", G_CALLBACK(on_flow_selection), NULL);
    gtk_container_add(GTK_CONTAINER(scroll), g_app.flow);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);
    return vbox;
}

static GtkWidget *build_sources_tab(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(toolbar), "toolbar");
    gtk_widget_set_margin_start(toolbar, 10);
    gtk_widget_set_margin_end(toolbar, 10);
    gtk_widget_set_margin_top(toolbar, 8);
    gtk_widget_set_margin_bottom(toolbar, 8);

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

static GtkWidget *build_tasks_tab(void) {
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

static void on_destroy(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    gtk_main_quit();
}

int dpm_gui_main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    memset(&g_app, 0, sizeof(g_app));
    g_mutex_init(&g_app.task_lock);
    g_app.tasks = g_ptr_array_new();

    /* CSS 主题：商店皮肤完整覆盖；系统模式（Breeze 等）只做布局微调 */
    gboolean store_skin = use_store_skin(argc, argv);
    if (!store_skin && !getenv("GTK_THEME")) {
        /* 主题依赖保证 Breeze 已安装：主动启用，任何桌面下开箱即 Breeze 外观 */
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

    /* 窗口：Firefox 式 CSD —— 标题栏 + 最小化/最大化/关闭全部自绘在窗口内部，
     * 不依赖窗口管理器装饰；按钮由 GTK 主题渲染（Breeze 主题是依赖，保证可用） */
    g_app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(g_app.window), "dpm 软件商店");
    gtk_window_set_default_size(GTK_WINDOW(g_app.window), 1000, 700);
    g_signal_connect(g_app.window, "destroy", G_CALLBACK(on_destroy), NULL);

    g_app.search_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.search_entry), "搜索软件包…");
    g_signal_connect(g_app.search_entry, "activate", G_CALLBACK(on_search_activate), NULL);
    GtkWidget *search_btn = gtk_button_new_with_label("搜索");
    gtk_style_context_add_class(gtk_widget_get_style_context(search_btn), "suggested-action");
    g_signal_connect(search_btn, "clicked", G_CALLBACK(on_search), NULL);

    /* CSD HeaderBar：标题 + 搜索框 + 窗口按钮（最小化/最大化/关闭）都在窗口内 */
    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), "dpm 软件商店");
    gtk_header_bar_set_subtitle(GTK_HEADER_BAR(header), "Debian / Ubuntu 软件包管理");
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), g_app.search_entry);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), search_btn);
    gtk_window_set_titlebar(GTK_WINDOW(g_app.window), header);

    /* 主体 */
    GtkWidget *notebook = gtk_notebook_new();
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), build_packages_tab(), gtk_label_new("  软件包  "));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), build_sources_tab(), gtk_label_new("  软件源  "));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), build_tasks_tab(), gtk_label_new("  任务  "));

    GtkWidget *mainbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(mainbox), notebook, TRUE, TRUE, 0);

    /* 总进度条 */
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
    append_log("dpm 软件商店已启动。\n提示：点击卡片选择软件包，用上方按钮执行操作。\n");
    refresh_packages(NULL);
    refresh_sources();

    gtk_main();
    return 0;
}

#endif /* WITH_GUI */
