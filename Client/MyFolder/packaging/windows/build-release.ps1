param(
    [string]$BuildDirectory = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'build-v2-perception'),
    [string]$WorkerDirectory
)

$ErrorActionPreference = 'Stop'
$sourceDirectory = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$distDirectory = Join-Path $sourceDirectory 'dist'
$cmakeText = Get-Content -LiteralPath (Join-Path $sourceDirectory 'CMakeLists.txt') -Raw
if ($cmakeText -notmatch 'project\(MyFolder VERSION ([0-9]+\.[0-9]+\.[0-9]+)') {
    throw 'Unable to read MyFolder version from CMakeLists.txt'
}
$version = $Matches[1]
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$stageDirectory = Join-Path $distDirectory "stage-v$version-release-$stamp"
$installerDirectory = Join-Path $distDirectory "installer-$stamp"
$versionedPortable = Join-Path $distDirectory "MyFolder-v$version-Windows-x64-Portable-$stamp.zip"
$latestPortable = Join-Path $distDirectory "MyFolder-v$version-Windows-x64-Portable.zip"
$latestSetup = Join-Path $distDirectory "MyFolder-v$version-Windows-x64-Setup.exe"
$latestMsix = Join-Path $distDirectory "MyFolder-v$version-Windows-x64-Shell.msix"
$windeployqt = 'G:\Qt\6.9.1\mingw_64\bin\windeployqt.exe'
$iscc = Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'

cmake --build $BuildDirectory --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { throw "Client build failed with exit code $LASTEXITCODE" }

New-Item -ItemType Directory -Path $stageDirectory, $installerDirectory | Out-Null
Copy-Item -LiteralPath (Join-Path $BuildDirectory 'appMyFolder.exe') -Destination $stageDirectory
foreach ($binary in @('MyFolderAgentService.exe', 'MyFolderDesktopAgent.exe', 'MyFolderUIAProbe.exe')) {
    Copy-Item -LiteralPath (Join-Path $BuildDirectory $binary) -Destination $stageDirectory
}
if (!$WorkerDirectory) { $WorkerDirectory = Join-Path $sourceDirectory '../ai-worker/dist/MyFolderAiWorker' }
if (!(Test-Path -LiteralPath (Join-Path $workerDirectory 'MyFolderAiWorker.exe'))) {
    throw 'Build Client/ai-worker/MyFolderAiWorker.spec with the pinned Python environment before packaging.'
}
Copy-Item -LiteralPath $workerDirectory -Destination (Join-Path $stageDirectory 'ai-runtime') -Recurse
New-Item -ItemType Directory -Path (Join-Path $stageDirectory 'ai-worker') | Out-Null
Copy-Item -LiteralPath (Join-Path $sourceDirectory '../ai-worker/worker.py') -Destination (Join-Path $stageDirectory 'ai-worker')

# The app's QML sources are top-level. Do not recursively scan prior installers,
# staged Qt modules, or old build trees when resolving imports for this bundle.
$qmlImportDirectory = Join-Path $installerDirectory 'qml-import-scan'
New-Item -ItemType Directory -Path $qmlImportDirectory | Out-Null
$qmlSources = Get-ChildItem -LiteralPath $sourceDirectory -File -Filter '*.qml'
if (!$qmlSources) { throw 'Application QML sources are missing' }
$qmlSources | Copy-Item -Destination $qmlImportDirectory
& $windeployqt --release --qmldir $qmlImportDirectory --compiler-runtime `
    (Join-Path $stageDirectory 'appMyFolder.exe') *> (Join-Path $stageDirectory 'windeployqt.log')
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed with exit code $LASTEXITCODE" }
& $windeployqt --release --compiler-runtime (Join-Path $stageDirectory 'MyFolderAgentService.exe') *> (Join-Path $stageDirectory 'windeployqt-service.log')
if ($LASTEXITCODE -ne 0) { throw 'Agent Service Qt/SQLite dependency deployment failed' }
if (!(Test-Path -LiteralPath (Join-Path $stageDirectory 'sqldrivers/qsqlite.dll'))) { throw 'SQLite Qt plugin missing from package' }

Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'qt.conf') -Destination $stageDirectory
& (Join-Path $PSScriptRoot 'build-modern-context-menu.ps1') `
    -BuildDirectory $BuildDirectory -OutputDirectory $stageDirectory -RequireExistingCertificate `
    *> (Join-Path $stageDirectory 'msix-build.log')
if ($LASTEXITCODE -ne 0) { throw "MSIX build failed with exit code $LASTEXITCODE" }

Compress-Archive -Path (Join-Path $stageDirectory '*') `
    -DestinationPath $versionedPortable -CompressionLevel Optimal

& $iscc "/DSourceDir=$stageDirectory" "/DOutputDir=$installerDirectory" "/DAppVersion=$version" `
    (Join-Path $PSScriptRoot 'MyFolder.iss') *> (Join-Path $installerDirectory 'iscc-build.log')
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with exit code $LASTEXITCODE" }

$versionedSetup = Join-Path $installerDirectory "MyFolder-v$version-Windows-x64-Setup.exe"
Copy-Item -LiteralPath $versionedSetup -Destination $latestSetup -Force
Copy-Item -LiteralPath $versionedPortable -Destination $latestPortable -Force
Copy-Item -LiteralPath (Join-Path $stageDirectory 'MyFolderShell.msix') -Destination $latestMsix -Force
Set-Content -LiteralPath (Join-Path $distDirectory 'latest-stage.txt') `
    -Value $stageDirectory -Encoding utf8NoBOM -NoNewline

$artifacts = Get-Item -LiteralPath $latestSetup, $latestPortable, $latestMsix
$setupArtifact = Get-Item -LiteralPath $latestSetup
$updateManifestPath = Join-Path $distDirectory "update-manifest-windows-v$version.json"
$updateManifest = [ordered]@{
    platform = 'windows'
    architecture = 'x86_64'
    version = $version
    fileName = $setupArtifact.Name
    size = $setupArtifact.Length
    sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $setupArtifact.FullName).Hash.ToLowerInvariant()
    downloadUrl = "https://github.com/SuoNam/MyFolder/releases/download/v$version/$($setupArtifact.Name)"
}
$updateManifest | ConvertTo-Json | Set-Content -LiteralPath $updateManifestPath -Encoding utf8NoBOM
$result = [ordered]@{
    stamp = $stamp
    stage = $stageDirectory
    versionedSetup = $versionedSetup
    versionedPortable = $versionedPortable
    updateManifest = $updateManifestPath
    artifacts = @($artifacts | ForEach-Object {
        [ordered]@{
            path = $_.FullName
            length = $_.Length
            sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash
        }
    })
}
$result | ConvertTo-Json -Depth 4
