/**
 * @file    app_link.c
 * @brief   手机链路实现（协议 v1.0，见 WORKFLOW_V2.md §7）
 * @note    收：drv_bt 行回调（bt_task 上下文）→ link_on_line 解析 → 命令执行 + A 应答；
 *          发：app_link_task 200ms 节拍 → P 帧 1Hz / E 帧边沿 / 心跳超时判定。
 *          安全性总则：所有远程命令都先过本地状态门控，避免绕过 FSM/避障。
 * @version 0.1  (2026-10-16)
 */
#include <stdio.h>
#include <string.h>

#include "app_link.h"
#include "app_avoid.h"
#include "app_alarm.h"
#include "app_fsm.h"
#include "app_guide.h"
#include "drv_bt.h"
#include "drv_us.h"
#include "drv_batt.h"
#include "drv_alarm.h"
#include "svc_log.h"
#include "svc_shell.h"
#include "bsp_time.h"
#include "cfg.h"

#define LOG_TAG "LNK "

#define LINK_LINE_MAX   64u

/* 协议 §7 事件码：0 无 / 1 boot / 2 warn / 3 lowbatt / 4 stop / 5 degraded / 6 crit / 7 fall */
#define LINK_EV_NONE     0u
#define LINK_EV_BOOT     1u
#define LINK_EV_WARN     2u
#define LINK_EV_LOWBATT  3u
#define LINK_EV_STOP     4u
#define LINK_EV_DEGRADE  5u
#define LINK_EV_CRIT     6u
#define LINK_EV_FALL     7u

/* 协议 §7 状态码（1 = SELFTEST 预留未用） */
#define LINK_ST_BOOT     0u
#define LINK_ST_IDLE     2u
#define LINK_ST_GUIDE    3u
#define LINK_ST_SOS      4u
#define LINK_ST_DEGRADED 5u
#define LINK_ST_FAULT    6u

typedef struct {
  uint8_t  inited;
  uint8_t  phone_seen;        /* 曾收到过 C,HB */
  uint8_t  hb_lost;           /* 心跳超时（仅提示，不改变任何行为） */
  uint8_t  hb_lost_logged;
  uint32_t last_hb_ms;
  uint32_t last_tx_ms;
  uint32_t tx_cnt;
  uint32_t tx_fail;
  uint32_t rx_lines;
  uint32_t rx_ok;             /* 成功处理的 C 帧 */
  uint32_t rx_bad;            /* C 帧但字段非法 */
  uint32_t rx_unknown;        /* 非 C 帧 / 未知命令 */
  uint8_t  ev_last;           /* 事件码去抖快照（边沿触发 E 帧） */
  uint8_t  fail_last;         /* app_avoid fail_mask 快照（上报 USx_FAIL） */
  char     last_rx[LINK_LINE_MAX];
} link_t;

static link_t s_lk;

/* ==================== 发送 ==================== */

static void link_tx(const char *s)
{
  if (bt_send(s) == ERR_OK) {
    s_lk.tx_cnt++;
  } else {
    s_lk.tx_fail++;
    err_record(MOD_LINK, ERR_BT_UART);
  }
}

/* A,<CMD>,OK / A,<CMD>,ERR,<code>（code：1=门控关闭 2=状态不允许 3=参数越界） */
static void link_reply(const char *cmd, err_t e)
{
  char buf[40];
  int  code;

  if (e == ERR_OK) {
    (void)snprintf(buf, sizeof(buf), "A,%s,OK\r\n", cmd);
  } else {
    code = (e == ERR_LINK_GATE) ? 1 : ((e == ERR_LINK_RANGE) ? 3 : 2);
    (void)snprintf(buf, sizeof(buf), "A,%s,ERR,%d\r\n", cmd, code);
  }
  link_tx(buf);
}

/* ==================== 事件 / 状态映射 ==================== */

static uint8_t link_state_code(void)
{
  switch (app_fsm_state()) {
    case ST_IDLE:      return LINK_ST_IDLE;
    case ST_GUIDE:     return LINK_ST_GUIDE;
    case ST_ALARM_SOS: return LINK_ST_SOS;
    case ST_DEGRADED:  return LINK_ST_DEGRADED;
    case ST_FAULT:     return LINK_ST_FAULT;
    case ST_BOOT:
    default:           return LINK_ST_BOOT;
  }
}

/* 当前事件等级：跌倒 > 电量严重 > 降级 > 停车 > 低电 > 减速 */
static uint8_t link_ev_code(void)
{
  const avoid_out_t *av  = app_avoid_out();
  const batt_data_t *bat = batt_data();

  if ((app_fsm_state() == ST_ALARM_SOS) || (app_alarm_is_sos() != 0u)) {
    return LINK_EV_FALL;
  }
  if ((bat->valid != 0u) && (bat->level == BATT_LEVEL_CRIT)) {
    return LINK_EV_CRIT;
  }
  if ((app_fsm_state() == ST_DEGRADED) || (av->degraded != 0u)) {
    return LINK_EV_DEGRADE;
  }
  if (av->level == AVOID_L2) {
    return LINK_EV_STOP;
  }
  if ((bat->valid != 0u) && (bat->level == BATT_LEVEL_LOW)) {
    return LINK_EV_LOWBATT;
  }
  if (av->level == AVOID_L1) {
    return LINK_EV_WARN;
  }
  return LINK_EV_NONE;
}

/* ev → E 帧名（boot/warn 不上报，避免开机噪声） */
static const char *link_ev_frame(uint8_t ev)
{
  static const char *const n[8] = {
    NULL, NULL, NULL, "BAT_LOW", "OBS_STOP", "DEGRADED", "BAT_CRIT", "FALL"
  };

  return (ev < 8u) ? n[ev] : NULL;
}

/* ==================== 命令处理（收帧上下文 = bt_task） ==================== */

/* 把 [s,end) 解析成 int32（svc_shell_parse_i32 不回显） */
static uint8_t link_parse_tok(const char *s, const char *end, int32_t *out)
{
  char tmp[12];
  size_t len = (size_t)(end - s);

  if ((len == 0u) || (len >= sizeof(tmp))) {
    return 0u;
  }
  memcpy(tmp, s, len);
  tmp[len] = '\0';
  return svc_shell_parse_i32(tmp, out);
}

static void link_do_stop(void)
{
  err_t e;

  (void)app_guide_set(GUIDE_STOP);        /* 先确保本地停车，再走状态机 */
  e = app_fsm_cmd("guide stop");
  link_reply("STOP", (e == ERR_OK) ? ERR_OK : ERR_LINK_STATE);
}

static void link_do_clear(void)
{
  (void)app_fsm_cmd("alarm clear");       /* 等价 SOS 长按 3s；任何状态都返回 OK */
  link_reply("CLEAR", ERR_OK);
}

static void link_do_mute(int32_t v)
{
  if ((v != 0) && (v != 1)) {
    link_reply("MUTE", ERR_LINK_RANGE);
    return;
  }
  alarm_set_enable((uint8_t)v);
  LOG_I(LOG_TAG, "alarm mute=%ld (from phone)", (long)v);
  link_reply("MUTE", ERR_OK);
}

static void link_do_fall(void)
{
  app_fsm_fall_external();
  link_reply("FALL", ERR_OK);
}

static void link_do_turn(char side, int32_t ms, int32_t duty)
{
#if (CFG_ADV_GUIDE_EN == 0)
  (void)side;
  (void)ms;
  (void)duty;
  link_reply("TURN", ERR_LINK_GATE);      /* 编译期门控：未启用高级牵引 */
#else
  err_t e;

  if (app_fsm_state() != ST_GUIDE) {
    link_reply("TURN", ERR_LINK_STATE);   /* 仅牵引状态允许 */
    return;
  }
  if ((ms < 100) || (ms > g_cfg.link_turn_max_ms) ||
      (duty < 0) || (duty > g_cfg.motor_max_duty)) {
    link_reply("TURN", ERR_LINK_RANGE);
    return;
  }
  e = app_guide_manual_spin((uint8_t)(side == 'R'), (uint16_t)ms, (uint16_t)duty);
  link_reply("TURN", (e == ERR_OK) ? ERR_OK : ERR_LINK_RANGE);
#endif
}

static void link_on_line(const char *line)
{
  const char *p;

  s_lk.rx_lines++;
  (void)snprintf(s_lk.last_rx, sizeof(s_lk.last_rx), "%s", line);

  if ((line[0] != 'C') || (line[1] != ',')) {
    s_lk.rx_unknown++;
    LOG_D(LOG_TAG, "ignored frame: %s", line);
    return;
  }
  p = line + 2;

  if (strcmp(p, "HB") == 0) {
    s_lk.phone_seen = 1u;
    s_lk.last_hb_ms = bsp_time_ms();
    s_lk.rx_ok++;
    return;                               /* 心跳不应答，避免链路刷屏 */
  }
  if (strcmp(p, "STOP") == 0) {
    s_lk.rx_ok++;
    link_do_stop();
    return;
  }
  if (strcmp(p, "CLEAR") == 0) {
    s_lk.rx_ok++;
    link_do_clear();
    return;
  }
  if (strcmp(p, "FALL") == 0) {
    s_lk.rx_ok++;
    link_do_fall();
    return;
  }
  if (strncmp(p, "MUTE,", 5u) == 0) {
    int32_t v   = 0;
    const char *end = line + strlen(line);

    if (link_parse_tok(p + 5, end, &v) == 0u) {
      s_lk.rx_bad++;
      link_reply("MUTE", ERR_LINK_RANGE);
      return;
    }
    s_lk.rx_ok++;
    link_do_mute(v);
    return;
  }
  if (strncmp(p, "TURN,", 5u) == 0) {
    const char *side_s = p + 5;
    const char *c1     = strchr(side_s, ',');
    const char *c2     = (c1 != NULL) ? strchr(c1 + 1, ',') : NULL;
    const char *end    = line + strlen(line);
    int32_t     ms   = 0;
    int32_t     duty = 0;
    char        side;

    if ((c1 == NULL) || (c2 == NULL) ||
        (link_parse_tok(c1 + 1, c2, &ms) == 0u) ||
        (link_parse_tok(c2 + 1, end, &duty) == 0u)) {
      s_lk.rx_bad++;
      link_reply("TURN", ERR_LINK_RANGE);
      return;
    }
    side = side_s[0];
    if ((side != 'L') && (side != 'R')) {
      s_lk.rx_bad++;
      link_reply("TURN", ERR_LINK_RANGE);
      return;
    }
    s_lk.rx_ok++;
    link_do_turn(side, ms, duty);
    return;
  }

  s_lk.rx_unknown++;
  LOG_D(LOG_TAG, "unknown C frame: %s", line);
}

/* ==================== 周期任务 ==================== */

void app_link_task(void)
{
  uint32_t now;

  if (s_lk.inited == 0u) {
    return;
  }
  now = bsp_time_ms();

  /* 1) 心跳超时判定（仅提示：日志 + UI 指示，行为不变） */
  if (s_lk.phone_seen != 0u) {
    if (bsp_time_expired(s_lk.last_hb_ms, (uint32_t)g_cfg.link_hb_timeout_ms) != 0u) {
      if (s_lk.hb_lost_logged == 0u) {
        s_lk.hb_lost        = 1u;
        s_lk.hb_lost_logged = 1u;
        LOG_W(LOG_TAG, "phone heartbeat lost (>%ldms) - local behavior unchanged",
              (long)g_cfg.link_hb_timeout_ms);
      }
    } else if (s_lk.hb_lost != 0u) {
      s_lk.hb_lost        = 0u;
      s_lk.hb_lost_logged = 0u;
      LOG_I(LOG_TAG, "phone heartbeat recovered");
    }
  }

  /* 2) 事件边沿 → E 帧 */
  {
    uint8_t ev = link_ev_code();

    if (ev != s_lk.ev_last) {
      const char *f = link_ev_frame(ev);

      if (f != NULL) {
        char buf[24];

        (void)snprintf(buf, sizeof(buf), "E,%s\r\n", f);
        link_tx(buf);
      }
      s_lk.ev_last = ev;
    }
  }
  /* 3) 单侧超声波失效边沿 → E,USx_FAIL */
  {
    const avoid_out_t *av     = app_avoid_out();
    uint8_t            newbits = (uint8_t)(av->fail_mask & (uint8_t)~s_lk.fail_last);

    if ((newbits & 0x01u) != 0u) {
      link_tx("E,US1_FAIL\r\n");
    }
    if ((newbits & 0x02u) != 0u) {
      link_tx("E,US2_FAIL\r\n");
    }
    s_lk.fail_last = av->fail_mask;
  }

  /* 4) P 帧（首个周期立即发一帧，便于手机确认握手） */
  if ((s_lk.last_tx_ms == 0u) ||
      (bsp_time_expired(s_lk.last_tx_ms, (uint32_t)g_cfg.link_tx_period_ms) != 0u)) {
    char               buf[64];
    const batt_data_t *bat = batt_data();

    (void)snprintf(buf, sizeof(buf), "P,%lu,%u,%u,%u,%u,%u,%u,%lu\r\n",
                   (unsigned long)now,
                   (unsigned)us_get_mm(US_CH_L), (unsigned)us_get_mm(US_CH_R),
                   (unsigned)app_avoid_out()->level, (unsigned)link_state_code(),
                   (unsigned)((bat->valid != 0u) ? bat->mv : 0u),
                   (unsigned)link_ev_code(), (unsigned long)err_total());
    link_tx(buf);
    s_lk.last_tx_ms = now;
  }
}

uint8_t app_link_phone_alive(void)
{
  return ((s_lk.phone_seen != 0u) && (s_lk.hb_lost == 0u)) ? 1u : 0u;
}

uint8_t app_link_phone_seen(void)
{
  return s_lk.phone_seen;
}

err_t app_link_init(void)
{
  memset(&s_lk, 0, sizeof(s_lk));
  bt_set_line_cb(link_on_line);
  s_lk.inited = 1u;
  LOG_I(LOG_TAG, "protocol v1.0 ready: P@%ldms HB-timeout %ldms TURN %s",
        (long)g_cfg.link_tx_period_ms, (long)g_cfg.link_hb_timeout_ms,
        (CFG_ADV_GUIDE_EN != 0) ? "enabled" : "gated off (C,TURN -> ERR,1)");
  return ERR_OK;
}

/* ==================== shell 命令 ==================== */
static int cmd_link(int argc, char **argv)
{
  if ((argc >= 2) && (strcmp(argv[1], "stat") == 0)) {
    uint32_t now = bsp_time_ms();

    LOG_I(LOG_TAG, "tx=%lu fail=%lu | rx lines=%lu ok=%lu bad=%lu unknown=%lu",
          (unsigned long)s_lk.tx_cnt, (unsigned long)s_lk.tx_fail,
          (unsigned long)s_lk.rx_lines, (unsigned long)s_lk.rx_ok,
          (unsigned long)s_lk.rx_bad, (unsigned long)s_lk.rx_unknown);
    LOG_I(LOG_TAG, "phone=%s hb_lost=%u last_hb=%lums ev=%u fail_mask=%u",
          (s_lk.phone_seen != 0u) ? "seen" : "never",
          (unsigned)s_lk.hb_lost,
          (unsigned long)((s_lk.phone_seen != 0u) ? (now - s_lk.last_hb_ms) : 0u),
          (unsigned)s_lk.ev_last, (unsigned)app_avoid_out()->fail_mask);
    LOG_I(LOG_TAG, "last rx: '%s'", s_lk.last_rx);
    return ERR_OK;
  }
  LOG_I(LOG_TAG, "usage: link stat   (protocol v1.0, see WORKFLOW_V2 §7)");
  return ERR_OK;
}

static const shell_cmd_t s_link_cmds[] = {
  { "link", "link stat - phone link counters / heartbeat / event state", cmd_link }
};

err_t app_link_shell_register(void)
{
  return svc_shell_register_table(s_link_cmds,
                                  (uint16_t)(sizeof(s_link_cmds) / sizeof(s_link_cmds[0])));
}
