param(
    [Parameter(Mandatory)][string]$Sample,
    [string]$Instance='.\SQL2008R2'
)
$ErrorActionPreference='Stop'
if ($Instance -notmatch '^\.(\\[a-zA-Z0-9_$-]+)?$') { throw 'Local SQL instance required.' }
$root=(Resolve-Path "$PSScriptRoot/..").Path
$prefix='SudaGuiTest'+[guid]::NewGuid().ToString('N')
$business=$prefix+'_Account'
$control=$prefix+'_SDAccset'
$alternate=$prefix+'_CWACCSET'
$names=@($business,$control,$alternate)
$run=Join-Path $root "BuildCheck/Suda5000/$prefix"
New-Item -ItemType Directory -Path $run | Out-Null
$env:PATH='D:\app\qt5_12\5.12.0\msvc2017\bin;'+$env:PATH
$env:QT_PLUGIN_PATH='D:\app\qt5_12\5.12.0\msvc2017\plugins'
$env:QT_QPA_PLATFORM='windows'
$env:QT_FORCE_STDERR_LOGGING='1'
$env:BAK_RESTORE_ONLY='1'
$env:APPDATA=Join-Path $run 'Roaming'
$env:LOCALAPPDATA=Join-Path $run 'Local'
$env:SUDA_GUI_TEST_INSTANCE=$Instance
$env:SUDA_GUI_TEST_STAGING=$run
$env:SUDA_GUI_TEST_PREFIX=$prefix
$env:SUDA_GUI_TEST_EDITION='5000'
$env:SUDA_GUI_TEST_SAMPLE=(Get-Item -LiteralPath $Sample).FullName
$env:SUDA_SDF_SAMPLE=$env:SUDA_GUI_TEST_SAMPLE
$hash=(Get-FileHash -LiteralPath $Sample).Hash
$cn=[Data.SqlClient.SqlConnection]::new("Server=lpc:$Instance;Database=master;Integrated Security=true;Encrypt=false;Connect Timeout=10")
function Read-Table([string]$sql) {
    $cmd=$cn.CreateCommand(); $cmd.CommandText=$sql; $cmd.CommandTimeout=120
    try { $t=[Data.DataTable]::new(); $r=$cmd.ExecuteReader(); try {$t.Load($r)} finally {$r.Close()}; return ,$t }
    finally {$cmd.Dispose()}
}
function Execute([string]$sql) {
    $cmd=$cn.CreateCommand(); $cmd.CommandText=$sql; $cmd.CommandTimeout=120
    try {[void]$cmd.ExecuteNonQuery()} finally {$cmd.Dispose()}
}
$ownedNames=($names | ForEach-Object {"N'$_'"}) -join ','
$inventory="SELECT d.name,d.database_id,CONVERT(nvarchar(33),d.create_date,126) AS created,m.physical_name FROM sys.databases d JOIN sys.master_files m ON m.database_id=d.database_id AND m.file_id=1 WHERE d.name IN ($ownedNames)"
$scriptSql=[IO.File]::ReadAllText("$root/QtWidgetsApplication1/Common/Suda3000Registration.sql")
$register="DECLARE @business sysname=N'$business', @suda5000 bit=1; "+$scriptSql
$owned=$false
try {
    $cn.Open()
    if ((Read-Table $inventory).Rows.Count) {throw 'Test database name already exists.'}
    $owned=$true
    # A compatible 3000 control must not divert 5000 registration from SDAccset.
    Execute "CREATE DATABASE [$alternate]"
    Execute "USE [$alternate]; CREATE TABLE dbo.ACCSET([NAME] sysname PRIMARY KEY,CORPNAME nvarchar(4000)); USE master;"
    $exe=Join-Path $root 'BuildCheck/Repository/Smoke-Release/bin/WorkspaceUiSmoke.exe'
    $p=Start-Process -FilePath $exe -ArgumentList ('"{0}"' -f $run) -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput "$run/gui.log" -RedirectStandardError "$run/gui-errors.log"
    try { if (!$p.WaitForExit(180000)) {throw 'Suda GUI test timed out.'} }
    finally {if (!$p.HasExited) {$p.Kill(); $p.WaitForExit()}}
    if ($p.ExitCode -ne 0) {throw (Get-Content "$run/gui-errors.log" -Tail 15 | Out-String)}
    $row=(Read-Table $register).Rows[0]
    if (!$row.registered -or $row.edition -ne '5000' -or $row.controlDatabase -ne $control) {throw "5000 registration failed: $($row.problem)"}
    if ((Read-Table "SELECT COUNT(*) AS n FROM [$control].dbo.ACCSET").Rows[0].n -ne 1) {throw 'Duplicate registration.'}
    if ((Read-Table "SELECT COUNT(*) AS n FROM [$alternate].dbo.ACCSET").Rows[0].n -ne 0) {throw '5000 wrote the 3000 control.'}
    # Same discovery and business-name mapping as Sd5000ProAccountSetManager/InitDatabase.
    $picker=Read-Table "SELECT a.NAME,a.CORPNAME FROM [$control].dbo.ACCSET a WHERE EXISTS(SELECT 1 FROM master.dbo.SysDatabases WHERE name=N'$control' AND name LIKE '%SDAccset')"
    if ($picker.Rows.Count -ne 1 -or $picker.Rows[0].NAME -ne 'Account' -or !$picker.Rows[0].CORPNAME) {throw 'Importer picker failed.'}
    if ($prefix+'_'+$picker.Rows[0].NAME -ne $business) {throw 'Importer business mapping failed.'}
    'PASS GUI SDF restore, completion notice, 5000 picker, idempotence and CWACCSET isolation'
    # Existing incompatible control must remain unchanged; only disposable objects are altered.
    Execute "USE [$control]; EXEC sys.sp_rename N'dbo.ACCSET',N'FixtureSavedAccset'; CREATE TABLE dbo.ACCSET(ACCSETNAME sysname,CORPNAME nvarchar(4000)); USE master;"
    $row=(Read-Table $register).Rows[0]
    if ($row.registered -or !$row.problem) {throw 'Incompatible control accepted.'}
    if ((Read-Table "SELECT COUNT(*) AS n FROM [$control].dbo.ACCSET").Rows[0].n -ne 0) {throw 'Incompatible control mutated.'}
    'PASS incompatible SDAccset rejected without writing existing control'
    Execute "USE [$business]; EXEC sys.sp_rename N'dbo.aa_cred',N'FixtureHiddenCred'; USE master;"
    $row=(Read-Table $register).Rows[0]
    if ($row.registered -or $row.edition -ne 'unknown') {throw 'Incomplete business accepted.'}
    'PASS incomplete business schema rejected'
} finally {
    if ($owned -and $cn.State -eq 'Open') {
        $cn.ChangeDatabase('master')
        foreach ($db in (Read-Table $inventory).Rows) {
            if ($db.name -cnotin $names) {throw 'Unexpected cleanup target.'}
            $file=([string]$db.physical_name).Replace("'","''")
            Execute "IF EXISTS(SELECT 1 FROM sys.databases d JOIN sys.master_files m ON d.database_id=m.database_id AND m.file_id=1 WHERE d.name=N'$($db.name)' AND d.database_id=$($db.database_id) AND CONVERT(nvarchar(33),d.create_date,126)=N'$($db.created)' AND m.physical_name=N'$file') DROP DATABASE [$($db.name)]"
        }
        if ((Read-Table $inventory).Rows.Count) {throw 'Test database cleanup incomplete.'}
        'PASS all owned test databases removed'
    }
    $cn.Dispose()
    if ((Get-FileHash -LiteralPath $Sample).Hash -ne $hash) {throw 'Original sample changed.'}
}
