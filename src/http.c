/*
 * http.c - HTTP 下载（libcurl 封装）
 */
#include "dpm.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    FILE *f;
    char *mem;
    size_t len, cap;
    bool to_memory;
} WriteCtx;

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
