# 桌面工具版本号

桌面工具版本号统一定义在 `QtWidgetsApplication1/AppVersion.h`，格式为 `主版本.次版本.修订号`。只有用户明确要求修改桌面工具版本号时，AI 才能将修订号加 1，每次请求只加一次。日常开发、修复、构建、打包和发布均保留当前版本，禁止 AI 自行改号或配置自动递增。

# AI 调用云端账套

在本项目中，`Release/LemonWorkToolCli.exe` 通过命名管道使用已登录的工作台。参数和结果见 [命令手册](docs/command-api.md)。未指定环境时跟随工作台，无需向用户索要环境、账套编号或 Cookie。

- “备份所有账套”用 `cloud backup --all`，单个账套可通过 `cloud list` 定位。
- “上传科目余额表”用 `balances catalog` 核对附件要求，`balances upload` 提交，`balances status --wait` 核对结果。
- “删除所有账套”用 `cloud delete --all` 预览。“删除刚刚导进去的账套”用 `cloud delete --last-import` 预览，若对话中已有导账任务编号，核对是否一致。向用户展示环境、账号、套餐、数量和账套名称，确认范围后用 `cloud delete --confirm` 携带预览码移入回收站。无法唯一匹配时不要按名称、列表顺序或其他任务猜测。

# AI 操作本机数据库

- “帮我把这个 T3 的数据库备份包恢复到本地数据库”对应 `Release/LemonWorkToolCli.exe bak recover --platform t3 --input <备份路径>`。采用用户提供的文件或目录，自动选择本地实例和库名，等待并核对恢复、账套登记结果。T6、U8、T+、金蝶 KIS 专业版、浪潮、新中大、金穗、企友 3E、速达和通用 BAK 的参数见 [命令手册](docs/command-api.md)。有多个候选时用清单让用户按账套或年度选择，无需用户填写清单编号。重名时保留已有库，恢复请求不授权清库。
- “一键清空所有本地非系统数据库”对应 `Release/LemonWorkToolCli.exe db clear`。先展示每个实例的库名、快照、数量、跳过项和永久删除风险。用户确认此范围后才用 `db clear --confirm <data.confirm>` 执行一次。只操作本地 SQL Server，不含 211 和云端账套。超时用 `db status` 核实，报告部分失败和剩余库。
