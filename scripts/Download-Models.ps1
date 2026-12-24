<#
.SYNOPSIS
    Downloads and SHA-256 verifies the Apache-2.0 OpenCV Zoo MediaPipe Palm Detection and Hand Pose
    Estimation ONNX models used by Theremin Studio's ONNX Runtime (DirectML / CPU) hand-tracking pipeline.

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

# Exact SHA-256 digests and byte lengths from opencv/opencv_zoo Git LFS pointers
$models = @(
    @{
        Name          = "palm_detection_mediapipe_2023feb.onnx"
        ExpectedBytes = 3905734
        Sha256        = "78FF51C38496B7FC8B8EBDB6CC8C1ABB02FA6C38427C6848254CDABA57FCCE7C"
        Urls          = @(
            "https://media.githubusercontent.com/media/opencv/opencv_zoo/8de36535ea29e8f9d41e6e3fa5a0df14bab00ec5/models/palm_detection_mediapipe/palm_detection_mediapipe_2023feb.onnx",
            "https://huggingface.co/opencv/palm_detection_mediapipe/resolve/main/palm_detection_mediapipe_2023feb.onnx"
        )
    },
    @{
        Name          = "handpose_estimation_mediapipe_2023feb.onnx"
        ExpectedBytes = 4099621
        Sha256        = "DB0898AE717B76B075D9BF563AF315B29562E11F8DF5027A1EF07B02BEF6D81C"
        Urls          = @(
            "https://media.githubusercontent.com/media/opencv/opencv_zoo/56cef36ae45e5a6da7eba01a91631f6d7e955da1/models/handpose_estimation_mediapipe/handpose_estimation_mediapipe_2023feb.onnx",
            "https://huggingface.co/opencv/handpose_estimation_mediapipe/resolve/main/handpose_estimation_mediapipe_2023feb.onnx"
        )
    }
)

function Test-VerifiedModel {
    param(
        [string]$Path,
        [long]$ExpectedBytes,
        [string]$ExpectedSha256
    )

    if (-not (Test-Path $Path)) {
        return $false
    }

    $item = Get-Item $Path
    if ($item.Length -ne $ExpectedBytes) {
        return $false
    }

    $actualHash = (Get-FileHash -Path $Path -Algorithm SHA256).Hash.ToUpperInvariant()
    return ($actualHash -eq $ExpectedSha256.ToUpperInvariant())
}

foreach ($model in $models) {
    $dest = Join-Path $OutputDir $model.Name
    if (Test-VerifiedModel -Path $dest -ExpectedBytes $model.ExpectedBytes -ExpectedSha256 $model.Sha256) {
        Write-Host "[OK] Already present (SHA-256 verified): $dest" -ForegroundColor Green
        continue
    }

    if (Test-Path $dest) {
        Write-Warning "Existing $($model.Name) failed size/SHA-256 verification; re-downloading..."
    }

    $tmp = "$dest.tmp"
    $downloaded = $false
    foreach ($url in $model.Urls) {
        try {
            if (Test-Path $tmp) {
                Remove-Item -Force $tmp -ErrorAction SilentlyContinue
            }
            Write-Host "Downloading $($model.Name) from $url ..."
            Invoke-WebRequest -Uri $url -OutFile $tmp -UseBasicParsing

            if (Test-VerifiedModel -Path $tmp -ExpectedBytes $model.ExpectedBytes -ExpectedSha256 $model.Sha256) {
                Move-Item -Force $tmp $dest
                $mb = [math]::Round($model.ExpectedBytes / 1MB, 2)
                Write-Host "[OK] Saved & SHA-256 verified $($model.Name) ($mb MB)" -ForegroundColor Green
                $downloaded = $true
                break
            } else {
                $actualSize = if (Test-Path $tmp) { (Get-Item $tmp).Length } else { 0 }
                $actualHash = if (Test-Path $tmp) { (Get-FileHash -Path $tmp -Algorithm SHA256).Hash } else { "N/A" }
                Write-Warning "Integrity check failed for $url (size=$actualSize expected=$($model.ExpectedBytes), sha256=$actualHash), trying mirror..."
                Remove-Item -Force $tmp -ErrorAction SilentlyContinue
            }
        } catch {
            Write-Warning "Download failed from $url : $_"
            Remove-Item -Force $tmp -ErrorAction SilentlyContinue
        }
    }

    if (-not $downloaded) {
        Remove-Item -Force $tmp -ErrorAction SilentlyContinue
        throw "Failed to download and verify $($model.Name) from all mirrors."
    }
}

Write-Host ""
Write-Host "All MediaPipe ONNX models are verified and ready in: $OutputDir" -ForegroundColor Cyan
Write-Host "Launch Theremin.exe (or click 'Reload ONNX' in the app) to enable 21-point DirectML hand tracking."
