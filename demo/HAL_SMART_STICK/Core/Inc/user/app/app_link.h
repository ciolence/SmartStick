/**
 * @file    app_link.h
 * @brief   手机链路应用层：协议 v1.0 组帧/解析、心跳、命令分发、事件推送（v2 M2）
 * @note    协议全文见 WORKFLOW_V2.md §7。链路只做"上报 + 远程命令"，
 *          绝不参与本地安全闭环（避障/跌倒/报警/牵引均不依赖蓝牙）：
 *            - 手杖 → 手机：P 周期帧(默认 1Hz) / E 事件帧(边沿触发) / A 命令应答
 *            - 手机 → 手杖：C,HB(3s 心跳) / C,STOP / C,CLEAR / C,MUTE / C,FALL / C,TURN
 *          C,TURN 三重门控：CFG_ADV_GUIDE_EN + ST_GUIDE 状态 + 时长/占空比钳位；
 *          未知或畸形帧一律忽略（计数留痕），不与手机争辩。
 * @version 0.1  (2026-10-16)
 */
#ifndef USER_APP_LINK_H
#define USER_APP_LINK_H

#include <stdint.h>
#include "err.h"

err_t   app_link_init(void);            /* 注册行回调（在 bt_init 之后调用） */
void    app_link_task(void);            /* 200ms 周期任务：P 帧节拍 / 心跳超时 / 事件边沿 */
uint8_t app_link_phone_alive(void);     /* 1 = 心跳未超时（UI 指示用） */
uint8_t app_link_phone_seen(void);      /* 1 = 本次上电曾收到过 C,HB */
err_t   app_link_shell_register(void);  /* link stat */

#endif /* USER_APP_LINK_H */
