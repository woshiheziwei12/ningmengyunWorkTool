# 往来单位转客户/供应商验证

入口位于“科目整理 → 往来单位转客户/供应商”；离线命令为 `packages convert-counterparties --input FILE --output-dir DIR`。

修改 AccountSet.json 的 GLProjectTypeList、GLProjectList、GLAccountList，并同步期初、凭证等数据的相关辅助引用。按名称合并单位，按科目 AcctName 包含“预付”或“应付”选择供应商，其余选择客户。同名合并或编码冲突时更新引用编码，已有目标槽位时合并相同单位的引用；金额、年份及其他字段原文保留，记录数量不变。两个槽位指向不同单位时仍报错且不生成结果。没有往来单位类别时无需转换，不生成新文件。

运行：

```powershell
python Tests/CounterpartyConversionTests.py Release/LemonWorkToolCli.exe --sample '原始导账包.zip'
```

测试以临时文件调用正式 CLI，检查源 SHA-256、金额原始字节、同名合并、编码冲突映射、同名编码映射、槽位合并与不同单位冲突拒绝、其他引用列表同步、父子层级、重复转换、无效引用、唯一科目跨年匹配、年份歧义拒绝、ZIP 附件原文、嵌套条目、重复 AccountSet.json 拒绝和同名输出不覆盖。可选样本断言针对本次江苏工至包。

2026-12-11：22 个集成用例通过，覆盖同名合并后引用同步，以及改码时金额和年份不变。真实样本 258 个往来单位分别完整复制到客户和供应商，无单位合并，1 个科目转客户、3 个科目转供应商。保存结果后再次逐字段比较，仅三个基础资料数组变更，所有期初/凭证原始字节、其他字段及 FinancialTables.json 均不变。

桌面与 CLI 的 Release/Win32 增量 Build 通过，使用原输出和中间目录、`/nr:false`；构建进程及 PDB 清理记录位于 `BuildCheck/CounterpartyConversion/`。桌面版本号保持 1.0.1。WorkspaceUiSmoke 已增加入口、忙碌状态与小窗口检查；本轮未运行整套界面回归。
