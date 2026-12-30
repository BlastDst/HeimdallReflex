# HeimdallReflex
Windows tray companion for God of War Ragnarök single-player parry assistance

当前为开发中的基础代码，尚未提供可用的自动弹反程序。目标版本为
`GoWR-6685700-Mon Jun 23 12:34:50 2025`。所有现有工具只在离线读取用户提供的游戏资产，
不会启动游戏、改动游戏文件或访问存档。

已实现：

- 便携配置、四态托盘图标绘制及 312×376 DIP 控制浮窗组件。
- PE 头、六处机器码锚点及九个已知主角动作的只读版本校验。
- 修改前完整备份、重复字段去重、提交失败回滚、恢复失败保留快照的内存事务。
- 使用真实 x64 机器码的全局格挡挂载探针，以及真实 PE/DCB 的结构校验。

待实现：进程连接、两种弹反模式、托盘消息宿主及完整离线弹反验收矩阵。
`PatchTransaction` 只提供字节备份与恢复，不宣称跨线程原子性；调用方必须在游戏停止执行时使用。

### 本地检查

Windows x64，Zig 0.13.0：

```powershell
$env:HEIMDALL_ZIG = 'C:\tools\zig\zig.exe'
.\tests\run-cpp.ps1
```

Python 3.12，依赖仅用于离线测试：

```powershell
python -m pip install -r tests/offline_emu/requirements.txt
.\tests\run-offline.ps1 `
  -GameExe 'D:\SteamLibrary\steamapps\common\God of War Ragnarok\GoWR.exe' `
  -HeroDcb 'D:\SteamLibrary\steamapps\common\God of War Ragnarok\exec\dc\pc_le\wad_r_heroa.dcb'
```

`tools/inspect_baseline.py --disassemble START END` 可额外反汇编指定 RVA 区间，
该选项需要安装 `iced-x86`。

### 尚待确定的恢复边界

阶段规格要求外置程序异常退出后恢复全部内存并释放远程缓冲。单个外置进程被强制结束后不能执行清理，
固定等待时间也不能证明游戏线程已经不再引用替换的数据。接入实际游戏写入前，需确认以下策略之一：

- 同一 EXE 启动独立监护进程，处理主程序崩溃后的恢复；仍不能承诺监护进程也被结束时清理。
- 保证显式关闭和正常退出的恢复；被强制结束后通过退出游戏恢复。

两种策略均需确定安全的数据回收时机；不能仅凭一个定时器释放游戏仍可能引用的内存。

### 离线核验发现

- 全局格挡表 `GoWR.exe + 0x6099640` 有 **32 槽**；仅在有效战斗栈/动作层路径中才会被查询。
- `tActionBlock + 0x20` 必须要求 `TAG_CAN_PARRY`；将该字段设为全位掩码会接受无招架标签的命中。
- DCB 重定位基点是文件偏移 `0x4C0`，运行时主角数据入口对应文件偏移 `0x570`。
- 原始动作表中猛攻盾 `0x5DC` 的近战弹反目标包含 `1008`，未发现规格所列的 `2456` 路由。
- `0xAC9690` 是 `0xAC9400` 函数内部地址，不能直接作为函数入口调用。

挂载探针没有执行完整的 `d19b00 → b38690 → b36a70` 命中与分支链路，
也未验证菜单、过场、船只或五种盾牌的完整行为；它们不等同于规格中的 EMU-01～09 验收。
