param(
    [string]$Compiler = 'D:\FPGA\QuartusII_13.0\quartus\bin64\cygwin\bin\gcc.exe'
)
$ErrorActionPreference = 'Stop'
$commandRepo = Split-Path -Parent $PSScriptRoot
$commandOldPath = $env:PATH
Push-Location -LiteralPath $commandRepo
try {
    $env:PATH = (Split-Path -Parent $Compiler) + ';' + $env:PATH
    New-Item -ItemType Directory -Path 'build/command-host' -Force | Out-Null
    & $Compiler --version
    if ($LASTEXITCODE -ne 0) { throw 'HOST compiler unavailable' }
    & $Compiler -std=c99 -Wall -Wextra -Werror -pedantic -I App/Application -I App/Algorithm -I App/Common -I App/Service -I App/Board -I Core/Inc `
        tests/axis_command_host_tests.c App/Application/axis_command_core.c `
        -o build/command-host/axis_command_host_tests.exe
    if ($LASTEXITCODE -ne 0) { throw 'Command core HOST compile failed' }
    & './build/command-host/axis_command_host_tests.exe'
    if ($LASTEXITCODE -ne 0) { throw 'Command core HOST test failed' }
    # No Application, Service, HAL, Core or register stubs on this include path.
    & $Compiler -std=c99 -Wall -Wextra -Werror -pedantic -fsyntax-only -I App/Algorithm -I App/Common -I App/Board App/Algorithm/open_foc.c App/Algorithm/foc_method.c App/Algorithm/foc_identify.c App/Algorithm/current_feedback.c App/Algorithm/foc_pi.c
    if ($LASTEXITCODE -ne 0) { throw 'FOC standalone compilation failed' }
    Write-Output 'PASS: FOC compiles without Application, Service, HAL or register stubs'
    # Link the production handoff between the algorithm and the board adapter.
    $runtime = Get-Content -Raw -Encoding UTF8 'App/Application/app_runtime.c'
    $commit = [regex]::Match($runtime, '(?ms)^static void CommitDuty\([^\n]+\n\{.*?^\}')
    if (-not $commit.Success) { throw 'Runtime duty handoff not found' }
    Set-Content -Encoding Ascii -Path 'build/command-host/commit_duty_under_test.h' -Value $commit.Value
    $protection = [regex]::Match($runtime, '(?ms)^static uint32_t CheckRunProtection\(.*?^\}')
    if (-not $protection.Success) { throw 'Runtime protection check not found' }
    $isr = [regex]::Match($runtime, '(?ms)^void AppRuntime_FastISR\(void\)\r?\n\{.*?^\}')
    if (-not $isr.Success) { throw 'Runtime TIM1 body not found' }
    Set-Content -Encoding Ascii -Path 'build/command-host/fast_isr_under_test.h' -Value @($protection.Value, $isr.Value)
    $control = @('App/Algorithm/foc_method.c', 'App/Algorithm/foc_identify.c', 'App/Algorithm/current_feedback.c',
                 'App/Algorithm/foc_pi.c', 'App/Application/axis_state_machine.c', 'App/Application/axis_status.c',
                 'App/Application/axis_command_core.c', 'App/Common/Xmath.c')
    foreach ($mode in @('default', 'diagnostics')) {
        $diagnose = @()
        if ($mode -eq 'diagnostics') { $diagnose += '-DDRIVE_DIAGNOSTICS_ENABLE=1' }
        # Check transitive includes too. Runtime owns the ADC-to-FOC handoff.
        $deps = & $Compiler @diagnose -std=c99 -MM -I App/Application -I App/Algorithm -I App/Common -I App/Board -I App/Service `
            App/Application/axis_state_machine.c App/Algorithm/open_foc.c App/Algorithm/foc_method.c App/Algorithm/foc_identify.c
        if ($LASTEXITCODE -ne 0) { throw 'Axis/FOC dependency scan failed' }
        $adcHeaders = $deps -match 'current_(feedback|raw)\.h'
        if ($adcHeaders) { throw "Axis/FOC ($mode) depends on ADC headers: $adcHeaders" }
        Write-Output "PASS: Axis/FOC ($mode) independent of current_feedback.h and current_raw.h"
        $binary = "./build/command-host/open_foc_command_host-$mode.exe"
        Write-Output "FOC integration ($mode)"
        & $Compiler @diagnose -std=c99 -Wall -Wextra -Werror -I build/command-host -I tests/host_stubs -I App/Application -I App/Algorithm -I App/Common -I App/Service -I App/Board -I Core/Inc `
            tests/open_foc_command_host.c @control App/Board/board_pwm.c tests/board_pwm_host.c -o $binary
        if ($LASTEXITCODE -ne 0) { throw 'FOC integration HOST compile failed' }
        & $binary
        if ($LASTEXITCODE -ne 0) { throw 'FOC integration HOST test failed' }
    }
    # Normal target, real Board declarations with CPU/RTOS include stubs only.
    & $Compiler -std=c99 -O2 -Wall -Wextra -Werror -I build/command-host -I App/Application -I App/Algorithm -I App/Common -I App/Service -I App/Board -I tests/port_stubs -I Core/Inc `
        tests/axis_runtime_host.c @control App/Algorithm/open_foc.c -o build/command-host/axis_runtime_host.exe
    if ($LASTEXITCODE -ne 0) { throw 'Axis runtime HOST compile failed' }
    & './build/command-host/axis_runtime_host.exe'
    if ($LASTEXITCODE -ne 0) { throw 'Axis runtime HOST test failed' }
    Write-Output 'HOST command and FOC integration suites PASS'
} finally {
    $env:PATH = $commandOldPath
    Pop-Location
}
