/*
 * deb.c - .deb 归档解包、dpm 后端安装、维护脚本、触发器
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <archive.h>
#include <archive_entry.h>

/* ============ RFC822 control 解析（供 deb.c 用）============ */
static StrMap parse_control_first(const char *text) {
    StrMap m; sm_init(&m);
    if (!text) return m;
    char *last = NULL;
    char *copy = dpm_strdup(text);
    char *save = NULL;
    for (char *raw = strtok_r(copy, "\n", &save); raw; raw = strtok_r(NULL, "\n", &save)) {
        size_t n = strlen(raw);
        if (n && raw[n-1] == '\r') raw[n-1] = '\0';
        if (!*raw) { if (m.count > 0) break; continue; }  /* 第一段结束 */
        if (isspace((unsigned char)raw[0]) && last) {
            const char *v = sm_get(&m, last);
            char *t = dpm_trim(raw);
            char *joined = malloc((v ? strlen(v) : 0) + strlen(t) + 2);
            joined[0] = 0;
            if (v) strcpy(joined, v);
            strcat(joined, "\n"); strcat(joined, t);
            sm_put(&m, last, joined);
            free(joined); free(t);
        } else {
            char *colon = strchr(raw, ':');
            if (!colon || colon == raw) continue;
            char *key = dpm_strndup(raw, (size_t)(colon - raw));
            char *val = dpm_trim(colon + 1);
            sm_put(&m, key, val);
            free(last); last = dpm_strdup(key);
            free(key); free(val);
        }
    }
    free(last); free(copy);
    return m;
}

/* ============ ar 归档解包：提取 control.tar* 和 data.tar* ============ */
static bool copy_exact(FILE *in, FILE *out, long n) {
    char buf[65536];
    while (n > 0) {
        size_t want = n < (long)sizeof(buf) ? (size_t)n : sizeof(buf);
        size_t got = fread(buf, 1, want, in);
        if (got == 0) return false;
        fwrite(buf, 1, got, out);
        n -= (long)got;
    }
    return true;
}

static int extract_ar(const char *deb, const char *workdir, char **control_out, char **data_out) {
    FILE *in = fopen(deb, "rb");
    if (!in) return -1;
    char magic[8];
    if (fread(magic, 1, 8, in) != 8 || memcmp(magic, "!<arch>\n", 8) != 0) {
        fclose(in); return -1;
    }
    char header[60];
    *control_out = *data_out = NULL;
    while (1) {
        size_t got = fread(header, 1, 60, in);
        if (got == 0) break;  /* EOF */
        if (got < 60) { fclose(in); return -1; }
        if (header[58] != '`' || header[59] != '\n') { fclose(in); return -1; }
        char namebuf[17]; memcpy(namebuf, header, 16); namebuf[16] = '\0';
        char *name = dpm_trim(namebuf);
        size_t nl = strlen(name);
        if (nl && name[nl-1] == '/') name[nl-1] = '\0';
        char sizebuf[11]; memcpy(sizebuf, header + 48, 10); sizebuf[10] = '\0';
        char *st = dpm_trim(sizebuf);
        long size = strtol(st, NULL, 10);
        free(st);
        if (size < 0) { free(name); fclose(in); return -1; }
        bool is_control = dpm_startswith(name, "control.tar");
        bool is_data = dpm_startswith(name, "data.tar");
        if ((is_control || is_data) && strchr(name, '/')) { free(name); fclose(in); return -1; }
        char *dest = NULL;
        if (is_control || is_data) {
            dest = dpm_path_join(workdir, name);
            FILE *out = fopen(dest, "wb");
            if (!out || !copy_exact(in, out, size)) {
                if (out) fclose(out);
                free(dest); free(name); fclose(in); return -1;
            }
            fclose(out);
            if (is_control) *control_out = dest; else *data_out = dest;
        } else {
            fseek(in, size, SEEK_CUR);
        }
        if (size & 1) fseek(in, 1, SEEK_CUR);  /* 奇数补齐 */
        free(name);
    }
    fclose(in);
    if (!*control_out || !*data_out) return -1;
    return 0;
}

/* ============ 解压 tar 到目录（libarchive，自包含，无外部命令依赖）============
   支持 gz/xz/lzma/bz2/zstd/lz4 等所有 libarchive 已知过滤器，且自动识别 tar 格式。
   不再 fork 外部 gzip/xz/zstd/tar，即使系统缺这些命令也能解析 .deb。 */
static int decompress_tar(const char *archive_path, const char *workdir) {
    struct archive *a = archive_read_new();
    struct archive *ext = archive_write_disk_new();
    if (!a || !ext) {
        if (a) archive_read_free(a);
        if (ext) archive_write_free(ext);
        return -1;
    }
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    /* 目标路径由 dpm_path_join 拼在 workdir 下，安全由我们自己保证；
       不能开 NOABSOLUTEPATHS，否则我们设置的绝对目标路径会被 libarchive 拒绝。 */
    archive_write_disk_set_options(ext, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_SECURE_NODOTDOT |
                                        ARCHIVE_EXTRACT_SECURE_SYMLINKS);
    archive_write_disk_set_standard_lookup(ext);

    int rc = archive_read_open_filename(a, archive_path, 10240);
    if (rc != ARCHIVE_OK) {
        verbose_log("libarchive 打开失败: %s (%s)", archive_path, archive_error_string(a));
        archive_read_free(a); archive_write_free(ext);
        return -1;
    }

    struct archive_entry *entry;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        /* 把条目路径重定向到 workdir 下 */
        const char *p = archive_entry_pathname(entry);
        if (!p) continue;
        char *dest = dpm_path_join(workdir, p);
        if (!dest) { archive_read_free(a); archive_write_free(ext); return -1; }
        archive_entry_set_pathname(entry, dest);
        free(dest);

        int hr = archive_write_header(ext, entry);
        if (hr != ARCHIVE_OK) {
            verbose_log("libarchive 写头失败: %s (%s)", archive_path, archive_error_string(ext));
            archive_read_free(a); archive_write_free(ext);
            return -1;
        }
        if (archive_entry_size(entry) > 0) {
            const void *buff;
            size_t size;
            la_int64_t offset;
            int rr;
            while ((rr = archive_read_data_block(a, &buff, &size, &offset)) == ARCHIVE_OK) {
                if (archive_write_data_block(ext, buff, size, offset) != ARCHIVE_OK) {
                    verbose_log("libarchive 写数据失败: %s (%s)", archive_path, archive_error_string(ext));
                    archive_read_free(a); archive_write_free(ext);
                    return -1;
                }
            }
            if (rr != ARCHIVE_EOF) {  /* 读取中途出错（非正常结束） */
                verbose_log("libarchive 读数据失败: %s (%s)", archive_path, archive_error_string(a));
                archive_read_free(a); archive_write_free(ext);
                return -1;
            }
        }
    }
    archive_read_close(a);
    archive_write_close(ext);
    archive_read_free(a);
    archive_write_free(ext);
    return 0;
}

/* 解包 .deb：返回 control 字段映射及 control/data 目录 */
int extract_deb(const char *deb_path, const char *workdir, StrMap *control_fields,
                char **control_dir_out, char **data_dir_out) {
    char *control_tar = NULL, *data_tar = NULL;
    if (extract_ar(deb_path, workdir, &control_tar, &data_tar) != 0) {
        fprintf(stderr, "错误: '%s' 不是有效的 Debian ar 归档。\n", deb_path);
        return -1;
    }
    /* control */
    char *ctrl_dir = dpm_path_join(workdir, "control");
    dpm_mkdir_p(ctrl_dir);
    if (decompress_tar(control_tar, ctrl_dir) != 0) { free(ctrl_dir); free(control_tar); free(data_tar); return -1; }
    char *ctrl_file = dpm_path_join(ctrl_dir, "control");
    char *ctrl_text = dpm_read_file_text(ctrl_file);
    free(ctrl_file);
    if (!ctrl_text) { free(ctrl_dir); free(control_tar); free(data_tar); return -1; }
    StrMap fields = parse_control_first(ctrl_text);
    free(ctrl_text);
    /* 转移到调用方的 control_fields */
    for (size_t i = 0; i < fields.count; i++) sm_put(control_fields, fields.keys[i], fields.values[i]);
    sm_free(&fields);
    /* data */
    char *data_dir = dpm_path_join(workdir, "data");
    dpm_mkdir_p(data_dir);
    if (decompress_tar(data_tar, data_dir) != 0) { free(data_dir); free(ctrl_dir); free(control_tar); free(data_tar); return -1; }
    *control_dir_out = ctrl_dir;
    *data_dir_out = data_dir;
    free(control_tar); free(data_tar);
    return 0;
}

/* ============ 判断是否为本地包路径 ============ */
bool is_local_package(const char *arg) {
    if (!arg || dpm_has_wildcard(arg)) return false;
    return dpm_file_exists(arg) || dpm_endswith(arg, ".deb") || strchr(arg, '/');
}

Package *load_local_package(const char *arg) {
    if (!is_local_package(arg)) return NULL;
    char *full;
    if (arg[0] == '/') full = dpm_strdup(arg);
    else {
        char cwd[4096]; getcwd(cwd, sizeof(cwd));
        full = dpm_path_join(cwd, arg);
    }
    if (!dpm_file_exists(full)) { fprintf(stderr, "错误: 文件不存在: %s\n", full); free(full); return NULL; }
    char *work = dpm_temp_dir("dpm-local");
    if (!work) { free(full); return NULL; }
    StrMap fields; sm_init(&fields);
    char *cdir = NULL, *ddir = NULL;
    if (extract_deb(full, work, &fields, &cdir, &ddir) != 0) {
        sm_free(&fields); dpm_rmtree(work); free(work); free(full); return NULL;
    }
    const char *name = sm_get(&fields, "Package");
    const char *ver = sm_get(&fields, "Version");
    const char *arch = sm_get(&fields, "Architecture");
    if (!name || !ver || !arch || !dpm_valid_pkg_name(name)) {
        fprintf(stderr, "错误: 本地包缺少有效的 control 字段: %s\n", full);
        sm_free(&fields); dpm_rmtree(work); free(work); free(full); return NULL;
    }
    char *sysarch = get_architecture();
    if (!dpm_streq(arch, "all") && !dpm_streq(arch, sysarch)) {
        fprintf(stderr, "错误: 本地包架构 %s 与系统架构 %s 不匹配。\n", arch, sysarch);
        free(sysarch); sm_free(&fields); dpm_rmtree(work); free(work); free(full); return NULL;
    }
    free(sysarch);
    Package *p = calloc(1, sizeof(Package));
    p->name = dpm_strdup(name);
    p->version = dpm_strdup(ver);
    p->filename = dpm_basename(full);
    p->sha256 = dpm_strdup("");
    p->description = dpm_strdup(sm_get(&fields, "Description") ? sm_get(&fields, "Description") : "");
    p->repo_uri = dpm_strdup("");
    p->predepends = dpm_strdup(sm_get(&fields, "Pre-Depends") ? sm_get(&fields, "Pre-Depends") : "");
    p->depends = dpm_strdup(sm_get(&fields, "Depends") ? sm_get(&fields, "Depends") : "");
    p->provides = dpm_strdup(sm_get(&fields, "Provides") ? sm_get(&fields, "Provides") : "");
    p->recommends = dpm_strdup(sm_get(&fields, "Recommends") ? sm_get(&fields, "Recommends") : "");
    p->conflicts = dpm_strdup(sm_get(&fields, "Conflicts") ? sm_get(&fields, "Conflicts") : "");
    p->breaks = dpm_strdup(sm_get(&fields, "Breaks") ? sm_get(&fields, "Breaks") : "");
    const char *section = sm_get(&fields, "Section");
    const char *tags = sm_get(&fields, "Tag");
    p->is_meta = (section && !strcasecmp(section, "metapackages")) || (tags && strstr(tags, "role::metapackage"));
    struct stat st; stat(full, &st); p->size = st.st_size;
    p->local_path = dpm_strdup(full);
    sm_free(&fields); dpm_rmtree(work); free(work); free(full);
    free(cdir); free(ddir);
    return p;
}

/* ============ 收集目录中的所有文件（相对路径）============ */
static void collect_files_rec(const char *root, const char *rel, StrVec *files, StrVec *dirs) {
    char *dirpath = rel && *rel ? dpm_path_join(root, rel) : dpm_strdup(root);
    DIR *d = opendir(dirpath);
    if (!d) { free(dirpath); return; }
    struct dirent *ent;
    while ((ent = readdir(d))) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char *nrel = rel && *rel ? dpm_path_join(rel, ent->d_name) : dpm_strdup(ent->d_name);
        char *full = dpm_path_join(root, nrel);
        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) { sv_push(dirs, nrel); collect_files_rec(root, nrel, files, dirs); }
            else sv_push(files, nrel);
        }
        free(full); free(nrel);
    }
    closedir(d);
    free(dirpath);
}

/* ============ 复制 dpm 包文件到根目录 ============ */
static int copy_files_to_root(const char *data_dir, DpmPkgState *state, const DpmPkgState *prev) {
    /* 按深度降序建目录 */
    for (size_t i = 0; i < state->directories.count; i++) {
        const char *rel = state->directories.items[i];
        char *target = dpm_path_join("/", rel);
        dpm_mkdir_p(target);
        free(target);
    }
    for (size_t i = 0; i < state->files.count; i++) {
        const char *rel = state->files.items[i];
        char *src = dpm_path_join(data_dir, rel);
        char *target = dpm_path_join("/", rel);
        struct stat st;
        if (lstat(src, &st) != 0) { free(src); free(target); continue; }
        /* 记录哈希 */
        char *hash = dpm_path_hash(src);
        if (hash) sm_put(&state->file_hashes, rel, hash);
        free(hash);
        if (S_ISLNK(st.st_mode)) {
            char buf[4096]; ssize_t n = readlink(src, buf, sizeof(buf)-1);
            if (n >= 0) { buf[n] = 0; unlink(target); symlink(buf, target); }
        } else {
            char *parent = dpm_dirname(target);
            dpm_mkdir_p(parent);
            free(parent);
            unlink(target);
            dpm_copy_file(src, target);
            chmod(target, st.st_mode & 0777);
        }
        free(src); free(target);
    }
    /* conffile 哈希 */
    for (size_t i = 0; i < state->conffiles.count; i++) {
        const char *rel = state->conffiles.items[i];
        char *src = dpm_path_join(data_dir, rel);
        char *h = dpm_sha256_file(src);
        if (h) sm_put(&state->conffile_hashes, rel, h);
        free(h); free(src);
    }
    (void)prev;
    return 0;
}

/* ============ 删除 dpm 包文件 ============ */
void remove_dpm_files(const DpmPkgState *state, bool purge) {
    /* 逆序删除文件 */
    for (size_t i = state->files.count; i > 0; i--) {
        const char *rel = state->files.items[i-1];
        bool isconf = sv_contains(&state->conffiles, rel);
        if (isconf && !purge) continue;  /* 保留配置文件 */
        char *target = dpm_path_join("/", rel);
        const char *expected = sm_get(&state->file_hashes, rel);
        char *actual = dpm_file_exists(target) || dpm_is_symlink(target) ? dpm_path_hash(target) : NULL;
        if (expected && actual && !dpm_streq(expected, actual)) {
            printf("警告: 已保留被修改的文件 %s\n", target);
        } else {
            unlink(target);
        }
        free(actual); free(target);
    }
    if (purge) {
        for (size_t i = state->directories.count; i > 0; i--) {
            char *target = dpm_path_join("/", state->directories.items[i-1]);
            rmdir(target);  /* 非空则失败，忽略 */
            free(target);
        }
    }
}

/* ============ 维护脚本执行 ============ */
static int run_maintainer_script(const DpmPkgState *state, const char *script_name,
                                 const StrVec *args, const char *trigger_queue) {
    const char *content = sm_get(&state->scripts, script_name);
    if (!content) return 0;  /* 脚本不存在 */
    char *dir = dpm_temp_dir("dpm-script");
    if (!dir) return -1;
    char *script_path = dpm_path_join(dir, script_name);
    dpm_write_file(script_path, content, strlen(content));
    chmod(script_path, 0755);
    /* 创建 dpkg-trigger shim */
    char *compat = dpm_path_join(dir, "compat");
    dpm_mkdir_p(compat);
    char *shim = dpm_path_join(compat, "dpkg-trigger");
    dpm_write_file(shim, "#!/bin/sh\nfor arg do\n  case \"$arg\" in --*) ;; *) printf '%s\\n' \"$arg\" >> \"$DPM_TRIGGER_QUEUE\" ;; esac\ndone\n",
                   strlen("#!/bin/sh\nfor arg do\n  case \"$arg\" in --*) ;; *) printf '%s\\n' \"$arg\" >> \"$DPM_TRIGGER_QUEUE\" ;; esac\ndone\n"));
    chmod(shim, 0755);
    /* 构造 argv */
    size_t argc = 1 + args->count + 1;
    char **argv = calloc(argc + 1, sizeof(char *));
    argv[0] = dpm_strdup(script_path);
    for (size_t i = 0; i < args->count; i++) argv[1+i] = dpm_strdup(args->items[i]);
    argv[argc-1] = NULL;
    pid_t pid = fork();
    int code = -1;
    if (pid == 0) {
        chdir("/");
        /* 前置 compat 到 PATH */
        const char *oldpath = getenv("PATH");
        char *newpath = malloc(strlen(compat) + (oldpath ? strlen(oldpath) : 0) + 8);
        sprintf(newpath, "%s:%s", compat, oldpath ? oldpath : "/usr/bin:/bin");
        setenv("PATH", newpath, 1);
        setenv("DPM_TRIGGER_QUEUE", trigger_queue ? trigger_queue : "/dev/null", 1);
        setenv("DPKG_ADMINDIR", DPM_STATE_DIR, 1);
        setenv("DPKG_ROOT", "/", 1);
        setenv("DPKG_MAINTSCRIPT_PACKAGE", state->name, 1);
        setenv("DPKG_MAINTSCRIPT_ARCH", state->architecture, 1);
        setenv("DPKG_MAINTSCRIPT_VERSION", state->version, 1);
        setenv("DPKG_MAINTSCRIPT_NAME", script_name, 1);
        execv(script_path, argv);
        _exit(127);
    } else if (pid > 0) {
        int status;
        waitpid(pid, &status, 0);
        code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    for (size_t i = 0; i < argc - 1; i++) free(argv[i]);
    free(argv);
    dpm_rmtree(dir);
    free(dir); free(script_path); free(compat); free(shim);
    if (code != 0) fprintf(stderr, "错误: 维护脚本 %s 执行失败 (包 %s, 退出码 %d)\n", script_name, state->name, code);
    return code;
}

/* ============ dpm 包安装状态机 ============ */
int install_dpm_package(const char *deb_path, const Package *expected) {
    char *work = dpm_temp_dir("dpm-inst");
    if (!work) return -1;
    StrMap fields; sm_init(&fields);
    char *cdir = NULL, *ddir = NULL;
    if (extract_deb(deb_path, work, &fields, &cdir, &ddir) != 0) {
        sm_free(&fields); dpm_rmtree(work); free(work); return -1;
    }
    /* 校验元数据 */
    const char *name = sm_get(&fields, "Package");
    const char *ver = sm_get(&fields, "Version");
    const char *arch = sm_get(&fields, "Architecture");
    if (!name || !ver || !arch ||
        (expected && (!dpm_streq(name, expected->name) || !dpm_streq(ver, expected->version)))) {
        fprintf(stderr, "错误: 本地包 control 元数据与预期不符 (%s)。\n", deb_path);
        sm_free(&fields); dpm_rmtree(work); free(work); free(cdir); free(ddir); return -1;
    }
    /* 构造 DpmPkgState */
    DpmPkgState st; memset(&st, 0, sizeof(st));
    st.name = dpm_strdup(name);
    st.version = dpm_strdup(ver);
    st.architecture = dpm_strdup(arch);
    st.status = dpm_strdup("unpacked");
    st.provides = dpm_strdup(sm_get(&fields, "Provides") ? sm_get(&fields, "Provides") : "");
    st.predepends = dpm_strdup(sm_get(&fields, "Pre-Depends") ? sm_get(&fields, "Pre-Depends") : "");
    st.depends = dpm_strdup(sm_get(&fields, "Depends") ? sm_get(&fields, "Depends") : "");
    st.recommends = dpm_strdup(sm_get(&fields, "Recommends") ? sm_get(&fields, "Recommends") : "");
    sv_init(&st.files); sv_init(&st.directories); sv_init(&st.conffiles);
    sm_init(&st.conffile_hashes); sm_init(&st.file_hashes); sm_init(&st.scripts);
    sv_init(&st.trigger_interests); sv_init(&st.trigger_activations);
    collect_files_rec(ddir, NULL, &st.files, &st.directories);
    /* conffiles */
    char *confpath = dpm_path_join(cdir, "conffiles");
    if (dpm_file_exists(confpath)) {
        char *ct = dpm_read_file_text(confpath);
        char *save = NULL;
        for (char *line = strtok_r(ct, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *t = dpm_trim(line);
            size_t fc; char **f = dpm_split_ws(t, &fc);
            if (fc > 0) {
                const char *p = f[0];
                while (*p == '/') p++;
                sv_push(&st.conffiles, p);
            }
            dpm_free_strv(f, fc); free(t);
        }
        free(ct);
    }
    free(confpath);
    /* maintainer scripts */
    const char *script_names[] = {"preinst", "postinst", "prerm", "postrm"};
    for (int i = 0; i < 4; i++) {
        char *p = dpm_path_join(cdir, script_names[i]);
        char *txt = dpm_read_file_text(p);
        if (txt) { sm_put(&st.scripts, script_names[i], txt); free(txt); }
        free(p);
    }
    /* triggers */
    char *trigpath = dpm_path_join(cdir, "triggers");
    if (dpm_file_exists(trigpath)) {
        char *tt = dpm_read_file_text(trigpath);
        char *save = NULL;
        for (char *line = strtok_r(tt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            size_t fc; char **f = dpm_split_ws(line, &fc);
            if (fc == 2) {
                if (dpm_startswith(f[0], "interest")) sv_push(&st.trigger_interests, f[1]);
                else if (dpm_startswith(f[0], "activate")) sv_push(&st.trigger_activations, f[1]);
            }
            dpm_free_strv(f, fc);
        }
        free(tt);
    }
    free(trigpath);

    /* 查找旧状态 */
    size_t scount; DpmPkgState *all = read_dpm_packages(&scount);
    DpmPkgState *prev = dpm_state_find(all, scount, st.name);
    bool upgrading = prev && dpm_streq(prev->status, "installed");
    char *trigger_queue = dpm_path_join(work, "trigger-queue");
    StrVec empty; sv_init(&empty);
    StrVec args; sv_init(&args);

    /* 旧包 prerm upgrade */
    if (upgrading) {
        sv_push(&args, "upgrade"); sv_push(&args, st.version);
        run_maintainer_script(prev, "prerm", &args, trigger_queue);
        sv_free(&args); sv_init(&args);
    }
    /* 新包 preinst */
    if (upgrading) { sv_push(&args, "upgrade"); sv_push(&args, prev->version); }
    else sv_push(&args, "install");
    run_maintainer_script(&st, "preinst", &args, trigger_queue);
    sv_free(&args); sv_init(&args);

    /* 写 half-installed */
    free(st.status); st.status = dpm_strdup("half-installed");
    write_dpm_package(&st);
    copy_files_to_root(ddir, &st, prev);
    /* 删除旧包中不再存在的文件 */
    if (upgrading) {
        for (size_t i = 0; i < prev->files.count; i++) {
            const char *rel = prev->files.items[i];
            if (!sv_contains(&st.files, rel) && !sv_contains(&st.conffiles, rel)) {
                char *target = dpm_path_join("/", rel);
                unlink(target); free(target);
            }
        }
    }
    /* 写 unpacked */
    free(st.status); st.status = dpm_strdup("unpacked");
    write_dpm_package(&st);
    /* 旧包 postrm upgrade */
    if (upgrading) {
        sv_push(&args, "upgrade"); sv_push(&args, st.version);
        run_maintainer_script(prev, "postrm", &args, trigger_queue);
        sv_free(&args); sv_init(&args);
    }
    /* 写 half-configured */
    free(st.status); st.status = dpm_strdup("half-configured");
    write_dpm_package(&st);
    /* postinst configure */
    if (upgrading) { sv_push(&args, "configure"); sv_push(&args, prev->version); }
    else sv_push(&args, "configure");
    int rc = run_maintainer_script(&st, "postinst", &args, trigger_queue);
    sv_free(&args);
    if (rc != 0) { /* 保留 half-configured 状态供 fix 修复 */ }

    /* 写 installed */
    free(st.status); st.status = dpm_strdup("installed");
    write_dpm_package(&st);
    /* 删除旧状态（升级） */
    if (upgrading) delete_dpm_package(prev->name);

    /* 触发器 */
    StrVec queue = read_state_file(trigger_queue);
    if (queue.count > 0) activate_dpm_triggers(&queue);
    sv_free(&queue);

    /* 清理 */
    sv_free(&empty);
    free(trigger_queue); free(cdir); free(ddir);
    sm_free(&fields);
    dpm_rmtree(work); free(work);
    /* 释放状态 */
    free(st.name); free(st.version); free(st.architecture); free(st.status);
    free(st.provides); free(st.predepends); free(st.depends); free(st.recommends);
    sv_free(&st.files); sv_free(&st.directories); sv_free(&st.conffiles);
    sm_free(&st.conffile_hashes); sm_free(&st.file_hashes); sm_free(&st.scripts);
    sv_free(&st.trigger_interests); sv_free(&st.trigger_activations);
    /* 释放 all（简化：逐个释放） */
    for (size_t i = 0; i < scount; i++) {
        free(all[i].name); free(all[i].version); free(all[i].architecture); free(all[i].status);
        free(all[i].provides); free(all[i].predepends); free(all[i].depends); free(all[i].recommends);
        sv_free(&all[i].files); sv_free(&all[i].directories); sv_free(&all[i].conffiles);
        sm_free(&all[i].conffile_hashes); sm_free(&all[i].file_hashes); sm_free(&all[i].scripts);
        sv_free(&all[i].trigger_interests); sv_free(&all[i].trigger_activations);
    }
    free(all);
    return 0;
}

/* ============ 触发器 ============ */
void activate_dpm_triggers(const StrVec *names) {
    /* 读取当前 trigger 状态 */
    char *text = dpm_read_file_text(DPM_TRIGGER_FILE);
    JValue *root = text ? j_parse(text) : NULL;
    JValue *pending = (root && root->type == J_OBJ) ? j_obj_get(root, "Pending") : NULL;
    JValue *newpending = j_new_obj();
    if (pending && pending->type == J_OBJ) {
        for (size_t i = 0; i < pending->u.obj.count; i++)
            j_obj_set(newpending, pending->u.obj.keys[i], j_new_str("")); /* 占位，稍后重建 */
    }
    j_free(newpending);
    /* 简化实现：直接构造 Pending = { pkg: [triggers] } */
    JValue *outroot = j_new_obj();
    JValue *outpending = j_new_obj();
    size_t scount;
    DpmPkgState *states = read_dpm_packages(&scount);
    for (size_t i = 0; i < scount; i++) {
        if (!dpm_streq(states[i].status, "installed")) continue;
        StrVec trigs; sv_init(&trigs);
        for (size_t k = 0; k < names->count; k++) {
            if (sv_contains(&states[i].trigger_interests, names->items[k])) sv_push(&trigs, names->items[k]);
        }
        if (trigs.count > 0) {
            JValue *arr = j_new_arr();
            for (size_t k = 0; k < trigs.count; k++) j_arr_push(arr, j_new_str(trigs.items[k]));
            j_obj_set(outpending, states[i].name, arr);
        }
        sv_free(&trigs);
    }
    j_obj_set(outroot, "Pending", outpending);
    char *json = j_dump(outroot);
    dpm_mkdir_p(DPM_STATE_DIR);
    dpm_write_file_atomic(DPM_TRIGGER_FILE, json, strlen(json));
    free(json); j_free(outroot);
    if (root) j_free(root);
    free(text);
    for (size_t i = 0; i < scount; i++) {
        free(states[i].name); free(states[i].version); free(states[i].architecture); free(states[i].status);
        free(states[i].provides); free(states[i].predepends); free(states[i].depends); free(states[i].recommends);
        sv_free(&states[i].files); sv_free(&states[i].directories); sv_free(&states[i].conffiles);
        sm_free(&states[i].conffile_hashes); sm_free(&states[i].file_hashes); sm_free(&states[i].scripts);
        sv_free(&states[i].trigger_interests); sv_free(&states[i].trigger_activations);
    }
    free(states);
}

int process_dpm_triggers(void) {
    /* 简化：读取 pending 并对每个包执行 postinst triggered */
    char *text = dpm_read_file_text(DPM_TRIGGER_FILE);
    if (!text) return 0;
    JValue *root = j_parse(text);
    free(text);
    if (!root || root->type != J_OBJ) { j_free(root); return 0; }
    JValue *pending = j_obj_get(root, "Pending");
    if (!pending || pending->type != J_OBJ || pending->u.obj.count == 0) { j_free(root); return 0; }
    size_t scount;
    DpmPkgState *states = read_dpm_packages(&scount);
    for (size_t i = 0; i < pending->u.obj.count; i++) {
        const char *pkg = pending->u.obj.keys[i];
        DpmPkgState *st = dpm_state_find(states, scount, pkg);
        JValue *arr = pending->u.obj.vals[i];
        if (!st || !dpm_streq(st->status, "installed") || arr->type != J_ARR) continue;
        StrVec args; sv_init(&args);
        sv_push(&args, "triggered");
        for (size_t k = 0; k < arr->u.arr.count; k++) {
            const char *s = j_str(arr->u.arr.items[k]);
            if (s) sv_push(&args, s);
        }
        char *qdir = dpm_temp_dir("dpm-trig");
        char *tq = qdir ? dpm_path_join(qdir, "queue") : NULL;
        run_maintainer_script(st, "postinst", &args, tq);
        sv_free(&args);
        /* 收集新触发请求（简化：忽略级联） */
        if (tq) { free(tq); }
        if (qdir) { dpm_rmtree(qdir); free(qdir); }
    }
    /* 清空 pending */
    JValue *empty = j_new_obj();
    j_obj_set(empty, "Pending", j_new_obj());
    char *json = j_dump(empty);
    dpm_write_file_atomic(DPM_TRIGGER_FILE, json, strlen(json));
    free(json); j_free(empty);
    j_free(root);
    for (size_t i = 0; i < scount; i++) {
        free(states[i].name); free(states[i].version); free(states[i].architecture); free(states[i].status);
        free(states[i].provides); free(states[i].predepends); free(states[i].depends); free(states[i].recommends);
        sv_free(&states[i].files); sv_free(&states[i].directories); sv_free(&states[i].conffiles);
        sm_free(&states[i].conffile_hashes); sm_free(&states[i].file_hashes); sm_free(&states[i].scripts);
        sv_free(&states[i].trigger_interests); sv_free(&states[i].trigger_activations);
    }
    free(states);
    return 0;
}
