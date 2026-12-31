param([switch]$Test, [switch]$StageOnly)
$ErrorActionPreference = 'Stop'
$compiler = 'D:\app\visualStdio\base\MSBuild\Current\Bin\Roslyn\csc.exe'
$framework = 'C:\Program Files (x86)\Reference Assemblies\Microsoft\Framework\.NETFramework\v4.8'
if (!(Test-Path -LiteralPath $compiler)) { throw "Roslyn compiler not found: $compiler" }
$bin = Join-Path $PSScriptRoot 'bin'
New-Item -ItemType Directory -Force -Path $bin | Out-Null
$refs = 'mscorlib','System','System.Core','System.Windows.Forms','System.Drawing','System.Web','System.Web.Extensions','System.IO.Compression','System.Management'
$options = @('/nologo','/noconfig','/nostdlib+','/optimize+','/deterministic','/warnaserror+','/codepage:65001','/platform:x64')
foreach ($ref in $refs) { $options += "/reference:$framework\$ref.dll" }
$sources = (Get-ChildItem -LiteralPath "$PSScriptRoot\src" -Filter '*.cs').FullName
$stage = Join-Path $PSScriptRoot 'obj'
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item -LiteralPath "$PSScriptRoot\engine.py" -Destination $stage -Force
if ($Test) {
    & $compiler @options /target:exe /main:LemonCapture.Tests "/out:$stage\CaptureTests.exe" @sources "$PSScriptRoot\Tests.cs"
    if ($LASTEXITCODE) { throw 'Test compilation failed' }
    & "$stage\CaptureTests.exe"
    if ($LASTEXITCODE) { throw 'Tests failed' }
    Copy-Item -LiteralPath "$stage\CaptureTests.exe","$stage\preview.png" -Destination $bin -Force
}
$exe = Join-Path $bin 'LemonCapture.exe'
$compiled = Join-Path $stage 'LemonCapture.exe'
& $compiler @options /target:winexe "/out:$compiled" @sources
if ($LASTEXITCODE) { throw 'Build failed' }
if ($StageOnly) { Get-Item -LiteralPath $compiled | Select-Object FullName,Length; return }
$active = Get-Process -Name LemonCapture -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe }
if ($active) { throw "Close LemonCapture.exe PID $($active.Id) before building." }
# Roslyn may rename a locked output before failing. Keep it away from the live EXE.
[System.IO.File]::Copy($compiled, $exe, $true)
Copy-Item -LiteralPath "$stage\engine.py" -Destination $bin -Force
Get-Item -LiteralPath $exe | Select-Object FullName,Length
