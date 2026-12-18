<#
.SYNOPSIS
    Builds the optional "AI pack" zip for RemoveVanillaDestructionMagicEffects.

.DESCRIPTION
    Layout (contracts/config-and-files.md):
      SKSE/Plugins/RemoveDrains/RemoveDrainsLLM.exe
      SKSE/Plugins/RemoveDrains/<model file>
      SKSE/Plugins/RemoveDrains/model.json      (promptVersion added from Prompts.h)
      SKSE/Plugins/RemoveDrains/languages/      (language packs and their guide, shared/languages/)
      SKSE/Plugins/RemoveDrains/LICENSES/       (llama.cpp, ggml, nlohmann-json, the model)
    Fails when the zip is larger than 1.5 GB (SC-008).

.EXAMPLE
    ./tools/package-ai-pack.ps1 -ModelDir specs/001-ai-spell-descriptions/eval/models/qwen2.5-1.5b-instruct-q4_k_m `
        -ModelLicense C:/models/qwen/LICENSE -Out dist/RemoveDrains-AIPack.zip
#>
param(
    [Parameter(Mandatory = $true)] [string] $ModelDir,      # folder with model.json and the model file
    [Parameter(Mandatory = $true)] [string] $ModelLicense,  # the model's license file
    [string] $Exe = "build/release/RemoveDrainsLLM.exe",
    [string] $VcpkgShare = "build/release/vcpkg_installed/x64-windows-static-md/share",
    [string] $Languages = "shared/languages",
    [string] $Out = "dist/RemoveDrains-AIPack.zip"
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
Set-Location $repo

function Fail($msg) { Write-Error $msg; exit 1 }

if (-not (Test-Path $Exe)) { Fail "Worker not found: $Exe (build the release preset first)." }
$manifestPath = Join-Path $ModelDir "model.json"
if (-not (Test-Path $manifestPath)) { Fail "model.json not found in $ModelDir." }
if (-not (Test-Path $ModelLicense)) { Fail "Model license not found: $ModelLicense." }
if (-not (Test-Path (Join-Path $Languages "en.json"))) { Fail "English language pack not found: $Languages/en.json." }

$manifest = Get-Content $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
$modelFile = Join-Path $ModelDir $manifest.file
if (-not (Test-Path $modelFile)) { Fail "Model file not found: $modelFile." }
$size = (Get-Item $modelFile).Length
if ($size -ne [int64]$manifest.bytes) { Fail "model.json bytes ($($manifest.bytes)) differs from the file size ($size)." }

# promptVersion lets the plugin detect prompt changes without starting the worker.
$prompts = Get-Content "tools/llm-worker/Prompts.h" -Raw
if ($prompts -notmatch 'kPromptVersion\s*=\s*"([^"]+)"') { Fail "kPromptVersion not found in Prompts.h." }
$promptVersion = $Matches[1]

$stage = Join-Path ([System.IO.Path]::GetTempPath()) ("rd-aipack-" + [guid]::NewGuid())
$dest = Join-Path $stage "SKSE/Plugins/RemoveDrains"
$licenses = Join-Path $dest "LICENSES"
New-Item -ItemType Directory -Force $licenses | Out-Null

try {
    Copy-Item $Exe $dest
    Copy-Item $modelFile $dest
    $langDest = Join-Path $dest "languages"
    New-Item -ItemType Directory -Force $langDest | Out-Null
    Copy-Item (Join-Path $Languages "*.json") $langDest
    Copy-Item (Join-Path $Languages "README.md") $langDest  # guide for writing a language pack

    $outManifest = [ordered]@{
        modelId       = $manifest.modelId
        file          = $manifest.file
        bytes         = [int64]$manifest.bytes
        contextSize   = if ($manifest.contextSize) { [int]$manifest.contextSize } else { 1024 }
        promptVersion = $promptVersion
    }
    $json = $outManifest | ConvertTo-Json -Compress
    [System.IO.File]::WriteAllText((Join-Path $dest "model.json"), $json, (New-Object System.Text.UTF8Encoding($false)))

    foreach ($pkg in @("llama-cpp", "ggml", "nlohmann-json")) {
        $src = Join-Path $VcpkgShare "$pkg/copyright"
        if (-not (Test-Path $src)) { Fail "License of $pkg not found: $src." }
        Copy-Item $src (Join-Path $licenses "$pkg.txt")
    }
    Copy-Item $ModelLicense (Join-Path $licenses "model-$($manifest.modelId).txt")

    $outDir = Split-Path -Parent $Out
    if ($outDir) { New-Item -ItemType Directory -Force $outDir | Out-Null }
    if (Test-Path $Out) { Remove-Item $Out -Force }
    Compress-Archive -Path (Join-Path $stage "SKSE") -DestinationPath $Out -CompressionLevel Optimal

    $zipSize = (Get-Item $Out).Length
    $gb = [math]::Round($zipSize / 1GB, 3)
    if ($zipSize -gt 1.5GB) {
        Remove-Item $Out -Force
        Fail "AI pack is $gb GB; it must stay at or under 1.5 GB (SC-008)."
    }
    Write-Host "AI pack written: $Out ($gb GB, model $($manifest.modelId), prompt $promptVersion)"
}
finally {
    Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
}
