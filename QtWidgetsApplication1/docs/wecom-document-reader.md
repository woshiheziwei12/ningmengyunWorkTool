# 企业微信文档读写

工作台 → 查询与会话 → 企业微信文档读写（功能 ID 28）。点击「在线读写」并粘贴文档链接即可在官方编辑器操作。也可以使用预填的当前表格链接。新链接无需加入清单，文档、子表、视图和单元格权限由当前扫码账号决定。

编辑窗口默认在工作台所在屏幕居中打开，可拖动边缘调整大小，也可以最大化。官方网页随窗口扩展。

## 通过 CLI 读写正文文档

准备企业微信官方的 Windows 原生程序 `wecom-cli.exe`，放在 `LemonWorkToolCli.exe` 同目录或系统 PATH 中。也可以将 `LEMON_WECOM_CLI` 设置为它的绝对路径，优先使用该路径。通过 `npm install -g @wecom/cli` 安装时，原生程序在 npm 全局模块目录下的 `@wecom/cli-win32-x64/bin/wecom-cli.exe`。首次运行对应的 `wecom-cli auth init` 完成授权，并确认该身份具有目标文档的阅读或编辑权限。这份授权由官方 CLI 管理。正文命令无需启动工作台。安装与授权见[企业微信官方 CLI](https://github.com/WecomTeam/wecom-cli#快速开始)。

| action | 请求字段 | 成功返回 |
| --- | --- | --- |
| `read` | `url`，可选 `format`，默认 `markdown`，也支持 `text` | `data.content`、`data.documentId`、`data.format`，有值时返回 `name` 和 `version` |
| `append` | `url`、非空的 `text` | 官方接口确认后返回 `data.appended: true` 和 `data.documentId` |

```powershell
$OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$link = Read-Host '粘贴企业微信正文链接'
$request = @{ url = $link; action = 'read'; format = 'markdown' } | ConvertTo-Json -Compress
$reply = $request | .\LemonWorkToolCli.exe wecom data --input - | ConvertFrom-Json
if (-not $reply.ok) { throw $reply.error.message }
$reply.data.content | Set-Content -Encoding UTF8 document.md
```

把以下结构保存为 UTF-8 的 `append.json`，用 `LemonWorkToolCli.exe wecom data --input append.json` 追加内容。

```json
{"url":"https://doc.weixin.qq.com/doc/EXAMPLE_ID","action":"append","text":"更新说明\n已核对本周内容。"}
```

追加保留现有正文。传给官方 CLI 的 JSON 参数上限为 12,000 字符。需要核对追加内容时再执行一次 `read`。遇到 `WRITE_STATE_UNKNOWN` 时，先读取确认是否已经追加，再决定是否重试，以免重复写入。

## AI 按记录和字段读写智能表格

默认共用一份 WebView2 会话和加密登录备份，不按文档链接拆分 Cookie。「在线读写」打开期间每五秒尝试保存一次，关闭时再保存；智能表格读取或写入核验成功后也会保存，保存失败通过 `sessionSaved=false`、`sessionWarning` 提示，不把已成功的写入误报为失败。空 Cookie 结果不会覆盖原备份。扫码窗口关闭后保留浏览器宿主，原生窗口意外销毁时后台重建。

同一文档连续请求可复用已加载页面，链接参数顺序和 `#` 片段变化不再触发重新加载。首次打开时省略的 `tab`、`viewId` 会记住实际解析出的目标，后续复用仍检查该目标；删除原来明确指定的选择参数、变更分享参数或无法确定默认目标时重新导航。文档、视图、在线状态和最低协作版本始终在实时编辑器中检查，不返回历史 JSON 缓存。

复用页面的 `read`、`schema` 在一次适配器调用中完成检查和查询。页面不就绪或只读调用异常时重新加载一次，再进入正常等待流程；明确的登录失效、无权限和字段错误直接返回。写入保留独立的只读探测，提交后不因响应不明而重放写入，并使用独立页面核验。响应中的 `details.pageReused` 标识操作页面是否复用。文本的四个默认 `false` 格式标志不再造成误报，真实格式及内容差异继续严格检查。

`details.elapsedMs` 是包含登录态保存的操作总耗时，`operationMs` 是保存前的耗时。`details.timings` 以毫秒累计各阶段：`navigationMs`（导航至首次可尝试读取，包括浏览器初始化）、`probeMs`（写入前探测）、`dataMs`（读取或提交调用）、`waitMs`（就绪/权限等待）、`syncMs`（写后同步）、`verificationMs`（独立核验的加载、调用与等待）、`sessionSaveMs`（Cookie 检查和保存）。未执行的阶段为零；调度和日志等少量开销可能使阶段之和略小于总耗时。日志中的 `[WecomData] timings` 使用同一 `traceId` 输出这些值，不记录 Cookie 或单元格内容。成功结果仍等待会话保存完成，保存失败通过 `sessionWarning` 提示。

AI 已连接运行中的工作台时，建议使用 `LemonWorkToolCli.exe wecom data --input request.json --pipe-only`，或将请求从标准输入传入。此模式使用轻量的命令行应用连接命名管道，跳过 CLI 图形界面初始化；工作台不在线时直接返回 `TOOL_NOT_RUNNING`，不启动独立浏览器。省略 `--pipe-only` 保留原有桌面优先、离线独立读取流程。两种模式使用相同 JSON 请求、权限检查和写后核验。

CLI JSON 顶层 `timings` 提供 `startupMs`（进入 main 后的初始化）、`commandMs`、`totalMs`，收到管道响应时另有 `pipeConnectMs`、`pipeSendMs`、`pipeWaitMs`、`pipeDecodeMs`、`pipeRoundTripMs`。`pipeWaitMs` 包含桌面服务端处理和返回数据，不能当作纯传输开销。`totalMs` 不含系统创建进程、装载 EXE/DLL 和最终输出/退出时间；测量 AI 调用端到端速度仍应在调用方记录墙钟耗时。使用长期运行的调用方直接发送 v1 JSON 管道请求，可以进一步省掉每次启动 CLI 的开销。

确认跳转到官方登录页时返回 `LOGIN_REQUIRED`，可点击「扫码登录」回到最近访问的文档，完成验证后重试原请求。仅未加载出编辑器不视为登录失效；无权限、页签不匹配和同步未完成分别保留对应错误或等待阶段。当前尚未用该特殊文档的抓包验证所有登录页形态。

### 诊断日志

运行目录的 `log/worktool_*.log` 使用 `[WecomData]`、`[WecomBrowser]`、`[WecomSession]`、`[WecomEditor]`、`[WecomRead]` 标记。智能表格返回的 `details.traceId` 可关联请求、浏览器实例、文档 ID、页签/视图、状态变化、耗时和最终错误；浏览器日志包含原生窗口有效性、重建、页面导航、HTTP 错误及会话保存恢复的数量和结果。等待阶段包括 `document_redirect`、`editor_unavailable`、`view_mismatch`、`sync_pending`。

日志不记录 Cookie 值、分享码、完整请求链接、二维码参数、文档正文或写入值。抓包对照时保留操作时间和 `traceId` 即可定位本地阶段；分享抓包前去除 Cookie、授权头和分享凭据。

`LemonWorkToolCli.exe wecom data --input request.json` 接收一个 UTF-8 JSON 对象，也可以通过 `--input -` 从标准输入传入。每次显式传目标文档的完整分享链接。`tab` 和 `viewId` 会定位并核对实际页签及视图。工作台在线时通过当前 Windows 用户的命名管道处理，工作台退出后由 CLI 自行加载已登录的文档会话。

| action | 请求内容 | 结果 |
| --- | --- | --- |
| `schema` | `url` | 文档标题、实际子表和视图 ID、可读字段 ID、名称和类型 |
| `read` | `url`、`fieldIds`，以及 `recordIds` 或分页参数 `offset`、`limit`；可用 `match` 精确匹配字段文本 | 记录 ID、指定字段的显示文本及原生值、`nextOffset`。省略字段时只返回记录 ID |
| `write` | `url`、`changes` 数组，每项指定 `recordId` 和 `fieldId` | 一批最多 1000 个单元格。全部通过权限、类型和可选原值检查后提交，另开同一账号的文档页面读回每个目标值 |

```json
{
  "action": "write",
  "url": "https://doc.weixin.qq.com/smartsheet/<文档ID>?tab=<子表ID>&viewId=<视图ID>",
  "changes": [
    {"recordId":"<记录ID>","fieldId":"<备注字段ID>","expected":null,"text":"已核对"}
  ]
}
```

同一张表的字段 ID 可以复用。AI 首次调用 `schema` 后，用 `read` 定位记录，再把本次修改放进一个 `changes` 数组。一次请求只需打开一次目标文档和一次独立核验页面，同一行的多个字段也会一起提交。

查找问题编号并读取反馈可以合并为一次 `read`：传 `"match":{"fieldId":"<问题编号字段ID>","text":"3801"}`，并在 `fieldIds` 中列出需要的字段。匹配仅遍历当前视图中已加载且有读取权限的记录；多条匹配会全部分页返回，不自动选第一条。`offset`、`limit` 针对匹配结果分页，`match` 不能与 `recordIds` 同时使用。

每次成功响应包含当前协作版本 `revision`，后续请求可传 `minRevision` 等待官方页面同步到该版本。文本字段用 `text`，其他字段用符合字段类型的原生 `value`。传 `"value": null` 可清除单元格，`"text": ""` 写入空文本。可将之前读取到的 `value` 放入 `expected`，其中 `null` 表示原值为空。原值检查发生在提交前，协同编辑期间仍可能有并发修改。成功写入返回 `verified: true`、核验的单元格数和实际变更数。多条记录按记录提交。如某条被拒绝，`PARTIAL_WRITE` 的 `details.submittedRecordIds` 给出已提交的记录。遇到 `PARTIAL_WRITE`、`WRITE_STATE_UNKNOWN` 或 `VERIFICATION_FAILED` 时，按原记录和字段 ID 重新读取后再决定是否重试。视图外、尚未加载或无权限的记录会返回对应错误。

普通在线表格的结构化快照使用 `wecom read`。记录 API 适配企业微信网页的智能表格编辑模型，网页升级后需要重新验证适配层。

## 普通在线表格快照

1. 从下拉列表按名称选择表格。初始清单包含“2026-运营支持组项目进度表”“2026-运营支持组站会总结表”和“2026-记账系统项目进度表”。“手动访问”可粘贴完整分享链接并读取，新的链接按原顺序读取全部页签，临时选项随页面关闭而消失。“添加到列表”填写名称和链接，保存新绑定后可按全部页签策略读取。临时访问后添加会预填链接，取数成功时也会预填文档标题。
2. 点击“扫码登录”，在嵌入的官方页面完成登录。工具使用独立 WebView2 用户目录，并在登录成功后加密保存文档 Cookie，不读取 Chrome/Edge 的个人配置。页面单独显示保存是否成功。
3. 点击“获取最新数据”。首次获取尚未登录时也会打开扫码窗口。关闭重开后先尝试复用本地登录，8 秒内仍未通过文档访问验证时显示官方页面。每次重新读取文档目录。两张项目进度表均显示今天及之后的工作表，记账系统项目进度表也识别日期前后带文字的页签。站会总结表只显示页签日期最新的一页。
4. 通过工作表标签查看内容。行号和列号保持原位置，悬停可查看完整文本和链接，Ctrl+C 复制选区。
5. 点击“导出 JSON”。导出采用原子写入；部分成功或停止读取的结果保留失败表及原因，`complete` 为 false。

快照支持 `https://doc.weixin.qq.com/sheet/<文档 ID>` 格式的企业微信表格。读取权限取决于当前扫码的企业微信账号。

## 表格清单与分发

「添加到列表」同时支持普通在线表格 `/sheet/…` 和智能表格 `/smartsheet/…`，保留完整分享链接及 `tab`、`viewId` 参数。保存后可从下拉框选择；智能表格对应「打开智能表格」进入官方编辑器，普通表格继续使用「获取最新数据」。自动化清单中的智能表格标记 `type=smartsheet`，结构化读取仍使用 `wecom data`。

项目中的 `QtWidgetsApplication1/WecomDocuments.json` 是初始清单，构建时复制到 EXE 旁，保留已有的运行目录清单。运行时先查 EXE 旁的文件，缺失时查 `%LOCALAPPDATA%/LemonCloud/LemonWorkTool/WecomDocuments.json`。两处都没有时显示内置的运营支持组项目进度表。已有清单损坏或无法读取时显示错误提示。

新增绑定原子写回当前生效的清单。两处都没有时优先在 EXE 旁创建，程序目录不可写时保存在用户目录。清单版本为 1，`documents` 数组的每项包含 `name` 和 `url`，完整分享链接保留查询参数。`sheetSelection` 支持 `all`（全部页签）、`from-date`（旧清单省略策略时采用）、`from-date-in-name`（页签名称含日期）、`latest-date`（只取日期最大的一页）。更新同一文档 ID 的名称或链接需要确认，并保留原筛选方式。

打包时将要分发的清单放到 EXE 旁。其他使用者解压后可直接按名称选择，使用自己的企业微信身份扫码。

## 日期与数据约定

- 日期范围策略按原规则识别 `10-15` 和 `2027-01-01`。月日缺少年份时使用在线标题开头的年份，在线标题没有年份时报告错误。无效日期和非日期页签跳过。
- 记账系统进度表从名称中提取第一个有效日期，如 `记账-11-26（上线）`、`11.26 需求` 或 `计划 2027年1月6日`，按日期升序读取当天和之后的所有匹配页签。缺少年份时先取在线标题开头的年份，再取清单名称开头的年份。
- 站会总结表识别页签中的日期，例如 `11-20`、`11.20`、`11月20日` 或带年份的日期。月日缺少年份时优先使用在线标题开头的年份，再用清单名称开头的年份。同日出现多页时选目录中最后一页。没有可识别日期的页签时返回空列表。
- 全部页签策略使用企业微信返回的页签顺序，包含历史页签和非日期页签。
- 读取全表（`startrow=0&endrow=-1`），校验工作表 ID 与版本。不同版本不混合，失败工作表提示重新获取。
- 普通文本、富文本、链接及数字按实际二进制协议解码。已核实的日期格式（`yyyy-mm-dd`、`yyyy/m/d`、`yyyy/mm/dd`）显示为日期，同时导出原始数字和格式。其他数字保留数值及可用格式信息，不承诺还原所有 Excel 格式。
- 文本型公式使用企业微信已计算的结果，显示并导出到 `text`，JSON 额外标记 `isFormula: true`。其他公式结果类型仍按未支持处理。未知类型的错误会列出行号、列号和类型值，损坏响应也会将页签标为未完成。超大响应限制为压缩响应 32 MiB、单个解码块 64 MiB、50 万个有值单元格、200 万行列位置。
- 标准同步成功响应可以带 `async_open_done=false`。只有服务器返回 `200156` 才进入 `async=1` 轮询；轮询完成后再读取，最多等待 30 次。
- 保留数据与坐标，不复制在线表格的颜色、字体、合并单元格外观、图片、评论或附件文件。

## 数据接口

`Common/WecomDocumentReader.h` 提供可复用的异步 `read(document, fromDate)`、`signIn(document)`、`cancel()`。从清单传入包含链接和筛选方式的文档配置，或仅传链接使用日期范围模式。传入独立的 `WecomBrowser` 实例后，监听 `finished(Snapshot)`、`failed`、`progress`、`busyChanged`、`loginRequired`、`authenticated`。

`Common/WecomDocumentData.h` 的解析、日期筛选和 JSON 转换不依赖 UI、登录或网络。`Snapshot::toJson()` 输出版本化格式：

```json
{
  "schemaVersion": 1,
  "documentId": "本次读取的文档标识",
  "title": "文档标题",
  "fromDate": "2026-10-14",
  "fetchedAt": "UTC 时间",
  "coordinateBase": 0,
  "complete": true,
  "cancelled": false,
  "sheets": [
    {
      "id": "工作表标识",
      "name": "10-15",
      "date": "2026-10-15",
      "rowCount": 200,
      "columnCount": 35,
      "loaded": true,
      "error": "",
      "cells": [{"row": 1, "column": 0, "text": "序号", "links": []}]
    }
  ]
}
```

记账系统进度表的快照包含 `sheetSelection: "from-date-in-name"` 和 `fromDate`。全部页签与站会总结快照的 `sheetSelection` 分别为 `all` 和 `latest-date`，均省略 `fromDate`。日期策略提取的日期见 `sheets[].date`。单元格是稀疏数组，坐标从 0 开始。未列出的坐标为空。数字单元格额外提供 `rawNumber`、`numberFormat`。文本型公式额外提供 `isFormula: true`。输入链接的分享码、请求 URL、鉴权字段及登录配置不会进入结果。

## 让外部助手读取

工作台运行时通过 Windows 本机命名管道接受请求，缩到托盘仍可用。工作台退出后，CLI 在本进程启动同一个 WebView2 读取器，在当前用户下尝试复用已保存的企业微信授权。两种方式都联网获取实时结果，直接返回 JSON。

调用脚本源码位于 `Tools/Read-WecomDocument.ps1`，构建时同时复制到 EXE 旁。读取时先尝试原管道，工作台退出后由同目录中的新版 CLI 执行。脚本的 `-Status` 继续只检查原管道。用当前 Windows 用户运行：

```powershell
# 检查工具是否提供接口（不验证企业微信授权，也不启动浏览器）
pwsh -NoProfile -File .\Read-WecomDocument.ps1 -Status

# 从本机今天开始获取最新数据；标准输出为一条 UTF-8 JSON
pwsh -NoProfile -File .\Read-WecomDocument.ps1

# 也可传入今天或之后的 yyyy-MM-dd 日期
pwsh -NoProfile -File .\Read-WecomDocument.ps1 -FromDate (Get-Date).AddDays(1).ToString('yyyy-MM-dd')
```

成功返回 `{"protocolVersion":1,"ok":true,"data":Snapshot}`。`ok` 表示已返回读取结果，仍应检查 `data.complete`、`data.cancelled` 及各工作表的 `loaded/error`。每次 read 都重新联网获取。PowerShell 的原调用读取运营支持组项目进度表，使用清单中该 ID 的完整分享链接，缺少绑定时使用默认链接。桌面选中其他文档时，助手读取结果通过接口返回，页面继续保留当前文档。

失败返回 `{"protocolVersion":1,"ok":false,"error":{"code":"...","message":"..."}}`，脚本退出码为 2。常见代码：

| code | 处理方式 |
| --- | --- |
| `tool_not_running` | 用 `-Status` 时表示桌面接口未运行。读取时可用同目录的新版 CLI，或启动桌面工具 |
| `access_denied` | 使用与工具相同的 Windows 用户；沙箱限制连接时需要正常用户上下文的执行权限 |
| `login_required` | 运行 `LemonWorkToolCli.exe wecom login`，或在桌面工具完成官方扫码，再重新读取 |
| `busy` | 工具正在登录/读取或有模态操作，等待后重试 |
| `read_failed` | 查看具体错误，必要时到文档页重新扫码 |
| `invalid_date` | 日期必须为今天或之后，使用 yyyy-MM-dd |
| `read_timeout` | 请求超过等待时间，查看工具进度或停止任务；不要立即并发重试 |
| `tool_disconnected` | 工具关闭或连接中断，重新打开后再请求 |

接口基于 Windows 命名管道 `LemonWorkTool.Wecom.v1.<当前用户SID>`，服务端仅授予同一 Windows 用户访问权限，不监听 HTTP/TCP 端口。协议为每连接一条以换行结尾的 UTF-8 JSON。PowerShell 使用 `{"protocolVersion":1,"action":"read"}` 或 `{"protocolVersion":1,"action":"status"}`，read 可选 `fromDate`，继续固定读取运营支持组文档。

CLI 还使用 `documents` 列出已保存表格，`read_document` 按清单中的 `documentId` 读取，`read_url` 临时访问 `url` 指定的官方企业微信 HTTPS 表格。三种操作均只读，登录凭据由阅读组件管理。命令和参数见 [命令 API 手册](command-api.md)。

请求上限 8 KiB、结果上限 64 MiB，服务端五分钟返回超时，脚本默认等待 310 秒。客户端退出后底层读取仍可能继续，界面可点击停止；保持忙碌直到实际任务完成。仅首先启动并取得用户级锁的工具实例提供接口，其他实例会在文档页面提示冲突。锁文件随退出释放，意外退出后由 Qt 检查失效锁。访问权限与 Windows 命名管道行为见 [Qt QLocalServer 文档](https://doc.qt.io/qt-6/qlocalserver.html)。

## 运行与构建

使用本机 Microsoft Edge WebView2 Evergreen Runtime；SDK 版本和来源见 `ThirdParty/WebView2/README.md`。构建自动将 x86 `WebView2Loader.dll` 复制到 EXE 旁；分发时必须一起携带。Qt 工程仍使用 Qt 5.12 Win32，不额外引入 Qt WebEngine。

GUI 和 CLI 共用当前用户本地数据目录下的 `LemonCloud/LemonWorkTool/WecomWebView`。配置目录加锁，在退出进程或浏览器实例销毁后释放。独立读表在隐藏窗口验证原有授权，无法验证时提示运行 `wecom login`。Cookie 保存在 WebView2 和 DPAPI 加密会话文件中。请求使用官方页面同源浏览器会话和正常 TLS 校验。

WebView2 进程中断或返回状态失效（例如 `0x8007139f`）时会释放旧浏览器。页面尚未打开时尝试重新连接一次。读取途中中断时，可点击“获取最新数据”重新连接，工具会继续使用本地加密会话。

### 授权期限与重启复用

- 企业微信网页会话未提供可确认的统一授权期限，不能套用柠檬云 Cookie/JWT 续期规则或写死为若干天。服务器可提前撤销会话、改变文档权限；是否可用以每次联网验证为准。工具不会延长服务器授权。
- WebView2 原生保存持久 Cookie；会话 Cookie 的 `Expires=-1` 不等于长期授权。为支持关闭程序后复用，在登录成功及读取结束时用 Windows DPAPI（当前用户范围）加密保存 `session.dat`，采用原子替换。应在界面显示保存完成后退出；保存失败不影响当前读取，但下一次可能需要扫码。
- 重启先解密并过滤过期记录，只恢复浏览器缺失的文档域 Cookie，保留名称、域、路径、Secure、HttpOnly、SameSite 和原到期时间；会话 Cookie 仍为 `-1`，不人为延长。只使用此工具自己的配置目录。损坏或无法解密时提示并回退官方页面，不影响其他功能。
- 此记录按 Windows 用户加密，不是可跨电脑/跨用户拷贝的授权文件。没有服务端验证之前，界面只说发现或恢复了本地记录，不显示“授权有效”。不会把凭据包含在表格 JSON 中。

## 验证

`Tests/WecomDocumentTests.targets` 是可选的独立测试入口。验证日期边界、文档链接与 ID、清单持久化、字符串/富文本/数字/日期映射、损坏内容、异步模式、部分结果、版本变化、取消后迟到回调、导出格式及页面初始状态。

本地抓包回归可运行 `Tests/prepare_wecom_capture.py CAPTURE.txt BuildCheck/WecomDocument/fixtures`，再向测试 EXE 传入 `--capture-dir`。脚本仅输出筛选后的数据响应，不保存请求头、Cookie 或原始请求 URL；测试数据含私人表格内容，仅放忽略目录。

测试 EXE 的 `--browser-smoke` 只验证 WebView2 和官方页面加载，不代表手机扫码及账号权限已验证。真实扫码需由账号持有人完成。

会话测试覆盖 DPAPI 磁盘往返、明文检查、损坏拒绝、过期及域名过滤、保存失败、保存期间忙碌与取消后迟到回调。`--session-smoke` 在独立目录中向真实 WebView2 恢复合成 Cookie，再通过 CookieManager 读回核对属性，全程不发网络请求、不使用真实账号。此测试不等同真实企业微信授权到期或跨进程扫码联调。

`--session-recovery-smoke` 同样使用合成会话。程序输出 `READY` 后，如果该隔离配置的 WebView2 进程被测试驱动终止，会验证浏览器重新创建并恢复原来的会话。

`WecomLocalServerTests.cpp` 使用独立命名管道验证状态、实时请求分发、日期/字段约束、分段请求、并发忙碌、部分结果、断开及登录错误。向测试程序传入 `--client-script Tools/Read-WecomDocument.ps1` 后，还会在独立 PowerShell 进程测试实际调用脚本：只替换临时副本的测试端点，传回含中文及多块内容的 JSON，不使用真实账号。

构建遵循根规则：`/nr:false`，隔离所有产物与中间路径，构建前后记录原 EXE/PDB SHA-256、跟踪构建进程，按归属核实并定向清理 PDB 服务。不会替换用户原启动 EXE/PDB。
