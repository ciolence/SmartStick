/**
 * @file    app_avoid.c
 * @brief   避障分级策略实现（v2 M1：双路输入 + 单侧失效降级；含回滞与 fail-safe）
 * @version 0.1  (2026-09-24)
 */
#include <stdio.h>

#include "app_avoid.h"
#include "svc_log.h"
#include "bsp_time.h"
#include "drv_us.h"
#include "cfg.h"
#include "board.h"

#define LOG_TAG "AVD "

static avoid_out_t s_out;
static uint32_t    s_invalid_start;                 /* 全部启用侧均无效的起始时刻（0 = 有有效数据） */
static uint8_t     s_stopped;                       /* 已进入停车状态 → 启用回滞 */
static uint32_t    s_side_inv_start[US_CH_NUM];     /* 每侧无效起始时刻 */
static uint8_t     s_side_fail[US_CH_NUM];          /* 每侧长时间无效 → 降级标志 */

/* 净空：距停车阈值还有多少余量（M3 选边用） */
static uint16_t us_net_mm(uint16_t d)
{
  uint16_t stop = (uint16_t)g_cfg.avoid_stop_mm;

  return ((d == US_DIST_INVALID) || (d <= stop)) ? 0u : (uint16_t)(d - stop);
}

void app_avoid_task(void)
{
  uint32_t now      = bsp_time_ms();
  uint16_t dmin     = US_DIST_INVALID;
  uint8_t  any_valid = 0u;
  uint8_t  ch;

  /* ---------- 两路输入：维护单侧无效/降级计时，取有效侧最小值 ---------- */
  for (ch = 0u; ch < US_CH_NUM; ch++) {
    uint16_t d;
    uint8_t  v;

    if (us_ch_active(ch) == 0u) {
      continue;                                 /* 未启用（单路模式只有 L） */
    }
    d = us_get_mm(ch);
    v = (uint8_t)((us_is_valid(ch) != 0u) && (d != US_DIST_INVALID));

    if (v != 0u) {
      if ((s_side_fail[ch] != 0u) || (s_side_inv_start[ch] != 0u)) {
        LOG_I(LOG_TAG, "US%u recovered", (unsigned)(ch + 1u));
      }
      s_side_inv_start[ch] = 0u;
      s_side_fail[ch]      = 0u;
      any_valid            = 1u;
      if (d < dmin) {
        dmin = d;
      }
    } else {
      if (s_side_inv_start[ch] == 0u) {
        s_side_inv_start[ch] = now;
      } else if ((s_side_fail[ch] == 0u) &&
                 (bsp_time_expired(s_side_inv_start[ch], (uint32_t)g_cfg.us_fail_degrade_ms) != 0u)) {
        s_side_fail[ch] = 1u;                   /* 单侧长时间失效 → 忽略该侧（降级） */
        LOG_W(LOG_TAG, "US%u fail >%ldms -> ignore side (degraded)",
              (unsigned)(ch + 1u), (long)g_cfg.us_fail_degrade_ms);
      }
    }
  }

  /* ---------- 输出镜像（供 UI 显示 / M2 协议上报） ---------- */
  s_out.mm_l     = (us_ch_active(US_CH_L) != 0u) ? us_get_mm(US_CH_L) : US_DIST_INVALID;
  s_out.mm_r     = (us_ch_active(US_CH_R) != 0u) ? us_get_mm(US_CH_R) : US_DIST_INVALID;
  s_out.net_l    = us_net_mm(s_out.mm_l);
  s_out.net_r    = us_net_mm(s_out.mm_r);
  s_out.fail_mask = (uint8_t)(((s_side_fail[US_CH_L] != 0u) ? 0x01u : 0u) |
                              ((s_side_fail[US_CH_R] != 0u) ? 0x02u : 0u));
  s_out.degraded = (s_out.fail_mask != 0u) ? 1u : 0u;

  /* ---------- 全部无效：fail-safe ---------- */
  if (any_valid == 0u) {
    if (s_invalid_start == 0u) {
      s_invalid_start = now;
    }
    if (bsp_time_expired(s_invalid_start, (uint32_t)g_cfg.avoid_invalid_ms) != 0u) {
      if (s_out.level != AVOID_L3) {
        LOG_W(LOG_TAG, "L3 sensor fail: no valid echo for %ldms -> treat as obstacle",
              (long)g_cfg.avoid_invalid_ms);
      }
      s_out.level = AVOID_L3;
      s_out.scale = 0u;
      s_out.mm    = US_DIST_INVALID;
      s_out.valid = 0u;
      s_stopped   = 1u;
    }
    /* 未超时：维持上一次等级（单次丢回波不打断牵引） */
    return;
  }
  s_invalid_start = 0u;
  s_out.valid     = 1u;
  s_out.mm        = dmin;

  /* ---------- 回滞：停车后必须真正退出危险区才恢复 ---------- */
  if (s_stopped != 0u) {
    uint16_t clear_mm = (uint16_t)((uint16_t)g_cfg.avoid_stop_mm +
                                   (uint16_t)g_cfg.avoid_hyst_mm);

    if (dmin > clear_mm) {
      s_stopped = 0u;
      LOG_I(LOG_TAG, "obstacle cleared: %umm > %umm", (unsigned)dmin, (unsigned)clear_mm);
    } else {
      s_out.level = AVOID_L2;
      s_out.scale = 0u;
      return;
    }
  }

  /* ---------- 三级判定（dmin = 有效侧最小距离） ---------- */
  if (dmin > (uint16_t)g_cfg.avoid_slow_mm) {
    s_out.level = AVOID_L0;
    s_out.scale = 1000u;
  } else if (dmin > (uint16_t)g_cfg.avoid_stop_mm) {
    /* 线性减速：stop_mm → avoid_min_scale，slow_mm → 1000 */
    uint32_t span  = (uint32_t)((uint16_t)g_cfg.avoid_slow_mm - (uint16_t)g_cfg.avoid_stop_mm);
    uint32_t over  = (uint32_t)(dmin - (uint16_t)g_cfg.avoid_stop_mm);
    uint32_t smin  = (uint32_t)g_cfg.avoid_min_scale;
    uint32_t scale = (span == 0u) ? 1000u : (smin + ((1000u - smin) * over) / span);

    s_out.level = AVOID_L1;
    s_out.scale = (uint16_t)((scale > 1000u) ? 1000u : scale);
  } else {
    s_out.level = AVOID_L2;
    s_out.scale = 0u;
    s_stopped   = 1u;
  }
}

const avoid_out_t *app_avoid_out(void)
{
  return &s_out;
}

const char *app_avoid_level_str(avoid_level_t lv)
{
  static const char *const n[4] = { "L0 clear", "L1 slow", "L2 stop", "L3 fail" };

  return ((uint8_t)lv < 4u) ? n[lv] : "?";
}
