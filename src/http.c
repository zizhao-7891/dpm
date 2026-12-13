/*
 * http.c - HTTP 下载（libcurl 封装）
 */
#include "dpm.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    FILE *f;
    char *mem;
    size_t len, cap;
    bool to_memory;
} WriteCtx;

/* 进度上下文：
   - GUI 模式：向 stderr 输出机器可解析 #dpm-progress 行
   - CLI 模式：向 stdout 输出人类可读进度条（仅包下载，索引下载不刷屏） */
typedef struct {
    const char *label;
    double last_out;
    double started;
    int last_pct;    /* 上次绘制的百分比：未推进则不重绘，避免刷屏 */
    bool human;      /* CLI 下是否显示人类可读进度条 */
    bool finished;
} ProgCtx;

static double prog_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* 人类可读下载进度条：
   下载中 "[1/12] htop [####----] 45% 剩余 8s 1.2 MB/s"
   完成态 "[1/12] htop [########] 100% 用时 3s 1.1 MB/s" —— \r 原地刷新。
   label 由调用方拼好（含 [i/n] 计数）；末段为时间 + 平均速度。 */
static void render_human_download(ProgCtx *pc, curl_off_t dltotal, curl_off_t dlnow, bool force_complete) {
    int pct = force_complete ? 100 : (dltotal > 0 ? (int)(dlnow * 100 / dltotal) : 0);
    if (pct > 100) pct = 100;
    char bar[32];
    dpm_render_bar(pct, bar, sizeof(bar));
    double elapsed = prog_now() - pc->started;
    double speed = elapsed > 0 ? (double)dlnow / elapsed : 0;
    char tlabel[48];  /* 含"剩余"/"用时"前缀的完整时间字段 */
    if (force_complete) {
        long sec = (long)elapsed;
        if (sec >= 60) snprintf(tlabel, sizeof(tlabel), "用时 %ldm%02lds", sec / 60, sec % 60);
        else           snprintf(tlabel, sizeof(tlabel), "用时 %lds", sec);
    } else if (speed > 0 && dltotal > dlnow) {
        long rem = (long)((double)(dltotal - dlnow) / speed);
        if (rem >= 3600)      snprintf(tlabel, sizeof(tlabel), "剩余 %ldh%02ldm%02lds", rem / 3600, (rem % 3600) / 60, rem % 60);
        else if (rem >= 60)   snprintf(tlabel, sizeof(tlabel), "剩余 %ldm%02lds", rem / 60, rem % 60);
        else                  snprintf(tlabel, sizeof(tlabel), "剩余 %lds", rem);
    } else {
        snprintf(tlabel, sizeof(tlabel), "计算中");
    }
    char spd[32];
    if (speed >= 1024 * 1024) snprintf(spd, sizeof(spd), " %.2f MB/s", speed / 1024 / 1024);
    else if (speed > 0)       snprintf(spd, sizeof(spd), " %.0f KB/s", speed / 1024);
    else                      spd[0] = '\0';
    printf("\r%s [%s] %3d%% %s%s\033[K", pc->label, bar, pct, tlabel, spd);
    fflush(stdout);
}

static int xferinfo_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                       curl_off_t ultotal, curl_off_t ulnow) {
    ProgCtx *pc = (ProgCtx *)clientp;
    (void)ultotal; (void)ulnow;
    double now = prog_now();
    if (now - pc->last_out < 0.25) return 0;  /* 节流：0.25s 一次，降低刷新频率 */
    int pct = (dltotal > 0) ? (int)(dlnow * 100 / dltotal) : 0;
    if (pct > 100) pct = 100;
    if (dpm_progress_enabled()) {
        pc->last_out = now;
        fprintf(stderr, "#dpm-progress download %d %s\n", pct, pc->label);
        fflush(stderr);
    } else if (pc->human) {
        /* 仅在百分比真正推进时重绘，同一进度不反复刷屏 */
        if (pct != pc->last_pct) {
            pc->last_out = now;
            pc->last_pct = pct;
            render_human_download(pc, dltotal, dlnow, false);
        }
    }
    return 0;
}

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    WriteCtx *ctx = (WriteCtx *)userdata;
    size_t n = size * nmemb;
    if (ctx->to_memory) {
        if (ctx->len + n + 1 > ctx->cap) {
            size_t newcap = (ctx->len + n + 1) * 2;
            char *p = realloc(ctx->mem, newcap);
            if (!p) return 0;
            ctx->mem = p; ctx->cap = newcap;
        }
        memcpy(ctx->mem + ctx->len, ptr, n);
        ctx->len += n;
        ctx->mem[ctx->len] = '\0';
    } else if (ctx->f) {
        fwrite(ptr, 1, n, ctx->f);
    }
    return n;
}

static CURL *new_handle(const char *ua) {
    CURL *curl = curl_easy_init();
    if (!curl) return NULL;
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 900L);  /* 15 分钟 */
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua ? ua : "dpm/0.1 (C port)");
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);  /*  ourselves 检查状态码 */
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    return curl;
}

int dpm_http_download(const char *url, const char *out_path, long *http_status,
                      long range_start, long range_end, const char *ua, const char *display_label) {
    CURL *curl = new_handle(ua);
    if (!curl) return -1;
    FILE *f = fopen(out_path, "wb");
    if (!f) { curl_easy_cleanup(curl); return -1; }
    WriteCtx ctx = { .f = f, .to_memory = false };
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    /* 进度输出：GUI 解析 #dpm-progress 行；CLI 仅对 .deb 包显示人类可读进度条，
       索引（InRelease/Packages）保持静默，避免与"正在更新索引"总进度条重复刷屏 */
    const char *basename = strrchr(url, '/');
    basename = basename ? basename + 1 : url;
    bool is_package = dpm_endswith(basename, ".deb");
    /* 显示用标签：优先用调用方给的包名（如 htop），否则从 URL 提取并去 .deb。
       非包下载（索引）不显示人类可读进度条。 */
    char label_buf[256];
    if (display_label && *display_label) {
        snprintf(label_buf, sizeof(label_buf), "%s", display_label);
    } else {
        snprintf(label_buf, sizeof(label_buf), "%s", basename);
        size_t dl = strlen(label_buf);
        if (dl > 4 && dpm_endswith(label_buf, ".deb")) label_buf[dl - 4] = '\0';
    }
    /* 人类进度条仅在 stdout 是终端时绘制：管道/重定向/GUI 捕获下 \r 会变成
       一堆控制字符刷屏，此时保持静默（GUI 有自己的 #dpm-progress 协议行）。 */
    ProgCtx pctx = { .label = label_buf, .last_out = 0, .started = prog_now(),
                     .last_pct = -1,
                     .human = is_package && !dpm_progress_enabled() && isatty(STDOUT_FILENO),
                     .finished = false };
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferinfo_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &pctx);
    struct curl_slist *headers = NULL;
    if (range_start >= 0) {
        char range[64];
        if (range_end >= range_start)
            snprintf(range, sizeof(range), "Range: bytes=%ld-%ld", range_start, range_end);
        else
            snprintf(range, sizeof(range), "Range: bytes=%ld-", range_start);
        headers = curl_slist_append(headers, range);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }
    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    if (http_status) *http_status = code;
    /* CLI 包下载完成：画满进度条并换行，让后续"已下载:"输出另起一行 */
    if (pctx.human && rc == CURLE_OK && code >= 200 && code < 300) {
        curl_off_t total = 0;
        curl_easy_getinfo(curl, CURLINFO_SIZE_DOWNLOAD_T, &total);
        render_human_download(&pctx, total, total, true);
        printf("\n");
        fflush(stdout);
    }
    if (headers) curl_slist_free_all(headers);
    fclose(f);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        if (g_ctx.verbose) fprintf(stderr, "[verbose] 下载失败 %s: %s\n", url, curl_easy_strerror(rc));
        return -1;
    }
    /* 成功状态：2xx；Range 请求 206 也算成功 */
    if (!(code >= 200 && code < 300)) return -1;
    return 0;
}

char *dpm_http_get(const char *url, size_t *out_len, const char *ua) {
    CURL *curl = new_handle(ua);
    if (!curl) return NULL;
    WriteCtx ctx = { .mem = malloc(1), .len = 0, .cap = 1, .to_memory = true };
    ctx.mem[0] = '\0';
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK || !(code >= 200 && code < 300)) {
        free(ctx.mem);
        return NULL;
    }
    if (out_len) *out_len = ctx.len;
    return ctx.mem;
}

/* 快速探测 URL 可达性（HEAD 请求）；返回 HTTP 状态码（>=200 可用），不可达返回 -1 */
long dpm_http_probe(const char *url, long timeout_sec) {
    CURL *curl = new_handle(NULL);
    if (!curl) return -1;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_sec > 0 ? timeout_sec : 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, timeout_sec > 0 ? timeout_sec : 5L);
    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) return -1;
    return code;
}
