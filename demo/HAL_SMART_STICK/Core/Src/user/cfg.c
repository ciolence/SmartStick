/**
 * @file    cfg.c
 * @brief   参数表实现：默认值 / 表驱动读写 / 范围 + 交叉关系校验 / 列表打印
 * @note    v1 参数掉电丢失（不写 Flash）；cfg_save() 预留（CFG_ENABLE_NV_SAVE）
 * @version 0.1  (2026-09-24)
 */
#include <string.h>
#include <stdio.h>

#include "cfg.h"
#include "svc_log.h"

cfg_t g_cfg;

#define LOG_TAG "CFG "

static err_t cfg_validate(const char *context);   /* 交叉关系校验（定义见下方） */

/* ---------------- 参数表（新增参数请同步在此登记） ---------------- */
typedef struct {
  const char *name;
  int32_t    *pval;
  int32_t     vmin;
  int32_t     vmax;
  const char *unit;
} cfg_item_t;

#define CFG_ITEM(field, vmin, vmax, unit) \
  { #field, &g_cfg.field, (vmin), (vmax), (unit) }

static const cfg_item_t s_items[] = {
  /* 周期 */
  CFG_ITEM(imu_period_ms,        10,    1000, "ms"),
  CFG_ITEM(us_period_ms,         60,    5000, "ms"),
  CFG_ITEM(us_second_en,          0,       1, "0/1"),
  CFG_ITEM(batt_period_ms,      100,   10000, "ms"),
  CFG_ITEM(ui_period_ms,         50,    2000, "ms"),
  /* 避障 */
  CFG_ITEM(avoid_slow_mm,       300,    5000, "mm"),
  CFG_ITEM(avoid_stop_mm,       100,    3000, "mm"),
  CFG_ITEM(avoid_hyst_mm,         0,    2000, "mm"),
  CFG_ITEM(avoid_invalid_ms,     50,    3000, "ms"),
  CFG_ITEM(avoid_beep_ms,       100,    5000, "ms"),
  CFG_ITEM(avoid_min_scale,     100,    1000, "permille"),
  CFG_ITEM(avoid_stuck_ms,      200,   30000, "ms"),
  /* 超声波降级 / ★M3 绕行选边 */
  CFG_ITEM(us_fail_degrade_ms,  500,   30000, "ms"),
  CFG_ITEM(us_side_max_diff_mm,   0,    2000, "mm"),
  CFG_ITEM(us_side_min_clear_mm,  0,    5000, "mm"),
  /* ★绕行（现场调参最常动的 7 个） */
  CFG_ITEM(detour_enable,         0,       1, "0/1"),
  CFG_ITEM(detour_spin_ms,      100,    5000, "ms"),
  CFG_ITEM(detour_spin_duty,      0,    1000, "duty"),
  CFG_ITEM(detour_fwd_ms,       100,   10000, "ms"),
  CFG_ITEM(detour_retry,          0,      10, "times"),
  CFG_ITEM(detour_cooldown_ms,  500,   60000, "ms"),
  CFG_ITEM(detour_recheck_mm,   200,    5000, "mm"),
  /* 牵引 */
  CFG_ITEM(guide_base_duty,       0,    1000, "duty"),
  CFG_ITEM(motor_max_duty,        0,    1000, "duty"),
  CFG_ITEM(motor_min_duty,        0,     400, "duty"),
  CFG_ITEM(motor_ramp_per10ms,    1,     200, "duty/10ms"),
  CFG_ITEM(motor_trim_l,       -200,     200, "duty"),
  CFG_ITEM(motor_trim_r,       -200,     200, "duty"),
  CFG_ITEM(motor_l_invert,        0,       1, ""),
  CFG_ITEM(motor_r_invert,        0,       1, ""),
  /* 跌倒 */
  CFG_ITEM(fall_freefall_mg,    100,     900, "mg"),
  CFG_ITEM(fall_freefall_ms,     10,     200, "ms"),
  CFG_ITEM(fall_impact_mg,     1200,    8000, "mg"),
  CFG_ITEM(fall_tilt_deg10,     200,    1700, "0.1deg"),
  CFG_ITEM(fall_confirm_ms,     500,   10000, "ms"),
  CFG_ITEM(fall_cooldown_ms,   1000,   60000, "ms"),
  /* 电池 */
  CFG_ITEM(batt_div_ratio_x1e4, 10000, 100000, "x1e-4"),
  CFG_ITEM(batt_low_mv,          6000,  15000, "mV"),
  CFG_ITEM(batt_crit_mv,         5000,  14000, "mV"),
  CFG_ITEM(batt_avg_n,              1,     32, ""),
  /* 按键 */
  CFG_ITEM(key_debounce_ms,         5,    200, "ms"),
  CFG_ITEM(key_long_ms,           200,   5000, "ms"),
  CFG_ITEM(key_vlong_ms,          500,  10000, "ms"),
  /* 报警 */
  CFG_ITEM(alarm_dedup_ms,        200,  30000, "ms"),
  /* 蓝牙手机链路（v2 M2） */
  CFG_ITEM(link_tx_period_ms,     200,   5000, "ms"),
  CFG_ITEM(link_hb_timeout_ms,   2000,  60000, "ms"),
  CFG_ITEM(link_turn_max_ms,      100,   3000, "ms"),
  /* 磁力计校准 */
  CFG_ITEM(mag_off_x_x100,     -20000,  20000, "x100"),
  CFG_ITEM(mag_off_y_x100,     -20000,  20000, "x100"),
  CFG_ITEM(mag_off_z_x100,     -20000,  20000, "x100"),
  CFG_ITEM(mag_scale_x_x100,       10,    400, "x100"),
  CFG_ITEM(mag_scale_y_x100,       10,    400, "x100"),
  CFG_ITEM(mag_scale_z_x100,       10,    400, "x100")
};

#define CFG_ITEM_COUNT ((uint16_t)(sizeof(s_items) / sizeof(s_items[0])))

/* ---------------- 默认值 ---------------- */
void cfg_load_defaults(void)
{
  /* 周期 */
  g_cfg.imu_period_ms        = 20;
  g_cfg.us_period_ms         = 80;
  g_cfg.us_second_en         = 1;
  g_cfg.batt_period_ms       = 500;
  g_cfg.ui_period_ms         = 200;
  /* 避障 */
  g_cfg.avoid_slow_mm        = 1200;
  g_cfg.avoid_stop_mm        = 400;
  g_cfg.avoid_hyst_mm        = 200;
  g_cfg.avoid_invalid_ms     = 300;
  g_cfg.avoid_beep_ms        = 700;
  g_cfg.avoid_min_scale      = 250;
  g_cfg.avoid_stuck_ms       = 2000;
  /* 超声波降级 / ★M3 绕行选边 */
  g_cfg.us_fail_degrade_ms   = 3000;
  g_cfg.us_side_max_diff_mm  = 300;
  g_cfg.us_side_min_clear_mm = 600;
  /* ★绕行（默认关闭：现场 cfg set detour_enable 1 启用） */
  g_cfg.detour_enable        = 0;
  g_cfg.detour_spin_ms       = 700;
  g_cfg.detour_spin_duty     = 450;
  g_cfg.detour_fwd_ms        = 900;
  g_cfg.detour_retry         = 3;
  g_cfg.detour_cooldown_ms   = 3000;
  g_cfg.detour_recheck_mm    = 600;
  /* 牵引 */
  g_cfg.guide_base_duty      = 600;
  g_cfg.motor_max_duty       = 700;
  g_cfg.motor_min_duty       = 120;
  g_cfg.motor_ramp_per10ms   = 40;
  g_cfg.motor_trim_l         = 0;
  g_cfg.motor_trim_r         = 0;
  g_cfg.motor_l_invert       = 0;
  g_cfg.motor_r_invert       = 0;
  /* 跌倒 */
  g_cfg.fall_freefall_mg     = 400;
  g_cfg.fall_freefall_ms     = 30;
  g_cfg.fall_impact_mg       = 2200;
  g_cfg.fall_tilt_deg10      = 550;
  g_cfg.fall_confirm_ms      = 2000;
  g_cfg.fall_cooldown_ms     = 10000;
  /* 电池（暂按 3S 锂电：11.1V 标称 / 12.6V 满 / 9.0V 空） */
  g_cfg.batt_div_ratio_x1e4  = 43000;
  g_cfg.batt_low_mv          = 10500;
  g_cfg.batt_crit_mv         = 9900;
  g_cfg.batt_avg_n           = 8;
  /* 按键 */
  g_cfg.key_debounce_ms      = 20;
  g_cfg.key_long_ms          = 1000;
  g_cfg.key_vlong_ms         = 3000;
  /* 报警 */
  g_cfg.alarm_dedup_ms       = 5000;
  /* 蓝牙手机链路（v2 M2） */
  g_cfg.link_tx_period_ms    = 1000;
  g_cfg.link_hb_timeout_ms   = 10000;
  g_cfg.link_turn_max_ms     = 1500;
  /* 磁力计校准 */
  g_cfg.mag_off_x_x100       = 0;
  g_cfg.mag_off_y_x100       = 0;
  g_cfg.mag_off_z_x100       = 0;
  g_cfg.mag_scale_x_x100     = 100;
  g_cfg.mag_scale_y_x100     = 100;
  g_cfg.mag_scale_z_x100     = 100;
}

void cfg_init(void)
{
  err_t e;

  cfg_load_defaults();
  e = cfg_validate(NULL);
  if (e != ERR_OK) {
    err_record(MOD_CFG, e);
  }
  LOG_I(LOG_TAG, "cfg loaded: %u items, bounds+relations checked", (unsigned)CFG_ITEM_COUNT);
}

/* ---------------- 查找 ---------------- */
static const cfg_item_t *cfg_find(const char *key)
{
  uint16_t i;

  if (key == NULL) {
    return NULL;
  }
  for (i = 0u; i < CFG_ITEM_COUNT; i++) {
    if (strcmp(s_items[i].name, key) == 0) {
      return &s_items[i];
    }
  }
  return NULL;
}

/* ---------------- 交叉关系校验 ---------------- */
/**
 * @brief  校验参数之间必须成立的关系
 * @param  context 触发校验的键名；NULL = 默认配置/复位
 * @return ERR_OK / ERR_CFG_RELATION
 * @note   单值范围校验在 cfg_set / 参数表中完成；本函数只检查组合约束，
 *         失败时由 cfg_set 回滚到修改前的配置。
 */
static err_t cfg_validate(const char *context)
{
  const char *why = NULL;

  if (g_cfg.motor_min_duty > g_cfg.motor_max_duty) {
    why = "motor_min_duty <= motor_max_duty";
  } else if (g_cfg.avoid_stop_mm >= g_cfg.avoid_slow_mm) {
    why = "avoid_stop_mm < avoid_slow_mm";
  } else if (g_cfg.batt_crit_mv >= g_cfg.batt_low_mv) {
    why = "batt_crit_mv < batt_low_mv";
  } else if (g_cfg.detour_recheck_mm <
             (g_cfg.avoid_stop_mm + g_cfg.avoid_hyst_mm)) {
    /* 判通条件为 mm >= detour_recheck_mm；与回滞门限相等是安全的（默认即相等） */
    why = "detour_recheck_mm >= avoid_stop_mm + avoid_hyst_mm";
  }

  if (why != NULL) {
    if (context != NULL) {
      LOG_W(LOG_TAG, "%s change rejected: require %s", context, why);
    } else {
      LOG_W(LOG_TAG, "defaults: require %s", why);
    }
    return ERR_CFG_RELATION;
  }
  return ERR_OK;
}

/* ---------------- 读写 ---------------- */
err_t cfg_get(const char *key, int32_t *out)
{
  const cfg_item_t *it = cfg_find(key);

  if (it == NULL) {
    return ERR_CFG_KEY;
  }
  if (out == NULL) {
    return ERR_PARAM;
  }
  *out = *(it->pval);
  return ERR_OK;
}

err_t cfg_set(const char *key, int32_t value)
{
  const cfg_item_t *it = cfg_find(key);
  int32_t           old;
  err_t             e;

  if (it == NULL) {
    return ERR_CFG_KEY;
  }
  if ((value < it->vmin) || (value > it->vmax)) {
    LOG_W(LOG_TAG, "%s=%ld out of range [%ld,%ld]",
          it->name, (long)value, (long)it->vmin, (long)it->vmax);
    return ERR_CFG_RANGE;
  }

  /* 先临时应用，再校验交叉关系；失败则回滚，保证一次 cfg_set 原子生效 */
  old = *(it->pval);
  *(it->pval) = value;
  e = cfg_validate(it->name);
  if (e != ERR_OK) {
    *(it->pval) = old;
    return e;
  }

  LOG_I(LOG_TAG, "set %s=%ld %s", it->name, (long)value, it->unit);
  return ERR_OK;
}

void cfg_list(void)
{
  uint16_t i;

  LOG_I(LOG_TAG, "---- cfg (%u items) ----", (unsigned)CFG_ITEM_COUNT);
  for (i = 0u; i < CFG_ITEM_COUNT; i++) {
    LOG_I(LOG_TAG, "%-20s = %-8ld %s",
          s_items[i].name, (long)*(s_items[i].pval), s_items[i].unit);
  }
}

uint16_t cfg_count(void)
{
  return CFG_ITEM_COUNT;
}

const char *cfg_key_at(uint16_t idx)
{
  return (idx < CFG_ITEM_COUNT) ? s_items[idx].name : NULL;
}

err_t cfg_reset(void)
{
  err_t e;

  cfg_load_defaults();
  e = cfg_validate(NULL);
  LOG_I(LOG_TAG, "cfg reset to defaults (%s)", err_str(e));
  return e;
}

err_t cfg_save(void)
{
#if (CFG_ENABLE_NV_SAVE == 0)
  LOG_W(LOG_TAG, "cfg_save: NV storage disabled (CFG_ENABLE_NV_SAVE=0)");
  return ERR_UNSUPPORTED;
#else
  /* ★预留：使用 Flash 最后一页（0x0800FC00）保存参数快照，阶段 4 后段实现 */
  return ERR_UNSUPPORTED;
#endif
}
