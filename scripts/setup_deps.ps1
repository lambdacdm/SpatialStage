# SpatialStage — Reproducible Third-Party Dependency Setup (Windows PowerShell)
# Clones pinned commits of Dear ImGui and AOMedia OAR/OBR v2 and applies the MSVC/3OA-only patch.
$ErrorActionPreference = "Stop"

$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
$ThirdParty = Join-Path $RepoRoot "third_party"
New-Item -ItemType Directory -Force -Path $ThirdParty | Out-Null

# 1. Dear ImGui (pinned commit, MIT)
$ImguiDir = Join-Path $ThirdParty "imgui"
$ImguiRev = "34e18a4b854a19f7fe8bb4e1185d3e332ab0950f"
if (-not (Test-Path (Join-Path $ImguiDir ".git"))) {
    Write-Host "[1/4] Cloning Dear ImGui ($ImguiRev)..."
    git clone https://github.com/ocornut/imgui.git $ImguiDir
    git -C $ImguiDir checkout $ImguiRev
} else {
    Write-Host "[1/4] third_party/imgui already present; verifying revision..."
    git -C $ImguiDir checkout $ImguiRev
}

# 2. AOMedia OAR / OBR v2 (pinned commit, BSD-3 Clear + AOM Patent 1.0) + MSVC/3OA patch
$OarDir = Join-Path $ThirdParty "oar"
$OarRev = "3ef592f218db94c474d4156d0e066115925b9717"
$PatchFile = Join-Path $RepoRoot "patches\oar-msvc-3oa.patch"
if (-not (Test-Path (Join-Path $OarDir ".git"))) {
    Write-Host "[2/4] Cloning AOMedia OAR/OBR ($OarRev)..."
    git clone https://github.com/AOMediaCodec/oar.git $OarDir
    git -C $OarDir checkout $OarRev
} else {
    Write-Host "[2/4] third_party/oar already present; checking patch state..."
}

# Apply patch idempotently (safe under PowerShell 5.1 & pwsh 7 with ErrorActionPreference=Stop)
$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
git -C $OarDir apply --reverse --check $PatchFile 2>&1 | Out-Null
$patchAlreadyApplied = ($LASTEXITCODE -eq 0)
$ErrorActionPreference = $prevEap

if ($patchAlreadyApplied) {
    Write-Host "      patches/oar-msvc-3oa.patch is already applied."
} else {
    Write-Host "      Applying patches/oar-msvc-3oa.patch..."
    git -C $OarDir apply --ignore-space-change $PatchFile
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to apply $PatchFile"
    }
}

# 3. Lua 5.4.7 (pinned official tag v5.4.7, MIT) for sandboxed Spatial Workshop scripts
$LuaDir = Join-Path $ThirdParty "lua"
$LuaRev = "1ab3208a1fceb12fca8f24ba57d6e13c5bff15e3"
if (-not (Test-Path (Join-Path $LuaDir ".git"))) {
    Write-Host "[3/4] Cloning Lua 5.4.7 ($LuaRev)..."
    git clone https://github.com/lua/lua.git $LuaDir
    git -C $LuaDir checkout $LuaRev
} else {
    Write-Host "[3/4] third_party/lua already present; verifying revision..."
    git -C $LuaDir checkout $LuaRev
}

# 4. libmysofa v1.3.5 (pinned commit, BSD-3-Clause, sparse checkout ~5 MB) + HDF5 security/MSVC hardening patch
$MysofaDir = Join-Path $ThirdParty "libmysofa"
$MysofaRev = "6cc5b15a73e9bd97810d03767082edda7f315881"
$MysofaPatch = Join-Path $RepoRoot "patches\libmysofa-hardening.patch"
if (-not (Test-Path (Join-Path $MysofaDir ".git"))) {
    Write-Host "[4/4] Sparse-cloning libmysofa v1.3.5 ($MysofaRev)..."
    git clone --filter=blob:none --no-checkout --depth 1 --branch v1.3.5 https://github.com/hoene/libmysofa.git $MysofaDir
    git -C $MysofaDir sparse-checkout init --no-cone
    git -C $MysofaDir sparse-checkout set /src/hdf/ /src/hrtf/ /LICENSE /share/MIT_KEMAR_normal_pinna.sofa /tests/Pulse.sofa /tests/CIPIC_subject_003_hrir_final_itdInDelayField.sofa /tests/fail-issue-130.sofa /tests/fail-issue-75.sofa
    git -C $MysofaDir checkout
} else {
    Write-Host "[4/4] third_party/libmysofa already present; checking revision & patch state..."
}

$actualMysofaRev = (git -C $MysofaDir rev-parse HEAD).Trim()
if ($actualMysofaRev -ne $MysofaRev) {
    throw "third_party/libmysofa HEAD ($actualMysofaRev) does not match pinned revision $MysofaRev!"
}

$prevEap2 = $ErrorActionPreference
$ErrorActionPreference = "Continue"
git -C $MysofaDir apply --reverse --check $MysofaPatch 2>&1 | Out-Null
$mysofaPatchApplied = ($LASTEXITCODE -eq 0)
$ErrorActionPreference = $prevEap2

if ($mysofaPatchApplied) {
    Write-Host "      patches/libmysofa-hardening.patch is already applied."
} else {
    Write-Host "      Applying patches/libmysofa-hardening.patch..."
    git -C $MysofaDir apply --ignore-space-change $MysofaPatch
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to apply $MysofaPatch"
    }
}

Write-Host "`nDone! Now build from a Visual Studio 2022 x64 Developer Command Prompt:"
Write-Host "  cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DOBR_EMBED_3OA_ONLY=ON"
Write-Host "  cmake --build build -j"
