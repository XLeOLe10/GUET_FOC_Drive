# 当前架构：STM32H750 纯 C 控制程序

本页只维护**已经实现的当前架构**；拟议机制留在 spec。入口见 [docs/README.md](README.md)，移植路线见 [003 第7节](specs/003-c-port-architecture.md#7-移植表与顺序)。目标是参考 ODrive 的组织与算法，用 C 实现，不接入其 C++ 对象体系。

Drive_V1 以 [006.06 Axis 选择控制操作](specs/006-axis-run-phase.md) 为基础，已完成 [009.10 TIM1 快环分步执行](specs/009-foc-layers.md)。[drive_diagnostics.h](../App/Common/drive_diagnostics.h) 的 DRIVE_DIAGNOSTICS_ENABLE 默认关闭。下文的 Bench 首错与间隔抓取仅在显式启用排查后编译。以下 008 板测属于历史版本。008.15 已在板上捕获相邻 SAMPLE 间隔 1998.79 µs、本次后继 SAMPLE 至软件发布 248.61 µs。008.16 在禁输出 Bench 的后台任务中对同一边沿间隔分段。[008 第 13.12 节](specs/008-can-command-protocol.md#1312-00816-相邻采样间隔分段)

本工程有两个构建目标：`FOC_T`正常配置（未确认范围，拒绝START/UPDATE）；`FOC_T_CommandBench`以编译宏强制禁功率输出，合成命令只进入同一交接核心，FOC始终停机。测试目标已由CAN接入显式STOP及完整START/UPDATE事务，经app_runtime回调发布到同一命令核心；自动Bench演练不再调度，原源码保留供HOST回归，正常目标无生产者。当前验收与板测证据入口见[008](specs/008-can-command-protocol.md)，命令机制及旧演练见[005](specs/005-command-handoff.md)。

003旧AXF差异原因仍未知；原发现及当时重建保留在[原记录](validation/003-architecture-build.txt)。当前验收层级逐项查[008](specs/008-can-command-protocol.md)。


008.08保留的去重：CanLink_LeaseValid每次现读一次固定配置，在TSCV前后各检查动态状态，BeginCycle/FinalPermit两道守卫不变。008.09在原runtime模块增加Bench-only首次active→NOT_READY冻结记录：同拍ready输入/快照、DWT与HAL年龄、epoch及粗任务阶段；TIM1单写，撤销及输出处理之后才冻结，DMB后captured=1。48 B记录和4 B阶段标记不参与控制；正常拍少量标量保存/分支，失败拍包含冻结成本，非无扰动探针。所有保护门槛保持不变；008.11已捕获仅DWT年龄超限2009.475us，具体延迟来源与最坏时序未验收。历史版本008.17 Bench ROM70508 B、RW+ZI26360 B；普通ROM61556/RAM25776 B，堆栈及链接布局不变。


普通目标用 -O0。CommandBench 的 app_runtime.c、can_link.c 和从后者分出的 board_can.c 用 -O1，其余用 -O0。局部变量调试可见性可能降低，重生成或重载工程后应复核文件级覆盖。

008.12后台调度仅Bench：StartAppTask结束本轮后由AppTaskWaitNext判deadline，首次超期最多立即运行新一轮；补跑后下一次必须osDelay(1)，成功返回后才恢复资格并重建期限。正常路径仍osDelayUntil；其osOK不保证内部竞争时实际阻塞，本版保证限定为显式补跑有界。普通目标原等待不变；2ms门槛、真实SAMPLE时间戳和保护不改。补跑改变少量采样间隔，原速度差分按真实时间；反馈超龄仍撤许可，任务超期计数本身不直接控制许可。

历史 008.14 电流路径仅 Bench：FastISR在原输出安全检查/已有故障撤输出之后、AD2S快照与命令处理之前，唯一检查JEOS并仅成功时读取四路raw到当拍MSP局部变量。原RotorFeedback/Ramp之后才以当处foc_theta调用CurrentMonitor_ProcessRaw_20kHz，沿用原校准、sequence/ready及Clarke/Park处理体；失败不重试/不复用，原active ADC_FRAME关断后才冻结记录。普通目标Run路径和HEX保持不变。该局部交接不依靠volatile/锁，不跨拍保存，也不能证明四JDR同一硬件触发或电流/角度物理同刻；早检查仍可能未就绪。实际FastISR固定软件栈144 B（原120 B，+24 B），不含硬件压栈/被调函数/嵌套，MSP最坏水位仍待验。无新静态缓存，原app_start_rejected_count未使用且被链接移除，当前关键诊断仍保留。

008.15 中，TIM1 的 CaptureReadyLoss 在完成本拍输出处理后，遇到首次包含 DWT 年龄超限的 ready 损失会调用 AD2S1210_ArmAgeTrace，保存用于判定的已发布序号、边沿时间和检查年龄。appTask 在 AD2S1210_PublishSnapshot 中复用 8 个字段复制及 DMB 后已有的 DWT 读数作为软件发布时刻，此读数早于恢复 PRIMASK。恢复后仅在记录处于等待状态时处理配对。若 TIM1 打断发布者的时机处于解屏蔽与配对调用之间，发布者遇到源样本自身的序号会继续等待。相邻序号按无符号递增判断，允许回绕。

触发后最多保留一份 24 B 的 ad2s_age_trace 及 8 B 私有源时间戳。两个阶段的写者先写数据，再用 DMB 发布状态。state=2/3 才读取两个周期间隔。SAMPLE 发生在判定时或之前归入 2，发生在判定之后归入 3。间隔分别表示从源样本到后继样本的 SAMPLE 间距，以及后继 SAMPLE 到该次软件发布时间的时差。两段都可能影响交付时间。初始值 0 也涵盖尚未触发该年龄诊断的其它失效路径。时差检查采用连续运行的时钟，超过配对窗口或信息不一致时记为无法解释。008.15 的台架结果为 state=2。

008.16 的 appTask 在同步采集返回后检查上述配对状态。首次终态由 appTask 核对后继快照有效性、两个序号和边沿顺序，再复用上轮工作结束及本轮入口的已有时间戳。16 B 的 app_task_interval_trace 保存状态和三个周期数。上一轮结束标记取在任务主体尾部，中段覆盖此前标记至下一次任务入口间的一切活动，包括调度记账、等待及中断抢占。三项写完经 DMB 发布最终状态，供 Keil 在同次启动读取。有完整记录时三项之和等于配对边沿间隔。008.17 将记录扩展至 24 B，另给出同一旧轮从 SAMPLE 到采集结束标记、到期遥测入槽或放弃的耗时。两项使用已有工作计时，都属于首段。

## 源码分类导航

手写业务代码在 App 下。CubeMX 的 main、freertos、外设和中断入口保留在 Core。两个 Keil 目标都独立列出 App/Common、App/Algorithm、App/Board、App/Application 和 App/Service。

同名.c/.h作为一个模块看待：.c是实现，.h是对外接口；只在本模块内使用的辅助函数留在.c，不再单独拆头文件。

| 分类 | 现有文件入口 | 以后什么改动放这里 |
| --- | --- | --- |
| 启动与调度 | [main.c](../Core/Src/main.c)、[freertos.c](../Core/Src/freertos.c)、[app_runtime.c](../App/Application/app_runtime.c)、[app_policy.h](../App/Application/app_policy.h)、[FreeRTOSConfig.h](../Core/Inc/FreeRTOSConfig.h) | 启动、任务节拍、实时/后台调用、运行门禁组合 |
| 通用数学 | [Xmath.h](../App/Common/Xmath.h)、[Xmath.c](../App/Common/Xmath.c) | 数学常量、限幅、角度归一化、正余弦多项式、Clarke 和 Park 正逆变换等，独立于 HAL 和 RTOS |
| 控制命令与状态观察 | [axis_command.c](../App/Application/axis_command.c)、[axis_command_core.c](../App/Application/axis_command_core.c)、[axis_status.c](../App/Application/axis_status.c) | 命令交接/同步、纯C许可规则、状态观察；状态观察不授予许可 |
| Axis 运行状态机 | [axis_state_machine.c](../App/Application/axis_state_machine.c)、[接口](../App/Application/axis_state_machine.h) | 唯一管理运行阶段、电角标定计时和控制选择，遵守命令许可与板级保护 |
| FOC 配置和类型 | [foc_config.h](../App/Algorithm/foc_config.h)、[foc_types.h](../App/Algorithm/foc_types.h) | 默认增益、限幅和控制周期，FOC_Handle 及其成员类型 |
| FOC 与 PI | [open_foc.c](../App/Algorithm/open_foc.c)、[foc_method.c](../App/Algorithm/foc_method.c)、[foc_pi.c](../App/Algorithm/foc_pi.c) | 调用入口和单轴实例、反馈变换和控制计算、独立 PI 更新 |
| 辨识与开环测试 | [foc_identify.c](../App/Algorithm/foc_identify.c)、[foc_identify.h](../App/Algorithm/foc_identify.h) | 极对数估计、测试给定和开环电压。正常命令不能选择辨识 |
| 三相 PWM 输出 | [board_pwm.h](../App/Board/board_pwm.h)、[board_pwm.c](../App/Board/board_pwm.c) | TIM1 周期换算、CH4 触发、更新中断、六路功率通道准备、相序映射、限幅和 CCR1–3 写入 |
| 通信硬件与时基 | [board_can.c](../App/Board/board_can.c)、[board_io.c](../App/Board/board_io.c) | 前者操作 FDCAN1 和时间戳，后者读启动 RNG 和毫秒计数，查询 USART1 并提交中断发送 |
| 采样与反馈 | [ad2s1210.c](../App/Board/ad2s1210.c)、[current_sense.c](../App/Board/current_sense.c)、[current_feedback.c](../App/Algorithm/current_feedback.c) | 旋变读取、电流/母线读取与换算、反馈有效性 |
| 电机与驱动配置（Zone） | [motor_config.h](../App/Board/motor_config.h) | 电机和旋变极对数、方向、相序、传感器换算和极性。沿用待核实的原配置 |
| 板级配置与安全 | [board_config.h](../App/Board/board_config.h)、[board_safety.c](../App/Board/board_safety.c) | 功率模式、EN/MOE管理、锁存故障与关断 |
| 通信与报文 | [can_link.c](../App/Service/can_link.c)、[can_link_protocol.c](../App/Service/can_link_protocol.c)、[telemetry_format.c](../App/Service/telemetry_format.c) | CAN有界收发、字节编解码、串口遥测格式化；新增查询优先扩展现有文件 |
| 外设与芯片支持 | [adc.c](../Core/Src/adc.c)、[tim.c](../Core/Src/tim.c)、[spi.c](../Core/Src/spi.c)、[usart.c](../Core/Src/usart.c)、[fdcan.c](../Core/Src/fdcan.c)、[rng.c](../Core/Src/rng.c)、[gpio.c](../Core/Src/gpio.c)、Core中stm32h7xx/system_stm32h7xx文件 | CubeMX生成配置、中断入口、HAL时基与芯片初始化；不混入协议/控制业务 |
| 验证代码 | [axis_command_bench.c](../App/Application/axis_command_bench.c)；[tests](../tests)下的主机测试、桩与运行脚本 | Bench演练与HOST回归；tests不参与板端固件链接 |
| 底层库 | [Drivers](../Drivers)、[Middlewares](../Middlewares) | HAL/CMSIS/FreeRTOS等外部库；不把应用新功能塞进库文件 |

### FOC 数据归属

开机初始化后，TIM1 独占 [open_foc.c](../App/Algorithm/open_foc.c) 中的私有实例 `static FOC_Handle foc`。后台任务通过命令槽和旋变快照交接。`AxisMachine_BeginCycle` 复核有效帧、校准与故障，并核对 axisTask 批准的运行代次，把当拍的速度给定（rpm）和 Iq 幅值上限（A）组成 `FOC_Command`。`OpenFOC_ApplyCommand` 当场复制，NULL 清零目标和上限。命令编号、期限、操作码和批准逻辑留在 Application。仅在打开排查时编译的 `OpenFOC_MirrorControl` 只更新运行与对齐的 Watch 镜像，无授权权力。

`foc.control.d`、`foc.control.q` 和 `foc.control.speed` 各自保存 `kp`、`ki`、`integral` 和 `output`。复位清积分与输出，保留增益。电流环输出归一化电压，速度环输出以安培为单位的 Iq 给定。

| 在 Keil Watch 中查什么 | 字段 |
| --- | --- |
| 当前指令与内部给定 | `foc.command` 保存生效的转速和 Iq 限制，`foc.reference` 保存斜坡给定、Id/Iq 与前馈 |
| 实测量与校准 | current_feedback.c 中 `current.ia_adc` 仅在排查开启时保留 U 相实测，`current.ia` 为重构值，`current.vbus` 为母线电压，`calibration` 为零偏和计数 |
| 电角与反馈电流 | `foc.feedback.sample_angle` 对应 Park，`foc.runtime.theta_e` 对应输出角，`foc.feedback.id_a / iq_a` 为电流反馈 |
| 调参、调制与辨识 | `foc.config`、`foc.control`、`foc.output`、`foc.identify`。不要在运行中并发修改 |
| 原 Watch 观察项 | `foc.debug` 默认不编译。实际阶段查 Axis，输出查 `axis_status_word` |

`foc_config.h` 用标称电流环频率与速度环频率生成 PI 步长和软件分频，默认 20 kHz / 1 kHz。编译时要求分频是 1 至 255 的整数。修改宏不会配置 TIM1，需同时核对 CubeMX、预定位和辨识的慢拍计时。

### TIM1 快环入口

`main` 初始化外设和 Runtime，并通过 CubeMX 生成的代码创建任务。调度器启动后，`StartAppTask` 调用 `AppRuntime_TaskStart` 开启采样和 TIM1 更新中断。每次更新中断通过 `TIM1_UP_IRQHandler` 和 `HAL_TIM_PeriodElapsedCallback` 进入 [AppRuntime_FastISR](../App/Application/app_runtime.c)。启动就绪后，每次中断按下表执行。四个私有函数共享栈上的 `FastTick`，本拍结束即失效。第 4 步直接调用 Axis。

| 顺序 | 入口 | 这一拍做什么 |
| --- | --- | --- |
| 1 | `ReadFastFeedback` | 先核对输出回读。Bench 在此读 ADC。取旋变快照，检查位置、速度和时效。若已使能且反馈失效，立即关断并锁存 |
| 2 | `BeginControlCycle` | 按本拍换算前的零偏状态接收命令。Axis 决定执行什么。Bench 只验证命令，传给 Axis 的命令为空。无故障才更新转子反馈，每 20 拍执行一次慢环 |
| 3 | `UpdatePhaseCurrent` | 普通版在此读 ADC，Bench 用第 1 步读的值。处理零偏、换算和运行保护。仅无故障且有有效相电流时做 Clarke/Park，否则清除 FOC 当拍电流有效标志 |
| 4 | `AxisMachine_RunFast` → `CommitDuty` | 无锁存故障才执行。Axis 选模式，FOC 计算，Runtime 立即提交返回的占空比。写占空比不会使能输出 |
| 5 | `FinishControlCycle` | 有故障也执行。先汇总禁止原因，再在短临界区复核命令期限和输出条件，向 Board 提交唯一的正常使能请求，同步状态与遥测。退出临界区后处理完成或退控 |

### FOC 关键函数与执行顺序

原 `OpenFOC_SetVoltageNorm`、`OpenFOC_SetUqVoltageNorm`、`OpenFOC_SetIdFeedback` 和 `OpenFOC_SetCurrentFeedback` 已退出接口。原启动时应用的前馈和测试电压保存在 `FOC_TEST_UQ_FF` 和 `FOC_TEST_OPEN_LOOP_UQ`。无锁存故障且换算成功时，Runtime 将重构的 U 相和实测 V 相电流（A）复制到局部 `FOC_PhaseCurrent`，供 `OpenFOC_SetPhaseCurrent` 当场使用。FOC 不保留指针，也不依赖 ADC 原始码和反馈模块头文件。零电流有效，缺帧、故障锁存或零偏未完成时传 NULL，完成零偏的最后一帧也传 NULL。电角度标定仍使用本拍有效电流。

从 [AppRuntime_FastISR](../App/Application/app_runtime.c) 进入。下面按普通目标的控制顺序排列。慢环与快环都在 TIM1 中断中执行，慢环每 20 拍调用一次。预定位和速度 PI 在同一次慢环内互斥。

| 时机 | 函数 | 本步交给下一步的内容 |
| --- | --- | --- |
| 启动与停机 | `OpenFOC_Init`、`OpenFOC_Stop` | 共用 `OpenFOC_ResetMotion` 清除斜坡、给定和三组 PI 状态，再返回 50% 占空比交给 Runtime。STOP 当拍复位，不等慢环 |
| 每拍接收 | `OpenFOC_ApplyCommand`、`OpenFOC_SetRotorFeedback` | 只有批准的运行命令安装速度和 Iq 限值。标定不安装速度命令，两个阶段均使用本拍旋变快照 |
| 标定入口 | `AxisMachine_BeginCycle` → `OpenFOC_BeginAlignment` | 批准显式标定请求后初始化 PI，固定电角度励磁。无标定请求时不施加对齐电压 |
| 电角标定慢拍 | `OpenFOC_StepAlignment` | Axis 计满 1200 次后仅置完成条件，末拍不执行速度或电流 PI |
| 闭环慢拍 | `OpenFOC_Ramp_1ms` → `FOC_RunSpeedLoop` | 第一慢拍 `OpenFOC_BeginSpeedLoop` 从反馈转速起步，保留电流 PI 积分。`FOC_RampSpeed` 更新速度给定，速度 PI 算出 Iq 给定 |
| 电流 PI 前 | `OpenFOC_SetPhaseCurrent` → `FOC_TransformCurrent`，随后 `OpenFOC_EnforceCommandLimit` | 新相电流经 Clarke 和 Park 得到 Id/Iq。每拍由算法内部 `ClampIq` 限制 Iq 给定、速度 PI 输出和积分。负上限或非有限数值按零处理 |
| 快环入口 | `AxisMachine_RunFast` → `OpenFOC_Run_20kHz` → `FOC_CalculateDuty` | 预定位由 `FOC_AlignmentVoltage` 给定固定方向电压，闭环由 `FOC_RunCurrentLoop` 计算 D/Q 电压。无命令或电流无效时返回 50% 占空比 |
| 调制与输出 | `ipark` → `SVPWM` → Axis 返回 → `CommitDuty` → `BoardPWM_WriteDuty` | 逆 Park 和三相居中调制后记录逻辑占空比，再按相序映射、限幅并写 CCR。EN/MOE 仍由原安全逻辑控制 |
| 标定末拍 | `AxisMachine_CompleteOperation` → `OpenFOC_FinishAlignment` | 先撤功率，末拍有效才写 RAM 偏置。命令口结束本次命令，退回待机 |

普通 START 不计标定拍数。快环用局部 `FOC_DqVoltage`，逻辑占空比保存在 `foc.output`。Park 和反 Park 角相同时复用当拍正余弦。预定位强制输出角为 0，开环试验另行推进角度，角度不同则重算。正常命令只选择速度电流双环。原旋变开环试验和电流测试分别保留在 `FOC_RunResolverTest`、`FOC_OpenLoopVoltage` 和 `FOC_SetTestCurrent`，未增加运行入口。

```text
CurrentSense_TryReadRaw → CurrentRaw → CurrentFeedback_Process
  → 运行保护检查 → Runtime 取 ia、ib → OpenFOC_SetPhaseCurrent → Clarke → Park → Id/Iq
  → FOC_RunCurrentLoop → Ud/Uq → ipark → Uα/Uβ
  → SVPWM → foc.output → Axis 返回 → CommitDuty → BoardPWM_WriteDuty
```

上图是有效闭环数据流。Xmath 的 `SVPWM` 接收 αβ 电压，用最大、最小相电压的中点做共模偏移。旧七参数扇区实现改名为 `SVPWM_SectorReference`，与实际路径的归一化尺度不同，未接入运行。沿用原 d、q 分别限幅和板级 5% 至 95% 限幅，未增加矢量限幅。

### 外设调用边界

- CubeMX 生成初始化、IRQ 和任务入口。Core 保留启动与中断分发。应用层决定何时调用 Board，保留 RTOS、PRIMASK、DWT 和内存屏障。Board 执行运行期外设操作。现有 `main.h` 仍引入 CMSIS/HAL 定义。
- FOC 计算后，Axis 将 `const FOC_PhaseDuty *` 原样交回 Runtime。该指针借用 `foc.output`，须在下一次控制调用前消费，不能缓存到下一拍。初始化、快环、退出执行阶段各自立即调用 `CommitDuty`。返回 NULL 表示此次没有 CCR 更新。50% 是中性占空比，撤使能另走 BoardSafety。
- `board_can` 负责寄存器、接收和发送。`can_link` 负责每轮工作量、时间可信状态、事务和期限。`can_link_protocol` 定义字节格式。Bench 的服务经既有提供者接口交给应用，由命令端口接收请求。命令端口可撤输出，不能使能。
- Board 不包含 Application、Service 或 Algorithm 的头文件。保留一条故障通知，`BoardSafety_OnFaultLatched` 在 Board 声明，由 axis_status.c 实现。故障入口先撤输出、清功率通道并锁存，再在屏蔽中断期间更新 RAM 状态字。通知不能回调 Board、调用任务或更改许可。

008.03共用范围函数继续复用。008.04启动身份业务放app_runtime、查询放原CAN模块；新增固件文件仅CubeMX/HAL所需的7个RNG文件，不按查询拆业务模块。新增一个HOST脚本验证实际启动身份块；沿用008文档/证据入口。008.05在原core/port增加处理回执，008.06在原CAN模块增加硬件时间观察，均扩展既有测试、新文件0。旧008.01/02截图只证明对应历史版本。文件归类不改变运行职责，具体调用/时序仍以下文为准。

## 任务入口与权限

在 [FOC_T.ioc](../FOC_T.ioc) 的 FREERTOS → Tasks and Queues 配置业务任务。CubeMX 生成句柄、属性、创建语句和入口。在 [freertos.c](../Core/Src/freertos.c) 对应的 `USER CODE BEGIN Start…` 中安排等待和调用，将具体业务写在 [app_runtime.c](../App/Application/app_runtime.c) 对应的步骤或其下属模块。不能在用户区添加第二次创建。Idle 和 Timer 由内核管理。

| CubeMX 名称 | 入口与业务步骤 | 唤醒与权限 |
| --- | --- | --- |
| appTask | StartAppTask → AppRuntime_TaskStart 一次，再执行 AppRuntime_ResolverStep | 首先启动采样与 TIM1，Bench 同时初始化 CAN 服务。周期采集，不能发布命令 |
| axisTask | StartAxisTask → AppRuntime_AxisStep | 两版都等启动标志。处理生命周期、功率准备和遥测。普通版预留命令发布身份，当前无实际命令源 |
| canTask | StartCanTask → AppRuntime_CanStep | 只有 Bench 收到标志并执行 CAN 轮询与命令发布。普通版永久等待，无轮询，若收到意外放行则触发 Fatal |

`MX_FREERTOS_Init` 在调度前检查三个句柄非空、互异，再调用 [AxisCommandPort_BindPublisher](../App/Application/axis_command.c) 一次。私有身份只在启动时写入，持续到复位，运行期不得替换或删除该任务。命令端口不引用生成的任务名，仍用 CMSIS 检查运行状态和当前任务，拒绝中断、未绑定和错误任务。发布者有权提交请求，实际输出仍由 TIM1 和 BoardSafety 复核。

## 启动与执行上下文

```mermaid
flowchart LR
    M[main 初始化] --> BID[RNG启动取数 / 完整发布后固定]
    BID --> K[生成代码创建三个任务 / 绑定发布者 / 启动内核]
    BID -->|只读状态及四字 / 无许可| CAN
    K --> INIT[appTask 启动 ADC / TIM1 和 Bench CAN]
    INIT --> A[appTask 约 1 kHz]
    INIT -->|线程标志| AX[axisTask 管理生命周期]
    K --> CT[canTask 等待启动标志]
    INIT -->|仅 Bench 线程标志| CT
    K --> IDLE[内核空闲任务 / 可被抢占]
    IDLE -->|约1秒一次 按各任务句柄| STK[栈水位 / 次数 / 完成时戳]
    A -->|SAMPLE + 阻塞 SPI1| R[AD2S1210]
    R -->|SPI返回| A
    A -->|发布32 B快照| S[旋变发布副本]
    T[TIM1计数器] --> P[CH4 / TRGO2]
    P -->|上升沿| ADC[ADC1 / ADC2 / ADC3 注入组]
    T -->|update IRQ| I[TIM1 FastISR 约 20 kHz]
    ADC -->|JDR + JEOS| I
    S -->|有界复制 / 年龄检查| I
    CAN -->|Bench STOP / 短PRIMASK| STOPQ[独立STOP票据]
    CAN -->|完整事务 / SubmitCanCommand / SubmitTimed| Q[整组命令槽 + 原始SOF期限 / 同锁发布]
    STOPQ -->|先处理STOP| BND[命令核心 / epoch / 有效期]
    Q -->|TIM1边界消费 / 最终许可复核| BND
    I --> BND
    BND -->|普通目标有效帧| SM[TIM1 核对操作批准]
    SM -->|请求代次 / 操作 / 零偏 / 故障| AX
    AX -->|批准代次和状态| SM
    SM -->|电角标定或闭环| C[FOC 计算三相占空比]
    C -->|Axis 返回占空比| COMMIT[Runtime CommitDuty]
    COMMIT --> PWM[BoardPWM 写 CCR1-3]
    BND -->|Bench 始终传空命令| SM
    SM -->|待机或电流校准| OFF[中性占空比 / 禁功率输出]
    I -->|命令许可和 Axis 决定| B[BoardSafety 控制 EN 和 MOE]
    I -->|入口回读和运行保护| PROTECT[检查故障原因]
    PROTECT -->|故障| F
    F[异常 / 故障入口] -->|先撤输出| B
    I -->|两列遥测副本| AX
    AX -->|普通目标 格式化和 TX_IT| U[USART1 IRQ]
    AX -->|Bench 每5ms交接两列速度| IDLE
    IDLE -->|Bench 格式化和 TX_IT| U
    CT -->|仅 Bench 每轮最多1帧| CAN[CAN 查询 / STOP / 预检 / START与UPDATE事务]
    CAN <-->|FDCAN1 专用Message RAM 无IRQ/DMA| PC[USB-CAN电脑]
    CAN -->|局部完整速度/Iq / 无授权| CHECK[CheckTargets 共用范围检查]
    CHECK -->|预检结果及原参数回显| CAN
    I -->|诊断镜像| OBS[状态 / 许可 / 输出观察]
    F -->|故障锁存| OBS
    OBS -->|查询与STOP结果重读 / 短PRIMASK复制| CAN
```

测试目标的STOP箭头由CanLink_Poll→RequestCanStop→AxisCommandPort_Stop驱动；START/UPDATE由CanLink_Poll→CommitTransaction→app_runtime.SubmitCanCommand→AxisCommandPort_SubmitTimed发布完整参数及BEGIN硬件时刻。后台ObserveTime锁定已失效序号，TIM1在BeginCycle/FinalPermit复核期限；自动AxisCommandBench_Init/Step不再调度。整组预检只调用纯范围检查，图中CHECK不连控制邮箱、不缓存待执行参数。正常目标仍无请求生产者/真实RX，范围未确认，拒绝START/UPDATE。测试目标的 `AxisCommandPort_BeginBenchCycle` 只返回软件许可，Runtime 给 `AxisMachine_BeginCycle` 传 NULL。图中的 `board_safety` 是共享安全入口，不是独立任务；HAL 启动也会写 MOE/CEN，见下方完整写者表。

1. [启动文件](../MDK-ARM/startup_stm32h750xx.s) `Reset_Handler:237`：`ExitRun0Mode → SystemInit → __main`，C 运行库初始化静态对象后进入 `main`。
2. [main.c](../Core/Src/main.c) `main`：`MPU_Config → HAL_Init → BoardSafety_InitSafe → SystemClock_Config/PeriphCommonClock_Config`。首次软件撤输出在 HAL 初始化之后，不能证明复位到此时的引脚电平。
3. `main`依次初始化GPIO、TIM1、ADC1/2/3、SPI1、USART1、FDCAN1、RNG（HSI48/CED），再调用[app_runtime.c](../App/Application/app_runtime.c) `AppRuntime_Init`。恢复功率GPIO低后，`InitBootIdentity`在TIM7 tick运行、调度器/TIM1控制中断尚未启动时一次取数；最多读五字、首字作参考，后四字全部有效才发布私有身份。随后保留原校准ADC、监测/旋变/FOC和命令初始化；RNG/时钟初始化失败进Fatal，身份取数失败则保留FAILED诊断，不授予许可。
4. main 在内核启动前经 [MX_FREERTOS_Init](../Core/Src/freertos.c) 创建全部三个业务任务，按目标绑定唯一命令发布者。创建、绑定失败或内核启动返回均进入 Fatal。
5. 普通目标的 `StartAppTask → AppRuntime_TaskStart`：启动三组 ADC，调用 `BoardPWM_StartTrigger` 启动 CH4 并再次撤 MOE，发布 `runtime_started`、执行 `__DMB()` 后才调用 `BoardPWM_StartUpdateIRQ`。`CurrentFeedback_Process` 消费 2000 帧等待加 4096 帧零偏标定后，axisTask 才准备六路 PWM/AF 引脚。
5a. 测试目标：MX_TIM1_Init在USER区域跳过能配置AF的post-init调用，保持六路GPIO低；TaskStart在周期采集前调用CanLink_Init；自动命令演练不再调度，然后直接只置CC4E，再Base_Start_IT，避免HAL启动CH4置MOE；不执行PreparePowerPWM。普通目标保留既有HAL路径。
5b. appTask 完成 AppRuntime_TaskStart 后用 ReleaseWorkers 发送一次线程标志。axisTask 与 canTask 先 WaitForStartup，只有获放行的任务执行相应步骤，每轮结束相对等待 1 tick，迟到不补跑。标志可先发后收，运行期不逐拍通知。AD2S 的 AppRuntime_ResolverStep 仍按原绝对截止时间调度，Bench 保留一次补采后强制等待。三个任务与 TIM1 没有固定相位关系。
6. `AppRuntime_FastISR` 取得反馈有效性后、任何慢环/FOC计算前，经 `AxisCommandPort_BeginCycle` 接收整组命令。最终短临界区调用 `AxisCommandPort_FinalPermit`，复核许可/期限/故障和原PWM准备/标定/反馈条件，才调用 `BoardSafety_SetOutputsEnabled`。普通目标配置未确认，因此没有运行许可；测试目标的命令许可不等于功率许可。STOP是撤EN/MOE，不是受控减速。

## 运行状态逻辑树

### State 与本拍执行的关系

[Axis 状态机](../App/Application/axis_state_machine.c) 在 main 初始化。axisTask 独占 axis.current、axis.previous 和本轮批准。TIM1 独占 `progress`、当前控制模式 `control` 和首个速度环周期标志，按实际慢拍计时。上电零偏由 CurrentFeedback 随 ADC 新帧自动累积，Axis 在就绪前禁止驱动。电角度标定需另行请求，由 axisTask 批准，TIM1 按拍执行。

```mermaid
flowchart TD
    B[BOOT] -->|零偏未完成| C[CALIBRATING]
    C -->|最后一帧零偏完成| I[IDLE]
    I -->|显式请求且获批| A[ELECTRICAL_CALIBRATION]
    A -->|1200 个慢拍后撤输出并核定结果| I
    A -->|STOP 或许可失效，标定无效| I
    I -->|电角有效且新 START 获批| R[RUNNING]
    R -->|STOP 或失去许可| I
    X[任意阶段] -->|板级故障先关输出| F[FAULT 锁存至复位]
```

1. 普通版的 Runtime 把本拍的硬件就绪、传感器故障字是否清零交给 `AxisMachine_Readiness`。Axis 产生准入条件，`AxisCommandPort_BeginCycle` 根据当前命令检查准入和时效，再由 `AxisMachine_BeginCycle` 接收整帧。普通版在 IDLE 才受理新操作，START 要求电角度偏置有效，标定额外要求旋变故障字为零。有效请求记下 run_epoch，等待期间输出关闭。axisTask 在 AppRuntime_AxisStep 中保存 PRIMASK，屏蔽中断，只调用 AxisMachine_TaskStep 完成固定大小的读写与判断，记录临界区耗时后恢复 PRIMASK。PWM 准备、遥测和诊断都在区外。
2. 下次 TIM1 复核实时命令、操作类型和批准代次，通过后才把 `progress.requested_control` 交给 `control`。未批准时保持 `AXIS_CONTROL_DISABLED`。标定和正常速度闭环分别选择 `AXIS_CONTROL_ALIGNMENT` 和 `AXIS_CONTROL_SPEED`。UPDATE 只可更新同一轮速度目标，标定中拒绝 UPDATE，不能单独启动。STOP、过期、故障等撤销使旧代次失效，批准不续期。任务记录的阶段可能滞后，甚至跳过两次唤醒之间的短暂阶段。
3. `AxisMachine_RunSlow` 每 20 拍执行一次。待机和电流零偏期间复位运动控制量。标定累计 1200 个慢拍，到期时 Axis 返回中性占空比，并要求结束本次操作。普通运行在首次慢拍依据本拍反馈初始化斜坡。
4. `AxisMachine_RunFast` 在电流反馈更新后先执行 Iq 限制，再按阶段选择固定方向对齐电压、闭环电流控制或中性占空比。已有故障时 TIM1 跳过控制计算。
5. `AxisMachine_OutputDecision` 按值给出本拍决定。`drive` 与最终许可同时满足才可使能。`aligning` 仅供状态字显示。`finish` 表示本次操作结束，要求关断并复查反馈年龄。最终许可仍有效时，Runtime 在临界区外把检查结果、关断前的使能值和故障位交给 `AxisMachine_CompleteOperation`。Axis 核定偏置和结果码。`AxisCommandPort_CloseActive` 结束操作并推进代次，`AxisMachine_EndCycle` 清理执行状态，下一次任务观察到 IDLE。故障或过期时保留原撤销结果。异步致命故障仍可直接关断。

### Status 反映输出结果

启动时 `axis_status_word` 的状态为 BOOT。第一次发布后，按 [axis_status.h](../App/Application/axis_status.h) 的 `AXIS_STATUS_PHASE` 从上到下判断。TIM1 先复核许可和设置输出，再由 `AxisStatus_Publish` 发布结果。故障入口可随时先关输出，再由 `BoardSafety_OnFaultLatched` 锁存状态。

```mermaid
flowchart TD
    B["0 BOOT · 尚未发布状态"] --> P{"本次或此前已有锁存故障？"}
    T["每次 TIM1 完成输出判定"] --> P
    P -->|有| F["5 FAULT · 关输出，锁存至复位"]
    P -->|无| E{"board_output_enabled 已置位？"}
    E -->|否| C{"三相电流零偏已算完？"}
    C -->|否| K["1 CALIBRATING · 等待和累计有效样本"]
    C -->|是| I["2 IDLE · 输出关闭，可能仍有禁止原因"]
    E -->|是| A{"Axis 正在预定位？"}
    A -->|是| L["3 ALIGNING · 电角标定励磁"]
    A -->|否| R["4 RUNNING · 软件已允许输出"]
```

- **两个校准步骤**。启动时 `CurrentSense_Init` 对 ADC1/2/3 执行芯片内部校准。启动注入采样后，TIM1 的 `current_feedback.c` 先等 2000 帧，再取 4096 帧计算电流零偏。只有后者对应 CALIBRATING。没有新帧时计数不前进。第 6096 个有效帧只完成标定，之后的有效帧才用于反馈换算。
- **旋变反馈并行更新**。appTask 的 `AD2S1210_Run_1kHz` 通过 SPI1 采集并发布快照。首帧或恢复首帧只有位置，后续有效差分才有速度。TIM1 只读快照，检查位置、速度和年龄。电角标定在受理和持续执行时均要求器件故障位为零。普通速度模式沿用原有策略。
- **电角偏置**。标定阶段沿用状态字编码 3。固定电角为 0，归一化 Ud 默认 0.05，Uq 为 0。末拍据旋变角、方向和极对数比计算 `theta_offset_rad`。软件只能确认偏置已计算，未验证真实励磁、转子到位或机械原点。
- **命令和许可**。`AxisCommandPort_BeginCycle` 先处理故障、STOP、到期与未就绪等情况。只有有效命令才可推进普通目标的 FOC。`AxisCommandPort_FinalPermit` 在本拍末尾再复核。命令、PWM 准备、电流校准、反馈与当拍电流、无故障和无测试锁止都要满足才可能打开输出。待机时未就绪的 START 会被拒绝，恢复条件不会自动启动。已使能时丢失旋变反馈会锁存故障。已有输出或已取得当拍命令许可时，缺少本拍 ADC 帧也会锁存故障。
- **当前可达范围**。普通目标未确认命令范围，Bench 即使受理命令也给 FOC 传 NULL，功率级强制禁用。正常无故障启动只会观察到 BOOT、CALIBRATING、IDLE。IDLE 不能证明已经满足启动条件，RUNNING 也不能证明转子在转。用 `AXIS_STATUS_STATE(word)` 和 `AXIS_STATUS_INHIBITS(word)` 分别看状态和禁止原因。

## 模块分工与实时链

| 模块 / 职责 | 当前上下文与边界 | 函数 / 符号依据 |
| --- | --- | --- |
| 采样触发 | TIM1 CH4 的 OC4REF 经 TRGO2 上升沿触发 ADC 注入组；CPU 不逐次软件启动 | [tim.c](../Core/Src/tim.c) `MX_TIM1_Init:30`；[adc.c](../Core/Src/adc.c) `MX_ADC1/2/3_Init` |
| 快速入口 | TIM1 update IRQ → HAL 回调 → FastISR；不调用 FreeRTOS API | [stm32h7xx_it.c](../Core/Src/stm32h7xx_it.c) `TIM1_UP_IRQHandler:168`；`main.c HAL_TIM_PeriodElapsedCallback:254`；`app_runtime.c AppRuntime_FastISR` |
| 电流 / 母线 | 三个 JEOS 全到才消费，未到立即返回；U=ADC1/JDR1，V=ADC2/JDR1，W=ADC3/JDR1，母线=ADC3/JDR2 | [current_sense.c](../App/Board/current_sense.c) `CurrentSense_TryReadRaw`；`current_feedback.c CurrentFeedback_Process` |
| 角度 / 速度 | appTask 每 1 tick 尝试 SAMPLE/SPI；TIM1 只拿已发布快照，不做 SPI | [ad2s1210.c](../App/Board/ad2s1210.c) `AD2S1210_Run_1kHz / AD2S1210_GetSnapshot`；`app_runtime.c AppRuntime_ResolverStep` |
| 命令与许可 | Bench 仅 canTask 能发布，普通版仅预留 axisTask 权限；TIM1唯一消费/active/epoch；局部校验、固定PRIMASK发布；默认配置未确认 | [axis_command.c](../App/Application/axis_command.c) `AxisCommandPort_*`；[核心](../App/Application/axis_command_core.c) `Validate/PublishValidated/Tick/Guard` |
| 历史命令演练 | 原START/UPDATE/STOP自动序列已退出运行调度；源文件保留，HOST独立回归 | `axis_command_bench.c AxisCommandBench_Init/Step`；不再由app_runtime调用 |
| 控制阶段 | axisTask 分别批准电角标定或运行。TIM1 执行已批准的操作，标定完成后撤输出，等待新的 START | [axis_state_machine.c](../App/Application/axis_state_machine.c) `AxisMachine_TaskStep/BeginCycle/RunSlow/RunFast/EndCycle` |
| 安全 / 只读状态 | board_safety 撤输出、锁存；axis_status 只汇报，不拥有启动权或完整 Axis 生命周期 | [board_safety.c](../App/Board/board_safety.c) `BoardSafety_LatchFault:88`；[axis_status.c](../App/Application/axis_status.c) `AxisStatus_Publish` 和 `BoardSafety_OnFaultLatched` |
| 遥测 / 堆监测 | 普通目标 axisTask 约 5 ms 格式化并启动 UART。Bench 的 axisTask 每 5 ms 向单槽交接两列速度，Idle 做格式化并启动发送。USART1 IRQ 搬运字节，堆监测仍属 axisTask | `app_runtime.c SendTelemetry/AppRuntime_AxisStep/AppRuntime_FastISR`；`telemetry_format.c TelemetryFormat_SpeedCsv` |
| 栈水位诊断 | 已有Idle任务约1000 ms扫描所有业务任务栈，业务任务和IRQ可抢占；不等待/分配/关调度 | `freertos.c vApplicationIdleHook`；本地`tasks.c uxTaskGetStackHighWaterMark/prvTaskCheckFreeStackSpace` |
| CAN服务 | 仅Bench由canTask轮询，每轮最多1收/1回包入队；PING、12个只读查询、STOP、预检，以及30–38完整START/UPDATE事务和39结果重读。canTask先ObserveTime，再CanLink_Poll；普通目标不启动CAN服务 | `can_link.c CanLink_Init/Poll/RefreshTransaction/CommitTransaction`；`app_runtime.c SubmitCanCommand/ReadCanReceipt/ReadCanStatus` |
| CAN时间观察 | appTask 初始化后交 canTask 独占重装 TOCV、读RxTimestamp/TSCV→私有state/reason/age及三项Watch镜像 | 内部PRESC16标称32µs，CONTINUOUS6250计数；不清TOO，失信至复位不恢复；队列8槽进展使模差有界，正常TSW允许。无新帧保留最近年龄观测，未知FFFFFFFF；Watch/查询不授予许可。CCFG=0x444截图符合旁路DIV1；仅该次配置观察，不证明真实计时精度 | `can_link.c CanLink_Init/CheckTime/ReloadServiceTimer/ObserveRxAge`、`board_can.c BoardCAN_TimeFaults/ReloadTimeout/AgeTicks`；[008第12节](specs/008-can-command-protocol.md#12-can硬件时间与接收年龄00806已实现2026-11-18) |
| 启动身份 | main唯一生成，调度器前完成；Getter只读不可变RAM，CAN05–09查询不触发取数。Watch状态仅镜像，不能改私有权威 | `app_runtime.c InitBootIdentity/ReadBootWord/AppRuntime_GetBootIdentity`；`rng.c MX_RNG_Init`、`board_io.c BoardIO_RngReady/RngReadWord` |
| 不存在的业务模块 | 无独立日志任务或持久化日志；USART TX_RX配置不代表已有RX业务 | [usart.c](../Core/Src/usart.c)；[freertos.c](../Core/Src/freertos.c) |

FreeRTOS 自带 Idle 和 Timer 服务任务不是额外业务任务，依据 `tasks.c vTaskStartScheduler`、`timers.c xTimerCreateTimerTask`。新增工作任务放在 CubeMX 的 USER CODE 区域。

TIM1 每拍只调用一次 `CurrentSense_TryReadRaw`。普通目标在旋变和分频慢环之后读，Bench 在旋变快照之前读。Board 按 ADC1、2、3 检查 JEOS，未齐返回 0，保留标志和调用者的缓冲。齐全时清三路 JEOS/JEOC，按 U、W、V、母线顺序填入 TIM1 本拍的 [CurrentRaw](../App/Common/current_raw.h)，返回 1。两者都在慢环后将本拍原始码交给 [CurrentFeedback_Process](../App/Algorithm/current_feedback.c)，用 V、W 重构 U，仅排查时换算实测 U 供观察。缺帧不重读，不更新校准，不复用上拍电流。sample_ok 表示本拍获得 ADC 原始码，校准中的帧也计入。第 6096 个有效帧只完成标定，第 6097 帧开始向 FOC 提供相电流。Bench 始终给 Axis 传 NULL，禁止功率输出。

## 数据交接、生命周期与时间对应

下表里的静态数据位于当前 AXI SRAM 链接区域；任务局部副本位于各自的任务栈，ISR 局部量使用中断栈。`volatile` 只声明访问特性，不能让多字段更新自动变成一笔完整交易。

| 数据 / 单位 | 写者 → 读者；生命周期 | 已实现的交接 / 失效处理 | 位置依据 |
| --- | --- | --- | --- |
| 整组速度命令 / rpm、A、辅助HAL ms＋原始CAN时刻 | canTask局部副本→32 B邮箱＋12 B pending时间元数据→TIM1 active；静态AXI SRAM | 区外参数校验；PRIMASK内再次核原始期限、发布并绑定内部seq。BeginCycle先核旧active/pending，FinalPermit再次核期限；FRAME/Core/Snapshot布局保持 | `axis_command.c SubmitTimed/BeginCycle/FinalPermit/GuardTimedCommands` |
| 运行许可 / STOP / fault | TIM1拥有active/epoch，任务发独立STOP票据，board_safety随时关断 | STOP/到期/ready丢失/故障作废pending与active；旧epoch拒绝；故障先关硬件，软件代次在边界撤销。无自动恢复 | `AxisCommand_Tick/Revoke/Guard`；`BoardSafety_LatchFault` |
| 电角标定 | 普通版绑定的发布任务可经 `AxisCommandPort_Submit` 提交 `AXIS_CMD_CALIBRATE_ELECTRICAL`，当前无实际生产者 | 仅本地模式，速度和 Iq 字段均为 0。期限须覆盖等待批准及 1200 个慢拍，不能靠 UPDATE 续期。受理重标即清有效位，正常 STOP 保留已完成的标定，复位清有效位，无持久化 | `axis_command.c`、`axis_state_machine.c`、`FOC_FinishAlignment` |
| 控制输入 / 调试镜像 | 普通目标TIM1把已验证且本轮获批的 active安装至FOC 私有 foc.command；测试目标始终传NULL；排查时可看原目标/run/请求模式/限制/step 镜像 | `OpenFOC_ApplyCommand`整组安装，`OpenFOC_Stop`立即复位且允许未来明确START；`EnforceCommandLimit`每快拍限三个Iq指令/积分量 | `open_foc.c`；当前范围未确认，所有真实START/UPDATE被拒绝 |
| PI/校准参数 | 初始化及调试量，未纳入命令合同 | 避免并发修改 PI、方向和零位 | `foc_config.h`、`motor_config.h`、`open_foc.c` |
| 命令确认/诊断 | Submit返回内部seq；TIM1记录applied/receipt/epoch；canTask以外部请求ID缓存结果 | GetSnapshot保持72 B；Watch标量仅观察。一个进行中槽＋一个完成缓存，下一普通单Submit前先缓存前单终态；control_seq仅观测、普通seq/epoch不回绕 | `axis_command.c/h`；`can_link.c RefreshTransaction/FinishTransaction` |
| 普通命令处理回执 | TIM1在pending处理/取消时→静态command_core.receipt→canTask副本；只保留最近一条 | command_seq/result/control_seq共12 B，seq=0为无记录；使用可信last_accepted_seq归属。受理/未受理拒绝、空STOP、active后来失效不覆盖。GetReceipt在PRIMASK内一次复制，不清空/ACK，错误上下文不写输出；CAN等待指定seq并缓存终态 | `axis_command_core.c Tick/Revoke/RetainPendingReceipt`；`axis_command.c AxisCommandPort_GetReceipt` |
| 旋变角 rad、速度 rpm、双时戳、序号及有效性 | appTask → TIM1/任务；最新固定 32 B 静态快照，读者持有副本 | 发布/读取均保存 PRIMASK、屏蔽中断、固定复制、DMB、恢复；失败也递增尝试序号并发布无效帧；不在临界区做 SPI | `ad2s1210.h AD2S1210_FeedbackSnapshot`；`ad2s1210.c PublishSnapshot:109/GetSnapshot:139/Run_1kHz:811` |
| ADC 电流 / 母线原始码及换算值 A/V | ADC 硬件 JDR → TIM1；寄存器会被后续转换覆盖 | JEOS检查后顺序读四JDR；Bench原始码只由TIM1早取、当拍晚处使用、调用结束失效，普通直接原位读取/换算；无触发帧号/采样时戳，不保证硬件同帧；运行中缺帧撤输出锁存 | `current_sense.c CurrentSense_TryReadRaw`；`current_feedback.c CurrentFeedback_Process`；`app_runtime.c AppRuntime_FastISR` |
| 积分器、dq 给定、占空比 | main 给初值，运行期间 TIM1 控制代码独占 | 同一执行上下文；后台尚无正式修改接口；板级故障独立覆盖输出 | `open_foc.c OpenFOC_Init/Ramp_1ms/Run_20kHz`、`app_runtime.c CommitDuty`、`board_pwm.c BoardPWM_WriteDuty` |
| CAN收发 | FDCAN RX→canTask栈副本→HAL复制TX RAM；644 B专用RAM，独占FDCAN1 | BLOCKING单消费者，每非空Poll消费/丢弃1帧或时间失信；DLC先检查再HAL复制；无DMA/cache维护；Bus-Off锁停服务并使时间失信；TIM1据硬件期限守卫撤软件许可，不把总线动作当硬件急停 | `can_link.c CanLink_Init/Poll/PollErrors`、`board_can.c BoardCAN_Receive/Send`；[008](specs/008-can-command-protocol.md) |
| CAN诊断及完成标记 | 原6项＋run_epoch→canTask局部28 B→单帧结果 | ReadCanStatus短PRIMASK复制，区外编码；前5项不保证同拍，epoch在Submit内原子复核；STOP票据只在消费后发布 | `app_runtime.c ReadCanStatus`；`axis_command.c PublishDiagnostics` |
| 启动身份 | main→私有4字/状态→canTask局部副本；单次生成后永不改写 | 无效返回全0，错误粘滞；任务启动前完整发布，无并发写者，不靠volatile/关中断同步；查询不分配/等待/续期 | `app_runtime.c InitBootIdentity/AppRuntime_GetBootIdentity`；`can_link.c QueryValue` |
| 整组参数预检 | canTask栈内一帧＋解码pair，检查后返回，未保留运行参数 | int16 rpm/uint16 mA完整解码；const command_limits共用；无Submit/lease/epoch/permit写入，无生效时刻 | `can_link_protocol.c ReadTargetCheck`；`app_runtime.c CheckCanTargets`；`axis_command.c CheckTargets`；`axis_command_core.c ValidateTargets` |
| CAN事务 / 完整请求 | canTask独占两个64 B静态槽，各含8个payload字/首SOF/期限/epoch/内部seq/结果；另有请求号高水位 | 完整boot128、严格顺序、CRC32、同号异参拒绝；同内容重读不续期；39按显式ID重读。CRC非鉴权，token非身份。FAULT/STOP/过期/epoch变化作废未成单 | `can_link.c BeginTransaction/HandleTransaction/CommitTransaction` |
| 硬件期限防复活 | pending/active时间元数据各12 B随命令seq交接；task单写4 B失效seq上限，TIM1只读 | 每轮ObserveTime先于CAN服务，短PRIMASK内检查并锁过期seq，不改Core/输出；TIM1独立检查硬件TOO和期限。task运行而TIM1停住由失效上限覆盖；task长停由TOO覆盖，硬件时钟停摆不在保证内 | `axis_command.c ObserveTime/TimedLeaseValid`；`can_link.c CanLink_LeaseValid` |
| STOP保留结果 | canTask独占last_stop_request_id/last_stop_ticket两个uint32，静态RAM | 同号不执行、小号拒绝、前单pending时新号BUSY；成功才覆盖，TX失败保留；仅本次启动、无回绕、无其它生产者；不需volatile/IRQ同步 | `can_link.c HandleStop`；[008第8节](specs/008-can-command-protocol.md) |
| 两列速度遥测 | TIM1 产生速度对，axisTask 取样；普通目标直接提交 UART，Bench 经单槽交给 Idle。发送缓冲 96 B | 复制速度对时短时屏蔽中断。Bench 槽占用则丢新样本并将旧槽标为过期，提交前复核年龄和槽状态。UART 忙、过期或错误计丢帧，USART1 IRQ 搬运 | `app_runtime.c SendTelemetry/FastISR`；`telemetry_format.c TelemetryFormat_SpeedCsv` |
| app_stack_min_free_bytes / probe_count / last_tick_ms | Idle Hook唯一写入 → 调试观察；32位静态标量，appTask不消费 | 用显式句柄同步更新 axis_stack_min_free_bytes 和两版的 can_stack_min_free_bytes；words转bytes，保留历史最小值，完成后计时；UINT32_MAX/count=0为未测。三项不是原子快照，不进入控制许可 | `freertos.c vApplicationIdleHook`；`app_runtime.c`定义与`app_runtime.h`说明 |
| current_sense_fault_trace（Bench 开排查） | TIM1驱动保存真实首缺JEOS→runtime原运行故障关断后冻结44 B→Watch | 只读观察，不参与控制；short-circuit后未读ADC未知；检查时间与失败后的DIR/CNT不原子、不是硬件采样帧；captured最后发布，复位前不改 | current_sense.c TryReadRaw/RecordMissingCheck/CaptureFault；app_runtime.c FastISR |
| app_ready_loss_trace（Bench 开排查） | TIM1首次真实NOT_READY撤销 → Watch只读48 B记录 | 同拍输入、epoch变化且前拍有许可才记录，captured最后发布；task_phase 仅标记旋变采集段 1 或其他 0，计数只作观察；复位前不重写，不授予许可 | app_runtime.c CaptureReadyLoss/FastISR/ResolverStep；app_runtime.h |
| axis_status_word / 板级故障 | TIM1正常发布、故障入口置位 → 调试读取；32位观察量 | TIM1用 AxisMachine_IsAligning 判断对齐，仍在最终输出后发布并保留FAULT；观察不授予许可，与其它Watch非原子帧 | `AppRuntime_FastISR`；`AxisStatus_Publish`、`BoardSafety_OnFaultLatched`；`BoardSafety_LatchFault` |

`AxisMachine_State()` 是任务发布的阶段，TIM1 在控制计算后读取一次 `AxisMachine_OutputDecision()`。该值只在本拍有效。`axis_status_word` 按实际软件使能发布。可选的 `foc.debug`、AppGapTrace 和 AppTaskIntervalTrace 不参与控制。`app_critical_max_cycles` 默认只含任务临界区，打开排查才计入快环临界区。[006.06](specs/006-axis-run-phase.md)

遥测保持两列三位小数CSV及CRLF；按binary32位模式做有界整数转换，最近值/中点取偶，保留负零，不调用printf或分配。NaN/Inf、编码越界或容量不足返回0并保留目标缓冲，调用端计丢帧；编码范围不代表电机运行范围，不保证所有MicroLIB舍入模式逐字节等价。`telemetry_format.c`必须加入两个Keil目标的源清单，`telemetry_format.h`须在包含路径中可达。

栈扫描在最低优先级Idle中执行，显式传入各业务任务的稳定句柄，跳过空句柄。扫描跨抢占时可能暂漏本轮更深使用，后续更新；繁忙时可能延迟，以次数/完成时戳识别陈旧。正常目标总启用，测试目标`app_stack_probe_enabled`默认1、仅用于诊断A/B；开关不改变保护或许可。`configCHECK_FOR_STACK_OVERFLOW=2`、malloc失败钩子继续有效；普通目标空闲钩子静态深度 40 B，Idle 静态最大深度 104 B。本轮 Bench 的 Idle 最深调用链经遥测格式化达到 176 B，另预留 208 B 浮点任务上下文和对齐，512 B 栈的静态估算余量为 128 B。实际 Idle 栈低水位须另测。

旋变的当前时间合同：

- `ad2s1210.c PulseSample:295/311–314` 在 SAMPLE 置低并 DSB 后读取 DWT/HAL tick，表示下降沿附近的软件时间；SPI 完成时间不是采样时间，尚无硬件捕获精度证明。
- `Run_1kHz:833–851` 的角度为 `raw×2π/65536`，是**旋变电气角**；代码按旋变 4 极对将差分换成机械 rpm，再作 α=0.10 滤波。`OpenFOC_SetRotorFeedback / FOC_UpdateElectricalAngle` 用方向、极对比和偏置换成电机电角；实际极对数尚待硬件确认。
- 首帧没有差分速度；失败或间隔超过 2 ms 后重建速度基准。`app_runtime.c AppRuntime_FastISR` 要求位置、速度均有效，DWT 与 HAL 年龄都不超过现有 2 ms；已经使能时失效走锁存关断，未运行时不准启动。
- 2 ms 是当前软件新鲜度门槛，**不是任何转速下的角误差保证**。三个 ADC rank1 与 ADC3 rank2 也非同一瞬间；当前缺少 ADC 物理时戳/源帧号，没有把角度外推到电流采样或 PWM 生效时刻。
- 模式 2 的 Park 使用此前命令角，随后 FOC 推进角度；对齐阶段反馈坐标与固定输出角也不同。当前不能声称已完成 `theta_i/theta_pwm` 对时或补偿，详见 [003 第5节](specs/003-c-port-architecture.md#5-共享数据审查快照与时序方案2026-11-06)。

已实现机制和相对003的取舍见[005](specs/005-command-handoff.md)。普通目标运行配置仍未确认，拒绝START/UPDATE；Bench用合成范围接收完整CAN事务，但仍对FOC传NULL、禁止功率输出。008.07采用完整启动身份、运行代次、请求高水位、首SOF期限及可靠结果重读；首COMMIT受理不等于TIM1已安装，APPLIED也不等于当前运行。辅助HAL窗口不能延长原始硬件期限。ReadStatus为28 B，Frame32 B、Snapshot72 B、Receipt12 B保持不变；GetReceipt和SubmitTimed已在Bench被实际调用。缺配置不阻挡STOP；STOP回02表示软件停止路径完成，非物理静止。Bus-Off/时间失信由TIM1守卫撤许可，软件无法在CPU完全暂停期间执行关断。普通RTOS BASEPRI不能屏蔽IRQ0，因此完整交接用保存/恢复PRIMASK；NMI/Fatal独立先关输出且不返回。真实关断/最坏IRQ与临界区耗时尚未板验。


## PWM、驱动使能与故障写者

以下列出应用可达入口及其 HAL 下游；未调用的通用 HAL DMA/Stop API 不算活动写者。MOE 是定时器主输出门，EN 是板级驱动使能，50% 占空比不是关门。

| 当前写者 | 寄存器 / 行为及上下文 | 依据 |
| --- | --- | --- |
| MX_GPIO_Init / GateInactive | PB10 EN 拉低；后者还配置 MODER/OTYPER/PUPDR，供全部关断路径调用 | `gpio.c:54`；`board_safety.c GateInactive:22` |
| BoardSafety_InitSafe | 撤 EN/MOE，再把六路功率 PWM 引脚设为低电平 GPIO；main 早期及应用初始化 | `board_safety.c:48–66` |
| MX_TIM1_Init → TIM_Base_SetConfig | CR1/PSC/ARR/RCR/EGR；main 配置计数器 | `tim.c:30/52/61`；HAL `stm32h7xx_hal_tim.c TIM_Base_SetConfig:6935` |
| PWM_ConfigChannel → TIM_OCn_SetConfig | CCR1/2/3 初值 0、CCR4=1250，CCER 与预装载；main | `tim.c:79/83/87/93`；HAL `HAL_TIM_PWM_ConfigChannel:4268` |
| ConfigBreakDeadTime / MspPostInit | 写 BDTR；普通目标六路 GPIO 切 AF1，随后应用再次恢复 GPIO 低；测试目标跳过该AF调用 | `tim.c:108/138`；HAL `HAL_TIMEx_ConfigBreakDeadTime:2061` |
| AppRuntime_TaskStart → BoardPWM_StartTrigger | 普通目标置 CC4E、MOE、CEN，随后显式撤 MOE；测试目标只直接置 CC4E；appTask | `app_runtime.c AppRuntime_TaskStart`；HAL `HAL_TIM_PWM_Start:1463` |
| PreparePowerPWM → BoardPWM_PreparePower | 仅普通目标：置六路 CCER、MOE、CEN，再撤 MOE、接 AF；准备期间 EN 保持禁止 | `app_runtime.c PreparePowerPWM`；HAL `HAL_TIMEx_PWMN_Start:1112` |
| TaskStart → BoardPWM_StartUpdateIRQ | 开 update IRQ / CEN；appTask | `app_runtime.c AppRuntime_TaskStart`；HAL `HAL_TIM_Base_Start_IT:462` |
| BoardPWM_WriteDuty | main 初始化、TIM1 执行待机、退出活动阶段或本拍电流无效时写 50%。正常调制按 MOTOR_SWAP_VW 映射，限制到 5%–95%，用 ARR+1 换算并截断到 CCR1/2/3。保持 CH4 和 EN/MOE 不变 | [board_pwm.c](../App/Board/board_pwm.c)，应用唯一写入点 `app_runtime.c CommitDuty` |
| BoardSafety_SetOutputsEnabled | 普通目标允许时置 MOE、PB10 高；唯一正常调用点在 TIM1；不允许则 DisableOutputs；测试目标恒走关断 | `board_safety.c BoardSafety_SetOutputsEnabled`、`app_runtime.c FinishControlCycle` |
| BoardSafety_DisableOutputs | 先撤 EN、TIM1 有时钟时清 MOE，标志归 0；disabled另清六路功率CCER；main/任务/ISR/故障均可调用，保留 CH4/CEN | `board_safety.c:36–45` |
| BoardSafety_LatchFault / Fatal | 先撤输出再清 CH1–3 六路 CCER、锁存；Fatal 另禁 IRQ 且不返回 | `board_safety.c:88–117` |

`open_foc.c OpenFOC_Stop`由 TIM1 的 `AxisMachine_Disarm` 在退出活动阶段时调用，先复位 PI 和启动沿，再返回 50% 交 Runtime 同步提交，保留未来明确START能力；硬件撤输出由命令适配/board_safety先执行。`tim.c HAL_TIM_Base_MspDeInit`仍无应用调用。CCR 预装载最后由定时器更新事件生效，不等同于 CPU 写入时刻。

`CommitDuty` 在初始化写中性值。TIM1 拍首由 BeginCycle 处理退出，采样故障由 Disarm 退控，RunFast 给出对齐、闭环或中性值，EndCycle 处理末端否决。NULL 不写。命令若在计算中途到期，先撤使能，再写中性值覆盖本拍结果。命令口可提前关断，正常使能仅由 FastISR 末端复核后请求。

### 保护判断入口

| 新增哪类判断 | 放在哪里 | 如何处理 |
| --- | --- | --- |
| 是否允许启动 | Axis 准入和命令口 | 拒绝未就绪的请求。待机、零偏尚未完成不锁存故障 |
| 旋变反馈失效 | `ReadFastFeedback` 和命令口 | 已使能时在接收命令前关断并锁存。尚未使能时拒绝或撤销请求，恢复反馈不会自动重启 |
| 运行中的电流采样故障 | [app_runtime.c](../App/Application/app_runtime.c) 的 `CheckRunProtection` | 已使能或有命令许可时，在 ADC 处理后、Clarke/Park 前只返回故障位。由 `UpdatePhaseCurrent` 先请求 Board 关断并锁存，再撤销命令、通知 Axis 退控 |
| 硬件使能异常 | [board_safety.c](../App/Board/board_safety.c) 的 `BoardSafety_OutputGuardOK` | TIM1 入口先读再关，回读异常锁存 `BOARD_FAULT_OUTPUT_GUARD`。紧急故障可直接调用 `BoardSafety_LatchFault` |

新增运行保护时，在 [board_safety.h](../App/Board/board_safety.h) 分配故障位，在 `CheckRunProtection` 合并该位，复用现有的关断、撤命令和退控路径。用 [axis_runtime_host.c](../tests/axis_runtime_host.c) 测正常、触发和撤销。只有 `current != NULL` 时才可读本拍相电流（A）和母线电压（V）。缺帧和零偏期间都可能为空，用 `sample_ok` 区分。当前未启用过压或过流判定。要求待机也生效的保护应另核对执行时点。

普通版对照上次软件使能状态检查 EN 输出模式和 ODR。PWM 准备前 EN 必须关，HAL 可暂置 MOE。准备完成后还核对 MOE，待机可保留 CCER 和 AF。禁输出目标始终要求 MOE、功率 CCER、EN 和六路 GPIO 保持关断状态，保留 CH4。寄存器回读无法证明实际引脚和功率级状态。

| 清除 / 恢复对象 | 当前规则与位置 |
| --- | --- |
| 板级 fault / first_fault / ipsr | `board_safety.c:15–17/88` 仅 C 初始化和运行置位；`InitSafe` 不清 fault，无运行清错 API，无应用 `NVIC_SystemReset` 调用 |
| axis_status FAULT | `axis_status.c:3/12` 与 `AXIS_STATUS_KEEP_FAULT` 保持锁存；仅复位初始化回 BOOT，无清错 API |
| AD2S 软件诊断 | `ad2s1210.c Init:507/568/730/758–759` 初始化及启动恢复清诊断；`UpdateFeedbackHealth:335` 每帧覆盖当前值、OR 累计值，均不清 board_fault |
| AD2S 芯片 fault | `ReadAndClearFault:446/458–462` 在初始化/恢复路径 SAMPLE、读 0xFF、再次 SAMPLE；非周期清错，实际器件清除效果未板测 |
| AD2S reset / ADC 事件 / 算法 reset | 0xF0 仅常量、无软件复位写入且 RESET 未接 MCU；`current_sense.c CurrentSense_Init / CurrentSense_TryReadRaw` 清 JEOS/JEOC 是事件消费；`FOC_ResetCurrentPI / FOC_ResetSpeedPI / FOC_ResetPolePairEstimator` 是 PI/估计器复位，均不授予输出许可 |

故障入口包括 `main.c Error_Handler/assert_failed`、`freertos.c` 栈溢出/malloc/创建失败钩子、`FreeRTOSConfig.h configASSERT`、`stm32h7xx_it.c` CPU 异常和 `AppRuntime_*` 检查。反馈/ADC 运行失效走 `LatchFault` 后返回，保留诊断运行；初始化/内核/HAL 致命错误及 CPU 异常走不返回的 `Fatal`。Break/Break2/AOE 当前关闭，不能宣称已有独立硬件关断保护。

## 时钟、外设与调度

| 项目 | 当前配置 / 约束 | 依据 |
| --- | --- | --- |
| 时钟 / 电压 / Flash 等待 | SYSCLK/HCLK 200 MHz，APB 分频 2；**VOS1**；生成代码 `FLASH_LATENCY_2`（读等待；Flash编程延迟另核） | `FOC_T.ioc RCC.CortexFreq_Value/HCLKFreq_Value/PWR_Regulator_Voltage_Scale`；`main.c SystemClock_Config:150/163–189`；这些是配置事实，非电气裕量验收 |
| TIM1 | 输入时钟 200 MHz，PSC=1、ARR=2499、中心对齐、RCR=1；推算 49.98 μs / 约 20.008 kHz；代码算法保留 50 μs 常量 | `tim.c MX_TIM1_Init:46–50`；`app_runtime.c AppRuntime_Init`；真实频率/相位待测 |
| HAL / RTOS 时基 | HAL TIM7，RTOS SysTick 1000 Hz；两者起点不同，时间戳不可混算 | `stm32h7xx_hal_timebase_tim.c HAL_InitTick:41`；`FreeRTOSConfig.h configTICK_RATE_HZ`；`main.c HAL_TIM_PeriodElapsedCallback` |
| IRQ | 抢占 TIM1=0、TIM7=4、USART1=5、SysTick/PendSV=15，子优先级均 0；RTOS 系统调用门槛 5，TIM1/TIM7 禁调用 RTOS API | `FOC_T.ioc NVIC.*`；`FreeRTOSConfig.h configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY` |
| RTOS | CMSIS_V2，appTask AboveNormal 4096 B，axisTask Normal 3072 B，canTask BelowNormal 4096 B（普通版只等待）；heap_4，16384 B，溢出检查2、malloc hook及Idle Hook开 | `FOC_T.ioc FREERTOS.*`；`freertos.c MX_FREERTOS_Init`；`FreeRTOSConfig.h` |
| ADC | TIM1 TRGO2 上升沿注入；U ADC1 rank1 CH16，V ADC2 rank1 CH19，W ADC3 rank1 CH10，母线 ADC3 rank2 CH1 | `adc.c MX_ADC1/2/3_Init:98–111/161–174/224–246`；禁止沿用 ADC1/JDR2 读 W 的旧假设 |
| AD2S SPI / GPIO | SPI1 Mode 1、8 bit、250 kHz，PB3/4/5；SAMPLE PB8、A1 PB9、A0 PE0、WR PE1；控制/采样来自 appTask | `spi.c MX_SPI1_Init:32/HAL_SPI_MspInit:74`；`main.h:62–69`；`ad2s1210.c` |
| FDCAN1 | HSE25 MHz，500 kbit/s，PD0 RX/PD1 TX AF9，FIFO0=8、TX FIFO=32、8B，644 B专用RAM；无IRQ/DMA | `fdcan.c MX_FDCAN1_Init/HAL_FDCAN_MspInit`；`board_can.c` 只在 Bench 启动与轮询 |
| RNG | HSI48 48 MHz、CED Enable，无IRQ/DMA；两目标均启动取数，普通目标仍无CAN服务 | `main.c SystemClock_Config/main`；`rng.c MX_RNG_Init/HAL_RNG_MspInit`；`app_runtime.c` |
| USART / EN | USART1 115200 8N1，现有 TX_IT；PB10 EN 低为禁止、高为使能 | `usart.c MX_USART1_UART_Init:31`；`board_config.h`、`board_safety.c`；物理电平与驱动响应待测 |

## 构建与内存

009.10 普通版 / Bench 的 TIM1_UP_IRQHandler 静态调用深度为 240 / 264 B。appTask 为 216 / 232 B，axisTask 为 184 / 120 B，canTask 为 120 / 340 B。静态调用图不计未解析的回调、中断嵌套和上下文保存。按 heap_4 的 8 B 对齐、每栈及 TCB 各 8 B 头、TCB 92 B、末端 8 B 估算，结合两版 ucHeap 的首尾对齐，仅扣业务任务后堆约余 4776 / 4776 B。普通版新增 CAN 任务本身占用 4208 B。实际水位查看 app_heap_min_free_bytes 和各任务的栈余量。

| 项目 | 当前事实与依据 |
| --- | --- |
| 工具链 / 语言 | ARMCC 5.06 update 7 build 960，C99 + GNU 扩展；每个目标工程71个`.c`、1个`.s`、0 C++；不从扩展名或 AC6 遗留选项推断语言标准 |
| ABI / 优化 | 实际对象参数 `--cpu Cortex-M7.fp.dp --c99 --gnu -O0 --debug --split_sections`；VFP 硬浮点参数 ABI，MicroLIB；依据 uvprojx、对象属性与 003 记录 |
| Flash | `0x08000000`、128 KiB，仅一个128 KiB擦除扇区；当前普通/测试目标map的实际ROM为62192/69796 B（60.73/68.16 KiB）。不能在程序尾部安排独立擦除参数区；器件头文件`stm32h750xx.h FLASH_SECTOR_TOTAL/SIZE`与RM0433一致 |
| RAM | DTCM `0x20000000`、128 KiB，当前两个目标使用0 B；AXI SRAM `0x24000000`、512 KiB，普通/测试目标RW+ZI为25784/26080 B，已含静态ucHeap及MSP；依据两目标实际sct/map |
| RTOS heap / 业务任务 | `ucHeap`仍为16384 B，实际地址见[009.10 两目标 map](validation/009-foc-layers.txt)；普通版和 Bench 的业务栈各合计 11264 B，运行时连同 TCB 从此堆分配，不能再计一次静态 RAM |
| 中断栈 / 内核任务 | MSP仍4096 B，实际地址见[009.10 两目标 map](validation/009-foc-layers.txt)；Idle/Timer 静态栈 512/1024 B、TCB 各 92 B；启动 C 库堆配置 512 B 但已被链接剔除 |

项目依据 [FOC_T.uvprojx](../MDK-ARM/FOC_T.uvprojx) `uAC6=0/useUlib/uC99/uGnu`；scatter 由 uVision 生成（`useFile=0`），实际 `.lnp` 引用 `MDK-ARM/FOC_T/FOC_T.sct`。本轮指纹与 map 见 [009.10 构建记录](validation/009-foc-layers.txt)，历史资源见[008构建记录](validation/008-can-query-20261116.txt)，005原map摘录留作历史；可复现全量/增量及独立策略检查命令见 [003 第4节](specs/003-c-port-architecture.md#4-构建语言标准与内存审查快照2026-11-06)。静态容量足够不等于最坏运行栈已经安全。

008.03在2026-11-17存储审查时的旧map摘录见[003原始记录](validation/003-architecture-build.txt)；历史 008.17 资源及指纹见[008 验证记录](validation/008-can-query-20261116.txt)。用户已确认新板仍为STM32H750并增加W25Q32JV（32 Mbit＝4 MiB）和保护相关运放；这是新板硬件信息，不是现有固件能力。当前IOC未配置QSPI，工程没有外Flash存储/启动实现，链接仍全部使用内部Flash/AXI RAM。新板分区、启动与掉电方案统一见[003第10节](specs/003-c-port-architecture.md#10-新板存储与程序执行规划2026-11-17拟议未实施)，尚未实施/板测；新增运放也不等于硬件关断路径已通过。

## DMA 与 cache：当前现状

- **没有业务 DMA。** Core 无 DMA handle、初始化、`__HAL_LINKDMA` 或启动调用；`.ioc` 没有 DMA IP/请求。`NVIC.ForceEnableDMAVector=true`、HAL DMA/MDMA 模块和驱动文件存在，只说明库可用。
- FDCAN1使用`0x4000AC00..0x4000AE84`（结束不含）的专用Message RAM，不是DMA1/2缓冲区；CPU按Device外设地址访问，工作帧在canTask栈，不新增数据缓存维护或D2 SRAM池。
- ADC 直接读 JDR；`ad2s1210.c ReadNormalHAL:490` 用阻塞 `HAL_SPI_TransmitReceive`，超时参数 10 ms；`board_io.c BoardIO_UartTransmitIT` 用 `HAL_UART_Transmit_IT`。当前缓冲是 CPU/IRQ 共享，不是假想的 DMA 所有权链。
- Core/启动路径没有 `SCB_EnableDCache/ICache`、CCR cache 开关写入或 cache 维护。正常复位后应用没有开启 cache；调试器接管场景的实际 `SCB->CCR` 尚待板读，不能仅凭源码报告运行值。
- `main.c MPU_Config:219–242` 只有 4 GiB NO_ACCESS、非缓存、子区域禁用 `0x87` 的区域，再开 privileged default；SRAM 地址落在被禁用的子区域，**这不等于已经把所有 SRAM 配成非缓存 DMA 池**。
- 当前 scatter 无 D2 专区；`system_stm32h7xx.c:86` 的 `DATA_IN_D2_SRAM` 未定义，对应 `SystemInit` D2 SRAM 时钟分支未启用。D2 SRAM3 专用池、可达性/cache 与启停所有权仅为 [003 第9节方案](specs/003-c-port-architecture.md#9-后续-dma内存与-d-cache-合同2026-11-06规划未实施)，未落地，不据此宣称 DMA 已可用。

## 尚未闭合的边界

旋变采样的间隔预算由 Runtime 在启动时传入，转换后的周期数假定运行中主频不变。008.17 的实测超限仍需复查。

005–008.06的历史构建与有限板测记录保留于对应spec/validation。历史 008.07已在Bench接入完整CAN START/UPDATE、原始期限与处理结果重读，SRC/HOST/BUILD通过，接口、首单到期及历史结果重读获HW PASS（有限），不能据软件status推断物理关断或带输出运行。当时仅新增电脑辅助脚本。实际工作仍包括同次启动START→UPDATE与异常事务板测、满负载/最坏时序与栈、正常功率配置和完整Axis生命周期、ADC/角度/PWM对时。最高机械转速、实际极对数、允许角误差及真实保护阈值未定；输出准备毛刺、Break路径、故障关断延迟和带输出闭环均需独立验收。

继续工作以 [当前入口](README.md)、对应 spec 和版本化 validation 为准。新增方案先写 spec；实现并验证后才更新本页的“当前事实”，旧截图和旧构建记录原位保留。
