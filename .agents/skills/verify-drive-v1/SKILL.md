---
name: verify-drive-v1
description: 验收 Drive_V1 已提交的 STM32H750 固件改动。用户要求合并前检查、回归 ADC 采样、Axis 标定与运行或 Bench CAN 命令时，执行 Windows 主机测试，给出中文结论和证据。实板测试需另行安排。
---

# Drive_V1 主机验收

从含 `FOC_T.ioc` 的 Drive_V1 仓库根目录运行。先核对当前分支和待审提交，遵守仓库 `AGENTS.md`。本技能只验证本地 HEAD，不改固件，不操作硬件，也不自动提交或合并。

## 预检

```powershell
python .agents/skills/verify-drive-v1/scripts/verify.py doctor
```

确认「预检通过」中的分支、完整提交号和 GCC 版本。需要 Python 3.10+、Git、PowerShell 7 和 Cygwin GCC。脚本沿用本项目编译器路径，可用环境变量 `DRIVE_GCC` 指定其他 gcc.exe 的绝对路径。

若主机测试输入有未提交的改动，列出差异并说明本次未验收。开发中可以直接运行仓库的相关测试。不要为了通过预检而提交、隐藏或还原改动。未提交的 Keil 配置不参与主机测试。

## 验收

```powershell
python .agents/skills/verify-drive-v1/scripts/verify.py all
```

合并前建议运行全部三组。单项复查可将 `all` 换为 `adc`、`axis` 或 `can`。ADC 改动同时核对采样与 Axis 缺帧关断。按[场景与判据](references/scenarios.md)检查动作和结果，未跑的项目单列。

## 读结果

脚本将本次提交导出到独立目录，测试完成或失败时自动清理临时副本。核对命令退出码、提交号、日志和清理结果。原始日志保留测试自身的输出。证据位于脚本打印的 `build/verify-drive-v1/` 子目录，入口为 `summary.txt`。

用中文简报「提交号、结论、失败项或未验项、证据链接」。主机通过仅证明模拟条件下的行为。若用户要求合并审查，另核对代码差异及普通版、Bench 构建证据是否与待审代码对应。没有证据的项目注明未验证。
