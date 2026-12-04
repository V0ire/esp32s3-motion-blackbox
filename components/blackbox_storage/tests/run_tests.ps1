#Requires -Version 5.1
<#
.SYNOPSIS
    Host build and verification runner for blackbox_storage on Windows.
.DESCRIPTION
    1. Optional: Cross-compiles blackbox_storage.c for esp32s3 when xtensa-esp32s3-elf-gcc
       and ESP-IDF v5.4 headers are present.
    2. Compiles and runs test_blackbox_storage_host.c with BB_STORAGE_HOST_TEST=1.
#>

$ErrorActionPreference = "Stop"
$CompRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $CompRoot "build_test_host"
$SdSimDir = Join-Path $CompRoot "build_test_sdcard"

if (Test-Path $SdSimDir) { Remove-Item -Recurse -Force $SdSimDir }
if (Test-Path $BuildDir) { Remove-Item -Recurse -Force $BuildDir }
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

try {
    Write-Host "============================================================"
    Write-Host " STEP 1: Optional ESP32-S3 Cross-Compilation Check"
    Write-Host "============================================================"

    $S3Sdk = if ($env:ESP32_S3_ARDUINO_SDK) {
        $env:ESP32_S3_ARDUINO_SDK
    } else {
        "$env:LOCALAPPDATA\Arduino15\packages\esp32\tools\esp32-arduino-libs\idf-release_v5.4-2f7dcd86-v1\esp32s3"
    }
    $XtensaGcc = if ($env:XTENSA_S3_GCC) {
        $env:XTENSA_S3_GCC
    } else {
        "$env:LOCALAPPDATA\Arduino15\packages\esp32\tools\esp-x32\2411\bin\xtensa-esp32s3-elf-gcc.exe"
    }

    if ((Test-Path $XtensaGcc) -and (Test-Path $S3Sdk)) {
        & $XtensaGcc --version | Select-Object -First 1
        $S3SdkFwd = $S3Sdk.Replace('\', '/')
        $CompRootFwd = $CompRoot.Replace('\', '/')
        $BuildDirFwd = $BuildDir.Replace('\', '/')

        & $XtensaGcc "-iprefix" "$S3SdkFwd/include/" `
            "@$S3SdkFwd/flags/includes" `
            "@$S3SdkFwd/flags/c_flags" `
            "@$S3SdkFwd/flags/defines" `
            "-I$S3SdkFwd/qio_qspi/include" `
            "-I$CompRootFwd/include" `
            -Wall -Wextra -Werror `
            -c "$CompRootFwd/blackbox_storage.c" `
            -o "$BuildDirFwd/blackbox_storage_esp32s3.o"
        if ($LASTEXITCODE -ne 0) { throw "ESP32-S3 cross-compile of blackbox_storage.c failed" }

        & $XtensaGcc "-I$CompRootFwd/include" `
            -DBB_STORAGE_HOST_TEST=1 `
            -std=gnu17 -Wall -Wextra -Werror `
            -c "$CompRootFwd/tests/test_blackbox_storage_host.c" `
            -o "$BuildDirFwd/test_blackbox_storage_host_check.o"
        if ($LASTEXITCODE -ne 0) { throw "GCC strict check of test_blackbox_storage_host.c failed" }

        Get-Item "$BuildDir\blackbox_storage_esp32s3.o", "$BuildDir\test_blackbox_storage_host_check.o" | Format-Table Name, Length -AutoSize
        Write-Host "[PASS] ESP32-S3 cross-compilation succeeded with 0 warnings."
    } else {
        Write-Host "[SKIP] xtensa-esp32s3-elf-gcc or ESP-IDF v5.4 SDK headers not found."
    }

    Write-Host ""
    Write-Host "============================================================"
    Write-Host " STEP 2: Host Unit & Fault-Injection Test Suite"
    Write-Host "============================================================"

    $HostSuitesExecuted = 0

    $MinGwGcc = $null
    if ($env:MINGW_GCC_PATH -and (Test-Path $env:MINGW_GCC_PATH)) {
        $MinGwGcc = $env:MINGW_GCC_PATH
    } else {
        $GccCmd = Get-Command gcc.exe -ErrorAction SilentlyContinue
        if ($GccCmd) {
            $MinGwGcc = $GccCmd.Source
        } elseif (Test-Path "C:\msys64\mingw64\bin\gcc.exe") {
            $MinGwGcc = "C:\msys64\mingw64\bin\gcc.exe"
        }
    }

    if ($MinGwGcc -and (Test-Path $MinGwGcc)) {
        Write-Host "[HOST] Running strict C11 build via MinGW GCC..."
        & $MinGwGcc --version | Select-Object -First 1
        & $MinGwGcc -std=gnu11 -Wall -Wextra -Werror `
            -DBB_STORAGE_HOST_TEST=1 `
            -I"$CompRoot\include" `
            "$CompRoot\blackbox_storage.c" `
            "$PSScriptRoot\test_blackbox_storage_host.c" `
            -o "$BuildDir\test_blackbox_storage_gcc.exe"
        if ($LASTEXITCODE -ne 0) { throw "MinGW GCC build failed" }

        Push-Location $CompRoot
        try {
            & "$BuildDir\test_blackbox_storage_gcc.exe"
            if ($LASTEXITCODE -ne 0) { throw "MinGW GCC host unit test suite failed" }
        } finally {
            Pop-Location
        }
        $HostSuitesExecuted++
    }

    $LccDir = if ($env:LCC64_DIR) {
        $env:LCC64_DIR
    } else {
        "C:\Program Files\MATLAB\R2026a\sys\lcc64\lcc64"
    }
    if (Test-Path "$LccDir\bin\lcc64.exe") {
        Write-Host ""
        Write-Host "[HOST] Running compatibility build via MATLAB lcc64..."
        & "$LccDir\bin\lcc64.exe" -noregistrylookup `
            -DBB_STORAGE_HOST_TEST=1 `
            -I"$LccDir\include64" `
            -I"$CompRoot\include" `
            -Fo"$BuildDir\blackbox_storage.obj" `
            "$CompRoot\blackbox_storage.c"
        if ($LASTEXITCODE -ne 0) { throw "lcc64 compile of blackbox_storage.c failed" }

        & "$LccDir\bin\lcc64.exe" -noregistrylookup `
            -DBB_STORAGE_HOST_TEST=1 `
            -I"$LccDir\include64" `
            -I"$CompRoot\include" `
            -Fo"$BuildDir\test_blackbox_storage_host.obj" `
            "$PSScriptRoot\test_blackbox_storage_host.c"
        if ($LASTEXITCODE -ne 0) { throw "lcc64 compile of test_blackbox_storage_host.c failed" }

        & "$LccDir\bin\lcclnk64.exe" -subsystem console `
            -L"$LccDir\lib64" `
            -o "$BuildDir\test_blackbox_storage_lcc.exe" `
            "$BuildDir\blackbox_storage.obj" `
            "$BuildDir\test_blackbox_storage_host.obj"
        if ($LASTEXITCODE -ne 0) { throw "lcclnk64 link failed" }

        Push-Location $CompRoot
        try {
            & "$BuildDir\test_blackbox_storage_lcc.exe"
            if ($LASTEXITCODE -ne 0) { throw "lcc64 host unit test suite failed" }
        } finally {
            Pop-Location
        }
        $HostSuitesExecuted++
    }

    if ($HostSuitesExecuted -eq 0) {
        throw "No host C compiler (MinGW GCC or lcc64) found; set MINGW_GCC_PATH or install gcc."
    }
} finally {
    if (Test-Path $SdSimDir) { Remove-Item -Recurse -Force $SdSimDir }
    if (Test-Path $BuildDir) { Remove-Item -Recurse -Force $BuildDir }
}
