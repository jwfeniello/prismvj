$ErrorActionPreference = 'Stop'
$projectDirectory = Split-Path -Parent $PSScriptRoot
# The installed app: a folder with prism-ui and prism-engine, written by
# cmake --install <ui build> --prefix release\prismvj or extracted from a
# PrismVJ-*-win-x64 zip. PRISM_UI_PACKAGE names another folder.
$qtFolder = if ($env:PRISM_UI_PACKAGE) { $env:PRISM_UI_PACKAGE } else {
    $found = @('release\prismvj', 'release\prismvj-qt') | ForEach-Object { Join-Path $projectDirectory $_ } | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'prism-ui.exe') } | Select-Object -First 1
    if ($found) { $found } else { Join-Path $projectDirectory 'release\prismvj' }
}
$qtApp = Join-Path $qtFolder 'prism-ui.exe'
try {
    # Keep the test build usable when the Windows drive is full. Data lives
    # beside the project so replacing the installed build preserves it.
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
    # Only automated checks hide the window and run headless; a user launch
    # must open its window.
    $automatedLaunch = $env:PRISM_HEADLESS -eq '1' -or $env:PRISM_TEST_DATA -or $env:NODE_TEST_CONTEXT -or ($env:CI -and $env:CI -notmatch '^(0|false)$')
    $windowStyle = if ($automatedLaunch) { 'Hidden' } else { 'Normal' }
    if (-not (Test-Path -LiteralPath $qtApp)) { throw "PrismVJ is not installed: $qtApp is missing. Install the build there (cmake --install <build> --prefix release\prismvj), extract a release zip there, or set PRISM_UI_PACKAGE." }
    if (-not $automatedLaunch) {
        # Two copies sharing one profile would fight over its files.
        $existing = Get-CimInstance Win32_Process -Filter "Name = 'prism-ui.exe'" -ErrorAction SilentlyContinue |
            Where-Object { $_.CommandLine -and $_.CommandLine.IndexOf($profileDirectory, [StringComparison]::OrdinalIgnoreCase) -ge 0 } | Select-Object -First 1
        if ($existing) { throw 'PrismVJ is already running. Switch to its window, or close it before starting a fresh session.' }
    }
    $diagnosticFile = Join-Path $diagnosticDirectory ('startup-' + [Guid]::NewGuid().ToString('N') + '.log')
    $qtArguments = @('--profile', ('"' + $profileDirectory + '"'))
    if ($automatedLaunch) { $qtArguments += '--headless' }
    if ($env:PRISM_ENGINE_ADAPTER) { $qtArguments += @('--adapter', $env:PRISM_ENGINE_ADAPTER) }
    $launched = Start-Process -FilePath $qtApp -ArgumentList $qtArguments -WorkingDirectory $qtFolder -WindowStyle $windowStyle -RedirectStandardError $diagnosticFile -PassThru
    if ($launched.WaitForExit(2500) -and $launched.ExitCode -ne 0) {
        $detail = if (Test-Path -LiteralPath $diagnosticFile) { Get-Content -LiteralPath $diagnosticFile -Raw } else { '' }
        throw "PrismVJ could not start. $detail`nStartup details: $diagnosticFile"
    }
    exit 0
} catch {
    Write-Host $_.Exception.Message -ForegroundColor Red
    exit 1
}
