# WORKFLOW_V2.md — 智能导盲杖 Demo v2 开发工作流程（第二轮）

> 状态：v1.0（2026-10-16）。依据与用户 Q1~Q10 逐条共识编写（见第 4 节）。
> 本文是 **v2 的总纲与验收依据**；v1 的全部记录保留在原 `WORKFLOW.md`（不改写历史）。
> v2 期间，凡本文与旧文档不一致处，**以本文为准**；已完成的旧文档笔误修正见第 14.3 节。
> 任何共识变更请回改本文并注明日期。

---

## 0. 本轮起点（v1 现状快照，2026-10-16）

| 项 | 状态 |
|---|---|
| 固件 | v1 已完成（基础框架 + 9 驱动 + 业务层；`UV4 -b` 编译 0 Error / 0 Warning；Flash 47.8 KB / RAM 4.8 KB） |
| 上硬件调试 | v1 阶段 6 未执行（**并入 v2 的 M1 一起做**，先跑基线再叠加新功能） |
| 硬件平台 | 12V 总电源；HC-SR04 ×1（PA0/PA1）；MPU6050（I2C1 0x68）；OLED（I2C1 0x3C）；L298N + GA25-370 ×2；蜂鸣/振动；按键 SOS/MODE；心跳灯 |
| 蓝牙 | **HC-05 双模模块已有（用户确认），未接线**；固件侧 `drv_bt` 仅有骨架（USART3 PB10/PB11 @9600） |
| 参考资产 | `REFERENCE/fall`：跌倒检测算法（Kotlin/Python/JS 三语言逐行一致；MobiFall 验证 召回 79.5% @s≥40）；`REFERENCE/` 已加入 `.gitignore`（不入库） |
| 已知遗留（v1 审查发现，M0 必修） | ① shell 命令表容量溢出（12 张表 > 8 上限，`guide` 等命令实际不存在）；② `app_alarm_task` 重名冲突致报警策略任务失效；③ BT 接收字节被 shell 任务清空 |

---

## 1. v2 目标（一句话）

在 v1 单主控导盲杖上加入 **双路超声波避障 + 自动选边绕行** 与 **手机伴侣 App（蓝牙链路 + 手机端跌倒检测复用 + GPS + 步行导航）**，
做到全链路可演示、可现场调参，且**手杖安全功能不依赖手机在线**。

---

## 2. 范围冻结

### 2.1 要做的

| # | 功能 | 载体 | 优先级 | 验收要点 |
|---|------|------|--------|----------|
| 1 | 双路超声波避障（左前 + 右前，各偏 15~20°） | 固件 | P0 | `min(左,右)` 分级减速/停车；双路交替刷新 ≤160ms/路；单侧失效可降级使用另一侧 |
| 2 | 绕行自动选边（比较左右净空） | 固件 | P0 | 左堵右空 → 选右绕行；双侧堵 → 重试/冷却；单侧失效 → 退回旧逻辑（固定方向） |
| 3 | 蓝牙链路 + 行文本协议（遥测/事件/命令/心跳） | 固件 + App | P0 | 1Hz 遥测；事件即时推送；断链只提示、不改变本地行为 |
| 4 | 手机端跌倒检测（**复用 REFERENCE/fall 已测试算法**） | App | P0 | 手机检测 → 本地告警 + 下发 `C,FALL` → 手杖联动 FALL_SOS；手杖 v1 检测保留兜底（手机放口袋） |
| 5 | 手机 GPS + 步行导航 | App | P0 | L2 高德 SDK（key 到位时）；备选 L1 跳转 / 内置航点直线引导（零 key 兜底） |
| 6 | 手机遥测/状态页 | App | P1 | 双路距离、状态、电压、报警事件、链路状态 |
| 7 | 导航 → 手杖转向（`C,TURN`） | 固件 + App | P1（**默认关闭**） | `CFG_ADV_GUIDE_EN` 门控；避障永远覆盖；限时限速；仅演示用 |

### 2.2 只预留、不实现（P2）

| 项 | 预留方式 |
|---|---|
| 紧急上报（短信/拨号/位置分享） | App 内 UI 占位与接口设计保留，**本轮不实现**（Q8） |
| 第三路超声波 | `drv_us` 按实例数组实现，加第三路 = 加配置 + 装机 |
| 板载 GPS / 4G / WiFi | 全部由手机承担；USART2 撤销后不做板载联网 |
| 参数掉电保存 | 沿用 v1 `CFG_ENABLE_NV_SAVE` 开关（默认关） |

### 2.3 明确不做

- 云平台 / 网页后台 / 视频图传 / LCD
- 视觉（YOLO/车牌）、语音识别、离线语音合成（导航语音用手机系统 TTS）
- iPhone 适配（先 Android；见 Q4）

---

## 3. 系统架构与安全原则

```
┌──────────────── 手杖 STM32F103C8T6（全本地闭环）────────────────┐
│  drv_us ×2 ──► app_avoid（分级 + 左右净空）                      │
│  drv_imu ────► app_fall（v1 启发式，保留兜底）                   │
│  drv_key ────► app_fsm ◄── app_guide（直行 + detour 选边）       │
│  app_alarm（蜂鸣/振动）   drv_oled（双路距离显示）                │
│  app_link（协议解析/心跳/事件）◄──► drv_bt（USART3 @9600）        │
└──────────────────────────────┬──────────────────────────────────┘
                               │  蓝牙 SPP（行文本协议 v1.0，见第 7 节）
┌──────────────────────────────▼──────────────────────────────────┐
│              手机 App（Android，伴侣端）                          │
│  link：连接/协议/心跳    telemetry：遥测页                        │
│  fall：FallDetector + ImuBuffer（逐行复用已测试算法，5s 窗口）     │
│  location：平台 LocationManager（不依赖 GMS）                     │
│  nav：NavProvider 三实现（高德 SDK / URI 跳转 / 内置航点）        │
│  ui：主页/导航页/设置页（保活引导）                               │
└─────────────────────────────────────────────────────────────────┘
```

**安全原则（违反即返工）：**

1. **本地闭环**：避障、跌倒兜底、报警、牵引全部不依赖蓝牙；断链不改变手杖任何行为。
2. **仲裁优先级**：避障 L2/L3 > 手机指令。手机指令中只有"停止/清除/告警"类可立即生效；**运动类指令（`C,TURN`）必须被避障覆盖**。
3. `C,TURN` 三重门控：`CFG_ADV_GUIDE_EN=1` + 仅 `ST_GUIDE` 状态 + 参数钳位（假设 ms ≤ 1500、duty ≤ 限速值）。
4. 协议容错：未知帧忽略并计数；非法参数钳位；单帧 ≤ 64 字节。
5. 任何手机侧动作都可被物理 SOS 键中止。

---

## 4. 共识与决策记录（2026-10-16，Q1~Q10）

| # | 问题 | 用户答复 | 落地决策 |
|---|------|----------|----------|
| Q1 | 跌倒检测位置 | 可以手机端复用，手机放口袋 | 选项 1：算法跑 App（逐行复用），手机检测→本地告警+下发 `C,FALL`→手杖 FALL_SOS；手杖 `app_fall` 保留兜底。demo 演示"检测→告警链路"，不做准确率背书（原报告亦注明缺真机评测） |
| Q2 | 双超声波布局 | 可以（左前+右前各偏 15~20°） | 按此结构安装；安全停车用 `min`，绕行选边比较左右净空 |
| Q3 | 第二路接口 | 我自己定，方便/改动少优先 | **裁定：PA2=TRIG / PA3=ECHO(EXTI3)，撤销 USART2**（与 v1 文档预留一致、改动最小；`huart2`/`BOARD_UART_US` 随之废弃但代码不删，仅不再使用） |
| Q4 | 手机平台 | 先 Android，适配多种型号 | 兼容 Android 8.0+（对齐既有 App API 26）；不依赖 GMS（定位走平台 LocationManager）；提供"保活引导"页；测试矩阵 ≥3 机型（MIUI/HarmonyOS/类原生） |
| Q5 | 蓝牙模块 | 已有 HC-05（双模） | SPP 模式 @9600 8N1；到货后先做 AT 配置验证（名称 SmartStick / PIN 1234 / 波特率 9600），写入 VERIFY |
| Q6 | 导航实现 | 内嵌 SDK 适配是否更好？key 尝试申请，不行给备选 | **L2 高德 SDK 步行导航为首选**（需 key）；备选链：L1 URI 跳转高德/百度 App（零 key）→ 内置航点直线引导（零 key、离线可用，App 自研）。用 `NavProvider` 接口隔离三种实现，导航 UI 不感知差异 |
| Q7 | 导航控车 | 可以尝试，先做后调，默认关闭 | `C,TURN` 实现 + 默认关（`CFG_ADV_GUIDE_EN=0`），M6 现场调试 |
| Q8 | 紧急上报 | 先保留，暂不做 | 设计保留（UI 占位 + 接口），本轮不实现 |
| Q9 | 采购 | 我会采购，你给清单 | 清单见第 5 节 |
| Q10 | 时间 | 保质保量完成 | 里程碑按顺序推进，不设硬 deadline；每里程碑产出即提交 |

**补充裁定（我方，需用户知悉）：**
- 三路超声波：v2 先双路；`drv_us` 按 N 实例写，第三路为增量配置（见 §2.2）。
- 手机 App 工程：**新建 `mobile/SmartStickApp/`**（仓库内），从 `REFERENCE/fall` 移植 3 个算法文件（逐行保留），REFERENCE 里的原工程只作对照不改动。
- 板载 USART2 撤销后，v1 文档中 `BOARD_UART_US` 保留定义但不再使用（不做"未来 UART 模块"预留承诺）。

---

## 5. 硬件变更与采购清单

### 5.1 接线变化

| 变更 | 细节 |
|---|---|
| 第二路超声波 | HC-SR04 同 v1 型号：VCC→5V（+100nF 去耦）；TRIG→PA2；ECHO→**分压后**接 PA3（ECHO →2.2kΩ 串→ PA3，PA3 →3.3kΩ→ GND） |
| USART2（PA2/PA3） | **撤销**（CubeMX Disable）；GPIO 复用如上 |
| HC-05 蓝牙 | VCC→5V 轨（模块常见 3.6~6V，板载稳压）；GND 共地；TXD→PB11(RX3)、RXD→PB10(TX3)；不占用新引脚 |
| 电源 | 无变化（第二超声 ≈15mA 峰值，蓝牙 ≈40mA，均在现有 5V 轨余量内） |

### 5.2 采购清单（用户执行）

| # | 物料 | 规格 | 数量 | 状态 |
|---|------|------|------|------|
| 1 | HC-SR04 超声波模块 | 同 v1 | 1（第二路） | 待购 |
| 2 | 电阻 2.2kΩ / 3.3kΩ | 1/4W，±5% | 各 1 | 待购（有库存则免） |
| 3 | HC-05 蓝牙模块 | 双模 | 1 | ✅ 已有 |
| 4 | 传感器支架 | 左前/右前各偏 15~20°（3D 打印/亚克力/扎带+双面胶） | 1 套 | 视结构 |
| 5 | 杜邦线 | 公母/母母 | 若干 | 视库存 |
| 6 | Android 手机 | 8.0+，≥3 台做适配测试 | 1+ | ✅ 已有 |

### 5.3 到货后第一件事（VERIFY 条目）

1. HC-05 AT 模式确认：名称、PIN、波特率 9600、模式（SPP 从机）。
2. HC-SR04 第二路单测：`us2` 命令读数正常、ECHO 分压后电平 ≤3.3V。

---

## 6. 固件改造明细

### 6.1 M0 修复项（必须先做，否则 v2 无法联调）

| # | 问题 | 位置 | 修复 |
|---|------|------|------|
| 1 | shell 命令表溢出（注册 12 张 > 上限 8，静默失败） | `svc_shell.c:30`、`app.c:117-203` | `SHELL_TBL_MAX` 扩到 16；注册返回值不再用 `(void)` 吞掉，失败打日志 |
| 2 | `app_alarm_task` 重名（static 包装 vs 策略函数）致报警策略任务不执行 | `app.c:52` vs `app_alarm.h:12` / `app_alarm.c:38` | 包装函数改名（如 `app_alarm_drv_task`），确认"palm/alarm"两调度项语义正确 |
| 3 | BT 接收字节被 shell 清空（`CFG_BT_MIRROR_SHELL=0` 分支） | `svc_shell.c:411-416` | 解耦"日志镜像"与"清环"：BT 字节永远交给 `drv_bt`；镜像开关只控制日志外发 |
| 4（顺带） | 运行期周期参数不生效（调度注册即固化） | `svc_sched` 调用处 | 低优先级，M2 时若需要再处理；不阻塞 |

### 6.2 双超声波（M1）

**CubeMX 变更（v2 M1 已完成：CLI headless 再生 + Core 手工合并；`uvprojx` 未被触及，无需 `sync_keil_project.ps1`）：**

| 项 | 配置 |
|---|---|
| USART2 | **Disable** |
| PA2 | GPIO_Output，User Label `US2_TRIG`，初值 LOW |
| PA3 | GPIO_EXTI，Both Edges，Pull-Down，User Label `US2_ECHO` |
| NVIC | 使能 `EXTI3_IRQn`（优先级与 EXTI1 同级） |

**代码变更（我方）：**

| 层 | 变更 |
|---|---|
| `main.h` / `board.h` | 补 `US2_TRIG_Pin` / `US2_ECHO_Pin` 宏 → 已有 `BOARD_US2_READY` 宏块自动生效 |
| `bsp_gpio` | 增加 US2 TRIG 写、US2 ECHO 读 |
| `drv_us` | 单实例 → 双实例数组；`init/update/get/selftest` 带通道参数；两路**交替触发**（每 `us_period_ms` 触发一路，单路刷新 ≤160ms）；保留 3 点中值/超时/fail-safe |
| `stm32f1xx_it.c` / EXTI 回调 | 增加 `EXTI3_IRQHandler`；`HAL_GPIO_EXTI_Callback` 按 `GPIO_Pin` 分派到对应实例 |
| `app_avoid` | 输入双路；`level` 用 `min(有效侧)`；输出结构增 `mm_l/mm_r/net_l/net_r(净空)`；**单侧失效策略**：一侧无效持续 >3s → 该侧忽略、另一侧照常工作并置降级标志（`E,USx_FAIL`）；双侧无效 → L3 fail-safe |
| `app_guide` | detour 选边逻辑见 6.4 |
| `app_ui` | 第 1 行改为双路显示（格式 M1 内定，如 `S:IDLE L0456 R----`） |
| shell | `us` 显示两路；`us mon` 两路；`us2` 单测第二路 |
| `svc_cfg` | 新参数见下表 |

**新增参数（M1 已定名并落地，`cfg.c` 参数表为准）：**

| 键 | 默认 | 范围 | 说明 |
|---|---|---|---|
| `us_second_en` | 1 | 0/1 | 第二路使能（调试用） |
| `us_side_max_diff_mm` | 300 | 0~2000 | 绕行选边判定"明显更空"的差值阈值（M3 用） |
| `us_side_min_clear_mm` | 600 | 0~5000 | 选边时该侧须达到的最小净空（M3 用） |
| `us_fail_degrade_ms` | 3000 | 500~30000 | 单侧失效判降级时间 |

### 6.3 蓝牙链路与协议（M2）—— **已实现（2026-10-16）**

| 项 | 内容 |
|---|---|
| `drv_bt` 重构 | 行接收不再被 shell 清空；保留 64 字节行缓冲；`bt_on_line()` 交给 `app_link`（新增 `bt_set_line_cb()` 行回调钩子）；发送改**非阻塞**（`bsp_uart` 新增 TX 环形缓冲 256B + `HAL_UART_Transmit_IT` 逐字节续发——9600 下 64B 帧 ≈ 67ms，原阻塞写 20ms 超时会丢帧） |
| 新模块 `app_link` | 协议解析/组帧、心跳（手杖 `P` 帧默认 1Hz；手机 3s `C,HB`）、掉线判定（超时 `link_hb_timeout_ms` 默认 10s，**仅提示**：日志 + OLED 第 2 行 `L`）、命令分发（`C,STOP/CLEAR/MUTE/FALL/TURN/HB`）、事件推送（`E` 帧边沿触发） |
| 新任务 | `link` 200ms（任务数 17，上限 20） |
| shell 调试 | `link stat`（计数/计时/掉线标志/fail_mask）、`bt sim <帧>`（注入模拟手机帧，走同一解析链）、`bt raw 0|1`（原始行转 INFO） |
| 错误码 | `ERR_LINK_FRAME/GATE/STATE/RANGE`（0x19xx）+ `MOD_LINK`（`err.h`/`err.c`） |
| 新增参数 | `link_tx_period_ms`=1000（200~5000）/ `link_hb_timeout_ms`=10000（2000~60000）/ `link_turn_max_ms`=1500（100~3000） |
| 门控 | `C,TURN` 三重门控：`CFG_ADV_GUIDE_EN`=0 → `A,TURN,ERR,1`；状态 ≠ GUIDE → `ERR,2`；时长/占空越界 → `ERR,3`（`app_guide_manual_spin()` 为 shell `guide spin` 与协议共用入口） |
| 安全性 | `C,FALL` 走 `app_fsm_fall_external()`（与本地跌倒同路径：刹车 + SOS + 进 SOS 态）；`guide stop` 在 SOS/FAULT 下拒绝（ERR,2），FAULT 只允许复位 |

### 6.4 绕行选边（M3）—— **已实现（2026-10-16）**

- 触发条件与安全约束**完全继承** v1（`detour_enable`、L2 停车超时、重试/冷却、L3 立即中止、SOS/FAULT 强制停车）。
- `DT_SPIN` 方向判定改为：
  1. 左、右距离均有效：`左 - 右 > us_side_max_diff_mm` 且左净空 ≥ `us_side_min_clear_mm` → 向**左**转；右侧对称；否则维持上次方向；
  2. 单侧失效：退回 v1"固定方向"逻辑；
  3. 每次重试方向翻转规则保留（避免连续同向死循环）。
- 新增日志：每次选边记录左右读数与判定结果（现场调参依据）。
- **实现说明（2026-10-16）**：`app_guide.c` 新增 `guide_choose_dir()`，仅在"新绕行启动"时调用（重试翻转不经过，规则保持不变）；"有效"判定 = `fail_mask` 未置位 **且** 该侧有当前读数（`us_second_en=0` 或瞬时丢回波同样退回 v1，记录为 `V1-x`）；净空差用 `net_l - net_r`（`net = max(0, mm - avoid_stop_mm)`，见 `app_avoid.c`）；每次选边打一行 `side select: fail=.. L=..(net ..) R=..(net ..) diff=.. thr=.. min=.. -> LEFT/RIGHT/KEEP-x/V1-x`；`guide status` 增补 `sides:` 一行（可随时查看两侧读数与当前方向）。UV4 0E/0W（Flash ≈53.4 KB）。

### 6.5 汇总：v2 固件新增清单

| 类别 | 新增项 |
|---|---|
| 任务 | `link`（200ms） |
| 驱动改动 | `drv_us` 双实例、`drv_bt` 重构、`bsp_gpio` 双路 |
| 业务改动 | `app_avoid` 双路、`app_guide` 选边、`app_ui` 双路显示 |
| 新模块 | `app_link` |
| shell | `us2`、`link stat`、`bt sim`、`bt raw` |
| 参数 | §6.2 四参数（+ 实现中可能新增 1~2 个） |
| 上报事件 | `E,FALL` / `E,OBS_STOP` / `E,DEGRADED` / `E,BAT_LOW` / `E,BAT_CRIT` / `E,US1_FAIL` / `E,US2_FAIL` |

---

## 7. 蓝牙协议规范 v1.0（冻结）

### 7.1 物理层

- 蓝牙 SPP（HC-05）透传，**9600 8N1**（后续可升 115200，属配置项）。
- 帧格式：**ASCII 行文本**，`\r\n` 结尾，单帧 ≤64 字节；字段以 `,` 分隔；所有数值为十进制整数（无浮点）；**大小写敏感（全大写）**。
- 手机→手杖帧以 `C` 开头；手杖→手机帧以 `P`、`E`、`A` 开头。

### 7.2 帧表

**手杖 → 手机：**

| 帧 | 频率 | 说明 |
|---|---|---|
| `P,<ms>,<usl>,<usr>,<lvl>,<st>,<mv>,<ev>,<errc>` | 1 Hz | 心跳 + 遥测。`ms`=开机毫秒(uint32)；`usl/usr`=左/右距离 mm，`65535`=无效；`lvl`=避障等级 0~3；`st`=状态码（0 BOOT/1 SELFTEST/2 IDLE/3 GUIDE/4 ALARM_SOS/5 DEGRADED/6 FAULT）；`mv`=电池 mV；`ev`=当前报警事件码（0=无，1 boot/2 warn/3 lowbatt/4 stop/5 degraded/6 crit/7 fall）；`errc`=错误总数 |
| `E,FALL` | 事件 | 手杖检测到跌倒（进入 FALL_SOS） |
| `E,OBS_STOP` | 事件 | 避障 L2 停车 |
| `E,DEGRADED` | 事件 | 进入降级（单侧超声失效等） |
| `E,BAT_LOW` / `E,BAT_CRIT` | 事件 | 低电分级 |
| `E,US1_FAIL` / `E,US2_FAIL` | 事件 | 某路超声波失效 |
| `A,<CMD>,OK` 或 `A,<CMD>,ERR,<code>` | 应答 | 对手机命令的应答；`code`：1=门控关闭 2=状态不允许 3=参数越界 |

**手机 → 手杖：**

| 帧 | 说明 |
|---|---|
| `C,HB` | 心跳，每 3s；手杖 10s 无接收 → 置链路丢失标志（仅提示） |
| `C,STOP` | 安全停车（等价 `guide stop`，进 ST_IDLE）；任何状态可执行 |
| `C,CLEAR` | 清除报警（等价 SOS 长按路径） |
| `C,MUTE,<0\|1>` | 静音开关 |
| `C,FALL` | 手机检测到跌倒 → 手杖进入 FALL_SOS（日志/屏幕标注来源=手机） |
| `C,TURN,<L\|R>,<ms>,<duty>` | 转向（**默认关**）。门控：`CFG_ADV_GUIDE_EN=1` 且 `ST_GUIDE`；钳位 ms≤1500、duty≤限速；避障 L2/L3 立即覆盖 |

### 7.3 时序与容错

- 手机 5s 收不到 `P` → UI"手杖离线"横幅；重新收到即恢复。
- 手杖 10s 收不到 `C,HB` → 日志 + UI 标志；**不改变任何行为**。
- 未知帧：忽略 + 计数（`link stat` 可见）；畸形帧同理。
- 事件帧可能连续（如 FALL 之后又 LOW_BATT），手机按序处理。

### 7.4 示例

```
P,1234567,452,65535,1,3,11450,0,2
E,OBS_STOP
C,STOP        →  A,STOP,OK
C,TURN,L,500,300  →  A,TURN,ERR,1   (gate 关闭)
```

---

## 8. 手机 App 规格（Android）—— **M4 基础部分已实现（2026-10-16）**

### 8.1 工程与目录

- 新建 `mobile/SmartStickApp/`（Kotlin，Gradle；package `com.smartstick.companion`）。
- **算法移植**：`FallDetector.kt`、`ImuSample.kt`、`ImuBuffer.kt` 从 `REFERENCE/fall/.../falldetector` 逐行复制（保留注释与常量），放入 `fall/` 包；原工程不改动。
- Android 构建产物入库红线（M4 创建工程时同步补充 `.gitignore`）：`build/`、`.gradle/`、`local.properties`、`*.apk/aab`、签名文件。
- **M4 实际实现（2026-10-16）**：工程已建于 `mobile/SmartStickApp/`（AGP 8.2.2 / Kotlin 1.9.22 / Gradle 8.4，阿里云 + 腾讯镜像；SDK 34 / minSdk 26 / JDK 17）；三份算法文件已逐行移植（仅改包名；移植首版有一处笔误已修正为与参考一致：`Math.toDegrees(acos(...).toDouble()).toFloat()`）；根 `.gitignore` 已含 `mobile/**/.gradle/` 红线；`gradlew.bat assembleDebug` 构建通过（APK ≈8.7 MB）。

### 8.2 模块

| 模块 | 职责 |
|---|---|
| `link` | SPP 连接（UUID 00001101-0000-1000-8000-00805F9B34FB）、重连、切片/组行、协议编解码、心跳与超时 —— **M4 ✅**（`link/StickLinkManager.kt` + `link/Protocol.kt`：连接/断开/3s 心跳/整行读取/P·E·A 解析/环形日志；`E,FALL` → 全屏警报） |
| `fall` | 已测试算法（5s 窗口 250 样本 @50Hz，每 1s 评分，阈值 40 可设）；前台服务采集 ACCELEROMETER + GRAVITY —— **M4 ✅**（移植 + `service/FallDetectionService.kt` 前台服务 + `AppBus` 联动 + 10s 触发冷却） |
| `location` | `LocationProvider` 抽象；默认平台 `LocationManager`（GPS+Network，1Hz，不依赖 GMS）—— M5 |
| `nav` | `NavProvider` 抽象 + 三实现：`AMapSdkNav`（L2）/`UriJumpNav`（L1）/`WaypointNav`（内置航点直线引导：方位角+距离语音，预设航点可编辑）—— M5 |
| `telemetry` | 解析 `P` 帧，维护最新状态 —— **M4 ✅**（并入 `link/Protocol.kt`：`Telemetry` 数据类 + 状态上屏） |
| `ui` | 主页（连接/遥测/开始停止）、导航页（目的地选择/预设管理/导航状态）、设置页（阈值、蓝牙选择、保活引导）—— **M4 ✅ 单页基础版**（`ui/MainScreen.kt`：标题/权限/遥测/操作 C,STOP\|MUTE\|CLEAR/已配对设备列表/跌倒监测+阈值滑条/通信日志/全屏警报）；导航页与设置页 M5 起补 |
| `emergency`（占位） | 紧急上报接口与 UI 占位，**不实现**（Q8） |

> `AppBus`（单例）：`fallEvent`（seq/source/score，来源 phone/stick）、`phoneScore/Svm/Angle`、`fallThreshold`（默认 40）、`fallServiceRunning`；手机跌倒 → `C,FALL` 仅由 UI 层 `LaunchedEffect` 发送。

### 8.3 跌倒联动流程（M4 ✅ 已实现）

1. `fall` 服务评分 ≥ 阈值 → 全屏告警（振动 + 声音 + "我没事"取消按钮）→ 同时发 `C,FALL`。
2. 收到手杖 `E,FALL` → 同样弹出告警页（来源标注"手杖"）。
3. 取消/确认后进入冷却，不重复报警（沿用算法冷却逻辑）。

> 实现细节：手机侧 10s 触发冷却（避免每秒重复推送）；"我没事"→ `C,CLEAR` + 关闭弹窗（两种来源一致）；"发送求助"按钮为禁用占位（Q8）。

### 8.4 权限与多 ROM 适配（Q4）

- 权限：`BLUETOOTH_CONNECT`/`BLUETOOTH_SCAN`(31+)、旧版 `BLUETOOTH`/`BLUETOOTH_ADMIN`、`ACCESS_FINE_LOCATION`（蓝牙扫描+定位）、`POST_NOTIFICATIONS`(33+)、`FOREGROUND_SERVICE(_SPECIAL_USE)`、`VIBRATE`。
  - M4 实际申报：`BLUETOOTH_CONNECT` + 旧版两权限 + `POST_NOTIFICATIONS`/`FOREGROUND_SERVICE(_SPECIAL_USE)`/`VIBRATE`；因只连**已配对**设备、不做扫描，暂未用 `BLUETOOTH_SCAN`/`ACCESS_FINE_LOCATION`（M5 导航定位时再补 `ACCESS_FINE_LOCATION`）。前台服务已加 `PROPERTY_SPECIAL_USE_FGS_SUBTYPE`。
- 适配策略：不用任何厂商专属 API；设置页提供"保活引导"（自启动/电池优化白名单/后台锁定步骤图）；前台服务常驻通知。
- 测试矩阵：≥3 台不同 ROM（如 MIUI / HarmonyOS / 类原生）各跑一遍连接+跌倒链路。

### 8.5 导航三档与 key 依赖（Q6）

| 档 | 依赖 | 能力 | 何时用 |
|---|---|---|---|
| L2 `AMapSdkNav` | 高德 key（申请中） | 应用内全屏步行导航 + 自带语音 + 转向事件（可驱动 `C,TURN`） | key 到位后默认 |
| L1 `UriJumpNav` | 无 | 跳转高德/百度 App 导航（对方播报）；无转向事件 | key 未到位期间的"地图导航"演示 |
| 内置 `WaypointNav` | 无 | 预设航点 + 手机罗盘/GPS：播报"目标方位/距离/到达"；可驱动 `C,TURN` | 无 key 兜底 / 离线场景 |

---

## 9. 里程碑与验收

| 阶段 | 内容 | 产出 | 验收标准 | 角色 | 依赖 |
|---|---|---|---|---|---|
| **M0** | 修复 3 项遗留 + 文档同步 + 旧文档笔误修正 | 固件补丁 + 本文 + 文档修正 | `UV4 -b` 0E/0W；`help/guide/mag/oled` 等全命令可用；报警策略任务生效；BT 字节不再丢；v1 VERIFY 桌面级不回归 | 我 | 无 |
| **M1** | 双超声波（含 CubeMX）| 固件 + VERIFY 增补 | `us` 双路读数；交替刷新 ≤160ms/路；单侧遮挡/拔线行为正确；`min` 分级触发；无串扰 | 你（CubeMX+接线）+ 我 | 第二颗 HC-SR04 到货；与 v1 阶段 6 硬件调试合并 |
| **M2** | 蓝牙链路 + 协议 v1.0 | 固件 | 用串口助手/手机串口 App 模拟联调：P 帧 1Hz、事件推送、C 指令全响应；断链提示但不改行为；`bt sim` 注入 `C,FALL` 触发报警 | 我 | HC-05 可接线 |
| **M3** | 绕行选边 | 固件 | 左堵右空→右绕；对称验证；双堵→重试/冷却；单侧失效→旧逻辑 —— **代码完成（2026-10-16）**，现场验收待硬件/联调（步骤见 VERIFY §13.1） | 我 | M1 |
| **M4** | App 基础（连接/遥测/跌倒复用/联动/保活） | `mobile/SmartStickApp` v0.1 | 真机联调：连接成功率、遥测刷新、跌倒→手机告警+手杖 FALL_SOS 端到端、断链重连 —— **代码完成（2026-10-16）**，真机验收待硬件；保活引导页归 M5/M6 | 我（你提供手机） | M2 + HC-05 + 手机 |
| **M5** | 导航（NavProvider 三实现 + 语音 + 可选 C,TURN） | App v0.2 | 室外 100m+ 路线：能听清播报、到达/偏航提示正确；C,TURN 在 gate 开后受控生效 | 我 | M4；高德 key（决定默认档） |
| **M6** | 联调、验收与演示 | VERIFY v2 + 演示脚本 + 调试记录 | 全链路彩排 ≥3 遍无阻断故障；边界场景（断链/低电/双堵/跌倒）全部走查 | 双方 | 全部 |

> 无硬 deadline（Q10）；顺序推进，每里程碑产出即提交。若赶外部时间点，缩短顺序为 M0→M1→M2→M4→M3→M5→M6。

---

## 10. 测试与验证（草案）

### 10.1 VERIFY v2 增补条目（M1/M2 时成文）

1. `us` 双路读数 / `us2` 单测 / 遮挡与环境光干扰 —— **已写入 VERIFY §7（M1）**
2. 双路串扰检查（同时遮挡 vs 交替遮挡）—— **已写入 VERIFY §7（M1）**
3. 单侧拔线 → `E,US1_FAIL` / 降级标志 / L3 触发条件 —— **已实现并入 VERIFY §10.4（M2）**
4. 分压电平确认（US2 ECHO ≤3.3V）—— **已写入 VERIFY §7/§0 接线核对（M1）**
5. BT 配对/AT 配置确认（名称/PIN/波特率）—— 硬件装配后补（命令已备）
6. P 帧 1Hz 稳定性（连续 10 分钟无丢帧统计）—— **已写入 VERIFY §10.6（M2）**
7. 事件推送时序（FALL/STOP/LOW_BATT）—— **已写入 VERIFY §10.4（M2）**
8. `C,STOP/CLEAR/MUTE/FALL` 逐一验证 —— **已写入 VERIFY §10.5（M2）**
9. 断链 10s 判定与恢复 —— **已实现并入 VERIFY §10.2（M2，仅提示不改变行为）**
10. `C,TURN` 门控与钳位（默认关时应返回 `ERR,1`）—— **已写入 VERIFY §10.5（M2）**
11. 绕行选边三种场景 —— **已实现并入 VERIFY §13.1（M3，2026-10-16）**
12. 手机端：跌倒链路端到端、多 ROM 连续运行 2h —— **App 基础已就绪（M4，2026-10-16，`assembleDebug` 构建通过）；真机连接/联动端到端与 2h 长稳待 M6（需 HC-05 与真机）**

### 10.2 演示脚本（草案，M6 完善）

1. 开机自检（屏 + 两声鸣）→ App 连接成功
2. 直行牵引 + 遇障分级减速/停车
3. 左（或右）前放置障碍 → 自动选边绕行
4. 手机导航目的地 → 语音引导（L2 或航点兜底）
5. 人工跌倒（软垫）→ 手机告警 + 手杖 FALL_SOS 联动 → `C,CLEAR` 恢复
6. 断电/断链演示 → 手杖本地功能不受影响

---

## 11. 资源预算

| 项 | v1 实测 | v2 预估 | 控制手段 |
|---|---|---|---|
| Flash | 47.8 KB | +2.5~4 KB（双 US + link + 选边）≈ 51~52 KB | **政策线由 50 KB 调整为 ≤56 KB**（物理 64 KB）；越线裁剪顺序：日志文案 → shell help → UI 字串 |
| RAM | 4.8 KB | ≈6 KB（link 环 128B、双 US 实例、行缓冲） | ≤10 KB 红线内 |
| 任务 | 16 | 17（上限 20） | — |
| shell 表 | 8（溢出） | 16 | M0 修复 |
| App 体积 | — | 起步 <20 MB（不含 SDK）；L2 加高德 SDK 之后另测 | ProGuard/R8 |

---

## 12. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| 双 HC-SR04 串扰 | 假读数 | 交替触发 + 角度安装；VERIFY 专项 |
| HC-05 出厂波特率/AT 配置未知 | 连不上 | 到货先 AT 校准（5.3）；固件侧波特率是参数可改 |
| 高德 key 未获批 | L2 不可用 | L1 + 内置航点兜底（已实现）；key 后续到位再切默认档 |
| 手机 ROM 杀后台 | 跌倒/链路中断 | 前台服务 + 保活引导 + 演示前白名单；测试矩阵覆盖 |
| 跌倒算法真机误报 | 演示翻车 | 演示链路而非准确率；现场标定；"我没事"取消；手杖侧联动一致性 |
| v1 未上硬件调试 | 问题叠加 | v2 从 M1 起与 v1 阶段 6 合并，先跑基线 VERIFY 再叠加 |
| Flash 越线 | 编译不过 | 预算表 + 裁剪顺序；兜底换 F103CBT6（引脚兼容） |
| iPhone 需求出现 | SPP 不可用 | 记录为 B 计划：换 BLE 模块 + BLE 协议（当前不做） |

---

## 13. 角色分工（沿用 v1）

| 角色 | 职责 |
|---|---|
| 你 | 采购；CubeMX 配置与重生成（跑 sync 脚本）；接线/装机；手机提供与真机测试；现场调试与反馈 |
| 我 | 全部固件代码；全部 App 代码；全部文档（本文、协议、VERIFY 增补）；远程排错 |

---

## 14. Git 与文档约定

### 14.1 提交

- 前缀沿用：`feat` / `fix` / `docs` / `refactor` / `chore`；v2 提交标题带 `(v2)`，例：`feat(v2): 双超声波驱动双实例`。
- 一次提交只做一件事；CubeMX 重生成与手写代码**分开提交**（v1 约定不变）。

### 14.2 入库红线（沿用 v1）

- 编译产物、`.uvguix.*`、`*.uvoptx`、`REFERENCE/`（已 ignore）、App 构建产物不入库。
- 敏感信息（蓝牙 PIN 可写、WiFi/API key 禁止）不写进源码。

### 14.3 本文生效时已完成的文档修正（消除冲突）

| 文件 | 修正 |
|---|---|
| `WORKFLOW.md` | 2.2 #10 与决策记录中第二路超声波引脚 `PA0/PA1` 笔误 → `PA2/PA3`；头部加 v2 指引 |
| `ARCHITECTURE.md` | §11 扩展表中第二路超声波 `PA0/PA1` → `PA2/PA3`（与 PINOUT 一致） |
| `PINOUT.md` | §3/§5 中第二路超声波 `PA0/PA1` → `PA2/PA3`（PA0/PA1 实为超声波 #1 占用）；US1"待补配"状态改为"已补配" |
| `CUBEMX_GUIDE.md` | 4.10 由"需重新生成"改为"已完成"（ioc 已含 US1_TRIG/US1_ECHO） |
| `HARDWARE.md` | 顶部加状态横幅：早期调研稿，最终以 PINOUT/WORKFLOW_V2 为准（GPS 不上板等） |
| `.gitignore` | 增加 `REFERENCE/`（用户要求）与 Android 构建产物规则（`mobile/**/build/`、`local.properties`、`*.apk/.aab/.jks/.keystore` 等） |

---

## 15. 开放项（遇到再问，不自行假设）

| # | 事项 | 触发时机 |
|---|---|---|
| 1 | HC-05 具体型号/固件差异（AT 指令集） | M2 开始前（到货 AT 验证） |
| 2 | 高德 key 申请结果 → 导航默认档 | M5 前 |
| 3 | 演示时间节点 → 里程碑压缩策略 | 用户通知 |
| 4 | 手机具体机型（≥3 台）用于适配矩阵 | M4 前 |
| 5 | 安装支架最终形态（角度实测） | M1 装机时 |

---

## 附：修订记录

| 版本 | 日期 | 说明 |
|---|---|---|
| v1.0 | 2026-10-16 | 首版：基于 Q1~Q10 共识冻结 v2 范围、协议 v1.0、里程碑与验收 |
