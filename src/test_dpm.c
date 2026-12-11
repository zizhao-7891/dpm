/*
 * test_dpm.c - 核心算法单元测试
 */
#define _GNU_SOURCE
#include "dpm.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int passed = 0, failed = 0;
#define CHECK(cond, msg) do { if (cond) { passed++; } else { fprintf(stderr, "FAIL: %s\n", msg); failed++; } } while(0)

int main(void) {
    /* 版本比较 */
    CHECK(compare_versions("1.0", "1.0") == 0, "版本相等");
    CHECK(compare_versions("2.0", "1.0") > 0, "2.0 > 1.0");
    CHECK(compare_versions("1:1.0", "2.0") > 0, "epoch 优先");
    CHECK(compare_versions("1.0-2", "1.0-1") > 0, "revision 比较");
    CHECK(compare_versions("1.0~rc1", "1.0") < 0, "~ 排前");
    CHECK(compare_versions("1.10", "1.9") > 0, "数字段比较");
    CHECK(compare_versions("1.0+b1", "1.0") > 0, "+ 字符比较");
    /* 通配符 */
    CHECK(dpm_wildcard_match("python3", "python*"), "通配符 *");
    CHECK(dpm_wildcard_match("abc", "a?c"), "通配符 ?");
    CHECK(!dpm_wildcard_match("abcd", "a?c"), "通配符不匹配");
    CHECK(dpm_wildcard_match("foo", "*"), "全匹配");
    /* 包名匹配 */
    CHECK(dpm_pattern_match("libfoo:amd64", "libfoo"), "多架构后缀");
    CHECK(dpm_pattern_match("python3-pip", "python3-*"), "包名通配");
    /* 字符串工具 */
    CHECK(dpm_streq(dpm_trim("  hi  "), "hi"), "trim");
    CHECK(dpm_endswith("abc.tar.gz", ".gz"), "endswith");
    CHECK(dpm_startswith("https://x", "http"), "startswith");
    /* 依赖解析 */
    size_t gc;
    DepGroup *gs = parse_dep_groups("foo (>= 1.0), bar | baz", &gc);
    CHECK(gc == 2, "依赖组切分");
    CHECK(gs[0].alt_count == 1, "第一组1个候选");
    CHECK(gs[1].alt_count == 2, "第二组2个候选");
    CHECK(dpm_streq(gs[0].alts[0].name, "foo"), "候选名");
    CHECK(dpm_streq(gs[0].alts[0].relation, ">="), "关系符");
    CHECK(dpm_streq(gs[0].alts[0].version, "1.0"), "版本");
    CHECK(version_satisfies("1.5", &gs[0].alts[0]), "版本满足");
    CHECK(!version_satisfies("0.9", &gs[0].alts[0]), "版本不满足");
    free_dep_groups(gs, gc);
    /* 版本约束单段写法 */
    gs = parse_dep_groups("foo (>= 2.0)", &gc);
    CHECK(gc == 1 && gs[0].alts[0].relation && dpm_streq(gs[0].alts[0].relation, ">="), "括号约束");
    free_dep_groups(gs, gc);
    /* SHA256 */
    char *h = dpm_sha256_bytes((const unsigned char *)"abc", 3);
    CHECK(h && strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0, "SHA256 abc");
    free(h);
    /* JSON */
    JValue *o = j_new_obj();
    j_obj_set(o, "name", j_new_str("test"));
    j_obj_set(o, "count", j_new_num(3));
    JValue *arr = j_new_arr();
    j_arr_push(arr, j_new_str("a"));
    j_arr_push(arr, j_new_str("b"));
    j_obj_set(o, "items", arr);
    char *json = j_dump(o);
    CHECK(strstr(json, "\"name\":\"test\"") != NULL, "JSON dump name");
    JValue *back = j_parse(json);
    CHECK(back && dpm_streq(j_str(j_obj_get(back, "name")), "test"), "JSON parse name");
    CHECK(j_obj_get(back, "items") && j_obj_get(back, "items")->u.arr.count == 2, "JSON parse array");
    j_free(back); free(json); j_free(o);

    printf("测试完成: %d 通过, %d 失败\n", passed, failed);
    return failed > 0 ? 1 : 0;
}
