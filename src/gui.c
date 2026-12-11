/*
 * gui.c - GTK3 图形界面（dpm 的 GUI 前端）
 *
 * 提供标签页：软件包（搜索/安装/卸载/升级）、软件源管理、操作日志。
 * 通过 fork/exec 调用 dpm 自身的 CLI 子命令执行操作，并实时显示输出。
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

typedef struct {
    GtkWidget *window;
    GtkWidget *pkg_store_view;      /* 包列表 */
    GtkListStore *pkg_store;        /* 包模型: 名称/版本/描述/状态 */
    GtkWidget *search_entry;
    GtkWidget *log_view;
    GtkTextBuffer *log_buffer;
    GtkWidget *statusbar;
    guint status_ctx;
} GuiApp;

static GuiApp g_app;

/* 列定义 */
enum { COL_NAME = 0, COL_VERSION, COL_DESC, COL_STATUS, N_COLS };

/* ============ 日志 ============ */
static void append_log(const char *text) {
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(g_app.log_buffer, &end);
    gtk_text_buffer_insert(g_app.log_buffer, &end, text, -1);
    /* 自动滚动到底部 */
    GtkTextMark *mark = gtk_text_buffer_get_mark(g_app.log_buffer, "end-mark");
    if (!mark) {
        gtk_text_buffer_create_mark(g_app.log_buffer, "end-mark", &end, FALSE);
        mark = gtk_text_buffer_get_mark(g_app.log_buffer, "end-mark");
    }
    gtk_text_buffer_move_mark(g_app.log_buffer, mark, &end);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(g_app.log_view), mark, 0.0, TRUE, 0.0, 1.0);
}

static void status_msg(const char *msg) {
    gtk_statusbar_pop(GTK_STATUSBAR(g_app.statusbar), g_app.status_ctx);
    gtk_statusbar_push(GTK_STATUSBAR(g_app.statusbar), g_app.status_ctx, msg);
}

/* ============ 加载包列表到模型 ============ */
static void refresh_packages(const char *filter) {
    gtk_list_store_clear(g_app.pkg_store);
    load_packages(&g_ctx);
    /* 从已安装包获取状态 */
    InstalledMap installed;
    get_installed(&installed);
    for (size_t i = 0; i < g_ctx.pkg_cache_count; i++) {
        Package *p = &g_ctx.pkg_cache[i];
        if (filter && *filter) {
            if (!strcasestr(p->name, filter) && !(p->description && strcasestr(p->description, filter))) continue;
        }
        /* 同名只显示最新版本 */
        bool newest = true;
        for (size_t j = 0; j < g_ctx.pkg_cache_count; j++)
            if (dpm_streq(g_ctx.pkg_cache[j].name, p->name) && compare_versions(g_ctx.pkg_cache[j].version, p->version) > 0) { newest = false; break; }
        if (!newest) continue;
        const char *desc = p->description ? p->description : "";
        const char *nl = strchr(desc, '\n');
        gchar *shortdesc = nl ? g_strndup(desc, nl - desc) : g_strdup(desc);
        InstalledPkg *ip = installed_get(&installed, p->name);
        const char *status = "未安装";
        if (ip) status = compare_versions(ip->version, p->version) >= 0 ? "已安装" : "可升级";
        GtkTreeIter iter;
        gtk_list_store_append(g_app.pkg_store, &iter);
        gtk_list_store_set(g_app.pkg_store, &iter,
                           COL_NAME, p->name, COL_VERSION, p->version,
                           COL_DESC, shortdesc, COL_STATUS, status, -1);
        g_free(shortdesc);
        if (gtk_tree_model_iter_n_children(GTK_TREE_MODEL(g_app.pkg_store), NULL) >= 500) break;
    }
    installed_map_free(&installed);
    gchar *msg = g_strdup_printf("已加载 %d 个软件包", gtk_tree_model_iter_n_children(GTK_TREE_MODEL(g_app.pkg_store), NULL));
    status_msg(msg);
    g_free(msg);
}

/* ============ 在终端执行 dpm 命令（带 -y 自动确认，捕获输出）============ */
static void run_dpm_command(const char *args[], int argc) {
    append_log(">>> dpm");
    for (int i = 0; i < argc; i++) {
        gchar *s = g_strdup_printf(" %s", args[i]);
        append_log(s);
        g_free(s);
    }
    append_log("\n");

    /* 构造 argv: dpm -y <args...> */
    char **argv = calloc(argc + 3, sizeof(char *));
    argv[0] = dpm_strdup("/proc/self/exe");  /* 用当前可执行文件作为 dpm CLI */
    argv[1] = dpm_strdup("-y");
    for (int i = 0; i < argc; i++) argv[2+i] = dpm_strdup(args[i]);
    argv[argc+2] = NULL;

    int pipefd[2];
    if (pipe(pipefd) != 0) { append_log("错误: 无法创建管道\n"); return; }
    pid_t pid = fork();
    if (pid < 0) { append_log("错误: 无法 fork\n"); close(pipefd[0]); close(pipefd[1]); return; }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    char buf[1024];
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf)-1)) > 0) {
        buf[n] = '\0';
        append_log(buf);
        while (gtk_events_pending()) gtk_main_iteration();
    }
    close(pipefd[0]);
    int status;
    waitpid(pid, &status, 0);
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    gchar *msg = g_strdup_printf("命令结束 (退出码 %d)\n", code);
    append_log(msg);
    g_free(msg);
    for (int i = 0; i < argc + 2; i++) free(argv[i]);
    free(argv);
}

/* ============ 回调 ============ */
static void on_search_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    const char *text = gtk_entry_get_text(GTK_ENTRY(g_app.search_entry));
    refresh_packages(text && *text ? text : NULL);
}

static void on_search_activate(GtkEntry *entry, gpointer data) {
    on_search_clicked(NULL, data);
}

/* 获取选中的包名 */
static char *get_selected_package(void) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(g_app.pkg_store_view));
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(sel, NULL, &iter)) return NULL;
    gchar *name = NULL;
    gtk_tree_model_get(GTK_TREE_MODEL(g_app.pkg_store), &iter, COL_NAME, &name, -1);
    return name;
}

static void on_install_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    char *name = get_selected_package();
    if (!name) { status_msg("请先选择一个软件包"); return; }
    const char *args[] = {"install", name};
    run_dpm_command(args, 2);
    g_free(name);
    refresh_packages(gtk_entry_get_text(GTK_ENTRY(g_app.search_entry)));
}

static void on_remove_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    char *name = get_selected_package();
    if (!name) { status_msg("请先选择一个软件包"); return; }
    const char *args[] = {"remove", name};
    run_dpm_command(args, 2);
    g_free(name);
    refresh_packages(gtk_entry_get_text(GTK_ENTRY(g_app.search_entry)));
}

static void on_upgrade_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    const char *args[] = {"upgrade"};
    run_dpm_command(args, 1);
    refresh_packages(gtk_entry_get_text(GTK_ENTRY(g_app.search_entry)));
}

static void on_update_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    const char *args[] = {"update"};
    run_dpm_command(args, 1);
    refresh_packages(gtk_entry_get_text(GTK_ENTRY(g_app.search_entry)));
}

static void on_clear_log_clicked(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    gtk_text_buffer_set_text(g_app.log_buffer, "", 0);
}

/* ============ 软件源标签页 ============ */
static GtkWidget *sources_text_view;

static void refresh_sources(void) {
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(sources_text_view));
    StrVec lines; sv_init(&lines);
    size_t sc;
    RepositorySource *sources = read_sources(&sc);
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

static void on_refresh_sources(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    refresh_sources();
}

static void on_change_mirrors(GtkButton *btn, gpointer data) {
    (void)btn; (void)data;
    const char *args[] = {"change-all-mirrors", "-y"};
    run_dpm_command(args, 2);
}

/* ============ 构建 GUI ============ */
static GtkWidget *create_packages_tab(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(vbox, 8);
    gtk_widget_set_margin_end(vbox, 8);
    gtk_widget_set_margin_top(vbox, 8);
    gtk_widget_set_margin_bottom(vbox, 8);

    /* 搜索栏 */
    GtkWidget *searchbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_app.search_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_app.search_entry), "搜索软件包名称或描述...");
    gtk_widget_set_hexpand(g_app.search_entry, TRUE);
    GtkWidget *search_btn = gtk_button_new_with_label("搜索");
    g_signal_connect(search_btn, "clicked", G_CALLBACK(on_search_clicked), NULL);
    g_signal_connect(g_app.search_entry, "activate", G_CALLBACK(on_search_activate), NULL);
    gtk_box_pack_start(GTK_BOX(searchbox), g_app.search_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(searchbox), search_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), searchbox, FALSE, FALSE, 0);

    /* 按钮栏 */
    GtkWidget *btnbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *update_btn = gtk_button_new_with_label("刷新索引");
    GtkWidget *install_btn = gtk_button_new_with_label("安装");
    GtkWidget *remove_btn = gtk_button_new_with_label("卸载");
    GtkWidget *upgrade_btn = gtk_button_new_with_label("升级全部");
    g_signal_connect(update_btn, "clicked", G_CALLBACK(on_update_clicked), NULL);
    g_signal_connect(install_btn, "clicked", G_CALLBACK(on_install_clicked), NULL);
    g_signal_connect(remove_btn, "clicked", G_CALLBACK(on_remove_clicked), NULL);
    g_signal_connect(upgrade_btn, "clicked", G_CALLBACK(on_upgrade_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(btnbox), update_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(btnbox), install_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(btnbox), remove_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(btnbox), upgrade_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), btnbox, FALSE, FALSE, 0);

    /* 包列表 */
    g_app.pkg_store = gtk_list_store_new(N_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    g_app.pkg_store_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(g_app.pkg_store));
    GtkCellRenderer *renderer;
    GtkTreeViewColumn *col;
    renderer = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("软件包", renderer, "text", COL_NAME, NULL);
    gtk_tree_view_column_set_min_width(col, 200);
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_app.pkg_store_view), col);
    renderer = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("版本", renderer, "text", COL_VERSION, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_app.pkg_store_view), col);
    renderer = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("状态", renderer, "text", COL_STATUS, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_app.pkg_store_view), col);
    renderer = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("描述", renderer, "text", COL_DESC, NULL);
    gtk_tree_view_column_set_expand(col, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_app.pkg_store_view), col);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), g_app.pkg_store_view);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);
    return vbox;
}

static GtkWidget *create_sources_tab(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(vbox, 8);
    gtk_widget_set_margin_end(vbox, 8);
    gtk_widget_set_margin_top(vbox, 8);
    gtk_widget_set_margin_bottom(vbox, 8);
    GtkWidget *btnbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *refresh_btn = gtk_button_new_with_label("刷新");
    GtkWidget *mirror_btn = gtk_button_new_with_label("自动测速并切换最快镜像");
    g_signal_connect(refresh_btn, "clicked", G_CALLBACK(on_refresh_sources), NULL);
    g_signal_connect(mirror_btn, "clicked", G_CALLBACK(on_change_mirrors), NULL);
    gtk_box_pack_start(GTK_BOX(btnbox), refresh_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(btnbox), mirror_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), btnbox, FALSE, FALSE, 0);
    sources_text_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(sources_text_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(sources_text_view), TRUE);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), sources_text_view);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);
    return vbox;
}

static GtkWidget *create_log_tab(void) {
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(vbox, 8);
    gtk_widget_set_margin_end(vbox, 8);
    gtk_widget_set_margin_top(vbox, 8);
    gtk_widget_set_margin_bottom(vbox, 8);
    GtkWidget *clear_btn = gtk_button_new_with_label("清空日志");
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(on_clear_log_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(vbox), clear_btn, FALSE, FALSE, 0);
    g_app.log_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(g_app.log_view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(g_app.log_view), TRUE);
    g_app.log_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_app.log_view));
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), g_app.log_view);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);
    return vbox;
}

static void on_destroy(GtkWidget *widget, gpointer data) {
    (void)widget; (void)data;
    gtk_main_quit();
}

int dpm_gui_main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    memset(&g_app, 0, sizeof(g_app));

    g_app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(g_app.window), "dpm - Debian 软件包管理器");
    gtk_window_set_default_size(GTK_WINDOW(g_app.window), 900, 620);
    g_signal_connect(g_app.window, "destroy", G_CALLBACK(on_destroy), NULL);

    GtkWidget *notebook = gtk_notebook_new();
    GtkWidget *pkg_tab = create_packages_tab();
    GtkWidget *src_tab = create_sources_tab();
    GtkWidget *log_tab = create_log_tab();
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), pkg_tab, gtk_label_new("软件包"));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), src_tab, gtk_label_new("软件源"));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), log_tab, gtk_label_new("操作日志"));

    GtkWidget *mainbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(mainbox), notebook, TRUE, TRUE, 0);
    g_app.statusbar = gtk_statusbar_new();
    g_app.status_ctx = gtk_statusbar_get_context_id(GTK_STATUSBAR(g_app.statusbar), "dpm");
    gtk_box_pack_start(GTK_BOX(mainbox), g_app.statusbar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_app.window), mainbox);

    gtk_widget_show_all(g_app.window);
    append_log("dpm GUI 已启动。\n");
    refresh_packages(NULL);
    refresh_sources();

    gtk_main();
    return 0;
}

#endif /* WITH_GUI */
