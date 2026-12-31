# 破解速达备份包

在“恢复备份包”中选择“速达 3000（自动识别版本）”。“恢复并识别版本”接受原生 BAK 和速达备份包，恢复后在页面摘要和日志中显示业务库、识别版本、控制库及登记结果。仅速达 3000 额外弹窗提示专业版（Pro / 3000.NET）、标准版（Std）或未能确定版本，速达 5000 不弹窗。“仅解包为 BAK”用于只导出原生备份。以下路径及拖放说明适用于解包页面。

恢复登记回归使用 `Tools/Build/build.ps1 -SmokeTest` 编译的界面测试程序。运行 `Tools/Build/test-suda3000.ps1 -StandardSample <标准版业务结构样本> -ProSample <专业版业务结构样本> -Instance '.\SQL2008R2'`，会在指定本机实例使用随机库名还原、检查版本弹窗和页内结果、控制表回读及重复登记，再用临时库测试冲突和缺失结构，最后清理本轮测试库。样本参数按业务结构选取。

与其他修复功能共享输入、输出目录；文件选择器从共享输入目录打开，默认在共享输出目录生成 `原文件名_解包.bak`，目录不存在时自动创建。
可直接拖入一个本地备份文件（页面、输入框和日志区均可），再点击“开始破解”；运行期间禁止更换文件或目录。
拖入文件的留存行为遵循[全局规则](../docs/global-rules.md)。
也可另存为其他新文件名，另存为所选目录同步为共享输出目录；切回页面时自动刷新共享路径。
解包在工作线程执行，可取消，完成后可打开输出目录。不会覆盖已有文件。
无需小畅导账、速达软件或额外附带的解包 DLL。

支持已验证的 `SD19960617-1998-0908-SDSOFT-ZWLQ` 单卷格式，以及 `SuperData SQLServer Backup File` 包装的单卷 CAB。v2 在版本号与产品字段之间多一个 4 字节字段。包装版本只用于解包。解包结果须含 SQL Server 的 TAPE 文件标记。
输出保留备份原来的数据库版本：SQL Server 2000 备份不能直接还原至 SQL Server 2022。
SuperData/CAB 必须仅含一个 `SDBackup.bak` 文件，压缩包大小不超过 Windows Cabinet API 的有符号 32 位范围（小于 2 GiB）。其他速达格式、分卷包及非 SQL Server 内容不在本次支持范围。

## 实现

- `QtWidgetsApplication1/Common/SudaBackupUnpacker.h/.cpp`：181 字节头、16 KiB 分块逆变换、流式 zlib、校验、取消和临时文件保护。
- `QtWidgetsApplication1/SudaBackupWidget.h/.cpp`：本地解包页面。
- 固定种子 `0xBC2FF`；每字节 `seed = seed * 0x08088405 + 1`（32 位回绕），减去 `(uint64(seed) * 块内位置) >> 32` 的低 8 位，再送入 zlib。
- 块内位置从 1 开始，每 16 KiB 重置；随机状态跨块连续。
- `ThirdParty/zlib` 仅包含随本机 Qt 5.12.0 提供的 zlib 1.2.11 头文件及原版权声明；使用 Qt5Core 已导出的 `z_` 前缀函数，不使用出现崩溃的旧 `zlib1.lib`。升级 Qt 时须重新验证这些导出。
- SuperData 分支解析 31 字节标记、16 位版本、三个长度前缀字符串及 CAB 长度，不通过扫描 `MSCF` 猜测偏移；校验内外包大小与单卷属性。通过 Windows 自带的 `Cabinet.dll` / `FDICopy` 流式解包，链接 `Cabinet.lib`，无需附带解包工具或生成中间 CAB 文件。虚拟输入游标限定在内嵌 CAB 范围；输出始终写入指定目标旁的新临时文件，不使用包内文件名作为路径。取消、大小上限、完整性校验、防覆盖及失败清理与旧格式保持一致。

## 验证

本机 MSBuild Release/Win32 整体编译成功。所有构建目录（含 OutDir、IntDir、TLogLocation、QtIntDir）均隔离；原 EXE/PDB 的存在状态及哈希复核不变。

`Tests/SudaBackupTests.pro` 是独立 Qt 测试工程。请在新的构建目录里使用 Qt 5.12 的 qmake 和 MSVC x86 环境编译，勿在主工程目录执行清理。

```bat
rem 在新的、独立的测试构建目录运行
call "D:\app\visualStdio\base\VC\Auxiliary\Build\vcvarsall.bat" x86
"D:\app\qt5_12\5.12.0\msvc2017\bin\qmake.exe" "D:\learnspace\ningmengyunWorkTool\QtWidgetsApplication1\Tests\SudaBackupTests.pro" "CONFIG+=release" "CONFIG-=debug"
nmake /NOLOGO
set "PATH=D:\app\qt5_12\5.12.0\msvc2017\bin;%PATH%"
release\SudaBackupTests.exe "D:\Backup\KDG4X42026-09-11.BAK" "D:\app\小畅导账\Temp\KDG4X42026-09-11.bak" "suda-feature.png"
```

测试包含真实样本对照、损坏/截断/非 SQL Server 内容、16 KiB 边界、大小上限、取消、输出保护、页面输入/忙碌/完成状态。需传入本次真实样本及已解包的对照文件。
`TAPE` 签名和解压校验通过并不替代 SQL Server 的数据库完整性检查。

`Tests/SudaSuperDataTests.pro` 是独立核心回归工程，运行 `SudaSuperDataTests.exe "D:\test\速达pro\提示科目不存在\012026-09-19.SDB"`。新增测试在修改前复现文件头拒绝，修改后通过：真实 MSZIP 样本输出 65,228,288 字节，SHA-256 与独立 Windows expand 解包结果相同（`efc522c6269b0c9765075fca851cb4df02232254983b76c74ee2b55f7a67009e`）。还覆盖头部长度/终止符/版本、截断、尾部数据、压缩块损坏、多文件/分卷拒绝、路径穿越名称、取消、大小限制、防覆盖、临时文件清理、中文路径、存储型 CAB、旧格式跨块与损坏回归。验证范围只到解包内容一致，不还原或检查账套数据。

核心测试同时覆盖合成 v2 备份的元数据、内容及截断校验。可在 Pro 样本参数后传入标准版样本 `20262026-08-14.SDB`，核对输出大小及 Windows expand 的 SHA-256。

`Tests/SudaBackupWidgetTests.pro` 默认不依赖外部样本，使用生成的备份包验证共享输出、切页同步、页面/输入框/日志区拖放、忙碌状态、创建输出目录及防覆盖。使用独立构建目录编译，运行 `SudaBackupWidgetTests.exe [截图路径] [上述真实 SDB 样本路径]`；传入样本时额外验证真实 SDB 拖入留存、解包完成及输出哈希。测试使用临时 INI 配置和离屏窗口，不修改用户的共享目录设置。

2026-09-20：上述核心和页面测试均通过，完整 Release/Win32 隔离构建通过。原启动 EXE/PDB 的 10 项存在状态及哈希记录前后相同；定向清理并确认本次构建创建的 PDB 服务退出。过程记录位于 `.diagnostics/suda-pro-20260920/`。

## 速达 5000 SDF 恢复

选择“恢复备份包 → 速达 5000 → 恢复并登记账套”。文件选择器及拖放支持 `.SDF`；“仅解包为 BAK”也支持该格式。原生 BAK、原有 SDB/SDQ 格式继续复用同一恢复服务。

5000 与 3000 标准版使用相同的 `ACCSET(NAME,CORPNAME)` 字段，但 5000 导账端只发现 `%SDAccset`，而 3000 专业版使用 `ACCSETNAME`。因此使用独立入口，5000 恢复后校验 `am_sysparam/al_subject/aa_cred/aa_creditem` 关键列，只创建或复用同前缀 `SDAccset` 控制库，拒绝不兼容的已有表，不改已有结构。

SDF ZIP 仅允许根目录 `SDACCSET.SDB` 及可选 `ACCSETINFO`，支持 stored/deflate，核对中央目录、本地头、成员边界、解压长度、CRC 和 SQL TAPE 标记。拒绝加密、分卷、ZIP64、数据描述符、其他或重复成员及路径穿越名称。元数据上限 64 KiB，业务备份同时受调用方上限和非 ZIP64 的 4 GiB 范围限制。元数据不作为数据库版本的判定依据。

`Tests/SudaSdfTests.cpp` 集成到 `WorkspaceUiSmoke`，覆盖合成 ZIP、损坏/截断、路径、大小、取消及防覆盖。设置 `SUDA_SDF_SAMPLE` 可验证本次 SDF 样本解包后为 53,364,224 字节，SHA-256 为 `8528531cd3ce7ef5ed6188787b67327937e9afefd7354de6223bb4af023b75a8`，与 .NET 独立解包一致。客户样本不纳入仓库。

`Tests/Test-Suda5000.ps1 -Sample <SDF路径>` 在本机 SQL 2008R2 以随机前缀验证 GUI 恢复、完成提示、导账端账套查询、重复登记及已有不兼容控制表保护，按身份核验清理本轮临时库。此样本为 SQL Server 2000 备份，不能直接恢复到 SQL Server 2022。

2026-12-10：真实 SDF 解包、GUI 恢复及控制表回读、独立 CLI 清单读取、3000 标准/专业版回归及完整界面回归通过。Release 桌面与 CLI 增量构建完成，保持版本 1.0.1；本轮临时库及已确认归属的 PDB 服务均已清理。
