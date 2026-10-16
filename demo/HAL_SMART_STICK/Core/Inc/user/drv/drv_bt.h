/**
 * @file    drv_bt.h
 * @brief   蓝牙串口（USART3 / PB10-PB11，9600）+ 行接收钩子（v2 M2 手机协议挂这里）
 * @note    驱动只负责"收行 / 发串"，业务协议在 app_link.c；
 *          发送为非阻塞（bsp_uart TX 环形缓冲），9600 下 64B 帧不会卡任务。
 * @version 0.2  (2026-10-16)  v2 M2：行回调钩子 + 异步发送 + bt sim/raw
 */
#ifndef USER_DRV_BT_H
#define USER_DRV_BT_H

#include <stdint.h>
#include "err.h"

typedef void (*bt_line_cb_t)(const char *line);   /* 一行接收完成（任务上下文） */

err_t       bt_init(void);
uint8_t     bt_ready(void);
uint16_t    bt_avail(void);
uint16_t    bt_read(uint8_t *dst, uint16_t max);
err_t       bt_send(const char *s);               /* 非阻塞（异步 TX 缓冲） */
err_t       bt_send_bytes(const uint8_t *data, uint16_t len);
void        bt_set_line_cb(bt_line_cb_t cb);      /* 注册行回调（NULL = 注销） */
void        bt_task(void);                        /* 100ms 周期任务：收行 + 分发回调 */
const char *bt_last_line(void);                   /* 最近收到的一行（调试/上报钩子用） */
uint32_t    bt_rx_count(void);
uint32_t    bt_line_count(void);
err_t       bt_selftest(char *out, uint16_t n);
err_t       bt_shell_register(void);

#endif /* USER_DRV_BT_H */
