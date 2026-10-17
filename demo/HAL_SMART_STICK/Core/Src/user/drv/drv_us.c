/**
 * @file    drv_us.c
 * @brief   HC-SR04 超声波驱动实现（v2 M1：双路 L/R，交替触发）
 * @version 0.1  (2026-09-24)
 */
#include <stdio.h>
#include <string.h>

#include "drv_us.h"
#include "svc_log.h"
#include "svc_shell.h"
#include "bsp_gpio.h"
#include "bsp_time.h"
#include "cfg.h"
#include "board.h"

#define LOG_TAG "US  "

#define US_ECHO_TIMEOUT_MS   40u      /* 4m 回波约 23ms，40ms 足够 */
#define US_FILTER_N          3u       /* 中值滤波点数 */

typedef struct {
  uint8_t  state;              /* 0 = 空闲，1 = 等待回波 */
  uint8_t  got_rise;           /* 已捕获上升沿 */
  uint8_t  done;               /* 一次测量已完成待消化 */
  uint16_t t_rise;
  uint16_t width_us;
  uint32_t trig_ms;            /* 触发时刻（毫秒，用于超时判定） */
  uint16_t raw_mm;             /* 本次换算结果 */
  uint16_t filt_mm;            /* 中值滤波后 */
  uint16_t buf[US_FILTER_N];   /* 滤波窗口 */
  uint8_t  buf_n;
  uint8_t  valid;
  uint32_t ok_cnt;
  uint32_t err_cnt;
  uint32_t ok_ms;
} us_ctx_t;

static us_ctx_t s_us[US_CH_NUM];
static uint8_t  s_next_ch = US_CH_L;   /* 下一次触发的通道（L/R 交替） */
static uint32_t s_last_trig_ms;        /* 上次触发时刻（任意一路，用于节流） */

/* ---- 非阻塞监视（shell: us mon / us2 mon） ---- */
#define US_MON_PERIOD_MS  150u
#define US_MON_MAX        20
static uint8_t  s_mon_active;
static uint8_t  s_mon_cnt;             /* 0 = 持续，直到下一次 us/us2 查询 */
static uint8_t  s_mon_nch;
static uint8_t  s_mon_ch[US_CH_NUM];
static uint32_t s_mon_idx;
static uint32_t s_mon_next_ms;

static void us_mon_service(void);      /* 由 us_update 推进，命令内不等待 */

static const char *us_ch_tag(uint8_t ch)
{
  return (ch == US_CH_L) ? "L" : "R";
}

/* ---------------- 通道可用性 ---------------- */
uint8_t us_ch_active(uint8_t ch)
{
  if (ch == US_CH_L) {
    return (BOARD_US1_READY == 1) ? 1u : 0u;
  }
  if (ch == US_CH_R) {
#if (BOARD_US2_READY == 1)
    return (g_cfg.us_second_en != 0) ? 1u : 0u;
#else
    return 0u;
#endif
  }
  return 0u;
}

static uint8_t us_next_active(uint8_t ch)
{
  uint8_t i;

  for (i = 1u; i <= US_CH_NUM; i++) {
    uint8_t c = (uint8_t)((ch + i) % US_CH_NUM);

    if (us_ch_active(c) != 0u) {
      return c;
    }
  }
  return ch;
}

/* ---------------- 内部：触发一次测距（阻塞 10µs，可接受） ---------------- */
static void us_trigger(uint8_t ch)
{
  us_ctx_t *c = &s_us[ch];
  uint16_t  t0;

  c->got_rise = 0u;
  c->done     = 0u;

  if (ch == US_CH_L) {
    bsp_us_trig(1u);
  } else {
    bsp_us2_trig(1u);
  }
  t0 = bsp_time_us_raw();
  while (bsp_time_us_diff(bsp_time_us_raw(), t0) < US_TRIG_PULSE_US) {
    /* 忙等 10µs（TIM4 计数，回绕安全） */
  }
  if (ch == US_CH_L) {
    bsp_us_trig(0u);
  } else {
    bsp_us2_trig(0u);
  }

  c->trig_ms     = bsp_time_ms();
  c->state       = 1u;
  s_last_trig_ms = c->trig_ms;
}

/* ---------------- 内部：中值滤波 ---------------- */
static uint16_t us_median3(uint16_t a, uint16_t b, uint16_t c)
{
  uint16_t t;

  if (a > b) { t = a; a = b; b = t; }
  if (b > c) { t = b; b = c; c = t; }
  if (a > b) { t = a; a = b; b = t; }
  return b;
}

static void us_filter_push(us_ctx_t *c, uint16_t mm)
{
  if (c->buf_n < US_FILTER_N) {
    c->buf[c->buf_n++] = mm;
  } else {
    c->buf[0] = c->buf[1];
    c->buf[1] = c->buf[2];
    c->buf[2] = mm;
  }
  if (c->buf_n >= 3u) {
    uint8_t n = c->buf_n;

    c->filt_mm = us_median3(c->buf[n - 1u], c->buf[n - 2u], c->buf[n - 3u]);
  } else {
    c->filt_mm = c->buf[c->buf_n - 1u];
  }
}

/* ---------------- 内部：消化一次测量结果 ---------------- */
static void us_consume(uint8_t ch)
{
  us_ctx_t   *c   = &s_us[ch];
  const char *tag = us_ch_tag(ch);
  uint32_t    mm;

  c->done  = 0u;
  c->state = 0u;

  if (c->width_us == 0u) {
    c->valid = 0u;
    c->err_cnt++;
    err_record(MOD_US, ERR_US_NO_ECHO);
    LOG_D(LOG_TAG, "%s no echo (timeout) err=%lu", tag, (unsigned long)c->err_cnt);
    return;
  }

  /* 距离(mm) = 回波宽度(µs) × 10 / 58  （先乘后除，避免精度损失） */
  mm = ((uint32_t)c->width_us * 10u) / US_US_PER_CM;

  if (mm < (uint32_t)US_MIN_MM) {
    c->valid = 0u;                 /* 过近：回波不可信，按"有障碍"处理 */
    c->err_cnt++;
    err_record(MOD_US, ERR_US_RANGE);
    LOG_D(LOG_TAG, "%s too close: %lumm (%uus)", tag, (unsigned long)mm, (unsigned)c->width_us);
    return;
  }
  if (mm > (uint32_t)US_MAX_MM) {
    mm = (uint32_t)US_MAX_MM;      /* 超量程 → 饱和为"远"，视为无障碍 */
  }

  c->raw_mm = (uint16_t)mm;
  us_filter_push(c, (uint16_t)mm);
  c->valid  = 1u;
  c->ok_cnt++;
  c->ok_ms  = bsp_time_ms();
}

/* ---------------- 对外接口 ---------------- */
err_t us_init(void)
{
  memset(s_us, 0, sizeof(s_us));
  s_next_ch      = US_CH_L;
  s_last_trig_ms = 0u;

#if (BOARD_US1_READY == 0)
  LOG_W(LOG_TAG, "TRIG/ECHO pins not configured in CubeMX -> %s", err_str(ERR_US_NOT_CFG));
  err_record(MOD_US, ERR_US_NOT_CFG);
  return ERR_US_NOT_CFG;
#else
  bsp_us_trig(0u);                     /* TRIG 拉低待命 */
#if (BOARD_US2_READY == 1)
  bsp_us2_trig(0u);
#endif
  {
    long per = (us_ch_active(US_CH_R) != 0u) ? (long)(g_cfg.us_period_ms * 2)
                                             : (long)g_cfg.us_period_ms;

    LOG_I(LOG_TAG, "init ok: L=PA0/PA1(EXTI1) R=%s, trigger every %ldms (per-ch refresh %ldms)",
          (us_ch_active(US_CH_R) != 0u) ? "PA2/PA3(EXTI3) on" : "off",
          (long)g_cfg.us_period_ms, per);
  }
  return ERR_OK;
#endif
}

err_t us_update(void)
{
#if (BOARD_US1_READY == 0)
  us_mon_service();
  return ERR_US_NOT_CFG;
#else
  uint8_t ch;

  /* 1) 两路都要服务：先消化已完成的结果 */
  for (ch = 0u; ch < US_CH_NUM; ch++) {
    if (us_ch_active(ch) == 0u) {
      continue;
    }
    if (s_us[ch].done != 0u) {
      us_consume(ch);
    } else if ((s_us[ch].state != 0u) &&
               (bsp_time_expired(s_us[ch].trig_ms, US_ECHO_TIMEOUT_MS) != 0u)) {
      s_us[ch].width_us = 0u;        /* 标记为无回波 */
      s_us[ch].done     = 1u;
    }
  }

  /* 1b) 非阻塞监视：按固定间隔打印当前缓存值（不在 shell 命令里 Delay） */
  us_mon_service();

  /* 2) 节流：距上次触发（任意一路）超过 us_period_ms → 触发下一路（L/R 交替） */
  if ((s_last_trig_ms == 0u) ||
      (bsp_time_expired(s_last_trig_ms, (uint32_t)g_cfg.us_period_ms) != 0u)) {
    if (us_ch_active(s_next_ch) == 0u) {
      s_next_ch = us_next_active(s_next_ch);    /* 对端被 shell 关掉 → 回落单路 */
    }
    ch = s_next_ch;
    if ((s_us[ch].state == 0u) && (s_us[ch].done == 0u)) {
      us_trigger(ch);
      s_next_ch = us_next_active(ch);
    }
  }
  return ERR_OK;
#endif
}

uint16_t us_get_mm(uint8_t ch)
{
  if (ch >= US_CH_NUM) {
    return US_DIST_INVALID;
  }
  return (s_us[ch].valid != 0u) ? s_us[ch].filt_mm : US_DIST_INVALID;
}

uint8_t us_is_valid(uint8_t ch)
{
  return (ch < US_CH_NUM) ? s_us[ch].valid : 0u;
}

uint16_t us_get_raw_mm(uint8_t ch)
{
  return (ch < US_CH_NUM) ? s_us[ch].raw_mm : 0u;
}

uint32_t us_get_ok_count(uint8_t ch)
{
  return (ch < US_CH_NUM) ? s_us[ch].ok_cnt : 0u;
}

uint32_t us_get_err_count(uint8_t ch)
{
  return (ch < US_CH_NUM) ? s_us[ch].err_cnt : 0u;
}

uint32_t us_get_last_ms(uint8_t ch)
{
  return (ch < US_CH_NUM) ? s_us[ch].ok_ms : 0u;
}

static void us_side_selftest(uint8_t ch, char *b, uint16_t n)
{
  const char *tag = us_ch_tag(ch);

  if (us_ch_active(ch) == 0u) {
    (void)snprintf(b, n, "%s:off", tag);
  } else if (s_us[ch].ok_cnt == 0u) {
    (void)snprintf(b, n, "%s:no-echo(err=%lu)", tag, (unsigned long)s_us[ch].err_cnt);
  } else {
    (void)snprintf(b, n, "%s:%umm raw=%umm ok=%lu err=%lu",
                   tag, (unsigned)us_get_mm(ch), (unsigned)s_us[ch].raw_mm,
                   (unsigned long)s_us[ch].ok_cnt, (unsigned long)s_us[ch].err_cnt);
  }
}

err_t us_selftest(char *out, uint16_t n)
{
  char    l[56];
  char    r[56];
  uint8_t any_ok;

  if ((out == NULL) || (n == 0u)) {
    return ERR_PARAM;
  }
#if (BOARD_US1_READY == 0)
  (void)snprintf(out, n, "FAIL: TRIG/ECHO not configured (see CUBEMX_GUIDE 4.10)");
  return ERR_US_NOT_CFG;
#else
  us_side_selftest(US_CH_L, l, sizeof(l));
  us_side_selftest(US_CH_R, r, sizeof(r));

  any_ok = 0u;
  if ((us_ch_active(US_CH_L) != 0u) && (s_us[US_CH_L].ok_cnt != 0u)) {
    any_ok = 1u;
  }
  if ((us_ch_active(US_CH_R) != 0u) && (s_us[US_CH_R].ok_cnt != 0u)) {
    any_ok = 1u;
  }

  if (any_ok == 0u) {
    (void)snprintf(out, n,
                   "FAIL: no valid echo [%s | %s] - check 5V, divider 2k2/3k3, TRIG/ECHO wiring",
                   l, r);
    return ERR_US_NO_ECHO;
  }
  (void)snprintf(out, n, "OK [%s | %s]", l, r);
  return ERR_OK;
#endif
}

/* ==================== shell 命令 ==================== */
static void us_log_side(uint8_t ch, int32_t idx)
{
  const char *tag = us_ch_tag(ch);
  us_ctx_t   *c   = &s_us[ch];
  char        pfx[12];

  if (us_ch_active(ch) == 0u) {
    LOG_I(LOG_TAG, "%s off (us_second_en=0 or PA2/PA3 not configured)", tag);
    return;
  }
  if (idx >= 0) {
    (void)snprintf(pfx, sizeof(pfx), "[%ld] ", (long)idx);
  } else {
    pfx[0] = '\0';
  }

  if (us_get_mm(ch) == US_DIST_INVALID) {
    LOG_W(LOG_TAG, "%s%s invalid: no echo / too close  (ok=%lu err=%lu)",
          pfx, tag, (unsigned long)c->ok_cnt, (unsigned long)c->err_cnt);
  } else if (idx >= 0) {
    LOG_I(LOG_TAG, "%s%s %u mm  (raw %u mm)", pfx, tag,
          (unsigned)us_get_mm(ch), (unsigned)c->raw_mm);
  } else {
    LOG_I(LOG_TAG, "%s: %u mm  raw=%u mm  valid=%u  ok=%lu err=%lu  last=%lums ago",
          tag, (unsigned)us_get_mm(ch), (unsigned)c->raw_mm, (unsigned)c->valid,
          (unsigned long)c->ok_cnt, (unsigned long)c->err_cnt,
          (unsigned long)(bsp_time_ms() - c->ok_ms));
  }
}

/* 打印一帧监视数据并推进计数；由 us_update 或命令入口调用 */
static void us_mon_emit(void)
{
  uint8_t k;

  for (k = 0u; k < s_mon_nch; k++) {
    us_log_side(s_mon_ch[k], (int32_t)s_mon_idx);
  }
  s_mon_idx++;

  if ((s_mon_cnt != 0u) && (s_mon_idx >= (uint32_t)s_mon_cnt)) {
    s_mon_active = 0u;                   /* 有限次数：打完自动停 */
  } else {
    s_mon_next_ms = bsp_time_ms();       /* 0 = 持续，直到下一次 us/us2 查询 */
  }
}

static void us_mon_service(void)
{
  if ((s_mon_active == 0u) ||
      (bsp_time_expired(s_mon_next_ms, US_MON_PERIOD_MS) == 0u)) {
    return;
  }
  us_mon_emit();
}

static int us_mon(const uint8_t *chs, uint8_t nch, int argc, char **argv)
{
  int32_t cnt = 5;
  uint8_t k;

  if ((argc >= 3) && (svc_shell_parse_i32(argv[2], &cnt) == 0u)) {
    return ERR_SHELL_ARG;
  }
  if (cnt < 0) { cnt = 1; }              /* 负数按旧行为按 1 次处理 */
  if (cnt > (int32_t)US_MON_MAX) { cnt = (int32_t)US_MON_MAX; }

  s_mon_nch = nch;
  for (k = 0u; k < nch; k++) {
    s_mon_ch[k] = chs[k];
  }
  s_mon_cnt     = (uint8_t)cnt;
  s_mon_idx     = 0u;
  s_mon_active  = 1u;
  s_mon_next_ms = bsp_time_ms();
  us_mon_emit();                         /* 立即打第 0 帧，后续由 us_update 推进 */
  return ERR_OK;
}

/* us           读两路当前值（L=左前 US1, R=右前 US2）
 * us mon [n]   两路按 150ms 间隔打印（默认 5，最多 20；0 = 持续），非阻塞 —— 便于移动目标观察
 */
static int cmd_us(int argc, char **argv)
{
  static const uint8_t both[2] = { US_CH_L, US_CH_R };

  if ((argc >= 2) && (strcmp(argv[1], "mon") == 0)) {
    return us_mon(both, 2u, argc, argv);
  }
  s_mon_active = 0u;                     /* 单次查询：顺带停止后台监视 */
  us_log_side(US_CH_L, -1);
  us_log_side(US_CH_R, -1);
  return ERR_OK;
}

/* us2          只读第二路（接线/排查用）
 * us2 mon [n]  第二路连续打印 n 次
 */
static int cmd_us2(int argc, char **argv)
{
  static const uint8_t only_r[1] = { US_CH_R };

  if ((argc >= 2) && (strcmp(argv[1], "mon") == 0)) {
    return us_mon(only_r, 1u, argc, argv);
  }
  s_mon_active = 0u;                     /* 单次查询：顺带停止后台监视 */
  us_log_side(US_CH_R, -1);
  return ERR_OK;
}

static const shell_cmd_t s_us_cmds[] = {
  { "us",  "us | us mon [n=5]   - L:PA0/1 R:PA2/3 (0=continuous)", cmd_us },
  { "us2", "us2 | us2 mon [n=5] - US2 PA2/PA3 only (0=continuous)", cmd_us2 }
};

err_t us_shell_register(void)
{
  return svc_shell_register_table(s_us_cmds,
                                  (uint16_t)(sizeof(s_us_cmds) / sizeof(s_us_cmds[0])));
}

/* ==================== EXTI 回调（ISR 上下文：只存时间戳） ==================== */
#if (BOARD_US1_READY == 1) || (BOARD_US2_READY == 1)
static void us_isr_edge(uint8_t ch, uint8_t high)
{
  us_ctx_t *c = &s_us[ch];
  uint16_t  t = bsp_time_us_raw();

  if (high != 0u) {                    /* 上升沿 */
    c->t_rise   = t;
    c->got_rise = 1u;
  } else if (c->got_rise != 0u) {      /* 下降沿 */
    c->width_us = bsp_time_us_diff(t, c->t_rise);
    c->got_rise = 0u;
    c->done     = 1u;
  }
}
#endif

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
#if (BOARD_US1_READY == 1)
  if (GPIO_Pin == US1_ECHO_PIN) {
    us_isr_edge(US_CH_L, bsp_us_echo());
    return;
  }
#endif
#if (BOARD_US2_READY == 1)
  if (GPIO_Pin == US2_ECHO_PIN) {
    us_isr_edge(US_CH_R, bsp_us2_echo());
    return;
  }
#endif
  (void)GPIO_Pin;
}
