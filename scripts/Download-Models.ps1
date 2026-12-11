<#
.SYNOPSIS
    Downloads the Apache-2.0 OpenCV Zoo MediaPipe Palm Detection and Hand Pose Estimation ONNX models
    used by Theremin Studio's ONNX Runtime (DirectML / CPU) hand-tracking pipeline.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\scripts\Download-Models.ps1
#>
[CmdletBinding()]
param(
    [string]$OutputDir = (Join-Path (Split-Path -Parent $PSScriptRoot) "models")
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $OutputDir)) {
    New-Item -ItemType Directory -Path $OutputDir | Out-Null
}

$models = @(
    @{
        Name = "palm_detection_mediapipe_2023feb.onnx"
        Urls = @(
            "https://huggingface.co/opencv/palm_detection_mediapipe/resolve/main/palm_detection_mediapipe_2023feb.onnx",
            "https://github.com/opencv/opencv_zoo/raw/main/models/palm_detection_mediapipe/palm_detection_mediapipe_2023feb.onnx"
        )
        MinBytes = 1000000
    },
    @{
        Name = "handpose_estimation_mediapipe_2023feb.onnx"
        Urls = @(
            "https://huggingface.co/opencv/handpose_estimation_mediapipe/resolve/main/handpose_estimation_mediapipe_2023feb.onnx",
            "https://github.com/opencv/opencv_zoo/raw/main/models/handpose_estimation_mediapipe/handpose_estimation_mediapipe_2023feb.onnx"
        )
        MinBytes = 2000000
    }
)

foreach ($model in $models) {
    $dest = Join-Path $OutputDir $model.Name
    if ((Test-Path $dest) -and ((Get-Item $dest).Length -ge $model.MinBytes)) {
        Write-Host "[OK] Already present: $dest" -ForegroundColor Green
        continue
    }

    $downloaded = $false
    foreach ($url in $model.Urls) {
        try {
            Write-Host "Downloading $($model.Name) from $url ..."
            Invoke-WebRequest -Uri $url -OutFile $dest -UseBasicParsing
            $size = (Get-Item $dest).Length
            if ($size -ge $model.MinBytes) {
                $mb = [math]::Round($size / 1MB, 2)
                Write-Host "[OK] Saved $($model.Name) ($mb MB)" -ForegroundColor Green
                $downloaded = $true
                break
            } else {
                Write-Warning "Downloaded file was unexpectedly small ($size bytes), trying mirror..."
                Remove-Item -Force $dest -ErrorAction SilentlyContinue
            }
        } catch {
            Write-Warning "Download failed from $url : $_"
        }
    }

    if (-not $downloaded) {
        throw "Failed to download $($model.Name) from all mirrors."
    }
}

Write-Host ""
Write-Host "All MediaPipe ONNX models are ready in: $OutputDir" -ForegroundColor Cyan
Write-Host "Launch Theremin.exe (or click 'Reload ONNX' in the app) to enable 21-point DirectML hand tracking."
