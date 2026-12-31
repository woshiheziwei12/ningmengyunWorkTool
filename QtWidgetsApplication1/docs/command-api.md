# 柠檬云工作助手命令 API

在 CLI 所在目录打开 PowerShell 7，或用完整路径调用 `LemonWorkToolCli.exe`。程序通过标准输出返回一个 UTF-8 JSON 对象。加 `--pretty` 可以展开显示。脚本应读取退出码和 JSON 字段。

```powershell
.\LemonWorkToolCli.exe help
.\LemonWorkToolCli.exe help wecom read --pretty
.\LemonWorkToolCli.exe help access convert --pretty
```

`help` 列出当前程序支持的命令，包括已有的登录和账套操作。`help <命令>` 提供下列命令的参数和示例。旧命令的设计说明见 [CLI 实施计划](../CLI_IMPLEMENTATION_PLAN.md)。

## 命令、参数与示例

<!-- BEGIN CLI REFERENCE -->

### `auth cookie`

读取 CLI 会话或后台工作台当前登录的柠檬云 Cookie。

`auth cookie [--source session|desktop] [--reveal] [--http-env Pro|Dev2] [--timeout-ms MS]`

- `--http-env` desktop 模式可指定预期环境 Pro 或 Dev2，工作台环境不匹配时报错。
- `--reveal` 在本次 JSON 的 data.ningmengCookie 返回完整值。默认脱敏。
- `--source` session 读取 CLI 登录会话（默认），desktop 读取当前工作台。
- `--timeout-ms` desktop 模式的等待上限，默认 5000 毫秒。

```powershell
.\LemonWorkToolCli.exe auth cookie
.\LemonWorkToolCli.exe auth cookie --source desktop --http-env Dev2
```

### `cloud list`

通过本机管道列出当前工作台可操作的云端账套，返回环境、清单和查询失败的套餐。

`cloud list [--http-env Pro|Dev2]`

- `--http-env` 可选。核对当前登录环境，省略则跟随工作台。

```powershell
.\LemonWorkToolCli.exe cloud list
```

### `cloud backup`

使用工作台会话备份云端账套，返回每个 ZIP 的 localFilePath 和 bytes。

`cloud backup (--all | --last-import | --as-id ID) [--out DIR] [--http-env Pro|Dev2]`

- `--all` 备份当前清单中的所有账套。
- `--as-id` 单个账套编号。
- `--last-import` 按最新导账任务定位账套。
- `--out` 保存目录，默认使用工作台备份目录。

```powershell
.\LemonWorkToolCli.exe cloud backup --all --out D:\Backups
```

### `cloud delete`

先预览当前工作台的目标账套。核对范围后用一次性确认码移入回收站。

`cloud delete (--all | --last-import | --as-id ID | --confirm TOKEN) [--http-env Pro|Dev2]`

- `--all` 预览当前账号账套清单中的全部账套。
- `--as-id` 预览单个账套。
- `--confirm` 使用预览的 data.confirm 执行，五分钟内有效，不能同时指定范围。
- `--last-import` 预览当前套餐最近一小时内最新 ZIP 或余额表任务对应的账套。

```powershell
.\LemonWorkToolCli.exe cloud delete --all
.\LemonWorkToolCli.exe cloud delete --last-import
```

### `balances catalog`

列出来源软件编号、表格字段、必填项、格式和会计准则限制。

`balances catalog [--http-env Pro|Dev2]`

- `--http-env` 可选。核对工作台环境。

```powershell
.\LemonWorkToolCli.exe balances catalog
```

### `balances upload`

通过当前工作台上传科目余额表等附件，新建专业版账套。受理后返回 importId。

`balances upload --input FILE|- [--http-env Pro|Dev2]`

- `--input` UTF-8 JSON 文件或标准输入，含 software、accountName、startMonth、accountingStandard、taxType、files，可选 importZero。

```powershell
.\LemonWorkToolCli.exe balances upload --input balance.json
```

### `balances status`

在任务所属账号、套餐和环境中查询科目余额表导账结果。

`balances status --import-id ID [--wait] [--timeout-ms MS] [--http-env Pro|Dev2]`

- `--import-id` 受理返回的任务编号。
- `--wait` 等待终态，默认上限五分钟。

```powershell
.\LemonWorkToolCli.exe balances status --import-id $id --wait
```

### `diagnostics data`

按编号读取工单，使用工作台个人会话和 WebView2 下载企微附件，支持文档中转和 Excel HTML 格式的 .xls，失败项见 attachmentErrors。按日查询、批量下载排查包和检查配置使用独立的遥测服务。

`diagnostics data --input REQUEST.json|-`

- `--input` UTF-8 JSON。list 按 date（默认北京时间今天）和 mobile 片段查询，batch 按 date 和 packageIds 下载。issue 按 number 取工单，可传 attachmentsOnly。传 listAttachments:true 只列附件，传 attachmentId 只下载选中项，两者互斥，自动启用 attachmentsOnly。大文件支持断点续传。manual 用 fileName 精确下载或用 number 查手动包。download 按任务查自动包。可同时处理 4 个任务，status 可随时查看配置状态和各任务进度。

```powershell
.\LemonWorkToolCli.exe diagnostics data --input request.json
```

### `wecom editor open`

在已运行的工作台打开当前账号的官方文档编辑器。直接传任意文档分享链接。

`wecom editor open (--url URL | --url-stdin)`


```powershell
$link | .\LemonWorkToolCli.exe wecom editor open --url-stdin
```

### `wecom data`

按文档链接读取或追加企业微信正文，也可查询智能表格结构、读写记录。正文使用企业微信官方 CLI 授权，智能表格使用桌面文档会话。

`wecom data (--input REQUEST.json | --input -) [--pipe-only]`

- `--input` UTF-8 JSON 文件或 -（标准输入）。正文支持 read 和 append，智能表格支持 schema、read 和 write。
- `--pipe-only` 智能表格仅连接运行中的桌面管道，跳过 CLI 图形界面初始化。工作台不在线时返回 TOOL_NOT_RUNNING。

```powershell
.\LemonWorkToolCli.exe wecom data --input request.json
$request | .\LemonWorkToolCli.exe wecom data --input -
```

### `wecom status`

检查企业微信使用桌面接口还是独立读取模式。

`wecom status [--timeout-ms MS]`

- `--timeout-ms` 等待上限，默认 5000 毫秒。

```powershell
.\LemonWorkToolCli.exe wecom status
```

### `wecom documents list`

列出当前表格清单中的 ID 和显示名称。

`wecom documents list [--timeout-ms MS]`

- `--timeout-ms` 等待上限，默认 5000 毫秒。

```powershell
.\LemonWorkToolCli.exe wecom documents list
```

### `wecom read`

读取已保存的文档或临时访问企业微信表格链接。新链接默认读取全部页签。

`wecom read [--document ID | --url URL | --url-stdin] [--from-date YYYY-MM-DD] [--timeout-ms MS] [--legacy-json]`

- `--document` 清单中的 ID。未指定文档或链接时使用固定进度表 project-progress。
- `--from-date` 日期范围模式的起始日期，含当天。默认本机今天，允许今天或未来。
- `--legacy-json` 供原 PowerShell 调用使用，输出 v1 JSON，退出码为 0 或 2。
- `--timeout-ms` 等待上限，默认 310000 毫秒。
- `--url` 手动访问完整企业微信表格链接。同一个文档 ID 已保存时沿用清单策略。
- `--url-stdin` 从标准输入读取一行 UTF-8 链接，适合含分享码的链接。

```powershell
.\LemonWorkToolCli.exe wecom read --document project-progress
.\LemonWorkToolCli.exe wecom read --url 'https://doc.weixin.qq.com/sheet/new-sheet-id'
$link | .\LemonWorkToolCli.exe wecom read --url-stdin
```

### `wecom login`

桌面工具退出后，打开官方授权窗口并保存已验证的扫码会话。

`wecom login [--document ID | --url URL | --url-stdin] [--timeout-ms MS]`

- `--document` 用于验证权限的清单 ID，默认固定项目进度表。
- `--timeout-ms` 等待上限，默认 180000 毫秒。
- `--url` 用完整企业微信表格链接验证扫码授权。
- `--url-stdin` 从标准输入读取一行 UTF-8 链接，用于验证扫码授权。

```powershell
.\LemonWorkToolCli.exe wecom login
```

### `packages convert-counterparties`

离线将往来单位合并到客户和供应商，按科目名称修改辅助类别，同步期初、凭证等相关引用；金额、年份不变，生成新文件。

`packages convert-counterparties --input FILE --output-dir DIR`

- `--input` AccountSet.json 或包含唯一 AccountSet.json 的导账 ZIP；不支持加密恢复备份。
- `--output-dir` 输出目录。保留源文件及 ZIP 附件，不覆盖同名文件。没有往来单位时不生成输出。

```powershell
LemonWorkToolCli.exe packages convert-counterparties --input AccountSet.json --output-dir converted
```

### `packages target`

核对后台工作助手此环境的实际专业版导账地址。

`packages target --http-env Pro|Dev2 [--timeout-ms MS]`

- `--http-env` 必填，须与工作助手当前环境一致。
- `--timeout-ms` 单次查询默认等待 35000 毫秒。

```powershell
.\LemonWorkToolCli.exe packages target --http-env Dev2
```

### `packages importing`

查询本次请求命中的导账服务实例，返回正在处理的账套数 count 和任务标识列表 importIds。

`packages importing --http-env Pro|Dev2 [--importer ADDRESS] [--timeout-ms MS]`

- `--http-env` 必填，须与工作助手当前环境一致。
- `--importer` 工作助手当前环境下可选的专业版导账服务完整地址，默认使用该环境的主地址。
- `--timeout-ms` 单次查询默认等待 35000 毫秒。

```powershell
.\LemonWorkToolCli.exe packages importing --http-env Dev2
```

### `packages inspect`

离线核验账套 ZIP、附件归属、原件及摘要。不登录、不上传，complete 表示是否齐全。

`packages inspect --http-env Pro|Dev2 --input FILE [--attachment-root DIR] [--timeout-ms MS]`

- `--attachment-root` AttachmentMigration 根目录，省略时在 ZIP 同级或上一级查找。
- `--http-env` 计划使用的环境，仅作标记。
- `--input` 本地财务 ZIP。
- `--timeout-ms` 默认 310000 毫秒。

```powershell
.\LemonWorkToolCli.exe packages inspect --http-env Dev2 --input 'D:\ImportPackages\账套.zip' --attachment-root 'D:\AttachmentMigration'
```

### `packages upload`

用后台工作助手的当前登录会话提交专业版账套 ZIP，返回导入任务 ID。

`packages upload --http-env Pro|Dev2 --input FILE [--attachment-root DIR] [--allow-partial-attachments] [--expected-importer ADDRESS] [--timeout-ms MS] [--as-name NAME] [--as-id ID] [--zip-file-name NAME] [--edition professional]`

- `--allow-partial-attachments` 明确允许只上传有原件的部分，须同时指定附件根目录。
- `--as-id` 账套标识，用于业务日志。
- `--as-name` 账套名称，默认 ZIP 文件名。
- `--attachment-root` 同时上传附件，指定 AttachmentMigration 根目录。
- `--edition` 可省略，支持 pro 或 professional。
- `--expected-importer` packages target 返回的完整地址。实际地址变化时拒绝上传。
- `--http-env` 必填。Pro 为正式环境，Dev2 为测试环境，须与工具当前登录环境一致。
- `--input` 要上传的本地 ZIP 文件。
- `--timeout-ms` CLI 等待受理响应的上限，默认 310000 毫秒。
- `--zip-file-name` 上传表单中的文件名，不含 .zip，默认取文件名。

```powershell
.\LemonWorkToolCli.exe packages upload --http-env Dev2 --input 'D:\input\账套.zip'
.\LemonWorkToolCli.exe packages upload --http-env Pro --input 'D:\input\账套.zip'
```

### `packages status`

通过提交时的导账地址查询指定任务，返回实际业务结果。

`packages status --http-env Pro|Dev2 --import-id ID [--wait] [--timeout-ms MS]`

- `--http-env` 必填。须与工作助手及导入任务的环境一致。
- `--import-id` 上传返回的导入任务 ID。
- `--timeout-ms` 单次查询默认 35000 毫秒。带 --wait 时默认共等待 300000 毫秒。
- `--wait` 轮询到结果返回，间隔 3 秒。

```powershell
.\LemonWorkToolCli.exe packages status --http-env Dev2 --import-id '任务ID' --wait
```

### `bak recover`

用工作台读取备份、选择本机实例和新库名、提交恢复并等待核验。不会覆盖同名数据库。

`bak recover --input FILE|DIR [--platform PLATFORM] [--instance INSTANCE] [--set N] [--database NAME] [--staging-dir DIR] [--preview] [--timeout-ms MS]`

- `--database` 指定新库名。默认用平台推荐名，通用 BAK 使用源库名。多年度包改名单独指定 --set。
- `--input` 备份文件或对应平台支持的目录。T3/T6 可选 UFDATA.BA_、原生备份、清单或所在目录。
- `--instance` 仅限本机。自动匹配兼容实例，优先默认实例。指定后只使用该实例。
- `--platform` 与 bak inspect 相同。通用 BAK 默认 bak，用友 T3/T6 选 t3，用友 U8 选 u8。
- `--preview` 只读取清单和目标建议，不提交恢复。
- `--set` 指定清单行号。默认选择唯一可恢复项，T3/T6 同一账套跨年度包默认整包恢复。
- `--staging-dir` 本地 SQL Server 可读的暂存目录，省略沿用工作台配置。
- `--timeout-ms` 读取、提交和等待的总预算，默认 600000 毫秒。

```powershell
.\LemonWorkToolCli.exe bak recover --platform t3 --input 'D:\Backup\UFDATA.BA_'
.\LemonWorkToolCli.exe bak recover --platform u8 --input 'D:\Backup\U8' --preview
.\LemonWorkToolCli.exe bak recover --platform aisino-a6 --input 'D:\Backup\A6.dat'
.\LemonWorkToolCli.exe bak recover --input 'D:\Backup\test.bak' --database Test_Restored
```

### `db clear`

默认仅预览所有本机 SQL Server 实例的非系统数据库和快照。确认后永久删除清单内数据库，断开连接并回滚未提交事务。不含远程 211。

`db clear [--confirm TOKEN] [--timeout-ms MS]`

- `--confirm` 用户确认预览范围后传入 data.confirm，五分钟内仅可使用一次。清单变化时拒绝执行。
- `--timeout-ms` 等待上限，默认 600000 毫秒。超时后先查询任务，勿重复提交。

```powershell
.\LemonWorkToolCli.exe db clear --pretty
```

### `db status`

查询当前工作台最近一次本地清库结果和各实例剩余数据库。

`db status [--job-id ID] [--timeout-ms MS]`

- `--job-id` 限定查询最近任务编号，编号不一致时报错。
- `--timeout-ms` 单次查询上限，默认 5000 毫秒。

```powershell
.\LemonWorkToolCli.exe db status
```

### `bak inspect`

通过后台工作助手读取指定恢复链路的备份清单。

`bak inspect --input FILE|DIR [--platform PLATFORM] [--instance INSTANCE] [--staging-dir DIR] [--timeout-ms MS]`

- `--input` 与所选平台匹配的备份文件或目录。通用 BAK 在目录内递归查找 .bak。
- `--instance` 平台恢复自动匹配兼容的本机实例，也可指定。通用 BAK 按备份集推荐实例，在 restore 指定。
- `--platform` bak（默认）、t3（用友 T3/T6，别名 t6）、u8、tplus、kis-pro、inspur、xinzhongda、aisino-a6（航天信息 A6 DAT / BAK，别名 a6，本机恢复）、qiyou3e（企友 3E ZIP / BAK，本机恢复）、jinsui（航天金穗财税通 .001/.temp，数据重建）、suda-3000（自动识别并登记）、suda-5000（5000 恢复并登记）、suda-3000-pro、suda-3000-std、suda-v3-industrial、suda-v3、suda-v5、suda-v7、suda-5000-pro、suda-7000。
- `--staging-dir` SQL Server 服务可读取的暂存目录，默认沿用工作助手配置。
- `--timeout-ms` 等待清单的上限，默认 310000 毫秒。

```powershell
.\LemonWorkToolCli.exe bak inspect --input 'D:\Backup\accounting.bak'
.\LemonWorkToolCli.exe bak inspect --platform t3 --input 'D:\Backup\UFData.BA_'
```

### `bak restore`

将选定的备份恢复为本机 SQL Server 新库，平台链路同时核对可选账套。

`bak restore --catalog-id ID --set N --instance INSTANCE --database NAME [--wait] [--timeout-ms MS]`

- `--catalog-id` bak inspect 返回的 catalogId。
- `--database` 要新建的目标数据库名称。
- `--instance` 清单中的本机 SQL 实例，例如 . 或 .\SQLEXPRESS。平台恢复须与读取实例一致。
- `--set` 清单中的 set 编号，从 1 开始。
- `--timeout-ms` 受理等待默认 5000 毫秒，带 --wait 时总等待默认 310000 毫秒。
- `--wait` 等待恢复结果，省略时返回任务 ID。

```powershell
.\LemonWorkToolCli.exe bak restore --catalog-id $catalog.data.catalogId --set 2 --instance '.' --database 'Accounting_Restored' --wait
```

### `bak status`

读取当前工作助手保留的 BAK 恢复任务状态。

`bak status [--job-id ID] [--timeout-ms MS]`

- `--job-id` bak restore 返回的 jobId，省略时查最近任务。
- `--timeout-ms` 单次查询默认等待 5000 毫秒。

```powershell
.\LemonWorkToolCli.exe bak status --job-id $restore.data.jobId
```

### `bak runheng`

离线恢复润衡单账套 ACD，原样保留凭证状态，生成导账用 rhsj/Rhzw01.db。

`bak runheng --input FILE --output-dir DIR`

- `--input` ZW 加两位编号开头的 .acd 文件。
- `--output-dir` 在该目录下新建“备份文件名_RunHeng”子目录，拒绝覆盖。

```powershell
.\LemonWorkToolCli.exe bak runheng --input 'D:\input\ZW01.acd' --output-dir 'D:\output'
```

### `access lixin`

将利信单账套 LBK 转为导账用 LexsenMain.mdb 和 LX编号.mdb。emptyTables 列出为查询补建的空表。

`access lixin --input FILE --output-dir DIR`

- `--input` 利信 .LBK 文件（zlx 版本 1）。
- `--output-dir` 在该目录下新建“备份文件名_MDB”子目录，拒绝覆盖。

```powershell
.\LemonWorkToolCli.exe access lixin --input 'D:\input\sample.LBK' --output-dir 'D:\output'
```

### `access convert`

批量转换 AIS、AIY、MDB，在输出目录生成 Access 2002–2003 格式文件。

`access convert --input PATH [--input PATH ...] --output-dir DIR [--mode MODE] [--no-recursive] [--password-stdin]`

- `--input` 输入文件或目录，可重复。目录默认递归扫描。
- `--mode` recovery 为默认数据恢复模式，access2003 使用旧版 Access 转换。
- `--no-recursive` 目录只扫描当前层。
- `--output-dir` 输出目录，缺失时自动创建。
- `--password-stdin` 仅 access2003 模式，从标准输入读取一行 UTF-8 密码。

```powershell
.\LemonWorkToolCli.exe access convert --input 'D:\input\sample.mdb' --output-dir 'D:\output'
.\LemonWorkToolCli.exe access convert --input 'D:\input\batch' --output-dir 'D:\output' --no-recursive
```

### `attachments find`

按账套搜索当前账号历史，指定 --root 时仅查本机 ImportResults。

`attachments find --http-env Pro|Dev2 [--product acc|aa|pro|proaa] [--match TEXT] [--root DIR]`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--match` 账套名称片段、编号或导入 ID。
- `--product` 默认自动定位，历史查询默认 pro。
- `--root` 包含 ImportResults 的本地部署目录。

```powershell
.\LemonWorkToolCli.exe attachments find --http-env Dev2 --match 示例
```

### `attachments detect`

校验导入 ID 并定位产品、任务和目标账套。

`attachments detect --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--product` 默认自动定位，历史查询默认 pro。

```powershell
.\LemonWorkToolCli.exe attachments detect --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001
```

### `attachments inspect`

查询清单、缺件、可补传数量及本机请求记录。

`attachments inspect --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--product` 默认自动定位，历史查询默认 pro。

```powershell
.\LemonWorkToolCli.exe attachments inspect --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001
```

### `attachments documents`

列出可关联单据，可用 --query 指定业务条件 JSON 文件。

`attachments documents --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID [--query FILE]`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--product` 默认自动定位，历史查询默认 pro。
- `--query` 单据条件 JSON。

```powershell
.\LemonWorkToolCli.exe attachments documents --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001
```

### `attachments export`

导出原附件清单至新文件，不覆盖已有文件。

`attachments export --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID --output FILE`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--output` 新建的 JSON 清单文件。
- `--product` 默认自动定位，历史查询默认 pro。

```powershell
.\LemonWorkToolCli.exe attachments export --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001 --output manifest.json
```

### `attachments preview`

只比较补传计划，返回变更和确认指纹 review，不上传文件。

`attachments preview --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID --plan FILE`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--plan` 本机补传计划 JSON 文件。
- `--product` 默认自动定位，历史查询默认 pro。

```powershell
.\LemonWorkToolCli.exe attachments preview --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001 --plan retry.json
```

### `attachments apply`

再次比对后执行补传。超时先查原请求，禁止盲目重试。

`attachments apply --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID --plan FILE --review HASH`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--plan` 本机补传计划 JSON 文件。
- `--product` 默认自动定位，历史查询默认 pro。
- `--review` 本次 preview 返回的 review。

```powershell
.\LemonWorkToolCli.exe attachments apply --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001 --plan retry.json --review $preview.data.review
```

### `attachments status`

核对提交、入档及剩余缺件，以 confirmed 为准。

`attachments status --http-env Pro|Dev2 [--product acc|aa|pro|proaa] --import-id ID --request-id ID`

- `--http-env` 必填，必须与当前工作台环境一致。
- `--import-id` 原导入记录的 GUID。
- `--product` 默认自动定位，历史查询默认 pro。
- `--request-id` 补传请求 GUID，与 CLI 日志编号不同。

```powershell
.\LemonWorkToolCli.exe attachments status --http-env Dev2 --import-id 00000000-0000-0000-0000-000000000001 --request-id 00000000-0000-0000-0000-000000000002
```

<!-- END CLI REFERENCE -->

## AI 调用云端账套和科目余额表

使用同一 Windows 用户启动新版工作助手并登录，窗口可以缩到托盘。`cloud` 和 `balances` 通过用户专属命名管道传递 JSON、文件路径和结果，文件由工作台直接读写。省略 `--http-env` 时跟随当前工作台，显式传入时检查是否匹配。无需读取 Cookie 或另存 CLI 会话。旧的 `accountsets` 命令仍使用独立 CLI 会话。

| 用户说法 | AI 调用 |
| --- | --- |
| 备份所有账套的数据包 | `cloud backup --all`，逐项报告输出路径和字节数 |
| 备份刚导入的账套 | `cloud backup --last-import` |
| 删除所有账套 | `cloud delete --all`，预览工作台清单内所有账套，可跨套餐 |
| 删除刚刚导进去的账套 | `cloud delete --last-import`，预览最近导入的单个账套 |
| 上传科目余额表 | 先看 `balances catalog`，按软件要求准备附件，再调用 `balances upload` 和 `balances status` |

删除预览不修改账套。向用户展示环境、账号、套餐、数量和账套名称，核对删除范围后调用 `cloud delete --confirm <data.confirm>`。确认码五分钟内有效，只能使用一次，重新预览会替换旧码。执行时重新获取清单，目标有变化则停止。实际操作是移入回收站。批量操作可能部分成功，遇到 `PARTIAL_FAILED` 或 `BACKUP_FAILED` 要查看 `error.details.items`，不要整批重试。

`--last-import` 使用当前环境、账号、套餐下最近一小时提交的最新任务，支持专业版 ZIP 和新版工具记录的科目余额表任务。工具重新查询任务结果，通过服务端返回的账套标识匹配。最新任务未完成、失败、时间并列或账套无法唯一定位时停止，不回退到上一笔成功任务，不按名称猜测。已知本次对话的任务编号时，核对预览的 `data.selection.importId`。

余额表上传会新建账套。下面的示例使用通用模板，来源软件和必传附件以当前 `balances catalog` 为准。文件参数中的相对路径以 JSON 所在目录为基准，标准输入以当前目录为基准。

```json
{
  "software": 99999,
  "accountName": "示例公司",
  "startMonth": "2026-01",
  "accountingStandard": 1,
  "taxType": 2,
  "importZero": false,
  "files": { "trialbalance": "科目余额表.xlsx" }
}
```

`accountingStandard` 取值 1 小企业、2 企业、3 民间非营利、4 农民专业合作社、5 农民专业合作社（2023）、6 工会、7 农村集体经济组织、9 民间非营利（2026）。`taxType` 取值 1 小规模、2 一般纳税人。只传实际需要的 `trialbalance`、`subject`、`voucher`。支持辅助附件时，可用辅助类别名称作为额外键。

```powershell
$job = .\LemonWorkToolCli.exe balances upload --input balance.json | ConvertFrom-Json
if ($job.ok) {
    .\LemonWorkToolCli.exe balances status --import-id $job.data.importId --wait
}
```

`accepted` 表示已受理，`running` 表示处理中。终态为 `succeeded`、`partial` 或 `failed`，应检查 `data.status`、`error`、`warnings` 和 `appAsId`。查询超时可用原任务编号再查。遇到 `UPLOAD_STATE_UNKNOWN` 或 `OPERATION_STATE_UNKNOWN`，先核对工作台记录、账套清单或目标目录，避免重复提交。

## 柠檬云 Cookie

`auth cookie` 默认读取 CLI 自己保存的会话。后台技能要使用工作台当前登录态时，显式传 `--source desktop`。同一个 Windows 用户需打开新版工具并登录到工作台，随后可以将工具缩到托盘。每次命令从当前会话取值，工作台续期后下一次调用会读到新值。

```powershell
# 在后台测试中先核对目标环境，避免误用正式会话。
$reply = .\LemonWorkToolCli.exe auth cookie --source desktop --http-env Dev2 --reveal | ConvertFrom-Json
if (-not $reply.ok) { throw $reply.error.message }
$cookie = $reply.data.ningmengCookie
```

`--http-env Dev2` 校验测试环境，改为 `Pro` 校验正式环境。省略时返回值仍包含实际 `data.environment`，调用方可核对。默认结果脱敏，`--reveal` 只在本次 stdout 的 JSON 内返回完整值。自动化将命令输出直接解析并在本进程中使用，避免回显 JSON 或将完整值写入日志。

工具未启动或停在登录界面时，工作台通道尚未就绪，CLI 返回 `TOOL_NOT_RUNNING`。通道已就绪而当前会话取不到 Cookie 时返回 `AUTH_REQUIRED`。环境切换中返回 `BUSY`，指定环境与实际不符返回 `ENVIRONMENT_MISMATCH`。

同一 Windows 用户同时运行多个工作台时，CLI 连接最先取得 Auth 通道的实例。`--http-env` 校验该实例的环境。需要改用另一实例时，退出当前提供通道的工作台，再重新启动并登录目标工作台，由它注册通道。

## 问题资料下载

工作台 → 查询与会话 → 问题资料下载。首次填写遥测 HTTPS 地址、管理台账号和密码，点击「验证并保存」。登录成功后使用当前 Windows 用户的 DPAPI 加密保存至 `%LOCALAPPDATA%\LemonCloud\LemonWorkTool\diagnostics-v1.dat`。会话失效时以原配置重新登录一次，密码或地址更改后需更新配置。「清除本地配置」只移除本机保存的信息。此配置独立于工作台正式、测试环境切换，请核对页面中的遥测地址。

窗口可缩到托盘。按编号前请在「在线读写」扫码登录个人企微文档账号并确认能打开「导账问题处理2026」视图。桌面和 CLI 均复用工作台保存的个人会话。CLI 对按编号取资料的请求自动加上 `personalOnly=true`，旧工作台会拒绝。请同步更新工作台，保留该参数。未登录或权限不足时请重新扫码或检查视图和单元格权限。按完整手动包名、导账任务号下载 ZIP 只需遥测配置。

- 在桌面端选择「按包名、问题编号或任务号下载」→「问题编号」→「单独下载附件…」。列表按列名、名称、大小和可续传进度展示，取消选择不会下载。原「下载资料」按钮仍按原流程取全部资料。
- `issue` 传 `listAttachments:true` 只读列表，返回 `data.attachments[]` 的 `field`、`index`、`name`、`image`、`attachmentId` 和已知的 `bytes`。传一项的 `attachmentId` 只下该项，检查 `data.complete`、`files` 和 `attachmentErrors`。失败明细和已保存文件均带标识，可据此单独重试。标识由工单和附件信息计算，不要用序号或文件名代替。返回 `attachment_changed` 时需重新列出附件。两个参数互斥，CLI 自动设置 `attachmentsOnly:true`，直接调用管道时须显式传入该值。两种模式都不查反馈包。
- 大于 8 MiB 的企微文档附件自动尝试分段下载。重新下载同一项时，从最近一个已校验完整段继续，列表或失败项中的 `resumeBytes` 表示已保存的字节数。断点位于 `Diagnostics\partial-v1`，成功后清除，满 7 天未更新的断点在下次大文件下载时清理。每一段均校验返回范围及长度，重试会核对本地 SHA-256、相邻段重叠内容和强 ETag（如有）。不支持分段或内容发生变化时改为整份重新下载。未校验通过的文件不会出现在 `files` 中。小文件和公开截图不保存跨次断点。
- `issue` 原有下载方式无需增加参数。截图支持 PNG、JPEG、GIF、WebP 和 BMP。截图和公开图片链接仅访问 `wdcdn.qpic.cn`，不携带登录信息。工单中的 `*ss*` 附件由读表所用的独立 WebView2 窗口请求 `doc.weixin.qq.com/webdisk/download`，允许跳转到 `shfront.wxwork.qq.com/downloadobject`（核对文件标识和文件名），或由文档接口跳转到同域 `/diskagent/download`（核对 `scene=web`、单个有效格式的 `agent_code` 及响应附件名）。不接受中转地址作为下载入口。受支持的文件直链也走原生下载。浏览器按域管理会话，无需提供 Cookie、下载地址或目标路径。
- 每个文件最多 1 GiB。企微附件、公开图片及排查包单次下载最长 60 分钟，连续 10 分钟未收到新数据会提前中止。下载到独立临时目录，核对字节数、内容类型和 ZIP 文件头后才发布。支持四方等软件导出的 Excel HTML 格式 `.xls`，核验 Excel 工作簿标记、表格结构和结束标签，普通 HTML 登录页和错误页仍会被拒绝。部分失败时保留其他成功文件，按 `attachmentErrors[].field`、`index` 对照缺失项。原有 `code`、`message` 继续保留。浏览器错误可带 `stage`（`document` 文档接口或 `download` 下载节点），收到响应时可带 `httpStatus` 及数字型 `businessCode`，例如 HTTP 400、`-5103009`。这些值用于定位失败步骤，不能单凭该业务码断定登录失效。
- 若返回 `browser_unavailable`，请检查工作台机器的 WebView2 Runtime。遇到 `access_denied` 时先核对本人对源附件的访问权限。不要向其他主机手动转发登录信息。

```powershell
'{"action":"status"}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"list"}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"list","date":"2026-12-16","mobile":"8000"}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"batch","date":"2026-12-16","packageIds":["替换为查询结果中的packageId"]}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"issue","number":"3900","attachmentsOnly":true}' | .\LemonWorkToolCli.exe diagnostics data --input -
$list = '{"action":"issue","number":"3900","listAttachments":true}' | .\LemonWorkToolCli.exe diagnostics data --input - | ConvertFrom-Json
$list.data.attachments | Format-Table index,field,name,bytes,resumeBytes
# 核对列表后输入所需序号，示例只在唯一匹配时下载。
$index = Read-Host '选择附件序号'
$item = @($list.data.attachments | Where-Object { "$($_.index)" -ceq $index })
if ($list.ok -and $item.Count -eq 1) {
    @{action='issue';number='3900';attachmentId=$item[0].attachmentId} | ConvertTo-Json -Compress | .\LemonWorkToolCli.exe diagnostics data --input -
}
'{"action":"manual","fileName":"13800000000_导账排查文件_20261214153010.zip"}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"manual","number":"3900"}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"download","importId":"替换为导账任务号"}' | .\LemonWorkToolCli.exe diagnostics data --input -
```

直接连接当前用户命名管道 `\\.\pipe\LemonWorkTool.Diagnostics.v1.<Windows SID>` 时，在上述请求中加 `"protocolVersion":1`。每次连接发一行 UTF-8 JSON，含换行最多 8192 字节。每个连接独立等待自己的结果。不同连接和桌面操作合计最多同时处理 4 个任务，工作台对整次请求最多等待 6 小时，CLI 额外预留 10 秒接收响应。超时后先核对工作台中已下载的文件，避免重复下载。请求不接受网址、输出路径或登录凭据。

- `status` 不占任务名额，不联网验证。返回 `configured`、`configuring`、`maxConcurrent` 和 `tasks`。每个进行中的任务包含本次工作台内的序号 `taskId`、动作 `action`、阶段和进度 `progress`、已用秒数 `elapsedSeconds`。涉及工单时显示问题编号。进度不含手机号、文件名、链接或登录信息。
- 不同工单、同一工单的不同单项附件、不同反馈包可以并行处理。整单下载与同一工单的单项下载互斥，列附件可与下载同时进行。同一个请求中的多份文件仍按顺序处理。重复下载、批次中有重叠的包、名额已满或正在保存遥测配置时返回 `busy`，该请求未入队。桌面按日期查询可独立进行。所有任务和查询结束后才可修改遥测配置。
- 可在不同终端分别执行下列命令。前两个任务各自返回原有格式的结果，第三个命令查看当前进度。

```powershell
'{"action":"issue","number":"3900","attachmentsOnly":true}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"issue","number":"3901","attachmentsOnly":true}' | .\LemonWorkToolCli.exe diagnostics data --input -
'{"action":"status"}' | .\LemonWorkToolCli.exe diagnostics data --input -
```

- `list` 的 `date` 采用北京时间 YYYY-MM-DD，省略时查今天。`mobile` 可选，按连续 1 至 11 位数字筛选。返回 `date` 和 `items`，每项含 `packageId`、`time`（北京时间）、`mobile`、`source`（manual、automatic、online）、`bytes`。在线包无手机号。返回值含个人信息，勿记录或公开完整号码。
- `batch` 传查询返回的 `date` 和 1 至 100 个不重复的 `packageIds`，省略日期时取今天。按顺序下载到本次独立目录，文件名含序号和标识前缀。检查 `complete`、`folder`、`files`、`errors`，成功和失败项都含 `packageId`。单包上限 1 GiB。只重试失败项，文件已变更时重新查询。
- `issue` 在「导账问题处理2026」指定视图内按问题编号精确定位唯一可读记录。返回 `recordId`、`fields`、`folder`、`files`、`attachmentErrors`、`feedback` 和 `complete`。隐藏账号密码备注及用户昵称/手机号列。文件、截图、图片补充说明和处理完成数据包分别保留来源列名。支持 gzip 传输的 TXT 日志，按浏览器解码后的文件大小核对工单记录。工单查询成功时仍可能缺少资料，必须检查 `complete` 和各项错误。
- Skill 先用 `issue` 加 `attachmentsOnly:true` 读取企微资料，此时 `feedback.code=deferred`、`complete=false`。由 AI 查看截图中的完整手动包名，按 `manual` + `fileName` 精确下载。只接受 `11位手机号_导账排查文件_14位北京时间.zip`。多份不同包名先问用户。按包名下载不受 24 小时限制。命令示例为虚构值，实际调用通过标准输入传 JSON，不把反馈信息写入命令行。
- 看不清包名时使用 `manual` + `number`，查唯一手机号在登记前 24 小时的手动反馈。可补充已确认的 `mobile`。候选以 OSS 实际上传时间为准，唯一时下载，返回 `source=manual`、`path` 和 `bytes`。多份返回 `code=ambiguous_match` 和 `candidates`，向用户展示北京时间与大小，确认后在原请求中加所选 `packageId`。无匹配返回 `no_match`，不会自动改下自动反馈包。下载后核对包内的原软件、时间及账套。
- 直接调用 `issue` 省略 `attachmentsOnly` 时，同时按手机号和登记时间查询手动包，结果放在 `feedback`。桌面页面可直接粘贴完整手动反馈包名，也可以按问题编号查询。在桌面页面中图片由操作者阅读。
- `download` 传 `importId` 或成对的 `producerId`、`attemptId`。沿用遥测管理台 `feedback/latest` 选择最近可下载的自动反馈包，返回 `path`、`bytes`、`eventId` 和 `scope`。服务端可能允许下载资料不完整的包，需检查包内实际记录。

资料保存在 `%LOCALAPPDATA%\LemonCloud\LemonWorkTool\Diagnostics` 下的独立子目录，不自动解压。附件可能包含客户数据，排查完成后按需清理。配套 skill 位于 `Tools/skills/diagnose-import-issue`，示例为 `$diagnose-import-issue 3900`。仅定位，不回写表格或修改业务代码。

## 企业微信数据接口

用 `wecom data --input request.json` 读取 UTF-8 文件，或用 `wecom data --input -` 从标准输入传入同样的 JSON。结果是标准输出中的 JSON。链接可以直接传入。

- 企业微信正文链接 `https://doc.weixin.qq.com/doc/…` 使用 `read` 读取 Markdown 或纯文本，使用 `append` 在文末追加纯文本。工作助手退出后也能调用。首次使用需单独配置企业微信官方 CLI 的授权。详见[正文请求示例和授权配置](wecom-document-reader.md#通过-cli-读写正文文档)。
- 智能表格使用原企业微信网页会话。先用 `schema` 了解字段，用 `read` 获取记录 ID，再用已知 ID 提交 `write`。详见[智能表格请求示例](wecom-document-reader.md#ai-按记录和字段读写智能表格)。

## 企业微信调用流程

1. 用 `wecom status` 查看运行方式。`data.mode=desktop` 表示工作台的 Windows 本机命名管道可用，`data.mode=standalone` 表示 CLI 将按需启动读取组件。`data.running` 表示桌面接口是否在线。`savedSession` 只表示本机有会话文件，授权有效性以联网读取为准。状态查询无需启动 WebView2。
2. 用 `wecom documents list` 查表格清单。将 `data.documents[].id` 传给 `wecom read --document`。桌面工具退出后，CLI 优先读取自己的 EXE 同目录下的 `WecomDocuments.json`，缺失时使用同一个 Windows 用户目录，再回退到内置进度表。GUI 和 CLI 放在同一目录时会共享其中的清单。省略 ID 或用 `project-progress` 时，继续读取固定运营支持组项目进度表。
3. 用 `wecom read` 获取最新数据。工作台在线时复用本机管道，退出后在 CLI 进程内启动隐藏的 WebView2 读取组件，复用当前 Windows 用户的浏览器配置和 DPAPI 加密授权，命令完成后释放组件。读取仍通过企业微信官网并需要网络。
4. 调用 `wecom read` 后检查 `data.complete`、`data.cancelled` 和各工作表的 `loaded`、`error`。成功返回 `sheets`、实际 `documentId` 和 `fetchedAt`。日期范围模式返回 `fromDate`。清单标记为 `latest-date` 的文档按页签名称日期只读取一页，返回 `sheetSelection` 和该页的 `sheets[0].date`。每次重新联网读取，没有匹配的工作表时 `sheets` 为空数组。清单损坏时，列表、按 ID 和手动链接入口都会返回 `CATALOG_ERROR`。原固定进度表入口可用内置绑定继续读取。

手动访问支持 `wecom read --url` 和 `wecom read --url-stdin`。把完整分享链接作为参数，或通过标准输入提供。用链接中的文档 ID 查找已有配置，新文档会返回 `sheetSelection=all` 并按原顺序读取全部页签。手动读取只获取数据，保存到列表由桌面操作完成。`--from-date` 用于文档本身的日期范围策略。

普通表格里的文本型公式与桌面显示一致。`sheets[].cells[].text` 返回企业微信已经计算的文本，`isFormula: true` 表示该值来自公式。遇到未支持的类型时，`sheets[].error` 会指出相关单元格的位置。

```powershell
$link = Read-Host '粘贴完整企业微信表格链接'
$link | .\LemonWorkToolCli.exe wecom read --url-stdin
```

预置清单中的站会总结表使用 `latest-date`。用下列命令按页签名称读取日期最大的一页。

```powershell
.\LemonWorkToolCli.exe wecom read --document e3_ARwAqwY-AAkCNsNndJmHGR5K578aV
```

记账系统项目进度表使用 `from-date-in-name` 策略。从页签名称中提取日期，读取今天及之后的所有匹配页签。例如 `记账-11-26（上线）` 按 11 月 26 日处理。结果同时返回 `data.sheetSelection`、`data.fromDate` 和 `sheets[].date`。传入 `--from-date` 可指定今天或更晚的起始日。

```powershell
.\LemonWorkToolCli.exe wecom read --document e3_AKcA1gZhAA0CNHYIuso0NR2O0Y8CZ
```

独立模式返回 `LOGIN_REQUIRED` 时，在交互式 Windows 用户会话中运行 `error.details.loginCommand` 指定的 `wecom login` 命令。手动链接使用原链接作为参数或标准输入。扫码授权通过并加密保存后返回 `data.saved=true`，随后可重试读取。工作台在线时可直接在桌面工具扫码。独立读取需要 Windows 图形会话和 WebView2 Runtime，首次授权或授权失效时由账号本人扫码。

`--timeout-ms` 范围为 1 至 600000。桌面端单次读取最多等待五分钟，调用方提前超时后，已有任务可能仍在运行。原 PowerShell 脚本的参数、固定表格、结果格式和退出码继续兼容。脚本和新版 CLI 放在同一目录时，也能在桌面工具退出后读取。详见 [企业微信文档读取说明](wecom-document-reader.md)。

## Access 调用流程

CLI 可单独运行。默认恢复模式由同目录的 `LemonJetRecovery.exe` 处理 Jet3，Jet4 直接复制。Jet3 恢复需要 Windows 的 32 位 Jet/DAO 3.6。旧版转换需要 Access 2003，本机未安装时会给出逐文件错误。

转换保留源文件。同名结果使用编号后缀。目录批量处理时，建议使用独立的输出目录，便于下次扫描只包含输入。全部成功时从 `data.items` 读取逐文件结果。每个结果包含 `input`、`output`、`ok`、`copied`、`recovered`、`recoveredTables`、`recoveredRows`、`report`、`warnings` 和 `error`。混合输入中的空目录或空路径会单独记录为失败，有效输入继续处理。有失败时从 `error.details.items` 读取原结构，已成功的文件可以继续使用。Jet3 恢复结果用于查询和导账，支持范围见 [Access 验证说明](../Tests/README-Access2003Conversion.md)。

旧版转换可以从标准输入读取密码。省略密码或输入空行时，沿用 GUI 的默认密码策略。下面的 PowerShell 7 示例使用遮挡输入。

```powershell
(Read-Host '账套密码' -MaskInput) | .\LemonWorkToolCli.exe access convert --input 'D:\input\sample.ais' --output-dir 'D:\output' --mode access2003 --password-stdin
```

## 已导入账套的附件补传

进入工作台的「云端账套 → 附件补传」，也可从「上传专业版账套」选中一条导入记录后点击「附件补传」，顶栏返回键回到进入前的页面。需要工作助手已登录并具有内部补传权限，可以最小化到托盘。沿用附件组件的 .NET 8 x64 运行时。Pro 是正式环境，Dev2 是测试环境。该功能只维护已有导入任务的附件，不上传财务 ZIP。

### 定位和预览

```powershell
$cli = '.\LemonWorkToolCli.exe'
& $cli attachments find --http-env Dev2 --match '账套名称片段'
& $cli attachments find --http-env Dev2 --root 'D:\导账工具\deploy' --match '账套名称片段'
$id = '00000000-0000-4000-8000-000000000001'  # 替换为原 ImportID
& $cli attachments detect --http-env Dev2 --import-id $id
& $cli attachments inspect --http-env Dev2 --import-id $id
& $cli attachments export --http-env Dev2 --import-id $id --output .\manifest.json
& $cli attachments documents --http-env Dev2 --import-id $id --query .\voucher.json
$preview = & $cli attachments preview --http-env Dev2 --import-id $id --plan .\retry.json | ConvertFrom-Json
$preview.data | ConvertTo-Json -Depth 12
```

- 直接使用原 ImportID 可以跨电脑定位。在线 find 只查当前账号指定产品的历史，默认 pro，最多 100 页，每页 100 条。指定 root 时只读该目录的 ImportResults，不代表已验证环境。记录里的名称或编号仅用于寻找候选，最终核对 detect 返回的 environment、product、importId、taskId、asId。重名或多产品命中时手动指定正确记录和 `--product`。
- inspect 的 Files 为原清单，outstanding 为未完成项。只有 Eligible 为 true 且 Disposition 为 Missing 的原件可按 AttachmentKey 补齐。只想补缺时，可在导出的 JSON 中给选中的 Files 行补充 LocalFile，再将完整文件作为计划。保留原名称、关联和清单版本，不允许覆盖已入档文件。
- documents 省略 query 则列出单据。voucher.json 示例为 `{"type":"Voucher","date":"2024-01-31","group":"记","number":"003"}`。仅唯一匹配可用。支持的 type 有 Voucher、Invoice、Journal、Asset、Salary。side 可选 source 或 target。
- preview 只读原件并请求服务端比对，需联网，不建立补传轮次。GUI 选中外部计划时只使用该计划。计划中相对路径基于 JSON 所在目录，缓存原件相对于缓存根目录。禁止网络路径和目录跳转。

retry.json 示例，删除不需要的条目并替换示例中的编号和路径。env 可用 test 或 prod，目标已知时可附加 asId、taskId、product、importId 或本机导入结果文件 result 作一致性校验。

```json
{
  "env": "test",
  "items": [
    {"path": "原件.pdf", "attachmentKey": "原缺件编号"},
    {"path": "凭证.pdf", "name": "记003.pdf", "voucher": {"date": "2024-01-31", "group": "记", "number": "003"}},
    {"path": "发票.pdf", "invoice": {"number": "00123456"}},
    {"path": "回单.pdf", "journal": {"number": "2-003-20240131-7"}},
    {"path": "资产.pdf", "asset": {"number": "FA001", "period": "2024-01"}},
    {"path": "工资.xlsx", "salary": {"period": "2024-01"}}
  ]
}
```

可单独使用 `{"cache":{"root":"D:/导账工具/AttachmentMigration","keys":["原缺件编号"]}}`，也可与 items 并列。核对 imports/{importId}/manifest.json 的任务、文件名和单据归属。单份原件上限 128 MiB，完整清单最多 10 万件，请求 JSON 上限 32 MiB，单次最多新增 500 件。新增附件的名称和单据可在提交前调整。数字编号建议用字符串保留前导零。发票可加 code、date、direction（Purchase/Sales），资产可加 kind（Fixed/Intangible/Deferred），工资可加 batch、line。日记账可改用 date、receipt 及 kind、account、line。在 documents 查询日记账时使用拆开的字段。

### 提交与查验

**下面的 apply 会实际补传。** 先检查 preview.ok 和 data.changes，逐项核对环境、目标账套、文件路径及单据归属。执行时重新核对 review，文件或目标改变后必须重新预览。

```powershell
if (!$preview.ok -or !$preview.data.review) { throw '缺少有效预览' }
$sent = & $cli attachments apply --http-env Dev2 --import-id $id --plan .\retry.json --review $preview.data.review | ConvertFrom-Json
$rid = if ($sent.ok) { $sent.data.requestId } else { $sent.error.details.requestId }
if ($rid) { & $cli attachments status --http-env Dev2 --import-id $id --request-id $rid }
```

- 顶层 requestId 是 CLI 调用编号。补传使用 data.requestId 或 error.details.requestId。工作台等待上限 600 秒，超时不代表取消，优先用 inspect 的 requests 找回本机最近 50 条请求，再用 status 查询。请勿重复提交。
- ok 代表操作有返回，confirmed 代表同轮结案。保留本机请求记录时可用 verifiedAll 核对所选文件是否均在真实记账模式下入档并关联成功。remaining 在预览阶段为未选数量，入档核验后为当前剩余未完成数量。核对 taskResult 和 items，区分本次结果和账套整体结果。
- 本机命名管道服务名为 `Attachments`，沿用 LocalToolEndpoint 和同一 Windows 用户限制。每个连接传一行 UTF-8 JSON。示例为 `{"protocolVersion":1,"action":"inspect","environment":"Dev2","importId":"00000000-0000-4000-8000-000000000001"}`。action 对应 8 个子命令，使用 product、match、root、importId、requestId、plan、review 同名业务参数。root 和 plan 给绝对路径，query 传 JSON 对象。export 通过管道返回清单，由 CLI 在调用端新建文件。工作台负责认证，禁止在请求中拼接登录信息或自行指定服务器地址。

## 专业版账套与附件

**先离线检查**。桌面端和 CLI 目录需保留随构建生成的 `PackageAttachments.exe`、同名 DLL、deps.json 和 runtimeconfig.json，机器需安装 .NET 8 x64 运行时。检查无需登录，`--http-env` 仅标记计划环境。下面这条命令不会上传。

```powershell
.\LemonWorkToolCli.exe packages inspect --http-env Dev2 --input 'D:\ImportPackages\账套.zip' --attachment-root 'D:\AttachmentMigration'
```

- 指向整个 `AttachmentMigration` 目录。省略检查命令的目录参数时，先查 ZIP 同级，再查父级。压缩包须含启用附件的唯一 AccountSet.json。用原 TaskId 找 imports 清单或 tasks（含 done-）分页。按业务类型与单据 ID 核对归属，读取 accounts 原件、managed-content 和 packages 分批 ZIP。只接受有下载校验记录且大小、SHA-256 一致的文件，允许同任务已验证的同内容副本。
- 返回 `total`、`available`、`missing`、`reused`、`discovery`、`complete`、`missingItems`（前 30 个）和校验指纹。检查命令成功只代表检查完成，自动化应检查 `data.complete`。完整缺失明细可从界面导出。没有原任务 ID 或可靠归属时，拒绝按文件名猜测。
- 在原上传页勾选“同时上传附件”后，选择或拖入 ZIP 仅预检查。确认目录、数量和目标套餐后再点击“开始上传”。缺件或原始采集未完成时默认停止。明确勾选“允许缺件”可上传剩余有效原件，至少需有一份可用，归属冲突不可跳过。

**提交会在目标环境创建账套**。以下命令要求已登录的工作助手，继续使用当前账号和套餐。附件上传仅使用当前环境的专业版主地址，防止财务包与附件跨环境提交。上传命令只有指定 `--attachment-root` 才启用附件。缺件时显式添加 `--allow-partial-attachments` 才允许提交。

```powershell
.\LemonWorkToolCli.exe packages upload --http-env Dev2 --input 'D:\ImportPackages\账套.zip' --attachment-root 'D:\AttachmentMigration' --expected-importer 'https://proimportertest2.ningmengyun.com'
.\LemonWorkToolCli.exe packages status --http-env Dev2 --import-id '实际返回的导入ID' --wait
```

- 使用新的附件任务 ID，原财务包和缓存保持不变。上传返回 `importId`、`taskId`、`summary`、`received`。accepted 仅表示财务受理及附件收件。查询返回 `financialStatus` 和 `attachments`，核对 `AccountingMode=Real`、`ResultConfirmed=true`、`Status=Succeeded` 和完成数量。模拟记账不计为完整成功。
- 上传的整包回执先于单件结果。成员仍为 Pending 时自动轮询原批次，全部 Accepted 后继续。编号或数量不匹配、拒收、未知状态及等待超时均停止。
- 附件预检的 `contentKinds` 按类型统计。原任务已清理时仍读取历史清单和缓存索引的类型，保留动态 Excel 的 `ApiDerivedWorkbook`。类型冲突时停止，所有来源均缺失时按旧格式使用 `Original`。
- 每批回执轮询预算为 180 秒，已发出的网络请求可能延长实际等待。`error.details` 中的 `confirmedBatches` 表示已确认批次数，`batchNumber` 从 1 开始，`waitingBatch` 和 `waitingAttempt` 定位待查批次和尝试，`pendingMembers` 为最近观察到的待确认件数，空值表示未知。续传优先查询该批回执，不重发该批内容。`financePending=true` 表示财务响应未确认，需核对历史，禁止重导。财务明确拒绝时允许修正后用原参数重试。批次上传遇到 5xx 或超时先核查原回执。
- `ATTACHMENT_INCOMPLETE` 时检查 `error.details.importId` 和任务历史。中断后保持同一环境、登录人、套餐、导账地址、ZIP 及附件内容，重试未完成任务会复用原任务 ID 和已确认批次。已完成后再次上传会创建新任务。超时、关轮结果不明或会话失效时先查询原记录，切勿换包重复提交。
- 本机同用户管道 `Packages` 使用现有一行 UTF-8 JSON 协议。检查示例为 `{"protocolVersion":1,"action":"inspect","environment":"Dev2","input":"D:/ImportPackages/账套.zip","attachmentRoot":"D:/AttachmentMigration"}`。提交使用 `action=upload`，可加 `allowPartialAttachments` 布尔值及 `expectedImporter`。查询使用 `action=status` 和 `importId`。通过管道检查时要求桌面登录环境匹配。管道只传路径和结果。

## 专业版账套 ZIP 上传

在同一 Windows 用户下登录新版工作助手并进入工作台。工作台缩到托盘后，CLI 仍可通过本机命名管道使用当前登录会话和选定套餐。上传和查询都显式传入 `--http-env Pro`（正式）或 `--http-env Dev2`（测试）。指定环境和工作台环境不同会返回 `ENVIRONMENT_MISMATCH`，并在 `error.details` 中给出两个环境。

```powershell
$expected = 'https://proimportertest2.ningmengyun.com'
$target = .\LemonWorkToolCli.exe packages target --http-env Dev2 | ConvertFrom-Json
if ($target.ok -and $target.data.importerAddress -ceq $expected) {
    $upload = .\LemonWorkToolCli.exe packages upload --http-env Dev2 --input 'D:\input\账套.zip' --expected-importer $target.data.importerAddress | ConvertFrom-Json
    if ($upload.ok) {
        .\LemonWorkToolCli.exe packages status --http-env Dev2 --import-id $upload.data.importId --wait
    }
}
```

`packages target` 是只读查询，返回 `data.environment` 和 `data.importerAddress`。将已确认的地址与查询结果核对，通过后把返回的原始地址传给 `--expected-importer`。提交时地址变化会返回 `IMPORTER_MISMATCH`。

`packages importing` 对应「云端账套 → 上传专业版账套 → 查询处理中的账套」。每次查询读取本次请求命中的服务实例，返回 `data.importerAddress`、`data.count`、`data.importIds`。实例空闲时数量为 0，列表为空。可以传入页面下拉框中的服务地址，例如 `packages importing --http-env Dev2 --importer http://localhost:55169`。

上传受理返回 `data.status=accepted`、`data.importId`、`data.importerAddress` 和 `data.historySaved`。CLI 查询使用该任务保存的导账地址，并校验环境、账号和套餐。桌面历史列表使用同一范围。历史只保留最近 100 条，旧版未记录归属的任务可在工作助手切换到提交时的环境，选择对应地址并手动输入 ID 查询。

查询成功时 `data.result` 是匹配任务的服务端结果。同步查询的退出码为 0 表示查询成功，业务结果由 `data.status` 判断。

| `data.status` | 含义 |
| --- | --- |
| `running` | 对应任务的结果尚未返回，`finished=false` |
| `succeeded` | 导入成功 |
| `partial` | 导入部分成功，原始错误详情见 `result` |
| `failed` | 导入失败，原因见 `result` |
| `action_required` | 服务端结果提示需要人工处理 |
| `unknown` | 已收到该任务结果，返回字段不足以判定业务成功或失败 |

使用 `--wait` 可等到结果返回。等待超时可用原 `importId` 继续查询。若上传返回 `UPLOAD_STATE_UNKNOWN`，先核对工作助手中的导入记录，再决定是否重传。若受理成功且 `historySaved=false`，同一工作台进程仍可用返回的任务 ID 查询。保持该进程运行并保留任务 ID，直到获取导入结果。

## AI 直接恢复本机数据库

各软件的实例范围、自动匹配和共享目录规则见[恢复备份包模块说明](backup-restore.md)。

`bak recover` 默认自动匹配本机兼容实例，优先默认实例。指定 `--instance` 时只使用该实例。`--staging-dir` 仅对本次调用有效，须能被本机 SQL Server 读取。省略时沿用工作台共享设置，未配置时默认为 `D:\Backup`。

工作台登录后可缩到托盘。用同一 Windows 用户调用 `bak recover`，CLI 通过工作台管道完成读取清单、选择目标、提交和等待核验。无需提供 SQL 密码或手动传递清单 ID。只想检查计划时加 `--preview`，会读取备份和准备暂存文件，不创建目标数据库。

| 备份所属软件 | `--platform` | 处理方式 |
| --- | --- | --- |
| 用友 T3 / T6 | `t3` 或 `t6` | 选 UFDATA.BA_、原生 BAK、清单或所在目录。若外层另有 ZIP，先解包定位实际备份。 |
| 用友 U8 | `u8` | 由主业务库行带上同包业务库及元数据库。 |
| 畅捷通 T+ | `tplus` | 选择带 AdditionalXml.xml 的原始 ZIP。 |
| 金蝶 KIS 专业版 | `kis-pro` | 使用专业版恢复和控制库登记流程。 |
| 浪潮、新中大 | `inspur`、`xinzhongda` | 沿用各自的备份和账套登记规则。 |
| 航天信息 A6 | `aisino-a6` 或 `a6` | 选择本机 `.dat` 或 `.bak`，核对总账启用年月并登记 `acc_sys.dbo.accinfo`。 |
| 航天金穗财税通 | `jinsui` | 从 .001/.temp 重建数据，检查 dataRestoreVerified。 |
| 企友 3E | `qiyou3e` | ZIP 或 BAK，多业务库时按清单选取。 |
| 速达 3000、5000 | `suda-3000`、`suda-5000` | 识别数据库结构并核对登记结果。其他速达版本见 bak inspect。 |
| SQL Server 原生备份 | `bak` | 默认入口，使用源库名或指定的新库名。 |

润衡单账套 ACD 用 `bak runheng --input D:\Backup\ZW01.acd --output-dir D:\Backup\out` 离线恢复。文件名以 ZW 和两位编号开头，成功时 `data.directory` 是导账工具应选择的目录，`data.database` 指向 `rhsj\Rhzw01.db`。`tables` 为 12，`subjects` 是科目数，`balances` 是历年期初行数，`vouchers` 和 `entries` 分别为全部原始凭证和分录数。`statusTwo` 和 `statusZero` 统计主表中两种状态的凭证张数。采集器另按分录状态 2 过滤，恢复时不改变状态。需保留随包的 `RunHeng` 文件夹，命令无需登录或选择 SQL Server 实例。

利信 LBK 转 MDB 使用独立的 `access lixin`。自动匹配时优先检查本机默认实例 `.`，再尝试已发现的命名实例。指定实例时用 `--instance '.\SQL2008R2'` 等本机地址。不会转到远程服务器，不覆盖已有数据库。

同一 T3/T6 账套、不同年度且库名合法时，工作台会在提交前统一检查各年度，按原库名恢复并回读 UFSystem 的账套列表。指定 `--set` 可只恢复其中一个年度。存在多个独立候选时，`BACKUP_SELECTION_REQUIRED` 的 `error.details.entries` 返回清单，按用户所选行再次运行并加 `--set N`。没有推荐库名时传入符合平台规则的 `--database`。默认总等待上限十分钟，受理后超时用 `bak status --job-id ID` 继续核对，避免重复恢复。

### 航天信息 A6

在“恢复备份包 → 航天信息 A6”选择或拖入单个文件，也可运行以下命令。

```powershell
.\LemonWorkToolCli.exe bak recover --platform aisino-a6 --input 'D:\Backup\A6.dat'
```

支持原库名以 `A6` 开头的 SQL Server 单文件完整备份。SQL Server 服务无法直接读取文件时，工具会按共享暂存设置准备副本。`accountName` 取自备份头 `BackupDescription`，为空时使用原库名。指定 `--database` 只更改目标库名。

登记前核对 `CO_SysInit` 中总账的启用年月及科目、凭证表。控制库缺失时创建导账选账所需的最小结构，仅向本工具创建的表新增登记，不改写原厂控制库或冲突记录。导账工具按 `DBNAME` 和 `ACCNAME` 选账，恢复后检查 `accountPickerVerified` 和 `accounts`。此操作不重建 A6 原厂管理系统。

对同名业务库，仅在 SQL Server 恢复历史和数据库标识确认来自同一备份集时核对或补建登记。此时 `items[].databaseRestored` 为 `false`。登记失败时保留已恢复的业务库。

## 一键清空本机非系统数据库

`db clear` 默认只读取所有本机实例的清单。检查 `data.instances` 中的实例、库名、状态和快照，列出 `skipped` 项及原因。SQL Server 系统库、分发库、远程 211 和云端账套不在范围内。业务库、导账控制库、其他应用的用户库和快照都可能在范围内。**执行时会断开连接、回滚未提交事务并永久删除这些数据库。**

用户确认具体范围后，执行 `db clear --confirm <预览返回的确认码>`。确认码在当前工作台五分钟内有效，只能使用一次。重新预览使旧码失效。执行前再次扫描所有实例，清单变化时停止。无法读取的实例在预览中列出并跳过。没有可删库时不返回确认码。

检查 `status`、`deleted` 和 `instances[].items`、`remaining`、`error`。若存在跳过、失败或未能核实的数据库，CLI 返回 `CLEANUP_FAILED`，详情存于 `error.details`。超时或断线后，先用 `db status` 核对当前工作台最近一次清库任务，已知任务号时加 `--job-id`。恢复备份和删除云端账套不会触发本机清库。

## 本机 SQL Server BAK 恢复

进入新版工作助手的工作台后，可以缩到托盘。用同一 Windows 用户运行 CLI，恢复使用 Windows 身份验证和本机 32 位 SQL Server ODBC 驱动。

```powershell
$catalog = .\LemonWorkToolCli.exe bak inspect --input 'D:\Backup\accounting.bak' | ConvertFrom-Json
$catalog.data.entries | Format-Table set, position, database, sourceVersion, restorable, error
$catalog.data.localInstances | Format-Table instance, version

# 将 2、. 和 Accounting_Restored 改为已确认的清单编号、本机实例和新库名。
if ($catalog.ok) {
    .\LemonWorkToolCli.exe bak restore --catalog-id $catalog.data.catalogId --set 2 --instance '.' --database 'Accounting_Restored' --wait
}
```

- `bak inspect` 读取一个文件或目录，返回 `catalogId`、读取实例、发现的本机实例及备份集清单。`set` 是清单中的行编号，`position` 是该备份集在原文件中的位置。多个 BAK 的位置可以相同。不可读的文件也列出并附原因。
- 选择 `restorable=true` 的行，再明确指定 `--instance` 和 `--database`。实例支持 `.` 或 `.\实例名`。恢复前重新核对文件身份、实际 SQL Server 版本、目标库同名和 `VERIFYONLY`。版本不兼容、源文件变更或目标库已存在时失败，既有数据库和源 BAK 受保护。
- `bak restore` 返回 `jobId` 和任务状态。带 `--wait` 时等待终态，成功需满足 `data.status=succeeded`。恢复失败时，退出码为 5，任务和逐库结果在 `error.details`。如果等待超时，可用 `bak status --job-id ID` 继续查询。状态查询的退出码为 0 表示查到了任务，恢复结果以 `status` 为准。
- 清单和任务状态保留在当前工作台内。重新读取清单后使用新的 `catalogId`。工作台保留最近 16 个恢复任务，退出或切换工作台后重新读取清单。CLI 等待超时后已受理的任务继续在工作台执行。

### 按平台恢复并检查账套列表

```powershell
$catalog = .\LemonWorkToolCli.exe bak inspect --platform t3 --input 'D:\Backup\UFData.BA_' | ConvertFrom-Json
if ($catalog.ok) {
    $sets = @($catalog.data.entries | Where-Object restorable)
    if ($sets.Count -eq 1) {
        .\LemonWorkToolCli.exe bak restore --catalog-id $catalog.data.catalogId --set $sets[0].set --instance $catalog.data.readerInstance --database $sets[0].recommendedDatabase --wait
    }
}
```

- `bak inspect --platform` 选择平台入口。平台恢复要求 `restore --instance` 与清单的 `readerInstance` 一致。省略读取实例时优先检查默认实例 `.`，再尝试本机命名实例。通用 BAK 清单提供 `defaultInstance` 和各备份集的 `compatibleInstances`、`recommendedInstance`。`bak recover` 默认采用所选行的推荐目标，手动指定的实例须在该行兼容列表内。
- 平台清单的 `recommendedDatabase` 通常是源库名。用友 T3/T6 共用 `--platform t3`，也接受 `--platform t6`。单年度包缺少名称时使用原账套号和年度（如 `008_2026`），缺少行业性质时留空。T3/T6 和 U8 库名保留库类型和年度，账套号使用三位数字。U8 选择标记 `includesAllSets=true` 的首个业务库行，会一起恢复同包的其他业务库及元数据库。
- `--platform suda-3000` 接受原生 BAK、传统速达备份、SuperData v1/v2 单卷包。恢复目标使用“前缀_账套标识”。还原后根据业务表及关键列识别导账结构，空账套也按结构判断。标准版登记到同前缀的 `CWACCSET` 控制库，使用 `NAME`、`CORPNAME`；专业版 / 3000.NET 登记到 `SDAccset`，使用 `ACCSETNAME`、`CORPNAME`。已有控制库的两个后缀均检查实际结构。缺少匹配控制库且目标名称空闲时，创建导账用控制库和最小账套表。
- 查看 `items[].sudaRegistration` 的 `edition`、`controlDatabase`、`registered` 和 `message` 获取识别和登记结果。桌面速达 3000 版本弹窗中的专业版（Pro / 3000.NET）对应 `pro`，标准版（Std）对应 `standard`。命令行直接返回这些字段。两套结构同时匹配或均未匹配时保留业务库，分别返回 `ambiguous`、`unknown`，并暂停登记。显式 `suda-3000-std`、`suda-3000-pro` 支持原有控制库备份；恢复业务备份时同样按实库识别。
- 新中大目标库名为 `USER` 加单位编号和备份年度。先解压，选择含 `ZWDATA.VAL` 和同组 `.tx_` 的目录、VAL 文件或上级账套目录。可用 `LemonWorkToolCli.exe bak inspect --platform xinzhongda --instance . --input D:\Backup\XZD` 查看各年度快照。清单 `data.entries[]` 中的 `subjectColumns` 为科目列数，`departmentBalanceRows` 为映射的部门余额行数，`voucherRows`、`approvedVoucherRows`、`lastVoucherDate` 分别为凭证明细行数、已审核行数和末笔日期。选择单个快照用 `bak recover --platform xinzhongda --input D:\Backup\XZD --set 1 --preview` 预览，核对后去掉 `--preview`。同一账套需要一次恢复多个年度时，在工作台“文件处理 → 恢复备份包 → 新中大”中按年勾选。
- 新中大 Ver 3.1 支持 15 列科目搭配 48 列凭证，保留单位往来中的部门编码及独立的部门期初。原有 9/31 列科目和 39/62 列凭证仍按原布局读取。未知或混用的布局会报错，不会创建目标库。
- `bak inspect --platform qiyou3e --instance . --input FILE` 读取企友 3E ZIP 或单个 BAK。按返回的 `file`、`database` 和 `set` 选择各行，逐个执行 `bak restore --wait`。使用本机 Windows 身份验证。新建业务库后，从 `Sys_Zt.ZtMc` 读取账套名，空值回退到 `Dwmc`，创建或追加本工具的控制库 `CF3E_Admin.dbo.Zt_Gl`。同名业务库仅在最新完整恢复历史的备份集 ID 和数据库族标识均匹配时复用。此时只补建或核对控制库，返回 `items[].databaseRestored=false` 和 `accountPickerVerified=true`。来源无法确认时拒绝复用。导账列表按 `Sjkmc||Ztmc` 回读，不覆盖已存在的登记或原软件控制库。
- `access lixin` 独立在本机运行，无需工作台登录。需 32 位 ADO、ADOX、Jet 4.0。保留 `mainFile` 和 `accountFile` 在同一目录，导账时选择前者。返回的 `tables` 只计备份原表，`emptyTables` 单列为查询补建的辅助核算空表。目标目录已存在或输入损坏时不会覆盖。
- 平台结果的 `accountPickerVerified=true` 和 `accounts` 表示工作台用当前 Windows 用户在目标实例确认了数据库可访问、账套列表可查询。若库已经恢复但账套列表验证失败，失败结果仍保留 `items[].databaseRestored`，便于核对并保留已恢复的库。通用 BAK 只验证数据库恢复。

## JSON 和退出码

成功时 `ok` 为 `true`，退出码为 0，业务结果在 `data`。失败时 `ok` 为 `false`，`data` 为 `null`，根据 `error.code` 判断原因，`error.message` 可显示给用户。

| 错误码 | 退出码 | 处理方式 |
| --- | --- | --- |
| `ARGUMENT_ERROR`、`INVALID_DATE`、`INVALID_DOCUMENT`、`DOCUMENT_NOT_FOUND` | 1 | 检查必填参数、日期或清单 ID |
| `BAK_CATALOG_NOT_FOUND`、`INVALID_BACKUP_SET`、`INVALID_SQL_INSTANCE`、`INVALID_PLATFORM`、`INSTANCE_MISMATCH` | 1 | 重新读取备份清单，选择对应平台、可恢复的备份集和本机实例 |
| `FILE_ERROR`、`CONVERSION_START_FAILED`、`CATALOG_ERROR` | 2 | 检查输入、输出目录或表格清单 |
| `LOGIN_REQUIRED`、`ACCESS_DENIED`、`SESSION_SAVE_FAILED` | 3 | 使用同一 Windows 用户，按提示扫码或检查授权保存 |
| `AUTH_REQUIRED`、`ENVIRONMENT_MISMATCH` | 3 | 登录指定的正式或测试工作台 |
| `IMPORTER_MISMATCH` | 3 | 停止上传，重新核对目标环境和实际导账地址 |
| `TOOL_NOT_RUNNING`、`READ_TIMEOUT`、`TOOL_DISCONNECTED`、`CONNECTION_FAILED` | 4 | 查看桌面工具状态，等在途任务结束后再读 |
| `UPLOAD_STATE_UNKNOWN`、`RESULT_WAIT_TIMEOUT` | 4 | 核对受理记录，或用原任务 ID 继续查询 |
| `RESTORE_STATE_UNKNOWN` | 4 | 先查 `bak status`，并核对目标库状态 |
| `BUSY`、`READ_FAILED` | 5 | 等待当前任务结束或查看具体错误 |
| `UPLOAD_FAILED`、`QUERY_FAILED`、`IMPORT_NOT_FOUND`、`IMPORTER_UNAVAILABLE` | 5 | 查看服务端错误，核对任务归属和导账地址 |
| `BAK_INSPECT_FAILED`、`BAK_RESTORE_FAILED`、`RESTORE_JOB_NOT_FOUND` | 5 | 查看错误详情，检查 SQL 实例、版本、文件权限或目标库 |
| `PARTIAL_CONVERSION`、`CONVERSION_FAILED` | 6 | 查看 `error.details.items` 的逐文件结果 |
| `RESPONSE_TOO_LARGE`、`INVALID_RESPONSE` | 6 | 检查桌面端版本或从桌面端导出 |
| `UNSUPPORTED_ACTION`、`UNSUPPORTED_VERSION` | 8 | 更新到匹配的桌面工具和 CLI |

## 更新手册

修改命令后，构建 CLI 并运行以下命令更新参考区。加 `-Check` 可检查参考区是否和当前 CLI 一致。运行前提、结果字段和错误处理在同一份手册里维护。

```powershell
pwsh -NoProfile -File Tools/Update-CommandApi.ps1 -CliPath 'D:\path\LemonWorkToolCli.exe'
```

### 速达 5000 恢复

`bak inspect --platform suda-5000 --input "C:\Backup\sample.SDF" --instance ".\SQL2008R2"` 读取 SDF ZIP（`SDACCSET.SDB` 和可选 `ACCSETINFO`），也接受原生 BAK 和已支持的速达包装。随后按返回的任务和备份集执行 `bak restore`。目标库必须为“前缀_账套标识”，同名库不覆盖。

5000 恢复校验标准业务表关键列，登记同前缀 `SDAccset.dbo.ACCSET(NAME,CORPNAME)`，不复用 `CWACCSET`，不接受 3000 专业版业务结构。结果 `items[].sudaRegistration.edition` 为 `5000`，`registered` 表示控制表已回读确认。原 `suda-5000-pro` 参数继续支持控制库备份，业务库备份改为走相同 5000 自动登记流程。包装信息不替代业务结构核验；失败时保留已还原业务库并报告登记原因。
