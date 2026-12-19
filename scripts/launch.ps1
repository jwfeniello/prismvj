$ErrorActionPreference = 'Stop'
$projectDirectory = Split-Path -Parent $PSScriptRoot
# Prefer the current PrismVJ package, then the last build made before the rename.
$packagedApp = Join-Path $projectDirectory 'release\prismvj\PrismVJ-win32-x64\PrismVJ.exe'
foreach ($candidate in @('release\prismvj\PrismVJ-win32-x64\PrismVJ.exe', 'release\resolume-transports\PrismLive-win32-x64\PrismLive.exe')) {
    $candidatePath = Join-Path $projectDirectory $candidate
    $candidateDirectory = Split-Path -Parent $candidatePath
    if ((Test-Path -LiteralPath $candidatePath) -and ((Test-Path -LiteralPath (Join-Path $candidateDirectory 'resources\app.asar')) -or (Test-Path -LiteralPath (Join-Path $candidateDirectory 'resources\app\dist\index.html')))) { $packagedApp = $candidatePath; break }
}
$packagedDirectory = Split-Path -Parent $packagedApp
$electronApp = Join-Path $projectDirectory 'node_modules\electron\dist\electron.exe'
$builtPage = Join-Path $projectDirectory 'dist\index.html'
$packagedArchive = Join-Path $packagedDirectory 'resources\app.asar'
$packagedPage = Join-Path $packagedDirectory 'resources\app\dist\index.html'
# The Qt UI (docs/cpp-port-plan.md, stage 3): an installed folder with prism-ui
# and prism-engine (cmake --install <build> --prefix release\prismvj-qt, or an
# extracted PrismVJ-*-qt-preview zip). Used with PRISM_UI=qt, or when there is
# no Electron build.
$qtFolder = if ($env:PRISM_UI_PACKAGE) { $env:PRISM_UI_PACKAGE } else { Join-Path $projectDirectory 'release\prismvj-qt' }
$qtApp = Join-Path $qtFolder 'prism-ui.exe'
try {
    Remove-Item Env:ELECTRON_RUN_AS_NODE -ErrorAction SilentlyContinue
    # Keep the test build usable when the Windows drive is full. Data lives
    # beside the project so replacing the packaged release preserves it.
    $dataDirectory = $projectDirectory + '-data'
    $profileDirectory = Join-Path $dataDirectory 'profile'
    if ($env:PRISM_TEST_DATA) {
        if (-not [IO.Path]::IsPathRooted($env:PRISM_TEST_DATA)) { throw 'PRISM_TEST_DATA must be an absolute directory.' }
        $profileDirectory = [IO.Path]::GetFullPath($env:PRISM_TEST_DATA)
    }
    $temporaryDirectory = Join-Path $dataDirectory 'temp'
    $diagnosticDirectory = Join-Path $dataDirectory 'logs'
    New-Item -ItemType Directory -Path $profileDirectory,$temporaryDirectory -Force | Out-Null
    New-Item -ItemType Directory -Path $diagnosticDirectory -Force | Out-Null
    $env:TEMP = $temporaryDirectory
    $env:TMP = $temporaryDirectory
    # SW_HIDE can suppress Electron's first editor.show(). Only automated
    # checks should hide the GUI process; a user launch must open its window.
    $automatedLaunch = $env:PRISM_HEADLESS -eq '1' -or $env:PRISM_TEST_DATA -or $env:NODE_TEST_CONTEXT -or ($env:CI -and $env:CI -notmatch '^(0|false)$')
    $windowStyle = if ($automatedLaunch) { 'Hidden' } else { 'Normal' }
    if (-not $automatedLaunch) {
        # Two packaged versions sharing one Chromium profile can leave the
        # launcher looking successful while the operator sees the old window.
        $releaseRoot = Join-Path $projectDirectory 'release'
        $existing = Get-CimInstance Win32_Process -Filter "Name = 'PrismVJ.exe' OR Name = 'PrismLive.exe' OR Name = 'prism-ui.exe'" -ErrorAction SilentlyContinue |
            Where-Object {
                $_.ExecutablePath -and $_.CommandLine -and
                ($_.ExecutablePath.StartsWith($releaseRoot + '\', [StringComparison]::OrdinalIgnoreCase) -or $_.ExecutablePath.StartsWith($qtFolder + '\', [StringComparison]::OrdinalIgnoreCase)) -and
                $_.CommandLine.IndexOf($profileDirectory, [StringComparison]::OrdinalIgnoreCase) -ge 0
            } | Select-Object -First 1
        if ($existing) {
            if ($existing.ExecutablePath.StartsWith($packagedDirectory + '\', [StringComparison]::OrdinalIgnoreCase) -or $existing.Name -eq 'prism-ui.exe') {
                throw 'PrismVJ is already running. Switch to its window, or close it before starting a fresh session.'
            }
            throw 'An older PrismVJ build is still running. Close all PrismVJ windows, then launch again to use the update.'
        }
    }
    $profileArgument = '--user-data-dir="' + $profileDirectory + '"'
    $diagnosticFile = Join-Path $diagnosticDirectory ('startup-' + [Guid]::NewGuid().ToString('N') + '.log')
    $electronBuilt = ((Test-Path -LiteralPath $packagedApp) -and ((Test-Path -LiteralPath $packagedArchive) -or (Test-Path -LiteralPath $packagedPage))) -or ((Test-Path -LiteralPath $electronApp) -and (Test-Path -LiteralPath $builtPage))
    $useQt = $env:PRISM_UI -eq 'qt' -or (-not $electronBuilt -and (Test-Path -LiteralPath $qtApp))
    if ($env:PRISM_UI -eq 'qt' -and -not (Test-Path -LiteralPath $qtApp)) { throw "PRISM_UI=qt, but $qtApp is missing. Install the Qt build there (cmake --install <build> --prefix release\prismvj-qt) or set PRISM_UI_PACKAGE." }
    if ($useQt) {
        $qtArguments = @('--profile', ('"' + $profileDirectory + '"'))
        if ($automatedLaunch) { $qtArguments += '--headless' }
        if ($env:PRISM_ENGINE_ADAPTER) { $qtArguments += @('--adapter', $env:PRISM_ENGINE_ADAPTER) }
        $launched = Start-Process -FilePath $qtApp -ArgumentList $qtArguments -WorkingDirectory $qtFolder -WindowStyle $windowStyle -RedirectStandardError $diagnosticFile -PassThru
    } elseif ((Test-Path -LiteralPath $packagedApp) -and ((Test-Path -LiteralPath $packagedArchive) -or (Test-Path -LiteralPath $packagedPage))) {
        $launched = Start-Process -FilePath $packagedApp -ArgumentList $profileArgument -WorkingDirectory (Split-Path -Parent $packagedApp) -WindowStyle $windowStyle -RedirectStandardError $diagnosticFile -PassThru
    } elseif ((Test-Path -LiteralPath $electronApp) -and (Test-Path -LiteralPath $builtPage)) {
        $launched = Start-Process -FilePath $electronApp -ArgumentList @(('"' + $projectDirectory + '"'), $profileArgument) -WorkingDirectory $projectDirectory -WindowStyle $windowStyle -RedirectStandardError $diagnosticFile -PassThru
    } else {
        throw 'PrismVJ needs a complete build. In the project folder, run npm ci and npm run build (or install the Qt build into release\prismvj-qt).'
    }
    if ($launched.WaitForExit(2500) -and $launched.ExitCode -ne 0) {
        $detail = if (Test-Path -LiteralPath $diagnosticFile) { Get-Content -LiteralPath $diagnosticFile -Raw } else { '' }
        throw "PrismVJ could not start. $detail`nStartup details: $diagnosticFile"
    }
    exit 0
} catch {
    Write-Host $_.Exception.Message -ForegroundColor Red
    exit 1
}
