[CmdletBinding()]
param(
    [Parameter(Position=0,Mandatory)][ValidateSet('start','status','stop','history','export','export-filtered')][string]$Action,
    [ValidateRange(5,2147483647)][int]$TargetPid,
    [ValidatePattern('^[0-9a-f]{32}$')][string]$Id
)
$ErrorActionPreference='Stop'
$request=@{ protocolVersion=1; action=$Action.ToLowerInvariant() }
if($Action -eq 'export-filtered' -and ($Id -or $TargetPid)){throw 'export-filtered uses the current paired window. Omit -Id and -TargetPid.'}
if($Action -eq 'start'){
    if(!$TargetPid){ throw 'Specify -TargetPid.' }
    $request.pid=$TargetPid
} elseif ($Action -in 'export','stop' -and !$Id) {throw 'Specify -Id.'}
if($Id -and $Action -in 'status','export','stop') { $request.id=$Id }
$user=[Security.Principal.WindowsIdentity]::GetCurrent()
$pipe=[IO.Pipes.NamedPipeClientStream]::new('.',"LemonWorkTool.Capture.v1.$($user.User.Value)",
    [IO.Pipes.PipeDirection]::InOut,[IO.Pipes.PipeOptions]::Asynchronous,
    [Security.Principal.TokenImpersonationLevel]::Identification)
try {
    try { $pipe.Connect(2500) } catch {throw 'Cannot connect to QtWidgetsApplication1. Check that the desktop is signed in under the same Windows account.'}
    $utf8=[Text.UTF8Encoding]::new($false)
    $bytes=$utf8.GetBytes(($request | ConvertTo-Json -Compress) + [char]10)
    $pipe.Write($bytes,0,$bytes.Length)
    $reader=[IO.StreamReader]::new($pipe,$utf8)
    $read=$reader.ReadLineAsync()
    $timeout=if($Action -eq 'export-filtered'){70000}else{8000}
    if(!$read.Wait($timeout)){throw 'Desktop response timed out. Check status before retrying.'}
    $line=$read.GetAwaiter().GetResult()
    if(!$line){throw 'Missing response from workbench.'}
    $result=ConvertFrom-Json -InputObject $line
    if($result.protocolVersion -ne 1){throw 'Unsupported response.'}
    Write-Output $line
    if(!$result.ok){exit 1}
} finally {
    $pipe.Dispose()
    $user.Dispose()
}
