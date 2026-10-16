/**
 * @file    app_avoid.h
 * @brief   避障分级策略（v2 M1：双路超声波 L/R，取有效侧最小距离）
 * @note    分级（阈值全部来自 g_cfg，可在 shell 在线改）：
 *            L0 通畅  d > slow_mm                 速度 ×1.00
 *            L1 减速  stop_mm < d ≤ slow_mm       速度线性降到 avoid_min_scale
 *            L2 停车  d ≤ stop_mm（带 hyst 回滞）  速度 ×0
 *            L3 失效  所有启用侧都无有效数据超过 avoid_invalid_ms → 速度 ×0
 *                     （fail-safe：测不到＝当有障碍）
 *          d = min(所有"当前有效"侧的距离)；无效侧不参与判定（也不会拉低速度）。
 *          单侧连续无效超过 us_fail_degrade_ms → 置 degraded（降级，E,USx_FAIL 待 M2 上报）；
 *          另一侧仍有效时避障照常工作（不因单侧损坏而停车）。
 * @version 0.1  (2026-09-24)
 */
#ifndef USER_APP_AVOID_H
#define USER_APP_AVOID_H

#include <stdint.h>

typedef enum {
  AVOID_L0 = 0,        /* 通畅 */
  AVOID_L1,            /* 减速 */
  AVOID_L2,            /* 停车 */
  AVOID_L3             /* 传感器失效 */
} avoid_level_t;

typedef struct {
  avoid_level_t level;
  uint16_t      scale;      /* 速度系数：千分比（1000 = ×1.0） */
  uint16_t      mm;         /* = min(有效侧)；全部无效时 = US_DIST_INVALID(0xFFFF) */
  uint8_t       valid;      /* 1 = 至少一侧有效 */
  uint16_t      mm_l;       /* 左前 US1 距离；无效/未启用 = US_DIST_INVALID(0xFFFF) */
  uint16_t      mm_r;       /* 右前 US2 距离；无效/未启用 = US_DIST_INVALID(0xFFFF) */
  uint16_t      net_l;      /* 左净空 = max(0, mm_l - avoid_stop_mm)；无效 = 0（M3 选边用） */
  uint16_t      net_r;      /* 右净空；无效 = 0 */
  uint8_t       degraded;   /* 1 = 单侧长时间失效已被忽略（降级标志） */
  uint8_t       fail_mask;  /* bit0 = 左前(US1)长时间失效，bit1 = 右前(US2)（M2 上报 E,USx_FAIL） */
} avoid_out_t;

void               app_avoid_task(void);        /* 20ms 周期任务 */
const avoid_out_t *app_avoid_out(void);
const char        *app_avoid_level_str(avoid_level_t lv);

#endif /* USER_APP_AVOID_H */
