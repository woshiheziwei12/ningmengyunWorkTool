#requires -Version 7.0
[CmdletBinding(DefaultParameterSetName='Issue')]
param(
    [Parameter(Mandatory, Position=0, ParameterSetName='Issue')]
    [Parameter(Mandatory, ParameterSetName='Manual')]
    [ValidatePattern('\A[1-9][0-9]{0,8}\z')][string]$Number,
    [Parameter(Mandatory, ParameterSetName='ByName')]
    [ValidatePattern('\A[0-9]{11}_导账排查文件_[0-9]{14}\.zip\z')][string]$FileName,
    [Parameter(Mandatory, ParameterSetName='Manual')][switch]$Manual,
    [Parameter(ParameterSetName='Manual')][ValidatePattern('\A[0-9a-f]{64}\z')][string]$PackageId,
    [Parameter(ParameterSetName='Manual')][ValidatePattern('\A[0-9]{11}\z')][string]$Mobile,
    [Parameter(Mandatory, ParameterSetName='Task')]
    [ValidatePattern('\A[A-Za-z0-9_.-]{1,128}\z')][string]$ImportId,
    [Parameter(Mandatory, ParameterSetName='Attempt')][guid]$ProducerId,
    [Parameter(Mandatory, ParameterSetName='Attempt')][guid]$AttemptId,
    [Parameter(Mandatory, ParameterSetName='Status')][switch]$Status
)

$ErrorActionPreference = 'Stop'
$cli = 'D:\learnspace\ningmengyunWorkTool\QtWidgetsApplication1\Release\LemonWorkToolCli.exe'
if (!(Test-Path -LiteralPath $cli -PathType Leaf)) { throw '未找到工作台 CLI，请核对安装位置。' }
$request = switch ($PSCmdlet.ParameterSetName) {
    Issue   { @{ action='issue'; number=$Number; attachmentsOnly=$true; personalOnly=$true } }
    ByName  { @{ action='manual'; fileName=$FileName } }
    Manual  {
        $query = @{ action='manual'; number=$Number; personalOnly=$true }
        if ($PackageId) { $query.packageId = $PackageId }
        if ($Mobile) { $query.mobile = $Mobile }
        $query
    }
    Task    { @{ action='download'; importId=$ImportId } }
    Attempt { @{ action='download'; producerId=$ProducerId.ToString('D'); attemptId=$AttemptId.ToString('D') } }
    Status  { @{ action='status' } }
}
$PSNativeCommandUseErrorActionPreference = $false
$raw = $request | ConvertTo-Json -Compress -EscapeHandling EscapeNonAscii | & $cli diagnostics data --input -
$exitCode = $LASTEXITCODE
$response = $raw | ConvertFrom-Json -Depth 100
if ($exitCode -ne 0 -or !$response.ok) {
    throw "工作台请求失败 $($response.error.code) $($response.error.message)"
}
$data = $response.data
if ($PSCmdlet.ParameterSetName -eq 'Issue') {
    if ($data.number -cne $Number -or !$data.recordId) { throw '工单编号或记录 ID 校验失败。' }
    $files = @($data.files)
    if ($data.feedback.path) { $files += $data.feedback }
} elseif ($PSCmdlet.ParameterSetName -eq 'Manual') {
    if ($data.number -cne $Number -or !$data.recordId) { throw '工单编号或记录 ID 校验失败。' }
    if (!$data.path -and $data.code -in @('no_match','ambiguous_match')) { return $data }
    $files = @($data)
} elseif ($PSCmdlet.ParameterSetName -eq 'Status') {
    return $data
} else {
    $files = @($data)
}
if ($PSCmdlet.ParameterSetName -in @('ByName','Manual') -and $data.source -cne 'manual') {
    throw '未取得手动反馈包，检查工作台版本。'
}
foreach ($file in $files) {
    if (!$file.path -or !(Test-Path -LiteralPath $file.path -PathType Leaf) -or
        (Get-Item -LiteralPath $file.path).Length -ne $file.bytes) {
        throw '工作台返回的文件不存在或大小已变化，请核对下载结果。'
    }
}
$data
