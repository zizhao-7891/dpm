/*
 * ratings.h - dpm 本地软件评分（用户打分，持久化到用户配置目录）
 */
#ifndef DPM_RATINGS_H
#define DPM_RATINGS_H

#include <stdbool.h>

/* 取某包评分：avg=平均分(0-5, -1 表示无评分)，count=评分人数，user=当前用户打分(0 未打) */
void ratings_get(const char *pkg, double *avg, int *count, int *user);

/* 当前用户给某包打分(1-5)，返回是否成功 */
bool ratings_set(const char *pkg, int stars);

/* 评分文件路径（用于展示/调试） */
char *ratings_path(void);

#endif
