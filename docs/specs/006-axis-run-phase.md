# 006 — Axis 运行阶段与状态机

## 006.06 Axis 选择控制操作

**目标**　延续 006.05 的工作区，将操作准入、快慢环控制选择、结束判定和结果归入 Axis。Runtime 只调度和交接这些决定，保留 Board 的硬件否决权。

**已实现**　固件只调整 Application 层。沿用原有状态机、命令口和 RTOS 任务。见[运行状态逻辑树](../ARCHITECTURE.md#运行状态逻辑树)。

| 交接点 | 006.05 | 006.06 |
| --- | --- | --- |
| 准入 | Runtime 分别判断 IDLE、速度和标定 | Axis 组合硬件条件及自身状态。命令口按当前操作检查，Bench 仅返回软件许可 |
| 执行 | 执行标志与标定标志组合判断 | Axis 区分待批准请求和当前生效的控制，快慢环共用已核准的控制模式 |
| 收尾 | Runtime 询问标定计数并生成结果码 | Axis 返回输出、结束请求和状态显示值。Runtime 确认先关断，再交由 Axis 核定结果。已撤销的命令不重复关闭 |

| 验收项 | 预期 |
| --- | --- |
| 职责 | FastISR 不按 Axis 状态、标定进度或命令类型分支，不生成标定结果码。Axis 不读外设、不调用 RTOS |
| 时序 | TIM1 分频、两目标 ADC 读点、控制计算和 CCR 写入顺序不变。正常闭环的 Park 与逆 Park 沿用同角 |
| 许可 | 未批准不输出，完成拍先撤输出再交付结果。过期、STOP、故障和失效反馈均不可误报成功 |
| 验证 | 两目标编译与调用图检查，主机覆盖待机、标定、启动、停止及末拍否决。硬件验收另列 |

**结果**　[006.06 验证记录](../validation/006-axis-run-phase-20261110.txt)

- 源码 PASS。两套目标的 Axis 状态机直接调用仅涉及自身和 OpenFOC。TIM1 中断调用图均无 RTOS。FOC、Board 及 CubeMX 文件相对 006.05 未改。
- 编译 PASS。两目标 Keil 全量编译均 0 错误、0 警告。TIM1 静态栈深普通版不变，Bench 增加 16 B。详见[内存核对](../ARCHITECTURE.md#构建与内存)。
- 编译期检查 PASS。两套配置分别编译 RTOS 策略和状态字检查。算法独立编译通过。
- 主机 PASS。七组回归通过。将此前一次性中断仿真整理为 [axis_runtime_host.c](../../tests/axis_runtime_host.c)，由 [run-command-host.ps1](../../tests/run-command-host.ps1) 每次从实际 Runtime 提取快环和提交函数。用模拟外设，在发布入口之后向命令核心注入测试帧，覆盖正常完成、末拍超龄、过期、缺帧、器件故障、STOP、前拍未使能及板级故障。另对 006.05 和 006.06 做离线对比，普通版 240925 拍记录一致，包括每次逻辑占空比提交和使能撤销顺序。
- 板测 NOT_RUN。未下载、未上电。主机未验证真实中断耗时、硬件采样窗口、CCR 生效时间或实际转子位置。

**下一步**　反馈接口和正常 PWM 提交点仍待单独审查。当前保留运行中途过期时先撤使能、再用中性占空比覆盖本拍计算值的路径。

## 006.05 电角度独立标定

**目标**　把上电电流零偏、显式电角度标定和闭环启动分开。停用临时排查代码。快环职责重排留待另行审查。

**已实现**　基于 main 的 535965e。原来每次 START 先对齐，满 1200 个慢拍直接转电流 PI。现在标定和运行分别申请、分别批准。状态与数据交接见[运行状态逻辑树](../ARCHITECTURE.md#运行状态逻辑树)。

| 验收项 | 预期 |
| --- | --- |
| 上电与空闲 | 零偏完成进入 IDLE，未标定时拒绝 START，不自动加压 |
| 电角标定 | 仅从 IDLE 独立请求，批准后固定电角度励磁，满 1200 个慢拍且末拍检查通过，撤输出并回 IDLE |
| 运行 | 新 START 直接进闭环，正常停止保留本次上电标定，重标中断不得沿用旧结果 |
| 否决 | STOP、超时、故障和无效反馈不能制造标定成功，旧请求不能自动开启下一阶段 |
| 排查与边界 | 可恢复地关闭临时镜像和首错抓取，保留保护、计时依据和命令隔离，不新增 CAN 操作或开放功率 |

**实现取舍**

- 复用 32 B 命令帧。普通版仅提供本地标定操作，速度与 Iq 字段须为零。命令处理回执 APPLIED 只表示本拍已安装命令。最终结果看命令口的 CALIBRATED 与 Axis 的电角有效位。未受理的请求不改既有偏置。重标一经受理就使原偏置失效，失败后要重新标定。
- 保留原有固定电角励磁算法。末拍先检查本拍电流、旋变、时效、故障和上拍软件使能，撤输出后才允许更新偏置。保留状态字观察码 3。没有机械回零、双向扫角、实际励磁或停稳判据。
- 新增 [drive_diagnostics.h](../../App/Common/drive_diagnostics.h) 统一三个层的排查开关，避免算法包含应用或外设头文件。默认编译去掉 Watch 镜像、ADC 序号与实测 U 换算、快环临界区探针，以及 Bench 首错与时序抓取。若需复查，在整个目标统一定义 DRIVE_DIAGNOSTICS_ENABLE=1 并重建。电流零偏仍采三路，控制用 V、W 重构 U。正式反馈年龄、缺帧保护、快环超时计数、状态和速度遥测保留。

**验收结果**　[原始记录](../validation/006-axis-run-phase-20261110.txt)

| 项目 | 状态 | 证据范围 |
| --- | --- | --- |
| 源码 | PASS | 无 CAN 标定指令，两目标默认不含临时抓取，TIM1 调用图无 RTOS，FOC 独立编译 |
| 工程编译 | PASS | 普通版和 Bench 隔离副本全量重建，均 0 错误 0 警告，核对 map 与栈深 |
| 编译期检查 | PASS | 两套宏下分别编译 RTOS 策略和 Axis 状态字检查 |
| 主机 | PASS | 七组回归，含默认与显式开排查两种 FOC 模式。另以模拟外设执行实际 FastISR 入口的八种末拍场景 |
| 板测 | NOT_RUN | 未下载、未上电。主机模拟不证明实际转子对齐、器件响应、PWM 生效或最坏中断时序 |

### 006.05 的快环对照与建议（控制操作选择已由 006.06 实施）

对照开源 ODrive fw-v0.5.6 的 v3 板。该版双轴时序依赖 TIM8、TIM1 与两次 ADC 采样，不能据此推断本板采样窗口。

| 环节 | ODrive 的判断与动作 | Drive_V1 的差异与建议 |
| --- | --- | --- |
| 发起控制 | [TIM8 更新与控制中断](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/Board/v3/board.cpp#L477-L571) 先判计数方向交替，上数时采编码器并触发控制中断，下数预写 50%。两次 ADC 取数检查完成标志，尾部核对跨过一次更新 | 本板单次 TIM1 回调承担整拍。保留现有频率和 ADC 读点，先量清采样、计算、CCR 生效的时间关系 |
| 选择算法 | [标定](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/encoder.cpp#L346-L459) 和 [闭环](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/axis.cpp#L299-L329) 接入不同给定和相位源，都可启用同一电流控制器。[退出时解除绑定](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/motor.cpp#L266-L281) | Axis 负责空闲、标定、运行的选择。建议由 Axis 给出本拍动作和完成结果，Runtime 无需展开判断标定阶段 |
| 采样与保护 | [测量回调](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/motor.cpp#L603-L683) 检查零偏有效性、母线和实测电流，第二次采样更新零偏 | 本板采用上电静态零偏。当前 Iq 限幅约束指令。实测过流和母线阈值应在硬件条件明确后独立审查 |
| 计算 | [每拍调度](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/main.cpp#L364-L465) 检查轴、看门狗并更新各组件。[FOC](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/foc.cpp#L66-L193) 先锁存输入，输出时验证测量与时间戳，按两个时刻的相位分别做 Park 与逆 Park | 本板旋变任务与电流采样异步，同一快照跨多拍。应先留清楚时间依据，再评估角度补偿 |
| 输出 | [PWM 回调](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/motor.cpp#L686-L715) 有控制器才计算，已使能且结果正常才提交控制占空比 | 当前 Runtime 可能一拍多次写 CCR，最后复核使能。建议把正常占空比提交集中到一处，继续允许故障随时先关输出，保留最终期限复核 |

下一步先审查正常输出的提交时刻及故障路径，再审查状态字和遥测读写归属。当前未变更 TIM1 触发、ADC 读点、任务划分或硬件授权策略。

## 006.04 CubeMX 管理业务任务

**目标**　基于 main 的 422aa55。新人打开一个 FOC_T.ioc 即可看到全部业务任务，在生成入口的 USER CODE 区接入对应业务步骤。保持 TIM1、FOC、命令时效和硬件授权策略。

**已实现**　任务入口、运行权限和堆栈预算见[架构页](../ARCHITECTURE.md#任务入口与权限)。CubeMX 6.16.0 的 CMSIS_V2 模板会为配置中的每个任务生成创建语句。采用单一配置，避免两套外设配置漂移或生成后手改。代价是普通版也要给 CAN 分配常驻栈和任务控制块。

| 范围 | 006.03 | 006.04 |
| --- | --- | --- |
| 创建与入口 | 只有 appTask 来自 CubeMX，两个工作任务手写 | 三个入口及创建语句都由 CubeMX 生成，保留启动同步和节拍 |
| CAN | 普通版无此任务 | 普通版不发送启动标志，意外放行报错，Bench 继续独占 CAN 轮询 |
| 命令发布者 | 命令端口直接引用生成代码的全局句柄名 | 三句柄非空且互异后按目标绑定一次，拒绝中断、重复及运行中绑定 |
| 诊断 | 仅 Bench 扫描 CAN 栈 | 两版 Idle 扫描全部业务栈，按目标保留原遥测路径 |

**验收**　副本实跑 CubeMX 再生成，检查入口、任务属性、无手写创建、两目标源列表与宏。验证启动失败、等待和放行、错误上下文、重复绑定、普通版不执行 CAN、Bench 禁输出、两版 ADC 顺序、Idle 诊断、命令及 FOC 回归。两目标 Keil 重建核对 map、栈及堆预算。板上时序和水位另验。

- 源码与再生成 PASS。CubeMX 在副本补齐 .ioc 的 RNG 初始化顺序，与 main.c 既有位置一致。最终再生成的 .ioc 与所有源文件逐字节一致。Keil XML 有格式、空节点和根属性命名空间差异。原工作区已有 Keil 改动保留。导入提示和核对明细见[006.04 验证记录](../validation/006-axis-run-phase-20261110.txt)。
- 编译 PASS。原工程副本全量重建和再生成副本构建，两目标均为 0 错误、0 警告，各目标前后 HEX 逐字节一致。编译期检查 PASS。两目标分别通过 85 项 RTOS 策略、27 项 Axis 状态检查，9 种功率配置符合预期。
- 主机 PASS。任务初始化及入口测试普通版 175 条、Bench 811 条断言，真实命令端口分别 97、649 条断言。两种 ADC 顺序各 71,269 条，命令、FOC、Idle、遥测和 CAN 回归通过。
- 板测 NOT_RUN。后续先看三任务启动与最低剩余堆，再看栈水位、旋变采样间隔及 TIM1 耗时。008.17 的采样超龄问题仍未关闭。

## 006.03 第五步 · RTOS 和 TIM1 分工

以下为历史记录。当前创建方式和任务数量见 006.04。

**目标**　以 19acfee 为基线。appTask 专管旋变采样，axisTask 管 Axis 生命周期、电源准备和低频诊断，只有 Bench 增设 canTask。TIM1 保留有效命令复核、20 拍分频、预定位执行、电流环、PWM 和快速否决。沿用原 ADC 校准和采样点。

**验收**　未获本轮批准不得输出，STOP、过期、故障及末端否决无需等待任务，旧批准不能重启。预定位按实际执行的慢拍计数，1200 拍边界及下一拍速度环不变。启动前任务不得访问未初始化设备，TIM1 不调用 RTOS，Bench 不得驱动电机。验证主机回归、双目标重建、Flash/RAM、堆和栈余量。实板另验任务时序、采样间隔、关断与水位。

**已实现**　[运行逻辑树](../ARCHITECTURE.md#运行状态逻辑树)和[构建与主机证据](../validation/006-axis-run-phase-20261110.txt)已更新。

| 范围 | 006.02 | 006.03 |
| --- | --- | --- |
| 调度 | 采集、通信、遥测共用 appTask | appTask 专职采集，axisTask 处理生命周期和遥测，Bench 的 canTask 处理 CAN |
| 启动 | START 生效当拍进入预定位 | 有效 START 提交代次，任务批准，TIM1 再核对实时命令。等待期间不延长期限 |
| 运行 | TIM1 写所有阶段 | 任务写阶段和计划，TIM1 执行并反馈慢拍进度，关断不等任务 |
| 诊断 | Idle 只扫描 appTask | Idle 扫描所有已创建业务任务，采集耗时只覆盖采集任务自身 |

- 源码 PASS。TIM1 保留硬件和命令否决权。校准、FOC 算法、增益和外设配置未改。两个工作任务启动用线程标志，运行期各自等待 1 tick，未做 TIM1 到 RTOS 的逐拍唤醒。
- 编译 PASS。普通版和 Bench 全量构建及注释更新后的增量构建均为 0 错误、0 警告。两个版本的 Flash、RAM、任务栈预算见[架构页](../ARCHITECTURE.md#构建与内存)。
- 编译期检查 PASS。9 组功率配置测试符合预期，普通版没有 canTask。两版 Axis 模块均无 HAL 或 RTOS 头文件依赖。
- 主机 PASS。命令核心 612 条、Axis/FOC 688 条断言。包括任务未唤醒、批准后撤销、过期、跨代重启、故障锁存和第 1200 拍交接。按实际执行起点对齐后，与 19acfee 在同种浮点模式下 85,000 拍的 16 项控制数据逐字节一致。已覆盖启动标志、等待、发布者、CAN、ADC、栈扫描及遥测。主机不模拟真实调度时间。
- 板测 NOT_RUN。普通目标仍无运行命令源，Bench 仍禁止功率输出且不向 FOC 安装命令。任务拆分尚未证明 008.17 记录的 2088.375 µs 采样间隔问题已解决。

**下一步**　先在禁输出条件下核对任务启动、水位、采样间隔、TIM1 和临界区最坏耗时，再测 CAN 负载下的 STOP、过期、故障和实际输出状态。电流零偏方案另行处理。

## 006.02 统一 Axis 运行状态机

以下为历史记录，生命周期归属与首次 START 时序以 006.03 为准。

**已实现**。基于 `6d696a8`，把运行阶段和预定位计时从 FOC 移至 TIM1 独占的 Axis 状态机，保留命令、快速关断和只读状态发布的原职责。RTOS 任务、通信、校准算法、TIM1 分频和 ADC 取样点不变。

| 范围 | 之前 | 当前实现 |
| --- | --- | --- |
| State | FOC 私有运行标志、启动沿和倒计时 | Axis 统一管理 BOOT、CALIBRATING、IDLE、ALIGNING、RUNNING、FAULT |
| Status | 实际使能和 FOC 阶段投影 | 按实际使能和 Axis 对齐状态发布，保留协议位定义 |
| 调度 | FOC 自行判定启动和预定位结束 | TIM1 在原快慢环位置调用 Axis，由 Axis 选择算法 |
| 保护 | 命令有效性、板级锁存和末端复核 | 保留原检查和关断顺序，Bench 始终不给控制器下发运行目标 |

新增 `App/Application/axis_state_machine.c/.h`。独立生命周期调度可在主机上直接测试，避免在观察器或命令校验模块中控制 FOC。初始化以后只允许 TIM1 推进状态，故障处理不等待下次调度。

验收覆盖首拍启动、校准未就绪、UPDATE 保持对齐进度、1200 拍边界、STOP/到期不自动重启、FAULT 锁存与末端撤许可。与上次提交逐拍比对控制量，核查命令、启动、禁输出、两目标编译及内存布局，板测另列。

### 本轮验证

- 源码 PASS。两目标各编入一份状态机。保留 ADC 早读与晚处理、每 20 拍的慢环位置、快环前 Iq 限制以及末端关断顺序。没有修改 FreeRTOS 任务和中断优先级。
- 主机 PASS。命令核心 612 条、Axis/FOC 507 条断言通过。旧 Watch 步进清零行为已回归。覆盖校准未完成、无效 UPDATE、对齐边界、同拍末端撤许可、重启和故障锁存。对齐阶段名称映射后，与 6d696a8 的 85,000 拍、16 项数据在同种浮点模式下逐拍一致。启动、空闲任务、CAN 和端口回归通过。
- 编译期检查 PASS。9 类配置检查符合预期，FOC 可脱离 HAL 编译。
- 编译 PASS。两目标全量编译均 0 错误、0 警告。普通与 Bench 的 ROM 分别增加 240 和 220 B。静态 RAM 普通不变，Bench 减少 8 B。链接器可见 FastISR 栈深分别由 216 和 264 B 增至 240 和 280 B。[追加记录和指纹](../validation/006-axis-run-phase-20261110.txt)
- 板测 NOT_RUN。下一步在禁输出条件下核对状态、最坏中断耗时和实际栈水位。008.17 旋变超龄仍未解决。

### 接口迁移与边界

- main 调用 `AxisMachine_Init`。仅 TIM1 调用 `AxisMachine_BeginCycle`、`RunSlow`、`RunFast` 和 `EndCycle`。校准进度仍由 CurrentMonitor 推进，不在状态机中再次计数。后台继续从已发布的数据读取状态。
- 删除 FOC 内的 `command.run`、启动沿、对齐剩余计数和三阶段枚举。原 `OpenFOC_GetRunPhase` 改为 `AxisMachine_State`。状态编号兼容 Axis 观察码，和旧的 FOC 三值编号不同。删除未使用的 `OpenFOC_Run_1ms` 别名，`OpenFOC_Run_20kHz` 现在接收本拍是否执行对齐的参数。外部旧调用点应走 Axis 调度，不能只给 FOC 写目标来启动。
- 实际使能取原有门禁和 Axis 活动阶段的交集。Bench 的命令测试允许有协议许可，给 Axis 的帧仍为 NULL。故障先交给板级关断，命令端口撤销后由 Axis 清理控制器。复位前不从 FAULT 重新对齐。见[运行状态逻辑树](../ARCHITECTURE.md#运行状态逻辑树)。

## 006.01 历史阶段接口

以下是旧接口和旧路径的历史记录。上面的 006.02 已取代旧的计算阶段判断，旧板测不覆盖本轮。

**一句话：** 复用现有命令/输出权威，为FOC提供准确的只读“待机／对齐／闭环计算”阶段，消除无命令却显示对齐的歧义。

**实施状态（2026-11-10）：** 第一段已实现；基线`1d3f101`＋本轮差异，分支`Xiao_ODrive`，开始工作区干净。SRC/BUILD/HOST PASS；HW本轮四项禁输出观察PASS（用户截图），物理对齐/闭环与最坏耗时仍未验证；[本轮原始记录与指纹](../validation/006-axis-run-phase-20261110.txt)。本006为Axis生命周期的第一段，不宣称完整Axis管理或带输出验收完成。

| 部位 | 改前 → 已实现 | 目的 |
| --- | --- | --- |
| FOC阶段接口 | 依赖多个内部量和诊断镜像 → 从私有量派生只读枚举 | 清楚区分请求已生效与FOC当前计算阶段 |
| 待机镜像 | Init/无命令慢拍可能aligning=1 → 始终0 | 避免“没开工却挂牌正在对齐” |
| Axis状态发布 | 读取可被Watch改写的aligning镜像 → 读取私有阶段Getter | 保留轴状态原有输出门控，不引入第二权威 |
| 验证 | 原命令/FOC覆盖 → 增加阶段边界与取消/重启测试 | 编译和HOST先行，板测不继承旧版本结论 |

| 验收 | 当前状态 | 要求 |
| --- | --- | --- |
| SRC | PASS | 两路复核；只派生私有阶段，无第二权威，取消清理和输出顺序保留 |
| BUILD | PASS | 两目标增量0错误0警告，13/14秒；输入及产物绑定原始记录 |
| HOST | PASS | 实际Core203＋FOC407＝610断言；新增352项FOC检查，旧55项保留；仅CPU桩，不模拟真实IRQ/硬件 |
| HW（本轮四项） | PASS（有限观察） | [用户截图](../validation/006-axis-run-phase-20261110-watch.png)：stage=0x64、aligning=0、fault=0、output=0；不含时长证明、板端固件指纹回读、物理对齐/闭环或最坏耗时 |

**下一步：** 本轮四项截图符合预期，006第一段可作为独立检查点由用户提交；不再重复栈开关A/B。后续功能先明确真实通信入口及Axis编排缺口，继续复用现有命令/输出权威。截图沿用此前母线断开、控制/传感器供电的测试安排；未据此开放功率输出。

## 1. 现状审查：已有职责与本次缺口

| 已有职责 | 文件 / 函数依据 | 本次处理 |
| --- | --- | --- |
| 完整请求/seq/期限/epoch/START/UPDATE/STOP | [axis_command_core.c](../../Core/Src/axis_command_core.c) `PublishValidated/RequestStop/Tick/Guard/Revoke` | 继续复用，不建立另一邮箱/许可或重放规则 |
| 任务交接与硬件先关、软件再撤销 | [axis_command.c](../../Core/Src/axis_command.c) `Submit/Stop/BeginCycle/FinalPermit/RejectActive` | 保持appTask唯一普通发布者，TIM1拥有active/epoch |
| 反馈/ADC验证与最终输出 | [app_runtime.c](../../Core/Src/app_runtime.c) `AppRuntime_FastISR`；[board_safety.c](../../Core/Src/board_safety.c) | 最终许可、fault和输出寄存器权威不变 |
| 命令安装、对齐倒计时、PI复位 | [open_foc.c](../../Core/Src/open_foc.c) `ApplyCommand/Ramp_1ms/Stop/Run_20kHz` | 这些行为已存在，本次只建立准确阶段接口 |
| BOOT/CALIBRATING/IDLE/ALIGNING/RUNNING/FAULT观察 | [axis_status.h](../../Core/Inc/axis_status.h) `AXIS_STATUS_NEXT`；`AxisStatus_Publish/LatchFault` | 保持只读观察职责，不升级成新控制权威 |

发现：`OpenFOC_Init`及`OpenFOC_Ramp_1ms`无command分支把`foc_aligning`写1，但`OpenFOC_Stop`写0。原AxisStatus还受`board_output_enabled`门控，故此问题没有证明会误开输出；它会混淆后续状态接口。控制实际使用私有`command_run/align_ms_left`，所以新阶段应从它们派生，不能再新增一份可写状态决定运行。

上游参考固定为[ODrive fw-v0.5.6 / axis.cpp run_state_machine_loop](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/axis.cpp#L455)及[axis.hpp requested_state/current_state](https://github.com/odriverobotics/ODrive/blob/a308314ed2ca613164b81e7bbdfacc53cd1859ff/Firmware/MotorControl/axis.hpp#L202)。本轮重新读取固定版本；只采纳“请求与执行阶段分开表达”的组织方式，不复制其C++对象、独立轴线程、任务链或自动清错路径。现有命令边界已经提供了请求交接，不直接暴露一个可写requested_state绕过它。

## 2. 阶段和转换合同

已新增`FOC_RunPhase OpenFOC_GetRunPhase(void)`；当前实现与数据所有权见[架构](../ARCHITECTURE.md)：

| 枚举 | 私有量判定顺序 | 含义 / 不代表什么 |
| --- | --- | --- |
| `FOC_PHASE_IDLE=0` | 首先判断command_run==0 | 无活动FOC命令；对齐计数可预置1200但不表示正在对齐；不代表轴无fault |
| `FOC_PHASE_ALIGNING=1` | 有命令且align_ms_left>0 | 当前选择对齐计算阶段；不证明物理转子对齐有效 |
| `FOC_PHASE_CLOSED_LOOP=2` | 有命令且align_ms_left==0 | 当前选择闭环计算阶段；不代表EN开启、反馈有效、转动或速度达标 |

这个枚举与`FOC_ControlState`控制模式不同。后者描述电流/速度环等模式；本次仍只接受现有速度模式，不开放旋变开环调试模式。

```mermaid
stateDiagram-v2
    [*] --> IDLE: 初始化
    IDLE --> ALIGNING: 已验证新命令在TIM1生效
    ALIGNING --> ALIGNING: 同一命令重投影或UPDATE
    ALIGNING --> CLOSED_LOOP: 对齐计数归零
    CLOSED_LOOP --> CLOSED_LOOP: 同一命令或UPDATE
    ALIGNING --> IDLE: STOP或活动命令撤销后ApplyCommand(NULL)
    CLOSED_LOOP --> IDLE: STOP或活动命令撤销后ApplyCommand(NULL)
```

- 首次非空命令在快拍立即进入ALIGNING，不等下一慢拍。保持既有1200次`Ramp_1ms`调用边界，不能把它说成精确1200 ms的物理对齐验收。
- 重复安装同一active和UPDATE不重启对齐、不恢复已撤销命令；新START是否合法仍由命令核心决定。
- STOP、到期、失去ready、故障由现有边界撤销。`OpenFOC_ApplyCommand(NULL)`立即回IDLE，保持现有PI/参考归零和中性占空比写入；随后再多次慢拍也不能把镜像改回ALIGNING。
- 快拍中STOP后下次有效START，即使之间没有慢拍，也必须重新对齐。故障仍由board_safety锁存到复位，新增Getter没有清错或启动接口。
- `foc_aligning`保留为兼容Watch镜像；Init、Stop、无命令慢拍一致为0，每次ApplyCommand尾部从Getter刷新；真实对齐为1。Watch伪造镜像不能改变Getter或授权输出。

## 3. 谁能读写、何时生效

- 私有`command_run/align_ms_left`继续由启动前初始化及运行中的TIM1代码写入；Getter不写数据、不分配、不阻塞、不调用RTOS、不操作PWM。
- Getter只允许启动前或TIM1同一控制调用上下文读取；它连续读取两个私有字段，**不是跨任务原子快照**。appTask以后要获取阶段，必须通过明确的已发布快照接口；本次不新增该共享接口或更改72 B命令快照。
- `AppRuntime_FastISR`在既有短PRIMASK区、`BoardSafety_SetOutputsEnabled`后，使用Getter的ALIGNING判断调用现有AxisStatus。轴FAULT仍优先，输出未使能仍不会报告轴RUNNING。
- `FinalPermit`撤销时先撤硬件，FOC清理仍在短临界区之外完成；状态发布此时受输出0门控。Getter不能在取消清理前被用来代替硬件状态判断。
- `foc_enable`、反馈有效性、输出门禁可使计算返回中性占空比；阶段只是私有命令及对齐进度的解释，绝不能替代这些条件。

## 4. 实施范围与验收

产品文件限定`open_foc.h/.c`、`app_runtime.c`；扩展现有`tests/open_foc_command_host.c`，复用`tests/run-command-host.ps1`。不新增需要手动加入Keil的源文件。

HOST使用实际FOC/Core/Xmath：初始化/无命令多次慢拍保持IDLE；首命令即时ALIGNING；第1199/1200拍边界；对齐中UPDATE不重置；闭环UPDATE不回对齐；STOP/NULL立即IDLE和PI归零；无慢拍间隔重新START；伪造诊断镜像不改变Getter。结合实际命令核心检查STOP/到期/ready丢失/故障撤销投影到IDLE且旧命令不自动恢复。

板测只在`FOC_T_CommandBench`、母线断开且控制/传感器供电条件下进行：`axis_bench_stage=0x64`、`foc_aligning=0`、`board_fault_mask=0`、`board_output_enabled=0`。测试目标的active命令仍不传FOC，因此FOC保持IDLE正是预期；不能用该结果声称已在硬件验证ALIGNING→CLOSED_LOOP。

没有调整命令范围、对齐时长/电压、PI、ADC/SPI/PWM、RTOS、2 ms预算、堆栈、CubeMX或DMA；不自动下载/提交。最高速度/极对数/物理对时/保护验收仍是带输出推进前的独立事项。

## 5. 实际结果与未关闭范围

修改3个产品文件及1个既有测试文件，未新增产品源文件或更改Keil/CubeMX配置。两目标map确认运行时及Apply确实链接Getter；代码24 B、函数静态栈0 B。实际ROM：测试61268 B、普通58996 B；静态RAM保持25760/25552 B。用户随后提供四项Watch截图，stage=100、aligning/fault/output均0，本轮禁输出待机/演练有限观察通过。截图本身不显示连续运行时长或板端版本；当前本地源码/HEX与初次记录一致，AXF全文件指纹变化但fromelf导出的61268 B加载内容及入口与原HEX完全一致，详情追加在原验证记录。未重新构建或操作硬件。

本次不实现完整校准任务链、受控减速、在线清错、自动重启、真实通信协议、输入队列/可靠ACK或跨复位会话。若后续需要更完整Axis协调器，必须先列出它独占的新职责，并复用现有命令核心、FOC算法和board_safety；不能有两个模块同时拥有active、epoch或PWM使能。
