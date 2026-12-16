param([ValidateSet('Debug','Release')][string]$BuildConfiguration='Release', [switch]$DiagnosticTests, [switch]$BridgeTests, [switch]$CredentialTests, [switch]$SmokeTest, [switch]$AccessConversionTests, [switch]$CopyLocalSqlConfiguration)
# Requires PowerShell 7 for ProcessStartInfo.ArgumentList.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
if (@(@($DiagnosticTests, $BridgeTests, $CredentialTests, $SmokeTest, $AccessConversionTests) | Where-Object { $_ }).Count -gt 1) { throw 'Select at most one test target.' }
$mode = if ($DiagnosticTests) { "Diagnostics-$BuildConfiguration" } elseif ($AccessConversionTests) { "AccessConversion-$BuildConfiguration" } elseif ($CredentialTests) { "Credentials-$BuildConfiguration" } elseif ($SmokeTest) { "Smoke-$BuildConfiguration" } elseif ($BridgeTests) { "Tests-$BuildConfiguration" } else { $BuildConfiguration }
$work = Join-Path $root "BuildCheck/Repository/$mode"
New-Item -ItemType Directory -Force -Path $work | Out-Null
$priorLogs = @(Get-ChildItem -LiteralPath $work -File | Where-Object { $_.Extension -in @('.json','.log') })
if ($priorLogs.Count -gt 0) {
    $audit = Join-Path $work ('audit-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
    New-Item -ItemType Directory -Path $audit | Out-Null
    foreach ($file in $priorLogs) { Copy-Item -LiteralPath $file.FullName -Destination $audit }
}
function Read-BuildProcesses {
    @(Get-CimInstance Win32_Process -Filter "Name='MSBuild.exe' OR Name='mspdbsrv.exe' OR Name='cl.exe' OR Name='link.exe' OR Name='Tracker.exe'" |
        Select-Object ProcessId,ParentProcessId,CreationDate,ExecutablePath,CommandLine,Name)
}
function Identity($process) { "$($process.ProcessId)|$($process.CreationDate.ToUniversalTime().Ticks)|$($process.ExecutablePath)" }
function Read-Artifacts {
    foreach ($path in $script:artifactPaths) {
        $exists = Test-Path -LiteralPath $path
        [pscustomobject]@{ Path=$path; Exists=$exists; SHA256=if ($exists) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash } else { '' } }
    }
}
$artifactPaths = @(
    foreach ($dir in @('Release','Debug','QtWidgetsApplication1/Release','QtWidgetsApplication1/Debug','dist/local')) {
        foreach ($extension in @('exe','pdb')) { Join-Path $root "$dir/QtWidgetsApplication1.$extension" }
    }
    Get-ChildItem -LiteralPath $root -Recurse -Filter QtWidgetsApplication1.exe -File |
        Where-Object { $_.FullName -notlike "$root\BuildCheck\*" } | ForEach-Object { $_.FullName; [IO.Path]::ChangeExtension($_.FullName,'pdb') }
) | Sort-Object -Unique
if (Test-Path -LiteralPath (Join-Path $root 'Release')) {
    $artifactPaths += @(Get-ChildItem -LiteralPath (Join-Path $root 'Release') -Filter 'QtWidgetsApplication1-BrowserSync*.exe' -File | ForEach-Object { $_.FullName; [IO.Path]::ChangeExtension($_.FullName,'pdb') })
}
$artifactPaths = @($artifactPaths | Sort-Object -Unique)
$beforeArtifacts = @(Read-Artifacts)
$beforeArtifacts | ConvertTo-Json -Depth 5 | Set-Content "$work/artifacts-before.json"
$baseline = @(Read-BuildProcesses)
ConvertTo-Json -InputObject $baseline -Depth 5 | Set-Content "$work/processes-before.json"
$baselineKeys = @{}
foreach ($entry in $baseline) { $baselineKeys[(Identity $entry)] = $true }
$seen = @{}
$owned = @{}
$buildExit = 1
$buildProcess = $null
try {
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = 'D:\app\visualStdio\base\MSBuild\Current\Bin\MSBuild.exe'
    $start.WorkingDirectory = $root
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $environment = [Environment]::GetEnvironmentVariables()
    $start.Environment.Clear()
    foreach ($entry in $environment.GetEnumerator()) { $start.Environment[$entry.Key.ToUpperInvariant()] = [string]$entry.Value }
    $props = @{
        Configuration=$BuildConfiguration; Platform='Win32'; PlatformToolset='v143'; QtMsBuild='C:\Users\10604\AppData\Local\QtMsBuild';
        WindowsTargetPlatformVersion='10.0.22000.0'; WindowsSdkDir='D:\app\winsdk\';
        OutDir="$work\bin\"; IntDir="$work\obj\"; QtIntDir="$work\obj\qt\";
        TLogLocation="$work\obj\tlog\"; MSBuildProjectExtensionsPath="$work\obj\";
        ForceImportBeforeCppTargets="$PSScriptRoot\isolation.targets";
        CredentialTests=if ($CredentialTests) { 'true' } else { 'false' };
        AccessConversionTests=if ($AccessConversionTests) { 'true' } else { 'false' };
        SmokeTest=if ($SmokeTest) { 'true' } else { 'false' };
        CopyLocalSqlConfiguration=if ($CopyLocalSqlConfiguration -and !$DiagnosticTests -and !$BridgeTests -and !$CredentialTests -and !$SmokeTest -and !$AccessConversionTests) { 'true' } else { 'false' };
        BridgeTests=if ($BridgeTests) { 'true' } else { 'false' };
        DiagnosticTests=if ($DiagnosticTests) { 'true' } else { 'false' }
        TargetName=if ($DiagnosticTests) { 'DiagnosticDownloadTests' } elseif ($AccessConversionTests) { 'Access2003ConversionTests' } elseif ($CredentialTests) { 'SqlCredentialsTests' } elseif ($SmokeTest) { 'WorkspaceUiSmoke' } elseif ($BridgeTests) { 'BrowserLoginBridgeTests' } else { 'QtWidgetsApplication1' }
    }
    foreach ($argument in @("$root\QtWidgetsApplication1\QtWidgetsApplication1.vcxproj",'/t:Build','/nr:false','/m:1','/nologo','/v:minimal')) { $start.ArgumentList.Add($argument) }
    foreach ($key in $props.Keys) { $start.ArgumentList.Add("/p:$key=$($props[$key])") }
    $props | ConvertTo-Json | Set-Content "$work/build-paths.json"
    $buildProcess = [Diagnostics.Process]::Start($start)
    $owned[$buildProcess.Id] = $true
    $stdout = $buildProcess.StandardOutput.ReadToEndAsync()
    $stderr = $buildProcess.StandardError.ReadToEndAsync()
    do {
        $observed = @(Read-BuildProcesses)
        foreach ($entry in $observed) {
            $key = Identity $entry
            if (!$baselineKeys.ContainsKey($key)) {
                $seen[$key] = $entry
                if ($owned.ContainsKey([int]$entry.ParentProcessId)) { $owned[[int]$entry.ProcessId] = $true }
            }
        }
        do {
            $priorCount = $owned.Count
            foreach ($entry in $seen.Values) {
                if ($owned.ContainsKey([int]$entry.ParentProcessId)) { $owned[[int]$entry.ProcessId] = $true }
            }
        } while ($owned.Count -gt $priorCount)
        Start-Sleep -Milliseconds 200
    } while (!$buildProcess.HasExited)
    $buildProcess.WaitForExit()
    $buildExit = $buildProcess.ExitCode
    $log = $stdout.GetAwaiter().GetResult() + $stderr.GetAwaiter().GetResult()
    [IO.File]::WriteAllText("$work/build.log",$log)
    $log -split "`n" | Select-Object -Last 24
} finally {
    ConvertTo-Json -InputObject @($seen.Values) -Depth 5 | Set-Content "$work/processes-observed.json"
    $remaining = @(Read-BuildProcesses)
    ConvertTo-Json -InputObject $remaining -Depth 5 | Set-Content "$work/processes-after.json"
    $active = @($remaining | Where-Object { $_.Name -in @('cl.exe','link.exe') })
    foreach ($entry in $remaining) {
        $key = Identity $entry
        if ($baselineKeys.ContainsKey($key)) { continue }
        if ($entry.Name -ne 'mspdbsrv.exe') {
            Write-Output "RETAIN PID=$($entry.ProcessId) NAME=$($entry.Name): non-PDB process, no automatic termination"
            continue
        }
        if (!$seen.ContainsKey($key) -or !$owned.ContainsKey([int]$entry.ProcessId) -or $active.Count -gt 0 -or !$entry.ExecutablePath) {
            Write-Output "RETAIN PDB PID=$($entry.ProcessId): ownership unproven, active compiler/linker, or path unavailable"
            continue
        }
        $live = Get-CimInstance Win32_Process -Filter "ProcessId=$($entry.ProcessId)"
        if ($live -and (Identity $live) -eq $key) {
            try {
                Stop-Process -Id $entry.ProcessId -ErrorAction Stop
                Wait-Process -Id $entry.ProcessId -Timeout 10 -ErrorAction SilentlyContinue
                $stillLive = Get-CimInstance Win32_Process -Filter "ProcessId=$($entry.ProcessId)"
                if ($stillLive -and (Identity $stillLive) -eq $key) { Write-Output "RETAIN PDB PID=$($entry.ProcessId): did not exit" }
                else { Write-Output "CLEANED PDB PID=$($entry.ProcessId) PATH=$($entry.ExecutablePath)" }
            } catch { Write-Output "RETAIN PDB PID=$($entry.ProcessId): $($_.Exception.Message)" }
        }
    }
    ConvertTo-Json -InputObject @(Read-BuildProcesses) -Depth 5 | Set-Content "$work/processes-final.json"
    $afterArtifacts = @(Read-Artifacts)
    $afterArtifacts | ConvertTo-Json -Depth 5 | Set-Content "$work/artifacts-after.json"
    if (($beforeArtifacts | ConvertTo-Json -Compress) -ne ($afterArtifacts | ConvertTo-Json -Compress)) { throw 'Original EXE/PDB changed during isolated build.' }
    Write-Output "ARTIFACTS_UNCHANGED=$($afterArtifacts.Count) BUILD_EXIT=$buildExit"
}
exit $buildExit
