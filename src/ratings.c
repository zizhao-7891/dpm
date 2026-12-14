/*
 * ratings.c - dpm 本地软件评分
 * 存储格式（纯文本，每行一个包）：pkg|sum|count|user
 * 位置：$XDG_CONFIG_HOME/dpm/ratings（默认 ~/.config/dpm/ratings）
 */
#define _GNU_SOURCE
#include "ratings.h"
#include "dpm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>

typedef struct {
    char *pkg;
    int sum;
    int count;
    int user;
} RatingEntry;

typedef struct {
    GPtrArray *items;   /* RatingEntry* */
    bool loaded;
} RatingsDB;

static RatingsDB g_db = { NULL, false };

char *ratings_path(void) {
    const gchar *cdir = g_get_user_config_dir();  /* 遵循 XDG_CONFIG_HOME */
    if (!cdir) cdir = "~/.config";
    char *dir = g_build_filename(cdir, "dpm", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *path = g_build_filename(dir, "ratings", NULL);
    g_free(dir);
    return path;
}

static RatingEntry *find_entry(const char *pkg) {
    for (guint i = 0; i < g_db.items->len; i++) {
        RatingEntry *e = g_ptr_array_index(g_db.items, i);
        if (!strcmp(e->pkg, pkg)) return e;
    }
    return NULL;
}

static void ensure_loaded(void) {
    if (g_db.loaded) return;
    g_db.items = g_ptr_array_new_with_free_func(g_free);
    char *path = ratings_path();
    gchar *data = NULL;
    if (g_file_get_contents(path, &data, NULL, NULL) && data) {
        gchar **lines = g_strsplit(data, "\n", -1);
        for (int i = 0; lines[i]; i++) {
            gchar *line = g_strstrip(lines[i]);
            if (!*line) continue;
            gchar **f = g_strsplit(line, "|", 4);
            if (f[0] && f[1] && f[2] && f[3]) {
                RatingEntry *e = g_new0(RatingEntry, 1);
                e->pkg = g_strdup(f[0]);
                e->sum = atoi(f[1]);
                e->count = atoi(f[2]);
                e->user = atoi(f[3]);
                g_ptr_array_add(g_db.items, e);
            }
            g_strfreev(f);
        }
        g_strfreev(lines);
        g_free(data);
    }
    g_free(path);
    g_db.loaded = true;
}

static void save_db(void) {
    char *path = ratings_path();
    GString *out = g_string_new(NULL);
    for (guint i = 0; i < g_db.items->len; i++) {
        RatingEntry *e = g_ptr_array_index(g_db.items, i);
        g_string_append_printf(out, "%s|%d|%d|%d\n", e->pkg, e->sum, e->count, e->user);
    }
    g_file_set_contents(path, out->str, out->len, NULL);
    g_string_free(out, TRUE);
    g_free(path);
}

void ratings_get(const char *pkg, double *avg, int *count, int *user) {
    ensure_loaded();
    RatingEntry *e = pkg ? find_entry(pkg) : NULL;
    if (avg)   *avg = (e && e->count > 0) ? (double)e->sum / e->count : -1.0;
    if (count) *count = e ? e->count : 0;
    if (user)  *user = e ? e->user : 0;
}

bool ratings_set(const char *pkg, int stars) {
    if (!pkg || !*pkg || stars < 1 || stars > 5) return false;
    ensure_loaded();
    RatingEntry *e = find_entry(pkg);
    if (!e) {
        e = g_new0(RatingEntry, 1);
        e->pkg = g_strdup(pkg);
        g_ptr_array_add(g_db.items, e);
    }
    if (e->user > 0) {
        /* 改分：用新分替换旧分 */
        e->sum = e->sum - e->user + stars;
    } else {
        /* 首次打分 */
        e->sum += stars;
        e->count += 1;
    }
    e->user = stars;
    save_db();
    return true;
}
