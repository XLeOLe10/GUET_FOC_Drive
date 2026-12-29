"""在 Windows 主机上验收 Drive_V1 当前提交，不连接硬件。"""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory, mkdtemp
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[4]  # 仓库根目录下的 .agents/skills/verify-drive-v1/scripts/verify.py
INPUTS = ("App", "Core", "FOC_T.ioc", "tests",
          "Middlewares/Third_Party/FreeRTOS/Source/CMSIS_RTOS_V2")
GCC = Path(os.environ.get("DRIVE_GCC", r"D:\FPGA\QuartusII_13.0\quartus\bin64\cygwin\bin\gcc.exe"))
SUITES = {
    "adc": "run_runtime_boot_host.py",
    "axis": "run-command-host.ps1",
    "can": "run-can-service-host.ps1",
}
LABELS = {"doctor": "环境预检", "all": "全部主机测试", "adc": "ADC 采样",
          "axis": "Axis 标定与运行", "can": "Bench CAN 命令"}
USAGE = "用法　python .agents/skills/verify-drive-v1/scripts/verify.py 选项\n" + "\n".join(
    f"  {key:8} {value}" for key, value in LABELS.items()
)


def git(*args):
    """执行本地只读 Git 命令，返回文本。失败时按原命令报错。"""
    return subprocess.check_output(["git", "--no-optional-locks", *args],
                                   cwd=ROOT, encoding="utf-8").strip()


def doctor():
    """只读检查工具和测试输入，返回提交号、编译器版本。失败时不创建验收目录。"""
    if not GCC.is_absolute() or not GCC.is_file() or not shutil.which("pwsh"):
        raise SystemExit("请检查 PowerShell 7（pwsh）及主机编译器。可用 DRIVE_GCC 指定 gcc.exe 的绝对路径。")
    if sys.version_info < (3, 10):
        raise SystemExit("需要 Python 3.10 或更新版本。")
    rev = git("rev-parse", "HEAD")
    changes = git("status", "--porcelain", "--", *INPUTS)
    if changes:
        raise SystemExit("下列主机测试输入与 HEAD 不一致，本次未运行。请先核对待验收的提交。\n" + changes)
    for name in ("FOC_T.ioc", "App/Board/current_sense.c", "Core/Src/freertos.c",
                 *("tests/" + script for script in SUITES.values())):
        git("cat-file", "-e", rev + ":" + name)
    gcc = subprocess.check_output([str(GCC), "--version"], stderr=subprocess.STDOUT,
                                  errors="replace")
    version = next((line for line in gcc.splitlines()
                    if "gcc" in line.lower() and "FAST_CWD" not in line), None)
    if not version:
        raise SystemExit("无法识别 GCC 版本，请检查 DRIVE_GCC。")
    print("预检通过", git("branch", "--show-current") or "分离的 HEAD", rev, version, flush=True)
    return rev, version


def drive(feature, work, proof):
    """在独立副本中运行指定主机测试。先保存原始输出，再核对退出码与证据。"""
    script = "tests/" + SUITES[feature]
    if feature == "adc":
        cmd = [sys.executable, "-E", script, "--compiler", str(GCC), "--output-dir", "build/adc"]
        checks = ["all 8 JEOS combinations", "ADC phase diagnostic assertions",
                  "capture follows original fault/disarm", "source order for Bench early ADC"]
    else:
        cmd = ["pwsh", "-NoProfile", "-File", script, "-Compiler", str(GCC)]
        if feature == "axis":
            checks = [f"PASS: final-tick scenario {i}," for i in range(8)]
            checks += ["FastISR assertions", "HOST command and FOC integration suites PASS"]
        else:
            checks = ["CAN service txn-core-0:", "CAN service txn-core-1:",
                      "CAN service txn-core-2:", "CAN service HOST:"]
    log = proof / (feature + ".log")
    with log.open("wb") as out:
        out.write(("$ " + subprocess.list2cmdline(cmd) + "\n").encode())
        out.flush()
        status = subprocess.run(cmd, cwd=work, stdout=out, stderr=subprocess.STDOUT)
        out.write(f"\nexit={status.returncode}\n".encode())
    trace = work / "build/adc/runtime-host.txt"
    if feature == "adc" and trace.is_file():
        shutil.copyfile(trace, proof / "runtime-host.txt")
    if status.returncode:
        raise RuntimeError(f"{feature} 退出码为 {status.returncode}，请查看 {log.name}")
    text = log.read_text(encoding="utf-8", errors="replace")
    missing = [key for key in checks if key not in text]
    if feature == "adc":
        modes = re.split(r"ADC feedback diagnostics=([01])", text)
        expected = {(mode, target) for mode in "01"
                    for target in ("Bench early-ADC", "normal late-ADC")}
        for mode, part in zip(modes[1::2], modes[2::2]):
            passed = re.search(r"PASS: \d+ (Bench early-ADC|normal late-ADC) processing assertions", part)
            if passed:
                expected.discard((mode, passed[1]))
        missing.extend(f"diagnostics={mode} {target}" for mode, target in sorted(expected))
        if not (proof / "runtime-host.txt").is_file():
            missing.append("runtime-host.txt")
    if missing:
        raise RuntimeError(f"{feature} 缺少验收证据 {missing}")
    return f"通过　{LABELS[feature]}　{log.name}　SHA256 {hashlib.sha256(log.read_bytes()).hexdigest()}"


def main():
    """每次命令只验证一个提交。证据目录独立，失败时同样保留摘要和已有日志。"""
    if sys.argv[1:] in (["-h"], ["--help"]):
        print(__doc__)
        print(USAGE)
        return
    if len(sys.argv) != 2 or sys.argv[1] not in LABELS:
        raise SystemExit(USAGE)
    request = sys.argv[1]
    rev, version = doctor()
    if request == "doctor":
        return
    folder = ROOT / "build/verify-drive-v1"
    folder.mkdir(parents=True, exist_ok=True)
    proof = Path(mkdtemp(prefix=rev[:8] + "-", dir=folder))
    print("证据目录", proof, flush=True)
    summary = proof / "summary.txt"
    refs = git("show-ref", "--heads")
    results = [f"提交　{rev}", f"范围　{LABELS[request]}（{version}）", "本次未运行 Keil 构建或实板测试。"]
    try:
        # 成功或失败都只清理本轮临时副本，保留上层的验收证据。
        with TemporaryDirectory(dir=proof, prefix="work-") as tmp:
            work = Path(tmp).resolve()
            if work.parent != proof.resolve():
                raise RuntimeError("临时目录不在本轮证据目录内")
            archive = work / "source.zip"
            git("archive", "--format=zip", "-o", str(archive), rev, "--", *INPUTS)
            with ZipFile(archive) as z:
                z.extractall(work)
            for name in (SUITES if request == "all" else [request]):
                results.append(drive(name, work, proof))
        if work.exists() or git("rev-parse", "HEAD") != rev or refs != git("show-ref", "--heads"):
            raise RuntimeError("临时目录未清理，或验收期间 HEAD 或本地分支指向发生变化")
        results.append("通过　临时副本已清理，HEAD 和本地分支指向未变。")
    except BaseException as error:
        results.append(f"未通过　{error}")
        raise
    finally:
        summary.write_text("\n".join(results) + "\n", encoding="utf-8")
    print(summary.read_text(encoding="utf-8"), end="")


if __name__ == "__main__":
    # Windows 在命令输出被 Codex 捕获时可能回退到本地代码页。
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"验收中止　{exc}") from exc
