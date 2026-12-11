/*
 * http.c - HTTP 下载（libcurl 封装）
 */
#include "dpm.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    FILE *f;
    char *mem;
    size_t len, cap;
    bool to_memory;
} WriteCtx;

/* 进度上下文：向 stderr 输出机器可解析进度行（GUI 依赖此协议） */
typedef struct {
    const char *label;
    double last_out;
} ProgCtx;

static double prog_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static int xferinfo_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                       curl_off_t ultotal, curl_off_t ulnow) {
    ProgCtx *pc = (ProgCtx *)clientp;
    (void)ultotal; (void)ulnow;
    if (!dpm_progress_enabled()) return 0;  /* 普通 CLI 不输出进度协议行 */
    double now = prog_now();
    if (now - pc->last_out < 0.15) return 0;  /* 无条件节流（dltotal=0 时旧条件失效会刷屏） */
    pc->last_out = now;
    int pct = (dltotal > 0) ? (int)(dlnow * 100 / dltotal) : -1;
    fprintf(stderr, "#dpm-progress download %d %s\n", pct, pc->label);
    fflush(stderr);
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
                      long range_start, long range_end, const char *ua) {
    CURL *curl = new_handle(ua);
    if (!curl) return -1;
    FILE *f = fopen(out_path, "wb");
    if (!f) { curl_easy_cleanup(curl); return -1; }
    WriteCtx ctx = { .f = f, .to_memory = false };
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    /* 进度输出（GUI 解析 #dpm-progress 行） */
    const char *label = strrchr(url, '/');
    label = label ? label + 1 : url;
    ProgCtx pctx = { .label = label, .last_out = 0 };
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
