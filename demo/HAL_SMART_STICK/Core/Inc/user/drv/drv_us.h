/**
 * @file    drv_us.h
 * @brief   超声波测距驱动（HC-SR04，TRIG/ECHO 模式，v2 M1 支持双路）
 * @note    工作方式：
 *            TRIG 发 10µs 高脉冲 → ECHO 变高 → ECHO 变低
 *            ECHO 双边沿由 EXTI 中断打 TIM4(1MHz) 时间戳（PA1→EXTI1, PA3→EXTI3），
 *            ISR 里只存时间戳；换算（µs/58 → mm）、量程判定、中值滤波都在任务里做。
 *          双路交替：us_update() 以 20ms 周期调用，内部按 g_cfg.us_period_ms 节流，
 *            每次只触发一路（L→R→L…）；单路刷新周期 = 2×us_period_ms（默认 160ms）。
 *            HC-SR04 要求同一传感器两次测距间隔 ≥60ms（cfg 范围已保证）。
 *            us_second_en=0 或 PA2/PA3 未配置时自动退化为单路（只有 L）。
 *          失败处理遵循 fail-safe：无回波/超量程 → valid=0，上层按"有障碍"处理。
 * @version 0.1  (2026-09-24)
 */
#ifndef USER_DRV_US_H
#define USER_DRV_US_H

#include <stdint.h>
#include "err.h"

/* 通道编号（L = 左前 US1/PA0-PA1；R = 右前 US2/PA2-PA3） */
#define US_CH_L    0u
#define US_CH_R    1u
#define US_CH_NUM  2u

err_t    us_init(void);
err_t    us_update(void);              /* 20ms 周期任务（两路结果消费 + 交替触发） */
uint8_t  us_ch_active(uint8_t ch);     /* 1 = 该路已配置且使能（g_cfg.us_second_en） */

uint16_t us_get_mm(uint8_t ch);        /* 当前距离；无效返回 US_DIST_INVALID */
uint8_t  us_is_valid(uint8_t ch);      /* 1 = 该路最近一次测量有效 */
uint16_t us_get_raw_mm(uint8_t ch);    /* 未经滤波的原始值（调试用） */
uint32_t us_get_ok_count(uint8_t ch);
uint32_t us_get_err_count(uint8_t ch);
uint32_t us_get_last_ms(uint8_t ch);   /* 最近一次有效测量时刻 */

err_t    us_selftest(char *out, uint16_t n);
err_t    us_shell_register(void);

#endif /* USER_DRV_US_H */
