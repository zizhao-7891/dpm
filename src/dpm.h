/*
 * dpm.h - Debian Package Manager (C port of zizhao-lito/dpm)
 *
 * 公共头文件：数据结构定义、常量、函数声明。
 * 原项目为 C#/.NET 8；本移植采用 C11 + libcurl + OpenSSL + GTK3。
 */
#ifndef DPM_H
#define DPM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ============================ 路径常量 ============================ */
#define SOURCE_DIR          "/etc/dpm/sources.list.d"
#define NOPURGE_FILE        "/etc/dpm/no-purge.list"
#define CACHE_DIR           "/var/cache/dpm"
#define INDEX_DIR           CACHE_DIR "/list"
#define PACKAGE_DIR         CACHE_DIR "/deb"
#define DPM_STATE_DIR       "/var/lib/dpm"
#define DPM_PKG_DIR         DPM_STATE_DIR "/packages"
#define DPM_TRIGGER_FILE    DPM_STATE_DIR "/triggers.json"
#define AUTO_INSTALLED_FILE DPM_STATE_DIR "/auto-installed"
#define HELD_FILE           DPM_STATE_DIR "/held-packages"
#define LOCK_FILE           "/run/lock/dpm.lock"
#define GITHUB_REPO         "zizhao-lito/dpm"
/* 用仓库数字 ID 查询最新 Release：仓库改名时 owner/repo 路径会变（旧路径 301），
   而数字 ID 永久不变，彻底避免自升级因改名失效。 */
#define GITHUB_REPO_ID      "1431704303"
#define LATEST_RELEASE_API  "https://api.github.com/repositories/" GITHUB_REPO_ID "/releases/latest"
#define GITHUB_PROXY        "https://gh-proxy.org/"
#define MIRROR_BENCH_BYTES  (512 * 1024)

/* ============================ 通用字符串向量 ============================ */
typedef struct {
    char **items;
    size_t count;
    size_t cap;
} StrVec;

void sv_init(StrVec *v);
void sv_push(StrVec *v, const char *s);
void sv_push_owned(StrVec *v, char *s);
bool sv_contains(const StrVec *v, const char *s);
void sv_remove_at(StrVec *v, size_t index);
void sv_free(StrVec *v);
char *sv_join(const StrVec *v, const char *sep);

/* ============================ 字符串工具 ============================ */
char *dpm_strdup(const char *s);
char *dpm_strndup(const char *s, size_t n);
char *dpm_strcat2(const char *a, const char *b);
char *dpm_trim(const char *s);           /* 返回新分配的字符串 */
char *dpm_strtolower(const char *s);
bool dpm_streq(const char *a, const char *b);
bool dpm_startswith(const char *s, const char *prefix);
bool dpm_endswith(const char *s, const char *suffix);
bool dpm_contains(const char *s, const char *sub);
char *dpm_replace_all(const char *s, char from, char to);
char **dpm_split_ws(const char *s, size_t *out_count);   /* 按空白切分，返回新数组 */
void dpm_free_strv(char **arr, size_t count);
bool dpm_has_wildcard(const char *s);
bool dpm_wildcard_match(const char *value, const char *pattern);
bool dpm_pattern_match(const char *indexed, const char *requested);  /* 支持 :arch 与通配符 */
char *dpm_dirname(const char *path);
char *dpm_basename(const char *path);
char *dpm_path_join(const char *a, const char *b);
char *dpm_ensure_trailing_slash(const char *s);

/* 字符串键值对映射（简单动态数组实现） */
typedef struct {
    char **keys;
    char **values;
    size_t count;
    size_t cap;
} StrMap;

void sm_init(StrMap *m);
void sm_put(StrMap *m, const char *key, const char *value);
const char *sm_get(const StrMap *m, const char *key);
bool sm_has(const StrMap *m, const char *key);
void sm_free(StrMap *m);

/* ============================ 哈希与安全 ============================ */
char *dpm_sha256_file(const char *path);            /* 返回小写十六进制，失败 NULL */
char *dpm_sha256_bytes(const unsigned char *data, size_t len);
bool dpm_file_has_hash(const char *path, const char *expected);
char *dpm_path_hash(const char *path);              /* 符号链接返回 link:目标，否则 SHA256 */

/* ============================ 文件工具 ============================ */
bool dpm_file_exists(const char *path);
bool dpm_is_symlink(const char *path);
bool dpm_is_dir(const char *path);
void dpm_mkdir_p(const char *path);
bool dpm_read_file(const char *path, char **out_data, size_t *out_len);
bool dpm_write_file(const char *path, const char *data, size_t len);
char *dpm_read_file_text(const char *path);         /* NUL 结尾文本 */
bool dpm_write_file_atomic(const char *path, const char *data, size_t len);
bool dpm_copy_file(const char *src, const char *dst);
void dpm_delete_file(const char *path);
void dpm_rmtree(const char *path);
char *dpm_temp_dir(const char *prefix);             /* 创建 /tmp/{prefix}.XXXXXX */
char *dpm_uuid_hex(void);                           /* 32 位十六进制随机串 */
bool dpm_valid_pkg_name(const char *name);

/* ============================ 子进程 ============================ */
typedef struct {
    int exit_code;
    char *output;   /* stdout */
    char *error;    /* stderr */
} ProcResult;

/* 运行子进程，捕获 stdout/stderr。argv 以 NULL 结尾。 */
ProcResult dpm_run(const char *const argv[]);
/* 运行子进程并 stream stdout 到文件（用于解压） */
int dpm_run_to_file(const char *const argv[], const char *out_path);
/* 运行 dpkg，失败时打印错误 */
int dpm_run_dpkg(const char *const argv[]);
void proc_result_free(ProcResult *r);

/* ============================ HTTP (libcurl) ============================ */
/* 下载到文件；返回 0 成功，-1 失败；http_status 输出 HTTP 码（可为 NULL）。
   range_start>=0 时使用 Range 请求。 */
int dpm_http_download(const char *url, const char *out_path, long *http_status,
                      long range_start, long range_end, const char *user_agent,
                      const char *display_label);  /* display_label: 进度条显示名，NULL 时从 URL 提取 */
/* 下载到内存；返回 malloc 的缓冲区（需 free），len 输出长度 */
char *dpm_http_get(const char *url, size_t *out_len, const char *user_agent);
/* 快速探测 URL 可达性（HEAD）；返回 HTTP 状态码，不可达 -1 */
long dpm_http_probe(const char *url, long timeout_sec);

/* ============================ 轻量 JSON ============================ */
/* 极简 JSON 值：对象/数组/字符串，够本项目持久化使用 */
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;
typedef struct JValue JValue;
struct JValue {
    JType type;
    union {
        int b;
        double num;
        char *str;
        struct { JValue **items; size_t count; } arr;
        struct { char **keys; JValue **vals; size_t count; } obj;
    } u;
};

JValue *j_parse(const char *text);
void j_free(JValue *v);
JValue *j_obj_get(JValue *obj, const char *key);
const char *j_str(JValue *v);
JValue *j_new_obj(void);
JValue *j_new_arr(void);
JValue *j_new_str(const char *s);
JValue *j_new_num(double n);
JValue *j_new_bool(int b);
void j_obj_set(JValue *obj, const char *key, JValue *val);
void j_arr_push(JValue *arr, JValue *val);
char *j_dump(JValue *v);   /* 紧凑 JSON 字符串 */

/* ============================ 数据结构 ============================ */
typedef struct {
    char *uri;
    char *suite;
    StrVec components;
    StrVec architectures;   /* 空表示未限定 */
    bool is_flat;
} RepositorySource;

typedef struct {
    char *name;
    char *main_uri;
    char *security_uri;
} MirrorCandidate;

typedef struct {
    char *source_uri, *suite, *component, *architecture, *index_path, *sha256;
} IndexCacheMeta;

typedef struct {
    char *name, *version, *filename, *sha256, *description, *repo_uri;
    char *section;          /* Debian Section（如 universe/devel），用于分类筛选 */
    char *predepends, *depends, *provides, *recommends, *conflicts, *breaks;
    bool is_meta;
    long size;              /* -1 表示未知 */
    char *local_path;       /* NULL 表示仓库包 */
} Package;

typedef struct {
    char *name, *relation, *version;   /* relation/version 可为 NULL */
} DependencyAlt;

/* 依赖组：OR 分支集合 */
typedef struct {
    DependencyAlt *alts;
    size_t alt_count;
} DepGroup;

typedef struct DpmPkgState DpmPkgState;  /* 前置声明 */

typedef struct {
    char *version, *provides, *predepends, *depends, *recommends;
    bool is_dpm;
    DpmPkgState *dpm_state;
} InstalledPkg;

/* 已安装包映射：name -> InstalledPkg */
typedef struct {
    char **keys;
    InstalledPkg *vals;
    size_t count, cap;
} InstalledMap;

struct DpmPkgState {
    char *name, *version, *architecture, *status;
    char *provides, *predepends, *depends, *recommends;
    StrVec files, directories, conffiles;
    StrMap conffile_hashes, file_hashes, scripts;
    StrVec trigger_interests, trigger_activations;
};

typedef struct {
    char *name, *current_version, *target_version, *reason;
} PackageChange;

typedef struct {
    char *key, *expression, *requiring;
    StrVec candidates;      /* identity 三元组 */
} DependencyDecision;

/* ============================ 全局配置 ============================ */
typedef enum { CONFIRM_PROMPT, CONFIRM_YES, CONFIRM_NO } ConfirmMode;

typedef struct {
    ConfirmMode confirm;
    bool verbose;
    bool progress;          /* --progress：输出 #dpm-progress 协议行（pkexec 会清环境变量，CLI 开关更可靠） */
    bool fix_broken;
    bool no_autoremove;
    bool force;
    char *architecture;     /* 缓存的 dpkg 架构 */
    StrVec keyrings;
    Package *pkg_cache;     /* 加载的包索引缓存 */
    size_t pkg_cache_count;
    bool pkg_cache_loaded;
} DpmCtx;

extern DpmCtx g_ctx;

/* ============================ 核心子系统函数 ============================ */

/* --- 翻译 --- */
const char *T(const char *msg);
void translations_init(void);

/* --- 日志/输出 --- */
void verbose_log(const char *fmt, ...);
/* #dpm-progress 机器可读进度协议：仅在 DPM_PROGRESS=1（GUI 子进程）时输出，
   普通 CLI 终端下不输出，避免刷屏 */
bool dpm_progress_enabled(void);
/* 渲染 20 格进度条到 buf（至少需 21 字节）：[####------]，pct 裁剪到 0-100 */
void dpm_render_bar(int pct, char *buf, size_t bufsz);
bool confirm_action(const char *prompt);
/* 判断子命令是否需要 root：只读命令（search/check 等）允许普通用户直接运行，
   其余命令由 CLI/GUI 通过 pkexec 自动提权 */
bool dpm_cmd_needs_root(const char *const *args, int argc);

/* --- 依赖解析 (deps.c) --- */
int compare_versions(const char *a, const char *b);       /* >0 a新, <0 b新 */
DepGroup *parse_dep_groups(const char *expr, size_t *out_count);
void free_dep_groups(DepGroup *groups, size_t count);
bool version_satisfies(const char *version, const DependencyAlt *dep);
bool pkg_satisfies(const Package *p, const DependencyAlt *dep);
bool installed_satisfies(const InstalledPkg *ip, const DependencyAlt *dep);
const char *get_base_name(const char *name);
/* 从已安装包映射构建双向候选，判断依赖组是否满足 */
bool dep_group_satisfied_by_installed(const DepGroup *g, const InstalledMap *installed);

/* --- 包索引 (packages.c) --- */
void load_packages(DpmCtx *ctx);
Package *select_candidates(const char *pattern, size_t *out_count);  /* 每名最新版本 */
Package *find_package_by_name(const char *name);
void free_packages(Package *arr, size_t count);

/* --- 已安装包 (dpkg.c) --- */
void get_installed(InstalledMap *out);
void installed_map_free(InstalledMap *m);
InstalledPkg *installed_get(InstalledMap *m, const char *name);
char *get_architecture(void);
StrVec get_keyrings(void);
StrVec get_system_managed_names(void);
StrVec get_system_config_names(void);
DpmPkgState *read_dpm_packages(size_t *count);
void write_dpm_package(const DpmPkgState *p);
void delete_dpm_package(const char *name);
DpmPkgState *dpm_state_find(DpmPkgState *arr, size_t count, const char *name);

/* --- 源管理 (sources.c) --- */
RepositorySource *read_sources(size_t *out_count);
void free_sources(RepositorySource *arr, size_t count);
int cmd_source(const char *const *args, int argc);
int cmd_init_sources(void);

/* --- 仓库/索引 (repo.c) --- */
int cmd_update(void);
int cmd_check_sources(void);
int cmd_change_all_mirrors(void);

/* --- 下载 (packages.c) --- */
StrVec download_packages(Package *pkgs, size_t count);
char *package_cache_path(const Package *p);

/* --- 命令 (commands.c) --- */
int cmd_install(char **pkg_args, int pkg_count);
int cmd_remove(char **names, int count, bool purge, bool no_autoremove, bool force);
int cmd_upgrade(const char *pkg_name);
int cmd_upgrade_dpm(void);
int cmd_reinstall(const char *pkg_name);
int cmd_set_held(char **patterns, int count, bool hold);
int cmd_fix(void);
int cmd_download(const char *pkg_name);
int cmd_search(const char *term);
int cmd_clear(void);
int cmd_check(void);
int cmd_check_filesystem(void);

/* --- deb 处理 (deb.c) --- */
/* 解包 .deb 到目录，返回 control 字段映射；同时把 data 文件安装到根目录由调用方控制。
   pkg 由调用方填充。返回 0 成功。 */
int extract_deb(const char *deb_path, const char *workdir, StrMap *control_fields,
                char **control_dir_out, char **data_dir_out);
bool is_local_package(const char *arg);
Package *load_local_package(const char *arg);
int install_dpm_package(const char *deb_path, const Package *expected);
void remove_dpm_files(const DpmPkgState *state, bool purge);

/* --- 依赖求解 (solver.c) --- */
/* 计算安装计划：roots 为根包，返回需要安装的包数组（按安装顺序），应用于系统。
   返回 0 成功，-1 失败。 */
Package *solve_install_plan(Package *roots, size_t root_count,
                            const InstalledMap *installed, size_t *out_count);

/* --- 触发器 (triggers.c) --- */
int process_dpm_triggers(void);
void activate_dpm_triggers(const StrVec *names);

/* --- 状态文件 (state.c) --- */
StrVec read_state_file(const char *path);
void write_state_file(const char *path, const StrVec *v);
StrVec read_no_purge(void);
StrVec read_held(void);

/* --- GUI --- */
#ifdef WITH_GUI
int dpm_gui_main(int argc, char **argv);
#endif

/* 主入口辅助 */
int dpm_cli_main(int argc, char **argv);
void print_usage(void);

#endif /* DPM_H */
