/*
 * util.c - 工具函数层：字符串、文件、哈希、子进程、JSON、翻译
 */
#define _GNU_SOURCE
#include "dpm.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <openssl/sha.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

DpmCtx g_ctx;

/* ============================ 字符串工具 ============================ */
char *dpm_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

char *dpm_strndup(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = '\0'; }
    return p;
}

char *dpm_trim(const char *s) {
    if (!s) return dpm_strdup("");
    while (*s && isspace((unsigned char)*s)) s++;
    const char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    return dpm_strndup(s, (size_t)(end - s));
}

char *dpm_strtolower(const char *s) {
    if (!s) return NULL;
    char *r = dpm_strdup(s);
    for (char *p = r; *p; p++) *p = (char)tolower((unsigned char)*p);
    return r;
}

bool dpm_streq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    return strcmp(a, b) == 0;
}

bool dpm_startswith(const char *s, const char *prefix) {
    return s && prefix && strncmp(s, prefix, strlen(prefix)) == 0;
}

bool dpm_endswith(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

bool dpm_contains(const char *s, const char *sub) {
    return s && sub && strstr(s, sub) != NULL;
}

char *dpm_replace_all(const char *s, char from, char to) {
    if (!s) return NULL;
    char *r = dpm_strdup(s);
    for (char *p = r; *p; p++) if (*p == from) *p = to;
    return r;
}

char **dpm_split_ws(const char *s, size_t *out_count) {
    size_t cap = 8, count = 0;
    char **arr = calloc(cap, sizeof(char *));
    if (!s) { if (out_count) *out_count = 0; return arr; }
    const char *p = s;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (count == cap) { cap *= 2; arr = realloc(arr, cap * sizeof(char *)); }
        arr[count++] = dpm_strndup(start, (size_t)(p - start));
    }
    if (out_count) *out_count = count;
    return arr;
}

void dpm_free_strv(char **arr, size_t count) {
    if (!arr) return;
    for (size_t i = 0; i < count; i++) free(arr[i]);
    free(arr);
}

bool dpm_has_wildcard(const char *s) {
    return s && (strchr(s, '*') || strchr(s, '?'));
}

/* 经典线性回溯通配符匹配：? 单字符, * 任意序列 */
bool dpm_wildcard_match(const char *value, const char *pattern) {
    size_t vi = 0, pi = 0, star = (size_t)-1, retry = 0;
    size_t vl = strlen(value), pl = strlen(pattern);
    while (vi < vl) {
        if (pi < pl && (pattern[pi] == '?' || pattern[pi] == value[vi])) {
            pi++; vi++;
        } else if (pi < pl && pattern[pi] == '*') {
            star = pi++; retry = vi;
        } else if (star != (size_t)-1) {
            pi = star + 1; vi = ++retry;
        } else return false;
    }
    while (pi < pl && pattern[pi] == '*') pi++;
    return pi == pl;
}

/* 匹配索引包名与请求名（处理 name:arch 和通配符） */
bool dpm_pattern_match(const char *indexed, const char *requested) {
    if (!indexed || !requested) return false;
    if (dpm_streq(indexed, requested)) return true;
    /* indexed 以 requested + ":" 开头 */
    size_t rl = strlen(requested);
    if (strncmp(indexed, requested, rl) == 0 && indexed[rl] == ':') return true;
    if (!dpm_has_wildcard(requested)) return false;
    const char *candidate = indexed;
    if (strchr(requested, ':') == NULL) {
        const char *colon = strchr(indexed, ':');
        if (colon) candidate = dpm_strndup(indexed, (size_t)(colon - indexed));
        else candidate = indexed;
    }
    bool r = dpm_wildcard_match(candidate, requested);
    if (candidate != indexed) free((void *)candidate);
    return r;
}

char *dpm_dirname(const char *path) {
    if (!path) return dpm_strdup(".");
    const char *slash = strrchr(path, '/');
    if (!slash) return dpm_strdup(".");
    if (slash == path) return dpm_strdup("/");
    return dpm_strndup(path, (size_t)(slash - path));
}

char *dpm_basename(const char *path) {
    if (!path) return dpm_strdup("");
    const char *slash = strrchr(path, '/');
    return dpm_strdup(slash ? slash + 1 : path);
}

char *dpm_path_join(const char *a, const char *b) {
    if (!a || !b) return NULL;
    size_t la = strlen(a);
    if (la && a[la - 1] == '/') return dpm_strcat2(a, b);
    char *r = malloc(la + strlen(b) + 2);
    if (r) { memcpy(r, a, la); r[la] = '/'; strcpy(r + la + 1, b); }
    return r;
}

char *dpm_strcat2(const char *a, const char *b) {
    if (!a) a = ""; if (!b) b = "";
    char *r = malloc(strlen(a) + strlen(b) + 1);
    if (r) { strcpy(r, a); strcat(r, b); }
    return r;
}

char *dpm_ensure_trailing_slash(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    if (n && s[n - 1] == '/') return dpm_strdup(s);
    char *r = malloc(n + 2);
    if (r) { memcpy(r, s, n); r[n] = '/'; r[n + 1] = '\0'; }
    return r;
}

/* ============================ StrVec ============================ */
void sv_init(StrVec *v) { v->items = NULL; v->count = v->cap = 0; }

void sv_push(StrVec *v, const char *s) { sv_push_owned(v, dpm_strdup(s)); }

void sv_push_owned(StrVec *v, char *s) {
    if (v->count == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 8;
        v->items = realloc(v->items, v->cap * sizeof(char *));
    }
    v->items[v->count++] = s;
}

bool sv_contains(const StrVec *v, const char *s) {
    for (size_t i = 0; i < v->count; i++) if (dpm_streq(v->items[i], s)) return true;
    return false;
}

void sv_remove_at(StrVec *v, size_t index) {
    if (index >= v->count) return;
    free(v->items[index]);
    memmove(v->items + index, v->items + index + 1, (v->count - index - 1) * sizeof(char *));
    v->count--;
}

void sv_free(StrVec *v) {
    for (size_t i = 0; i < v->count; i++) free(v->items[i]);
    free(v->items);
    v->items = NULL; v->count = v->cap = 0;
}

char *sv_join(const StrVec *v, const char *sep) {
    if (!v || v->count == 0) return dpm_strdup("");
    size_t total = 1, sl = strlen(sep);
    for (size_t i = 0; i < v->count; i++) total += strlen(v->items[i]) + (i ? sl : 0);
    char *r = malloc(total);
    if (!r) return NULL;
    r[0] = '\0';
    for (size_t i = 0; i < v->count; i++) {
        if (i) strcat(r, sep);
        strcat(r, v->items[i]);
    }
    return r;
}

/* ============================ StrMap ============================ */
void sm_init(StrMap *m) { m->keys = NULL; m->values = NULL; m->count = m->cap = 0; }

void sm_put(StrMap *m, const char *key, const char *value) {
    for (size_t i = 0; i < m->count; i++) {
        if (dpm_streq(m->keys[i], key)) {
            free(m->values[i]);
            m->values[i] = dpm_strdup(value);
            return;
        }
    }
    if (m->count == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        m->keys = realloc(m->keys, m->cap * sizeof(char *));
        m->values = realloc(m->values, m->cap * sizeof(char *));
    }
    m->keys[m->count] = dpm_strdup(key);
    m->values[m->count] = dpm_strdup(value);
    m->count++;
}

const char *sm_get(const StrMap *m, const char *key) {
    for (size_t i = 0; i < m->count; i++) if (dpm_streq(m->keys[i], key)) return m->values[i];
    return NULL;
}

bool sm_has(const StrMap *m, const char *key) { return sm_get(m, key) != NULL; }

void sm_free(StrMap *m) {
    for (size_t i = 0; i < m->count; i++) { free(m->keys[i]); free(m->values[i]); }
    free(m->keys); free(m->values);
    m->keys = m->values = NULL; m->count = m->cap = 0;
}

/* ============================ 哈希 ============================ */
char *dpm_sha256_bytes(const unsigned char *data, size_t len) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(data, len, digest);
    char *hex = malloc(SHA256_DIGEST_LENGTH * 2 + 1);
    static const char *hd = "0123456789abcdef";
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        hex[i * 2] = hd[digest[i] >> 4];
        hex[i * 2 + 1] = hd[digest[i] & 0xf];
    }
    hex[SHA256_DIGEST_LENGTH * 2] = '\0';
    return hex;
}

char *dpm_sha256_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) SHA256_Update(&ctx, buf, n);
    if (ferror(f)) { fclose(f); return NULL; }
    fclose(f);
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256_Final(digest, &ctx);
    char *hex = malloc(SHA256_DIGEST_LENGTH * 2 + 1);
    static const char *hd = "0123456789abcdef";
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        hex[i * 2] = hd[digest[i] >> 4];
        hex[i * 2 + 1] = hd[digest[i] & 0xf];
    }
    hex[SHA256_DIGEST_LENGTH * 2] = '\0';
    return hex;
}

bool dpm_file_has_hash(const char *path, const char *expected) {
    if (!expected || !*expected) return false;
    char *actual = dpm_sha256_file(path);
    if (!actual) return false;
    bool ok = dpm_streq(actual, expected);
    free(actual);
    return ok;
}

char *dpm_path_hash(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return NULL;
    if (S_ISLNK(st.st_mode)) {
        char buf[4096];
        ssize_t n = readlink(path, buf, sizeof(buf) - 1);
        if (n < 0) n = 0;
        buf[n] = '\0';
        return dpm_strcat2("link:", buf);
    }
    return dpm_sha256_file(path);
}

/* ============================ 文件工具 ============================ */
bool dpm_file_exists(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0;
}

bool dpm_is_symlink(const char *path) {
    struct stat st;
    return path && lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

bool dpm_is_dir(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

void dpm_mkdir_p(const char *path) {
    if (!path || !*path) return;
    char *tmp = dpm_strdup(path);
    size_t len = strlen(tmp);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (*tmp) mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    mkdir(tmp, 0755);
    free(tmp);
}

bool dpm_read_file(const char *path, char **out_data, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return false; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    if (out_data) *out_data = buf; else free(buf);
    if (out_len) *out_len = n;
    return true;
}

char *dpm_read_file_text(const char *path) {
    char *s = NULL;
    return dpm_read_file(path, &s, NULL) ? s : NULL;
}

bool dpm_write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t w = fwrite(data, 1, len, f);
    fclose(f);
    return w == len;
}

bool dpm_write_file_atomic(const char *path, const char *data, size_t len) {
    char *dir = dpm_dirname(path);
    dpm_mkdir_p(dir);
    char *uuid = dpm_uuid_hex();
    char *tmp = malloc(strlen(path) + strlen(uuid) + 8);
    sprintf(tmp, "%s.%s.tmp", path, uuid);
    bool ok = dpm_write_file(tmp, data, len);
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    free(tmp); free(uuid); free(dir);
    return ok;
}

bool dpm_copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return false; }
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
    fclose(in); fclose(out);
    return true;
}

void dpm_delete_file(const char *path) { if (path) unlink(path); }

void dpm_rmtree(const char *path) {
    if (!path || !dpm_file_exists(path)) return;
    /* 使用 sh 递归删除，路径用单引号包裹并转义其中的单引号 */
    char *esc = malloc(strlen(path) * 5 + 1);
    char *q = esc;
    for (const char *p = path; *p; p++) {
        if (*p == '\'') { strcpy(q, "'\\''"); q += 4; }
        else *q++ = *p;
    }
    *q = '\0';
    char *cmd = NULL;
    if (asprintf(&cmd, "rm -rf -- '%s' 2>/dev/null", esc) >= 0) system(cmd);
    free(cmd); free(esc);
}

char *dpm_uuid_hex(void) {
    static const char *hd = "0123456789abcdef";
    char *r = malloc(33);
    unsigned char bytes[16];
    FILE *f = fopen("/dev/urandom", "rb");
    if (f && fread(bytes, 1, 16, f) == 16) {
        fclose(f);
    } else {
        if (f) fclose(f);
        srand((unsigned)time(NULL) ^ (unsigned)(uintptr_t)r);
        for (int i = 0; i < 16; i++) bytes[i] = (unsigned char)(rand() & 0xff);
    }
    for (int i = 0; i < 16; i++) { r[i * 2] = hd[bytes[i] >> 4]; r[i * 2 + 1] = hd[bytes[i] & 0xf]; }
    r[32] = '\0';
    return r;
}

char *dpm_temp_dir(const char *prefix) {
    char *tpl = malloc(strlen(prefix) + 32);
    sprintf(tpl, "/tmp/%s.XXXXXX", prefix);
    char *r = mkdtemp(tpl);
    if (!r) { free(tpl); return NULL; }
    return r;
}

bool dpm_valid_pkg_name(const char *name) {
    if (!name || !*name) return false;
    char c = name[0];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    for (const char *p = name; *p; p++) {
        c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'))
            return false;
    }
    return true;
}

/* ============================ 子进程 ============================ */
void proc_result_free(ProcResult *r) {
    if (!r) return;
    free(r->output); free(r->error);
    r->output = r->error = NULL;
}

/* 读取 fd 到动态字符串 */
static char *read_fd(int fd) {
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    char tmp[4096];
    ssize_t n;
    while ((n = read(fd, tmp, sizeof(tmp))) > 0) {
        if (len + (size_t)n + 1 > cap) { cap = (len + (size_t)n + 1) * 2; buf = realloc(buf, cap); }
        memcpy(buf + len, tmp, (size_t)n);
        len += (size_t)n;
    }
    if (!buf) buf = malloc(1);
    buf[len] = '\0';
    return buf;
}

ProcResult dpm_run(const char *const argv[]) {
    ProcResult r = {0, NULL, NULL};
    if (!argv || !argv[0]) { r.exit_code = -1; return r; }
    int outp[2], errp[2];
    if (pipe(outp) != 0) { r.exit_code = -1; return r; }
    if (pipe(errp) != 0) { close(outp[0]); close(outp[1]); r.exit_code = -1; return r; }
    pid_t pid = fork();
    if (pid < 0) {
        close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]);
        r.exit_code = -1; return r;
    }
    if (pid == 0) {
        dup2(outp[1], STDOUT_FILENO); dup2(errp[1], STDERR_FILENO);
        close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(outp[1]); close(errp[1]);
    r.output = read_fd(outp[0]);
    r.error = read_fd(errp[0]);
    close(outp[0]); close(errp[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return r;
}

int dpm_run_to_file(const char *const argv[], const char *out_path) {
    if (!argv || !argv[0]) return -1;
    int outp[2];
    if (pipe(outp) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(outp[0]); close(outp[1]); return -1; }
    if (pid == 0) {
        dup2(outp[1], STDOUT_FILENO);
        close(outp[0]); close(outp[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(outp[1]);
    FILE *f = fopen(out_path, "wb");
    if (!f) { close(outp[0]); waitpid(pid, NULL, 0); return -1; }
    char buf[65536];
    ssize_t n;
    while ((n = read(outp[0], buf, sizeof(buf))) > 0) fwrite(buf, 1, (size_t)n, f);
    fclose(f);
    close(outp[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int dpm_run_dpkg(const char *const argv[]) {
    if (g_ctx.verbose) {
        fprintf(stderr, "[verbose] 执行: dpkg");
        for (int i = 0; argv[i]; i++) fprintf(stderr, " %s", argv[i]);
        fprintf(stderr, "\n");
    }
    ProcResult r = dpm_run(argv);
    int code = r.exit_code;
    if (code != 0) {
        fprintf(stderr, "dpkg 执行失败 (退出码 %d)\n", code);
        if (r.error && *r.error) fprintf(stderr, "%s\n", r.error);
        if (r.output && *r.output) fprintf(stderr, "%s\n", r.output);
    }
    proc_result_free(&r);
    return code;
}

/* ============================ 轻量 JSON 解析/生成 ============================ */
typedef struct { const char *p; } JParser;

static void js_skip(JParser *jp) { while (*jp->p && isspace((unsigned char)*jp->p)) jp->p++; }

static JValue *js_parse_value(JParser *jp);

static JValue *js_new(JType t) {
    JValue *v = calloc(1, sizeof(JValue));
    v->type = t;
    return v;
}

static char *js_parse_string(JParser *jp) {
    if (*jp->p != '"') return NULL;
    jp->p++;
    size_t cap = 16, len = 0;
    char *s = malloc(cap);
    while (*jp->p && *jp->p != '"') {
        char c;
        if (*jp->p == '\\') {
            jp->p++;
            switch (*jp->p) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u': {
                    /* 简化：只处理 BMP 基本区，转成 UTF-8 */
                    jp->p++;
                    unsigned cp = 0;
                    for (int i = 0; i < 4 && isxdigit((unsigned char)*jp->p); i++, jp->p++) {
                        char h[2] = {*jp->p, 0};
                        cp = cp * 16 + (unsigned)strtol(h, NULL, 16);
                    }
                    jp->p--;
                    unsigned char u[4];
                    int un = 0;
                    if (cp < 0x80) u[un++] = (unsigned char)cp;
                    else if (cp < 0x800) { u[un++] = 0xC0 | (cp >> 6); u[un++] = 0x80 | (cp & 0x3f); }
                    else { u[un++] = 0xE0 | (cp >> 12); u[un++] = 0x80 | ((cp >> 6) & 0x3f); u[un++] = 0x80 | (cp & 0x3f); }
                    if (len + (size_t)un + 1 > cap) { cap *= 2; s = realloc(s, cap); }
                    memcpy(s + len, u, (size_t)un); len += (size_t)un;
                    jp->p++;
                    continue;
                }
                default: c = *jp->p; break;
            }
            jp->p++;
        } else c = *jp->p++;
        if (len + 2 > cap) { cap *= 2; s = realloc(s, cap); }
        s[len++] = c;
    }
    if (*jp->p == '"') jp->p++;
    s[len] = '\0';
    return s;
}

static JValue *js_parse_value(JParser *jp) {
    js_skip(jp);
    char c = *jp->p;
    if (c == '"') {
        JValue *v = js_new(J_STR);
        v->u.str = js_parse_string(jp);
        return v;
    }
    if (c == '{') {
        jp->p++;
        JValue *v = js_new(J_OBJ);
        size_t cap = 4;
        v->u.obj.keys = calloc(cap, sizeof(char *));
        v->u.obj.vals = calloc(cap, sizeof(JValue *));
        js_skip(jp);
        while (*jp->p && *jp->p != '}') {
            if (*jp->p == ',') { jp->p++; js_skip(jp); continue; }
            char *key = js_parse_string(jp);
            js_skip(jp);
            if (*jp->p == ':') jp->p++;
            JValue *val = js_parse_value(jp);
            if (v->u.obj.count == cap) {
                cap *= 2;
                v->u.obj.keys = realloc(v->u.obj.keys, cap * sizeof(char *));
                v->u.obj.vals = realloc(v->u.obj.vals, cap * sizeof(JValue *));
            }
            v->u.obj.keys[v->u.obj.count] = key;
            v->u.obj.vals[v->u.obj.count] = val;
            v->u.obj.count++;
            js_skip(jp);
        }
        if (*jp->p == '}') jp->p++;
        return v;
    }
    if (c == '[') {
        jp->p++;
        JValue *v = js_new(J_ARR);
        size_t cap = 4;
        v->u.arr.items = calloc(cap, sizeof(JValue *));
        js_skip(jp);
        while (*jp->p && *jp->p != ']') {
            if (*jp->p == ',') { jp->p++; js_skip(jp); continue; }
            JValue *item = js_parse_value(jp);
            if (v->u.arr.count == cap) { cap *= 2; v->u.arr.items = realloc(v->u.arr.items, cap * sizeof(JValue *)); }
            v->u.arr.items[v->u.arr.count++] = item;
            js_skip(jp);
        }
        if (*jp->p == ']') jp->p++;
        return v;
    }
    if (c == 't' && strncmp(jp->p, "true", 4) == 0) { jp->p += 4; return j_new_bool(1); }
    if (c == 'f' && strncmp(jp->p, "false", 5) == 0) { jp->p += 5; return j_new_bool(0); }
    if (c == 'n' && strncmp(jp->p, "null", 4) == 0) { jp->p += 4; return js_new(J_NULL); }
    if (c == '-' || isdigit((unsigned char)c)) {
        char *end;
        double d = strtod(jp->p, &end);
        if (end != jp->p) {
            JValue *v = j_new_num(d);
            jp->p = end;
            return v;
        }
    }
    jp->p++;
    return js_new(J_NULL);
}

JValue *j_parse(const char *text) {
    if (!text) return NULL;
    JParser jp = {text};
    return js_parse_value(&jp);
}

void j_free(JValue *v) {
    if (!v) return;
    switch (v->type) {
        case J_STR: free(v->u.str); break;
        case J_ARR:
            for (size_t i = 0; i < v->u.arr.count; i++) j_free(v->u.arr.items[i]);
            free(v->u.arr.items); break;
        case J_OBJ:
            for (size_t i = 0; i < v->u.obj.count; i++) { free(v->u.obj.keys[i]); j_free(v->u.obj.vals[i]); }
            free(v->u.obj.keys); free(v->u.obj.vals); break;
        default: break;
    }
    free(v);
}

JValue *j_obj_get(JValue *obj, const char *key) {
    if (!obj || obj->type != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->u.obj.count; i++)
        if (dpm_streq(obj->u.obj.keys[i], key)) return obj->u.obj.vals[i];
    return NULL;
}

const char *j_str(JValue *v) { return (v && v->type == J_STR) ? v->u.str : NULL; }

JValue *j_new_obj(void) { return js_new(J_OBJ); }
JValue *j_new_arr(void) { return js_new(J_ARR); }
JValue *j_new_str(const char *s) { JValue *v = js_new(J_STR); v->u.str = dpm_strdup(s ? s : ""); return v; }
JValue *j_new_num(double n) { JValue *v = js_new(J_NUM); v->u.num = n; return v; }
JValue *j_new_bool(int b) { JValue *v = js_new(J_BOOL); v->u.b = b; return v; }

void j_obj_set(JValue *obj, const char *key, JValue *val) {
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        if (dpm_streq(obj->u.obj.keys[i], key)) { j_free(obj->u.obj.vals[i]); obj->u.obj.vals[i] = val; return; }
    }
    size_t c = obj->u.obj.count;
    obj->u.obj.keys = realloc(obj->u.obj.keys, (c + 1) * sizeof(char *));
    obj->u.obj.vals = realloc(obj->u.obj.vals, (c + 1) * sizeof(JValue *));
    obj->u.obj.keys[c] = dpm_strdup(key);
    obj->u.obj.vals[c] = val;
    obj->u.obj.count++;
}

void j_arr_push(JValue *arr, JValue *val) {
    size_t c = arr->u.arr.count;
    arr->u.arr.items = realloc(arr->u.arr.items, (c + 1) * sizeof(JValue *));
    arr->u.arr.items[c] = val;
    arr->u.arr.count++;
}

static void j_dump_str(const char *s, char **buf, size_t *len, size_t *cap) {
    /* 追加到 buf */
    size_t need = strlen(s) * 6 + 4;
    if (*len + need > *cap) { *cap = (*len + need) * 2; *buf = realloc(*buf, *cap); }
    char *p = *buf + *len;
    *p++ = '"';
    for (const unsigned char *q = (const unsigned char *)s; *q; q++) {
        switch (*q) {
            case '"': *p++ = '\\'; *p++ = '"'; break;
            case '\\': *p++ = '\\'; *p++ = '\\'; break;
            case '\n': *p++ = '\\'; *p++ = 'n'; break;
            case '\t': *p++ = '\\'; *p++ = 't'; break;
            case '\r': *p++ = '\\'; *p++ = 'r'; break;
            case '\b': *p++ = '\\'; *p++ = 'b'; break;
            case '\f': *p++ = '\\'; *p++ = 'f'; break;
            default:
                if (*q < 0x20) { p += sprintf(p, "\\u%04x", *q); }
                else *p++ = (char)*q;
        }
    }
    *p++ = '"';
    *len = (size_t)(p - *buf);
    (*buf)[*len] = '\0';
}

static void j_dump_into(JValue *v, char **buf, size_t *len, size_t *cap) {
    if (*len + 16 > *cap) { *cap = (*len + 16) * 2; *buf = realloc(*buf, *cap); }
    switch (v->type) {
        case J_NULL: strcpy(*buf + *len, "null"); *len += 4; break;
        case J_BOOL: if (v->u.b) { strcpy(*buf + *len, "true"); *len += 4; } else { strcpy(*buf + *len, "false"); *len += 5; } break;
        case J_NUM: *len += (size_t)sprintf(*buf + *len, "%g", v->u.num); break;
        case J_STR: j_dump_str(v->u.str, buf, len, cap); break;
        case J_ARR: {
            (*buf)[(*len)++] = '[';
            for (size_t i = 0; i < v->u.arr.count; i++) {
                if (i) (*buf)[(*len)++] = ',';
                j_dump_into(v->u.arr.items[i], buf, len, cap);
            }
            (*buf)[(*len)++] = ']';
            (*buf)[*len] = '\0';
            break;
        }
        case J_OBJ: {
            (*buf)[(*len)++] = '{';
            for (size_t i = 0; i < v->u.obj.count; i++) {
                if (i) (*buf)[(*len)++] = ',';
                j_dump_str(v->u.obj.keys[i], buf, len, cap);
                (*buf)[(*len)++] = ':';
                j_dump_into(v->u.obj.vals[i], buf, len, cap);
            }
            (*buf)[(*len)++] = '}';
            (*buf)[*len] = '\0';
            break;
        }
    }
}

char *j_dump(JValue *v) {
    size_t cap = 256, len = 0;
    char *buf = malloc(cap);
    buf[0] = '\0';
    j_dump_into(v, &buf, &len, &cap);
    return buf;
}

/* ============================ 翻译 (GNU MO) ============================ */
static StrMap g_translations;

void translations_init(void) {
    sm_init(&g_translations);
    const char *lang = getenv("LANG");
    if (!lang || !*lang) lang = getenv("LC_ALL");
    if (!lang || !*lang) return;
    if (strncmp(lang, "zh", 2) == 0) {
        /* 加载 zh_CN.mo（如存在） */
        const char *paths[] = {
            "/usr/share/locale/zh_CN/LC_MESSAGES/dpm.mo",
            "/usr/share/dpm/locale/zh_CN/LC_MESSAGES/dpm.mo",
            "/usr/share/locale/zh/LC_MESSAGES/dpm.mo"
        };
        for (size_t i = 0; i < 3; i++) {
            if (!dpm_file_exists(paths[i])) continue;
            /* MO 解析（小端） */
            char *data = NULL; size_t len = 0;
            if (!dpm_read_file(paths[i], &data, &len) || len < 28) { free(data); continue; }
            uint32_t magic;
            memcpy(&magic, data, 4);
            if (magic != 0x950412de && magic != 0xde120495) { free(data); continue; }
            int le = (magic == 0x950412de);
            uint32_t n, o_off, t_off;
            memcpy(&n, data + 8, 4);
            memcpy(&o_off, data + 12, 4);
            memcpy(&t_off, data + 16, 4);
            if (!le) { n = __builtin_bswap32(n); o_off = __builtin_bswap32(o_off); t_off = __builtin_bswap32(t_off); }
            for (uint32_t k = 0; k < n && k < 100000; k++) {
                size_t oe = o_off + k * 8, te = t_off + k * 8;
                if (oe + 8 > len || te + 8 > len) break;
                uint32_t olen, oofs, tlen, tofs;
                memcpy(&olen, data + oe, 4); memcpy(&oofs, data + oe + 4, 4);
                memcpy(&tlen, data + te, 4); memcpy(&tofs, data + te + 4, 4);
                if (!le) { olen = __builtin_bswap32(olen); oofs = __builtin_bswap32(oofs); tlen = __builtin_bswap32(tlen); tofs = __builtin_bswap32(tofs); }
                if (oofs + olen > len || tofs + tlen > len || olen == 0 || tlen == 0) continue;
                char *orig = dpm_strndup(data + oofs, olen);
                char *trans = dpm_strndup(data + tofs, tlen);
                sm_put(&g_translations, orig, trans);
                free(orig); free(trans);
            }
            free(data);
            break;
        }
    }
}

const char *T(const char *msg) {
    const char *t = sm_get(&g_translations, msg);
    return t ? t : msg;
}

/* ============================ 日志/确认 ============================ */
bool dpm_progress_enabled(void) {
    if (g_ctx.progress) return true;
    const char *v = getenv("DPM_PROGRESS");
    return v && *v && strcmp(v, "0") != 0;
}

void dpm_render_bar(int pct, char *buf, size_t bufsz) {
    const int width = 20;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int filled = pct * width / 100;
    for (int i = 0; i < width && (size_t)i + 1 < bufsz; i++) buf[i] = i < filled ? '#' : '-';
    buf[width < (int)bufsz - 1 ? width : (int)bufsz - 1] = '\0';
}

void verbose_log(const char *fmt, ...) {
    if (!g_ctx.verbose) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[verbose] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

/* 只读命令允许普通用户运行；其余命令需要 root（由调用方经 pkexec 提权） */
bool dpm_cmd_needs_root(const char *const *args, int argc) {
    if (argc < 1 || !args || !args[0]) return true;
    const char *cmd = args[0];
    /* 只读：查询/检查类 */
    if (!strcmp(cmd, "search") || !strcmp(cmd, "check") ||
        !strcmp(cmd, "check-sources") || !strcmp(cmd, "check-filesystem") ||
        !strcmp(cmd, "--help") || !strcmp(cmd, "-h"))
        return false;
    /* source list 只读；source add/remove 需要 root */
    if (!strcmp(cmd, "source")) {
        if (argc >= 2 && (!strcmp(args[1], "list") || !strcmp(args[1], "ls"))) return false;
        return true;
    }
    return true;
}

bool confirm_action(const char *prompt) {
    if (g_ctx.confirm == CONFIRM_YES) return true;
    if (g_ctx.confirm == CONFIRM_NO) return false;
    if (isatty(STDIN_FILENO) == 0) return false;  /* 非交互默认取消 */
    printf("%s", prompt);
    fflush(stdout);
    char line[256] = {0};
    if (!fgets(line, sizeof(line), stdin)) return false;
    char *s = dpm_trim(line);
    bool ok = dpm_streq(s, "y") || dpm_streq(s, "Y") || dpm_streq(s, "yes") ||
              dpm_streq(s, "YES") || dpm_streq(s, "是");
    free(s);
    return ok;
}
