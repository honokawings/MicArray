param(
    [string]$BuildDir = "build\Desktop_Qt_6_11_1_MinGW_64_bit_Release",
    [string]$DistDir = "dist",
    [ValidateSet("Release", "Debug", "MinSizeRel", "RelWithDebInfo")]
    [string]$Configuration = "Release",
    [string]$Generator = "Ninja",
    [string]$CMakePrefixPath = "",
    [switch]$SkipTests,
    [switch]$NoZip
)

$ErrorActionPreference = "Stop"

function Resolve-RepoPath {
    param([string]$Path)
    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }
    return [System.IO.Path]::GetFullPath((Join-Path (Join-Path $PSScriptRoot "..") $Path))
}

function Read-CMakeCacheValue {
    param(
        [string]$CachePath,
        [string]$Name
    )
    if (-not (Test-Path -LiteralPath $CachePath)) {
        return ""
    }
    $line = Get-Content -LiteralPath $CachePath | Where-Object { $_ -match "^$([regex]::Escape($Name)):" } | Select-Object -First 1
    if (-not $line) {
        return ""
    }
    return ($line -replace "^[^=]+=", "").Trim()
}

function Invoke-Checked {
    param([string]$Command, [string[]]$Arguments)
    & $Command @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed (exit ${LASTEXITCODE}): $Command $($Arguments -join ' ')"
    }
}

$repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
$buildPath = Resolve-RepoPath $BuildDir
$distPath = Resolve-RepoPath $DistDir
$cachePath = Join-Path $buildPath "CMakeCache.txt"
$debugCache = Join-Path $repoRoot "build\Desktop_Qt_6_11_1_MinGW_64_bit_Debug\CMakeCache.txt"
$originalPath = $env:PATH

Push-Location $repoRoot
try {
    if (!$CMakePrefixPath -and !(Test-Path -LiteralPath $cachePath) -and !$env:CMAKE_PREFIX_PATH) {
        $CMakePrefixPath = Read-CMakeCacheValue -CachePath $debugCache -Name "CMAKE_PREFIX_PATH"
    }

    $cmakeArgs = @(
        "-S", ".",
        "-B", $buildPath,
        "-G", $Generator,
        "-DCMAKE_BUILD_TYPE=$Configuration"
    )
    if (-not [string]::IsNullOrWhiteSpace($CMakePrefixPath)) {
        $cmakeArgs += "-DCMAKE_PREFIX_PATH=$CMakePrefixPath"
    }

    Write-Host "==> Configure $Configuration build"
    Invoke-Checked "cmake" $cmakeArgs
    $qtDir = Read-CMakeCacheValue $cachePath "Qt6_DIR"
    $qmake = Read-CMakeCacheValue $cachePath "QT_QMAKE_EXECUTABLE"
    if ($qtDir -and (Test-Path -LiteralPath (Join-Path $qtDir "..\..\..\bin\windeployqt.exe"))) {
        $qtBin = [IO.Path]::GetFullPath((Join-Path $qtDir "..\..\..\bin"))
    } elseif ($qmake) {
        $qtBin = Split-Path -Parent $qmake
    } else {
        throw "Could not locate windeployqt.exe for the configured Qt kit."
    }
    $windeployqt = Join-Path $qtBin "windeployqt.exe"
    if (!(Test-Path -LiteralPath $windeployqt -PathType Leaf)) {
        throw "Could not locate $windeployqt"
    }
    $compiler = Read-CMakeCacheValue $cachePath "CMAKE_CXX_COMPILER"
    if ($compiler) { $env:PATH = "$(Split-Path -Parent $compiler);$env:PATH" }
    $env:PATH = "$qtBin;$env:PATH"

    Write-Host "==> Build $Configuration"
    $buildArgs = @("--build", $buildPath, "--config", $Configuration)
    if ($SkipTests) { $buildArgs += @("--target", "MicArray") }
    Invoke-Checked "cmake" $buildArgs
    if (-not $SkipTests) {
        Write-Host "==> Run tests"
        Invoke-Checked "ctest" @("--test-dir", $buildPath, "--output-on-failure", "--no-tests=error", "-C", $Configuration)
    }

    $binaryDir = $buildPath
    if (Read-CMakeCacheValue $cachePath "CMAKE_CONFIGURATION_TYPES") {
        $binaryDir = Join-Path $buildPath $Configuration
    }
    $exePath = Join-Path $binaryDir "MicArray.exe"
    if (-not (Test-Path -LiteralPath $exePath)) {
        throw "Built executable was not found at '$exePath'."
    }

    $id = [Guid]::NewGuid().ToString("N")
    $packageName = "MicArray-$Configuration-$(Get-Date -Format 'yyyyMMdd-HHmmss')-$($id.Substring(0, 8))"
    $packagePath = Join-Path $distPath $packageName
    $zipPath = "$packagePath.zip"
    if ((Test-Path -LiteralPath $packagePath) -or (Test-Path -LiteralPath $zipPath)) {
        throw "Package name already exists: $packageName"
    }
    [IO.Directory]::CreateDirectory($distPath) | Out-Null
    $stageRoot = Join-Path $distPath ".staging-$id"
    New-Item -ItemType Directory -Path $stageRoot | Out-Null
    $stagedPackage = Join-Path $stageRoot $packageName
    New-Item -ItemType Directory -Path $stagedPackage | Out-Null
    Copy-Item -LiteralPath $exePath -Destination $stagedPackage
    $adminDir = New-Item -ItemType Directory -Path (Join-Path $stagedPackage "admin")
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot "set-developer-password.ps1") -Destination $adminDir.FullName

    Write-Host "==> Deploy Qt runtime"
    $deployMode = if ($Configuration -eq "Debug") { "--debug" } else { "--release" }
    Invoke-Checked $windeployqt @($deployMode, "--compiler-runtime", "--no-translations", (Join-Path $stagedPackage "MicArray.exe"))

    $manifest = @(
        "MicArray Release Package",
        "Generated: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')",
        "Configuration: $Configuration",
        "BuildDir: $buildPath",
        "QtBin: $qtBin",
        "Tests: $(if ($SkipTests) { 'skipped' } else { 'passed' })",
        "",
        "Run: MicArray.exe",
        "Developer access: the initial password is admin. Change it in Settings after unlocking developer mode.",
        "For a shared machine password, run admin\set-developer-password.ps1 from an elevated PowerShell.",
        "Default device endpoints:",
        "  Wired: 192.168.2.10:9968",
        "  Wireless: 192.168.5.1:9968"
    )
    $manifest | Set-Content -LiteralPath (Join-Path $stagedPackage "RELEASE.txt") -Encoding UTF8

    if (-not $NoZip) {
        Write-Host "==> Create zip package"
        $stagedZip = "$stagedPackage.zip"
        Compress-Archive -LiteralPath $stagedPackage -DestinationPath $stagedZip
    }
    # Publish only from this run's staging directory into its named output directory.
    $stageFull = (Resolve-Path -LiteralPath $stagedPackage).ProviderPath
    $distFull = (Resolve-Path -LiteralPath $distPath).ProviderPath
    if ([IO.Directory]::GetParent($stageFull).FullName -ne $stageRoot -or
        [IO.Directory]::GetParent($stageRoot).FullName -ne $distFull -or
        [IO.Directory]::GetParent($packagePath).FullName -ne $distFull) {
        throw "Unexpected publication path."
    }
    [IO.Directory]::Move($stageFull, $packagePath)
    if (-not $NoZip) { [IO.File]::Move($stagedZip, $zipPath) }
    [IO.Directory]::Delete($stageRoot, $false)

    Write-Host ""
    Write-Host "Package directory: $packagePath"
    if (-not $NoZip) {
        Write-Host "Package zip:       $zipPath"
    }
}
finally {
    $env:PATH = $originalPath
    Pop-Location
}
