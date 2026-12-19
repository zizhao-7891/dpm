/*
 * repo.c - 仓库索引更新、源校验、GPG 验签、镜像测速与切换
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <archive.h>
#include <archive_entry.h>
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

/* ============ GPG 验签 ============ */
/* keyrings: StrVec；signature/data 路径；out_release 可为 NULL（InRelease 时用）
   extra_output: 是否加 --output */
static bool verify_signature(const char *sig, const char *data, const StrVec *keyrings,
                             const char *out_release) {
    size_t argc = 0;
    char **argv = calloc(keyrings->count * 2 + 16, sizeof(char *));
    argv[argc++] = dpm_strdup("gpgv");
    argv[argc++] = dpm_strdup("--status-fd");
    argv[argc++] = dpm_strdup("1");
    if (out_release) {
        argv[argc++] = dpm_strdup("--output");
        argv[argc++] = dpm_strdup(out_release);
    }
    for (size_t i = 0; i < keyrings->count; i++) {
        argv[argc++] = dpm_strdup("--keyring");
        argv[argc++] = dpm_strdup(keyrings->items[i]);
    }
    argv[argc++] = dpm_strdup(sig);
    if (!out_release) argv[argc++] = dpm_strdup(data);
    argv[argc] = NULL;
    ProcResult r = dpm_run(argv);
    for (size_t i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    bool ok = r.exit_code == 0 && r.output && strstr(r.output, "[GNUPG:] VALIDSIG ") != NULL;
    if (!ok && g_ctx.verbose) fprintf(stderr, "[verbose] GPG 验签失败 (%s): %s\n", sig, r.error ? r.error : "");
    proc_result_free(&r);
    return ok;
}

/* ============ Release SHA256 解析 ============ */
static StrMap parse_sha256(const char *release) {
    StrMap m; sm_init(&m);
    if (!release) return m;
    bool in_section = false;
    char *save = NULL;
    char *copy = dpm_strdup(release);
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *l = line;
        size_t n = strlen(l);
        if (n && l[n-1] == '\r') l[n-1] = '\0';
        if (dpm_streq(l, "SHA256:")) { in_section = true; continue; }
        if (in_section && *l && !isspace((unsigned char)l[0])) break;
        if (!in_section || !*l) continue;
        size_t fc;
        char **f = dpm_split_ws(l, &fc);
        if (fc == 3 && strlen(f[0]) == 64) {
            char *lower = dpm_strtolower(f[0]);
            sm_put(&m, f[2], lower);
            free(lower);
        }
        dpm_free_strv(f, fc);
    }
    free(copy);
    return m;
}

static const char *get_release_field(const char *release, const char *field) {
    /* 在 parse_sha256 之外单独解析字段（这里返回一个静态缓存的字符串对每个字段不安全；
       调用方需自行复制）。改为简单实现：逐行查找 "field:" 前缀。 */
    static char buf[512];
    if (!release) return NULL;
    char *save = NULL;
    char *copy = dpm_strdup(release);
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *l = dpm_trim(line);
        size_t fl = strlen(field);
        if (strncmp(l, field, fl) == 0 && l[fl] == ':') {
            char *v = dpm_trim(l + fl + 1);
            snprintf(buf, sizeof(buf), "%s", v);
            free(v); free(l); free(copy);
            return buf;
        }
        free(l);
    }
    free(copy);
    return NULL;
}

/* ============ 下载 Release + 验签，返回 Release 文本 ============ */
static char *fetch_release(const char *dist_uri, const StrVec *keyrings, const char *workdir,
                           bool strict, const RepositorySource *src, const char *arch) {
    char *inrelease_path = dpm_path_join(workdir, "InRelease");
    char *release_path = dpm_path_join(workdir, "Release");
    char *sig_path = dpm_path_join(workdir, "Release.gpg");
    char *release_text = NULL;
    long status = 0;
    char *inurl = dpm_strcat2(dist_uri, "InRelease");
    if (dpm_http_download(inurl, inrelease_path, &status, -1, -1, NULL, NULL) == 0 && status == 200) {
        if (!verify_signature(inrelease_path, NULL, keyrings, release_path)) {
            fprintf(stderr, "错误: 仓库 Release 签名验证失败: %s\n", inurl);
        } else {
            release_text = dpm_read_file_text(release_path);
        }
    } else {
        char *relurl = dpm_strcat2(dist_uri, "Release");
        char *sigurl = dpm_strcat2(dist_uri, "Release.gpg");
        if (dpm_http_download(relurl, release_path, &status, -1, -1, NULL, NULL) != 0 || status != 200 ||
            dpm_http_download(sigurl, sig_path, &status, -1, -1, NULL, NULL) != 0 || status != 200) {
            fprintf(stderr, "错误: 无法下载仓库元数据: %s\n", dist_uri);
        } else if (!verify_signature(sig_path, release_path, keyrings, NULL)) {
            fprintf(stderr, "错误: 仓库 Release 签名验证失败: %s\n", dist_uri);
        } else {
            release_text = dpm_read_file_text(release_path);
        }
        free(relurl); free(sigurl);
    }
    free(inurl);

    /* 严格语义校验（CheckSources / 镜像测速用） */
    if (release_text && strict && src && !src->is_flat) {
        const char *suite_field = get_release_field(release_text, "Suite");
        char *suite_copy = suite_field ? dpm_strdup(suite_field) : NULL;
        const char *codename_field = get_release_field(release_text, "Codename");
        char *codename_copy = codename_field ? dpm_strdup(codename_field) : NULL;
        bool suite_ok = false;
        if (suite_copy && dpm_streq(src->suite, suite_copy)) suite_ok = true;
        if (codename_copy && dpm_streq(src->suite, codename_copy)) suite_ok = true;
        if (codename_copy) {
            char *prefix = dpm_strcat2(codename_copy, "-");
            if (dpm_startswith(src->suite, prefix)) suite_ok = true;
            free(prefix);
        }
        if (!suite_ok) {
            fprintf(stderr, "错误: 配置的 suite '%s' 与仓库元数据不符 (%s)。\n", src->suite, dist_uri);
            free(release_text); release_text = NULL;
        }
        /* 架构与组件校验 */
        if (release_text) {
            const char *archs = get_release_field(release_text, "Architectures");
            if (archs && *archs) {
                bool found = false;
                char *ac = dpm_strdup(archs); char *s2 = NULL;
                for (char *tok = strtok_r(ac, " \t", &s2); tok; tok = strtok_r(NULL, " \t", &s2))
                    if (dpm_streq(tok, arch)) found = true;
                free(ac);
                if (!found) { fprintf(stderr, "错误: 仓库不含架构 %s: %s\n", arch, dist_uri); free(release_text); release_text = NULL; }
            }
        }
        if (release_text) {
            const char *comps = get_release_field(release_text, "Components");
            if (comps && *comps && src->components.count > 0) {
                for (size_t i = 0; i < src->components.count; i++) {
                    bool found = false;
                    char *cc = dpm_strdup(comps); char *s3 = NULL;
                    for (char *tok = strtok_r(cc, " \t", &s3); tok; tok = strtok_r(NULL, " \t", &s3)) {
                        if (dpm_streq(tok, src->components.items[i])) found = true;
                        char *pref = dpm_strcat2("updates/", src->components.items[i]);
                        if (dpm_streq(tok, pref)) found = true;
                        free(pref);
                    }
                    free(cc);
                    if (!found) {
                        fprintf(stderr, "错误: 仓库不含组件 %s: %s\n", src->components.items[i], dist_uri);
                        free(release_text); release_text = NULL;
                        break;
                    }
                }
            }
        }
        free(suite_copy); free(codename_copy);
    }
    free(inrelease_path); free(release_path); free(sig_path);
    return release_text;
}

/* 选择索引相对路径：Packages.xz -> Packages.gz -> Packages */
static char *select_index_path(const StrMap *sha, const RepositorySource *src,
                               const char *component, const char *arch) {
    const char *bases[] = {
        /* flat 源 */
        "Packages.xz", "Packages.gz", "Packages",
        NULL
    };
    char *candidates[8]; size_t cn = 0;
    if (src->is_flat) {
        for (int i = 0; i < 3; i++) candidates[cn++] = dpm_strdup(bases[i]);
    } else {
        char *dir = malloc(strlen(component) + strlen(arch) + 32);
        sprintf(dir, "%s/binary-%s/", component, arch);
        candidates[cn++] = dpm_strcat2(dir, "Packages.xz");
        candidates[cn++] = dpm_strcat2(dir, "Packages.gz");
        candidates[cn++] = dpm_strcat2(dir, "Packages");
        free(dir);
    }
    char *chosen = NULL;
    for (size_t i = 0; i < cn; i++) {
        if (sm_has(sha, candidates[i])) { chosen = dpm_strdup(candidates[i]); break; }
    }
    for (size_t i = 0; i < cn; i++) free(candidates[i]);
    return chosen;
}

/* 解压到本地文件（libarchive 自包含，无外部 xz/gzip/bzip2/zstd 命令依赖）
   ext 仅用于判断是否为裸压缩流；无压缩后缀时直接按普通文件拷贝。
   支持 xz/lzma/gzip/bzip2/zstd/lz4 等 libarchive 已知过滤器。 */
static bool decompress_to_file(const char *src, const char *dst, const char *ext) {
    bool compressed =
        dpm_endswith(ext, ".xz")  || dpm_endswith(ext, ".lzma") ||
        dpm_endswith(ext, ".gz")  || dpm_endswith(ext, ".bz2") ||
        dpm_endswith(ext, ".zst") || dpm_endswith(ext, ".lz4");
    if (!compressed) return dpm_copy_file(src, dst);

    struct archive *a = archive_read_new();
    if (!a) return false;
    /* 索引是单个压缩流（非 tar 容器），必须用 format_raw + 全过滤器自动识别 */
    archive_read_support_filter_all(a);
    archive_read_support_format_raw(a);

    if (archive_read_open_filename(a, src, 64 * 1024) != ARCHIVE_OK) {
        verbose_log("libarchive 打开索引失败: %s (%s)", src, archive_error_string(a));
        archive_read_free(a);
        return false;
    }

    struct archive_entry *entry;
    int r = archive_read_next_header(a, &entry);
    if (r != ARCHIVE_OK && r != ARCHIVE_EOF) {
        verbose_log("libarchive 读取索引头失败: %s (%s)", src, archive_error_string(a));
        archive_read_close(a);
        archive_read_free(a);
        return false;
    }

    FILE *out = fopen(dst, "wb");
    if (!out) {
        archive_read_close(a);
        archive_read_free(a);
        return false;
    }

    bool ok = true;
    if (r == ARCHIVE_OK) {
        char buf[65536];
        la_ssize_t n;
        while ((n = archive_read_data(a, buf, sizeof(buf))) > 0) {
            if (fwrite(buf, 1, (size_t)n, out) != (size_t)n) { ok = false; break; }
        }
        if (n < 0) ok = false;
    }
    /* r == ARCHIVE_EOF：空压缩流，产出空索引文件也算成功 */

    if (fclose(out) != 0) ok = false;
    archive_read_close(a);
    archive_read_free(a);
    if (!ok) dpm_delete_file(dst);
    return ok;
}

/* 更新单个索引，返回 true=下载, false=缓存命中, -1=失败 用 int 表示 */
static int update_one_index(const RepositorySource *src, const char *component,
                            const char *arch, const StrVec *keyrings) {
    char *dist_uri;
    if (src->is_flat) dist_uri = dpm_ensure_trailing_slash(src->uri);
    else {
        char *base = dpm_ensure_trailing_slash(src->uri);
        char *tmp = dpm_strcat2(base, "dists/");
        free(base);
        char *tmp2 = dpm_strcat2(tmp, src->suite);
        free(tmp);
        dist_uri = dpm_ensure_trailing_slash(tmp2);
        free(tmp2);
    }
    char *workdir = dpm_temp_dir("dpm");
    if (!workdir) { free(dist_uri); return -1; }
    char *release_text = fetch_release(dist_uri, keyrings, workdir, false, NULL, arch);
    if (!release_text) { dpm_rmtree(workdir); free(workdir); free(dist_uri); return -1; }
    StrMap sha = parse_sha256(release_text);
    char *relpath = select_index_path(&sha, src, component ? component : "", arch);
    if (!relpath) {
        fprintf(stderr, "错误: 仓库 %s 中找不到架构 %s 的包索引。\n", src->uri, arch);
        sm_free(&sha); free(release_text); dpm_rmtree(workdir); free(workdir); free(dist_uri);
        return -1;
    }
    const char *expected = sm_get(&sha, relpath);
    /* 缓存 id */
    char *key = malloc(strlen(src->uri) + strlen(src->suite) + strlen(component ? component : "") + strlen(arch) + 8);
    sprintf(key, "%s|%s|%s|%s", src->uri, src->suite, component ? component : "", arch);
    char *idhash = dpm_sha256_bytes((unsigned char *)key, strlen(key));
    char id[21]; memcpy(id, idhash, 20); id[20] = '\0';
    free(key); free(idhash);
    char *dest = malloc(strlen(INDEX_DIR) + 64);
    sprintf(dest, "%s/%s.Packages", INDEX_DIR, id);
    char *sourcefile = dpm_strcat2(dest, ".source");
    char *metafile = dpm_strcat2(dest, ".meta");

    /* 缓存判断 */
    bool cache_ok = false;
    if (dpm_file_exists(dest) && dpm_file_exists(sourcefile) && dpm_file_exists(metafile)) {
        char *srcStored = dpm_read_file_text(sourcefile);
        if (srcStored && dpm_streq(dpm_trim(srcStored), src->uri)) cache_ok = true;
        free(srcStored);
        if (cache_ok) {
            char *metaText = dpm_read_file_text(metafile);
            JValue *mo = metaText ? j_parse(metaText) : NULL;
            if (mo && mo->type == J_OBJ) {
                const char *fields[] = {"SourceUri", "Suite", "Component", "Architecture", "IndexPath", "Sha256"};
                const char *vals[] = {src->uri, src->suite, component ? component : "", arch, relpath, expected ? expected : ""};
                for (int i = 0; i < 6; i++) {
                    const char *v = j_str(j_obj_get(mo, fields[i]));
                    if (!v || !dpm_streq(v, vals[i])) { cache_ok = false; break; }
                }
            } else cache_ok = false;
            j_free(mo); free(metaText);
        }
    }
    if (cache_ok) {
        verbose_log("索引缓存命中: %s", dest);
        free(dest); free(sourcefile); free(metafile); free(relpath);
        sm_free(&sha); free(release_text); dpm_rmtree(workdir); free(workdir); free(dist_uri);
        return 0;
    }

    /* 下载索引 */
    char *url = dpm_strcat2(dist_uri, relpath);
    char *dl = dpm_path_join(workdir, "Packages.download");
    if (dpm_http_download(url, dl, NULL, -1, -1, NULL, NULL) != 0) {
        fprintf(stderr, "错误: 无法下载包索引 %s\n", url);
        free(url); free(dl); free(dest); free(sourcefile); free(metafile); free(relpath);
        sm_free(&sha); free(release_text); dpm_rmtree(workdir); free(workdir); free(dist_uri);
        return -1;
    }
    if (expected && !dpm_file_has_hash(dl, expected)) {
        fprintf(stderr, "错误: 包索引 SHA256 校验失败: %s\n", url);
        free(url); free(dl); free(dest); free(sourcefile); free(metafile); free(relpath);
        sm_free(&sha); free(release_text); dpm_rmtree(workdir); free(workdir); free(dist_uri);
        return -1;
    }
    /* 解压 */
    char *staged = dpm_strcat2(dest, ".part");
    if (!decompress_to_file(dl, staged, relpath)) {
        fprintf(stderr, "错误: 无法解压包索引: %s\n", relpath);
        free(url); free(dl); free(staged); free(dest); free(sourcefile); free(metafile); free(relpath);
        sm_free(&sha); free(release_text); dpm_rmtree(workdir); free(workdir); free(dist_uri);
        return -1;
    }
    rename(staged, dest);
    dpm_write_file(sourcefile, src->uri, strlen(src->uri));
    JValue *mo = j_new_obj();
    j_obj_set(mo, "SourceUri", j_new_str(src->uri));
    j_obj_set(mo, "Suite", j_new_str(src->suite));
    j_obj_set(mo, "Component", j_new_str(component ? component : ""));
    j_obj_set(mo, "Architecture", j_new_str(arch));
    j_obj_set(mo, "IndexPath", j_new_str(relpath));
    j_obj_set(mo, "Sha256", j_new_str(expected ? expected : ""));
    char *mj = j_dump(mo);
    dpm_write_file(metafile, mj, strlen(mj));
    free(mj); j_free(mo);

    free(staged); free(url); free(dl); free(dest); free(sourcefile); free(metafile); free(relpath);
    sm_free(&sha); free(release_text); dpm_rmtree(workdir); free(workdir); free(dist_uri);
    return 1;
}

static void render_index_progress(int done, int total) {
    int pct = total ? done * 100 / total : 100;
    if (dpm_progress_enabled()) {
        /* GUI 模式：输出机器可读进度行，供任务进度条解析 */
        fprintf(stderr, "#dpm-progress update %d [%d/%d] 更新索引\n", pct, done, total);
        fflush(stderr);
        return;
    }
    int filled = pct * 20 / 100;
    char bar[21];
    for (int i = 0; i < 20; i++) bar[i] = i < filled ? '#' : '-';
    bar[20] = '\0';
    printf("\r正在更新索引 [%s] %3d%%\033[K", bar, pct);
    fflush(stdout);
    if (done == total) printf("\n");
}

int cmd_update(void) {
    size_t sc;
    RepositorySource *sources = read_sources(&sc);
    if (sc == 0) { fprintf(stderr, "错误: %s 中没有配置软件源。\n", SOURCE_DIR); free_sources(sources, sc); return 1; }
    char *arch = get_architecture();
    StrVec keyrings = get_keyrings();
    if (keyrings.count == 0) {
        fprintf(stderr, "错误: 未找到 APT 签名公钥环，拒绝使用未签名的仓库元数据。\n");
        sv_free(&keyrings); free(arch); free_sources(sources, sc); return 1;
    }
    /* 过滤适用架构 */
    size_t total = 0;
    for (size_t i = 0; i < sc; i++) {
        if (sources[i].architectures.count > 0 && !sv_contains(&sources[i].architectures, arch)) continue;
        total += sources[i].is_flat ? 1 : sources[i].components.count;
    }
    if (total == 0) {
        fprintf(stderr, "错误: 没有适用于架构 %s 的软件源。\n", arch);
        sv_free(&keyrings); free(arch); free_sources(sources, sc); return 1;
    }
    dpm_mkdir_p(INDEX_DIR);
    int done = 0, unchanged = 0, failed = 0;
    render_index_progress(0, (int)total);
    for (size_t i = 0; i < sc; i++) {
        if (sources[i].architectures.count > 0 && !sv_contains(&sources[i].architectures, arch)) continue;
        if (sources[i].is_flat) {
            int r = update_one_index(&sources[i], NULL, arch, &keyrings);
            if (r < 0) failed++; else if (r == 0) unchanged++;
            render_index_progress(++done, (int)total);
        } else {
            for (size_t j = 0; j < sources[i].components.count; j++) {
                int r = update_one_index(&sources[i], sources[i].components.items[j], arch, &keyrings);
                if (r < 0) failed++; else if (r == 0) unchanged++;
                render_index_progress(++done, (int)total);
            }
        }
    }
    if (unchanged > 0) printf("%d 个索引未变化，跳过下载。\n", unchanged);
    if (failed > 0) fprintf(stderr, "警告: %d 个索引更新失败。\n", failed);
    g_ctx.pkg_cache_loaded = false; /* 使缓存失效 */
    sv_free(&keyrings); free(arch); free_sources(sources, sc);
    return failed > 0 ? 1 : 0;
}

/* ============ CheckSources ============ */
int cmd_check_sources(void) {
    size_t sc;
    RepositorySource *sources = read_sources(&sc);
    if (sc == 0) { fprintf(stderr, "错误: 没有配置软件源。\n"); free_sources(sources, sc); return 1; }
    char *arch = get_architecture();
    StrVec keyrings = get_keyrings();
    if (keyrings.count == 0) {
        fprintf(stderr, "错误: 未找到 APT 签名公钥环。\n");
        sv_free(&keyrings); free(arch); free_sources(sources, sc); return 1;
    }
    int failures = 0, applicable = 0;
    for (size_t i = 0; i < sc; i++) {
        if (sources[i].architectures.count > 0 && !sv_contains(&sources[i].architectures, arch)) continue;
        applicable++;
        char *dist;
        if (sources[i].is_flat) dist = dpm_ensure_trailing_slash(sources[i].uri);
        else {
            char *b = dpm_ensure_trailing_slash(sources[i].uri);
            char *t = dpm_strcat2(b, "dists/"); free(b);
            char *t2 = dpm_strcat2(t, sources[i].suite); free(t);
            dist = dpm_ensure_trailing_slash(t2); free(t2);
        }
        char *workdir = dpm_temp_dir("dpm-check");
        char *release = workdir ? fetch_release(dist, &keyrings, workdir, true, &sources[i], arch) : NULL;
        if (release) {
            printf("可用: %s %s\n", sources[i].uri, sources[i].suite);
        } else {
            fprintf(stderr, "不可用: %s %s: 元数据校验失败\n", sources[i].uri, sources[i].suite);
            failures++;
        }
        free(release);
        if (workdir) { dpm_rmtree(workdir); free(workdir); }
        free(dist);
    }
    if (applicable == 0) fprintf(stderr, "错误: 没有适用于架构 %s 的软件源。\n", arch);
    printf("软件源判定完成：%d 个可用，%d 个不可用。\n", applicable - failures, failures);
    int rc = (failures > 0 || applicable == 0) ? 1 : 0;
    sv_free(&keyrings); free(arch); free_sources(sources, sc);
    return rc;
}

/* ============ 镜像测速与切换（简化实现，使用 curl 测速）============ */
typedef struct { MirrorCandidate mirror; double speed; char *error; } MirrorResult;

static const MirrorCandidate debian_mirrors[] = {
    {"清华大学","https://mirrors.tuna.tsinghua.edu.cn/debian/","https://mirrors.tuna.tsinghua.edu.cn/debian-security/"},
    {"中国科学技术大学","https://mirrors.ustc.edu.cn/debian/","https://mirrors.ustc.edu.cn/debian-security/"},
    {"阿里云","https://mirrors.aliyun.com/debian/","https://mirrors.aliyun.com/debian-security/"},
    {"华为云","https://repo.huaweicloud.com/debian/","https://repo.huaweicloud.com/debian-security/"},
    {"北京外国语大学","https://mirrors.bfsu.edu.cn/debian/","https://mirrors.bfsu.edu.cn/debian-security/"},
    {"上海交通大学","https://mirror.sjtu.edu.cn/debian/","https://mirror.sjtu.edu.cn/debian-security/"},
    {"南京大学","https://mirror.nju.edu.cn/debian/","https://mirror.nju.edu.cn/debian-security/"},
    {"浙江大学","https://mirrors.zju.edu.cn/debian/","https://mirrors.zju.edu.cn/debian-security/"},
    {"腾讯云","https://mirrors.cloud.tencent.com/debian/","https://mirrors.cloud.tencent.com/debian-security/"},
    {"网易","https://mirrors.163.com/debian/","https://mirrors.163.com/debian-security/"},
    {"Debian CDN","https://deb.debian.org/debian/","https://deb.debian.org/debian-security/"},
    {"Kernel.org","https://mirrors.edge.kernel.org/debian/","https://mirrors.edge.kernel.org/debian-security/"}
};
static const MirrorCandidate ubuntu_mirrors[] = {
    {"清华大学","https://mirrors.tuna.tsinghua.edu.cn/ubuntu/","https://mirrors.tuna.tsinghua.edu.cn/ubuntu/"},
    {"中国科学技术大学","https://mirrors.ustc.edu.cn/ubuntu/","https://mirrors.ustc.edu.cn/ubuntu/"},
    {"阿里云","https://mirrors.aliyun.com/ubuntu/","https://mirrors.aliyun.com/ubuntu/"},
    {"华为云","https://repo.huaweicloud.com/ubuntu/","https://repo.huaweicloud.com/ubuntu/"},
    {"北京外国语大学","https://mirrors.bfsu.edu.cn/ubuntu/","https://mirrors.bfsu.edu.cn/ubuntu/"},
    {"上海交通大学","https://mirror.sjtu.edu.cn/ubuntu/","https://mirror.sjtu.edu.cn/ubuntu/"},
    {"南京大学","https://mirror.nju.edu.cn/ubuntu/","https://mirror.nju.edu.cn/ubuntu/"},
    {"腾讯云","https://mirrors.cloud.tencent.com/ubuntu/","https://mirrors.cloud.tencent.com/ubuntu/"},
    {"Ubuntu archive","https://archive.ubuntu.com/ubuntu/","https://archive.ubuntu.com/ubuntu/"}
};

static bool is_ubuntu_based(void) {
    char *text = dpm_read_file_text("/etc/os-release");
    if (!text) return false;
    bool result = false;
    if (strstr(text, "ID=ubuntu") || strstr(text, "ID_LIKE=ubuntu") || strstr(text, "ID_LIKE=\"debian ubuntu")) result = true;
    free(text);
    return result;
}

static const char *mirror_uri_for(const MirrorCandidate *m, const char *src_uri, bool ubuntu) {
    if (!ubuntu && strstr(src_uri, "debian-security")) return m->security_uri;
    return m->main_uri;
}

/* 测速：下载 InRelease/Release 前 512KiB */
static void test_mirror(MirrorResult *res, const RepositorySource *src, const char *arch,
                        const StrVec *keyrings, bool ubuntu) {
    char *muri = (char *)mirror_uri_for(&res->mirror, src->uri, ubuntu);
    char *base = dpm_ensure_trailing_slash(muri);
    char *dist;
    if (src->is_flat) dist = dpm_strdup(base);
    else {
        char *t = dpm_strcat2(base, "dists/");
        char *t2 = dpm_strcat2(t, src->suite); free(t);
        dist = dpm_ensure_trailing_slash(t2); free(t2);
    }
    char *url = dpm_strcat2(dist, "InRelease");
    char *tmpfile = dpm_temp_dir("dpm-speed");
    if (!tmpfile) { res->error = dpm_strdup("无法创建临时目录"); free(base); free(dist); free(url); return; }
    char *path = dpm_path_join(tmpfile, "speed.bin");
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    long status = 0;
    int rc = dpm_http_download(url, path, &status, 0, MIRROR_BENCH_BYTES - 1, NULL, NULL);
    clock_gettime(CLOCK_MONOTONIC, &end);
    if (rc == 0 && (status == 200 || status == 206)) {
        struct stat st;
        long bytes = stat(path, &st) == 0 ? st.st_size : 0;
        double secs = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
        res->speed = secs > 0 ? bytes / secs : 0;
    } else {
        res->error = dpm_strdup("下载失败或元数据不可用");
    }
    free(path); free(url); free(base); free(dist);
    dpm_rmtree(tmpfile); free(tmpfile);
}

int cmd_change_all_mirrors(void) {
    size_t sc;
    RepositorySource *sources = read_sources(&sc);
    if (sc == 0) { fprintf(stderr, "错误: 没有配置软件源。\n"); return 1; }
    bool ubuntu = is_ubuntu_based();
    const MirrorCandidate *mirrors = ubuntu ? ubuntu_mirrors : debian_mirrors;
    size_t nmirrors = ubuntu ? sizeof(ubuntu_mirrors)/sizeof(MirrorCandidate) : sizeof(debian_mirrors)/sizeof(MirrorCandidate);
    char *arch = get_architecture();
    printf("系统类型: %s, 架构: %s\n", ubuntu ? "Ubuntu" : "Debian", arch);

    MirrorResult *results = calloc(nmirrors, sizeof(MirrorResult));
    for (size_t i = 0; i < nmirrors; i++) {
        results[i].mirror.name = mirrors[i].name;
        results[i].mirror.main_uri = mirrors[i].main_uri;
        results[i].mirror.security_uri = mirrors[i].security_uri;
        results[i].speed = 0;
        results[i].error = NULL;
    }
    /* 串行测速，用第一个适用源 */
    RepositorySource *sample = NULL;
    for (size_t i = 0; i < sc; i++) {
        if (sources[i].is_flat) continue;
        char *u = mirrors[0].main_uri;
        (void)u;
        sample = &sources[i];
        break;
    }
    if (!sample) { fprintf(stderr, "错误: 没有可用于测速的软件源。\n"); free(results); free(arch); free_sources(sources, sc); return 1; }
    printf("正在测试 %zu 个镜像的速度...\n", nmirrors);
    for (size_t i = 0; i < nmirrors; i++) {
        test_mirror(&results[i], sample, arch, NULL, ubuntu);
        if (results[i].error) printf("  %-16s 不可用: %s\n", results[i].mirror.name, results[i].error);
        else printf("  %-16s %.2f MB/s\n", results[i].mirror.name, results[i].speed / 1e6);
    }
    /* 选最快 */
    int best = -1;
    for (size_t i = 0; i < nmirrors; i++) if (!results[i].error && (best < 0 || results[i].speed > results[best].speed)) best = (int)i;
    if (best < 0) { fprintf(stderr, "错误: 没有可用的镜像。\n"); free(results); free(arch); free_sources(sources, sc); return 1; }
    printf("最快镜像: %s\n", results[best].mirror.name);
    if (!confirm_action("是否保存最快镜像源？[y/N] ")) {
        for (size_t i = 0; i < nmirrors; i++) free(results[i].error);
        free(results); free(arch); free_sources(sources, sc);
        return 0;
    }
    /* 替换所有 .list 中的 URI */
    char *uuid = dpm_uuid_hex();
    DIR *dir = opendir(SOURCE_DIR);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            if (!dpm_endswith(ent->d_name, ".list")) continue;
            char *full = dpm_path_join(SOURCE_DIR, ent->d_name);
            char *text = dpm_read_file_text(full);
            if (!text) { free(full); continue; }
            StrVec out; sv_init(&out);
            bool changed = false;
            char *save = NULL;
            int lineno = 0;
            (void)lineno;
            for (char *raw = strtok_r(text, "\n", &save); raw; raw = strtok_r(NULL, "\n", &save)) {
                char *line = dpm_strdup(raw);
                size_t pc;
                char **f = dpm_split_ws(line, &pc);
                if (pc >= 3 && dpm_streq(f[0], "deb")) {
                    size_t idx = 1;
                    if (dpm_startswith(f[idx], "[")) { while (idx < pc && !strchr(f[idx], ']')) idx++; idx++; }
                    if (idx < pc) {
                        /* 用简单字符串替换 URI token */
                        const char *newuri = mirror_uri_for(&results[best].mirror, f[idx], ubuntu);
                        if (!dpm_streq(f[idx], newuri)) {
                            char *p = strstr(line, f[idx]);
                            if (p) {
                                char *newline = malloc(strlen(line) - strlen(f[idx]) + strlen(newuri) + 1);
                                size_t off = (size_t)(p - line);
                                memcpy(newline, line, off);
                                strcpy(newline + off, newuri);
                                strcat(newline, p + strlen(f[idx]));
                                free(line); line = newline;
                                changed = true;
                            }
                        }
                    }
                }
                dpm_free_strv(f, pc);
                sv_push_owned(&out, line);
            }
            if (changed) {
                /* 备份 */
                char *bak = malloc(strlen(full) + strlen(uuid) + 40);
                sprintf(bak, "%s.change-all-mirrors-%s.bak", full, uuid);
                dpm_copy_file(full, bak);
                free(bak);
                char *content = sv_join(&out, "\n");
                char *final = dpm_strcat2(content, "\n");
                dpm_write_file(full, final, strlen(final));
                free(final); free(content);
            }
            sv_free(&out); free(text); free(full);
        }
        closedir(dir);
    }
    printf("已保存最快镜像源。\n");
    free(uuid);
    for (size_t i = 0; i < nmirrors; i++) free(results[i].error);
    free(results); free(arch); free_sources(sources, sc);
    return 0;
}
