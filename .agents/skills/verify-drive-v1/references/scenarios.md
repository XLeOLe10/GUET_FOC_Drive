# 验收场景与判据

所有命令从 Drive_V1 根目录运行。三组测试使用独立导出的已提交源码和仓库现有测试夹具。原始日志中的英文标识用于定位。

## ADC 采样与零偏

```powershell
python .agents/skills/verify-drive-v1/scripts/verify.py adc
```

- 上电后无需 START，普通版在慢环位置之后读数，Bench 在旋变快照前读数。诊断关闭和开启各覆盖两版。
- 在 `adc.log` 与 `runtime-host.txt` 核对 8 种 JEOS 组合。三路就绪才清标志，按 U、W、V、母线顺序读取。缺帧不改缓冲、不重试、不推进零偏。
- 第 6096 个有效样本只完成零偏，下一个有效样本才进入电流变换。模拟寄存器不能证明硬件同帧或实际采样时间。

## Axis 标定、启动和停止

```powershell
python .agents/skills/verify-drive-v1/scripts/verify.py axis
```

- 在 `axis.log` 核对 `final-tick scenario`。场景 0 覆盖标定后回待机、新 START、STOP 和到期撤销。
- 场景 1 至 7 依次覆盖标定末拍超龄、命令到期、ADC 缺帧、器件故障、STOP、上拍失能和板级故障。场景 3 必须锁存故障且标定失败。
- 检查 FastISR 断言、使能撤销和中性占空比结果。普通版缺少实际标定发起方，主机在发布入口后注入合成命令。无法据此推断实体引脚、转子动作或其他拍的超龄处理。

## Bench CAN 命令与回执

```powershell
python .agents/skills/verify-drive-v1/scripts/verify.py can
```

- 普通版 CAN 任务等待。Bench 禁止功率输出，主机用模拟 CAN 收发、时间及测试回调驱动通信处理。
- 在 `can.log` 核对 `txn-core-0` 的 START、UPDATE 和重发。测试目标更新为 100 rpm 和 1 A，重发不产生第三次提交。
- 核对 `txn-core-1`、`txn-core-2` 的 STOP 回执与撤销结果，以及最后的场景汇总。主机通过不证明实板通信时序或电机停稳。
