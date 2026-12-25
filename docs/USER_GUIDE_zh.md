# 7zx 操作手册

面向使用者的完整说明：装、用、每个开关、每个按钮、版本注入与排错。
想了解内部实现请看 [DESIGN.md](DESIGN.md)，想查系统兼容看 [COMPATIBILITY.md](COMPATIBILITY.md)。

## 1. 安装

发布包 `7zx-<版本>-win32.zip` 里有四个文件，**必须放在同一个目录**：

| 文件 | 作用 |
| --- | --- |
| `7zx.exe` | 命令行前端（控制台） |
| `7zxui.exe` | 图形前端 |
| `7zxsfs.exe` | 自解压桩，`-sfx` 打包时被复制进产物 |
| `7zxshellext.dll` | 资源管理器右键菜单扩展，由 `7zx reg` 注册 |

没有任何安装程序：解压即用，不写注册表（除非你执行 `7zx reg`），不留后台进程。
目录可以随便放，**但移动目录后要重跑一次 `7zx reg`**（注册表里存的是 DLL 绝对路径）。

## 2. 图形界面（`7zxui.exe`）

窗口布局照 7-Zip 文件管理器：

```
[ Open... ] [ Add... ] [ Extract ] [ Test ] [ Cancel ]
路径栏:  D:\downloads\out.7z
┌ 树 ──────┐ ┌ 列表 ────────────────────────────┐
│ out.7z   │ │ 名称        原始大小   压缩后     │
│  └ data  │ │ a.txt            12        14     │
│      └sub│ │ [sub]                             │
└──────────┘ └──────────────────────────────────┘
日志区（等同控制台输出）
状态 / 进度条
```

| 操作 | 怎么做 |
| --- | --- |
| 打开包 | `Open...`，或把 `.7z` 直接拖到窗口上 |
| 浏览子目录 | 左侧树点目录，右侧只列该层；目录显示为 `[name]` |
| 解压 | `Extract`：默认解到"包同级目录\包名"；按住时弹目录选择框可换目标 |
| 只解一部分 | 列表里 Shift/Ctrl 多选，再点 `Extract`——只解选中项 |
| 建包 / 追加 | `Add...` 选一个文件夹，整树压进当前包（包已存在则更新） |
| 校验 | `Test`，跑全量 CRC |
| 删除条目 | 选中后 `Archive → Delete selected`（多选可一次删多条） |
| 输口令 | `Password:` 输入框，作用于解压/校验，支持 `-mhe` 加密头 |
| 拖出 | 在选中项上按住左键拖到资源管理器窗口，得到真实文件（先解到 `%TEMP%\7zx-drag`） |
| 中断 | `Cancel` 或关窗口；已解出的文件保留 |
| 右键菜单开关 | `Help → Install Explorer menu / Remove Explorer menu` |
| 看版本 | `Help → About 7zx` |

树形视图依赖 `comctl32.dll`：Win95 初版可能没有，这时自动退回单列表平铺模式，功能不受影响。

## 3. 命令行

```
7zx.exe <命令> <包> [文件...] [开关...]
```

### 命令一览

| 命令 | 用法 | 说明 |
| --- | --- | --- |
| `a` | `7zx a out.7z data\` | 建包；包已存在则追加/更新同名条目 |
| `u` | `7zx u out.7z data` | 更新：新增 + 变更（解包→改树→重建，失败不动原包） |
| `d` | `7zx d out.7z "data\tmp\*"` | 删除匹配条目 |
| `rn` | `7zx rn out.7z a.txt b.txt` | 重命名，成对给参数 |
| `l` | `7zx l out.7z [-slt]` | 列目录 |
| `t` | `7zx t out.7z` | 校验 CRC |
| `x` | `7zx x out.7z -oD:\dst` | 保留完整路径解包 |
| `e` | `7zx e out.7z -oD:\dst` | 摊平（不带目录）解包 |
| `-version` | `7zx -version` | 版本 / 构建号 / 引擎版本 |
| `reg` / `unreg` | `7zx reg` | 安装 / 移除资源管理器右键菜单 |

### 常用开关

| 开关 | 作用 |
| --- | --- |
| `-mx=0..9` | 压缩等级，0 = 仅存储 |
| `-md=16m` | 字典大小 |
| `-mfb=64` `-mc=…` `-ms=off` | 快字节数 / 匹配循环 / 关闭固实 |
| `-m0=…` `-m1=…` `-m2=…` | 显式指定 coder 链，如 `-m0=BCJ -m1=LZMA2:d=16m` |
| `-mo=6` | PPMd 的 order |
| `-mhc=on` | 压缩头部 |
| `-mhe=on` | 加密头部（文件名也加密） |
| `-pPASSWORD` | 口令（编解码双向） |
| `-v10m` | 分卷，每卷 10 MB |
| `-mmt=4` | 多线程（NT 系生效，Win9x 自动单线程） |
| `-si[name]` | 从 stdin 读数据建包 |
| `-sfx` | 产出 `.exe` 自解压包 |
| `-o目录` | 输出/解压目录 |
| `-y` | 全部确认默认是 |
| `-r` | 递归 |
| `-w目录` | 工作目录（临时文件位置） |
| `-x!掩码` `-i!掩码` | 排除 / 包含 |
| `-sdel` | 打包成功后删源文件 |
| `-so` | 解到 stdout |
| `-slt` | 机器可读列表 |
| `-bb=1..3` | 日志级别 |
| `-t7z` | 指定格式（只支持 7z） |
| `@list.txt` | 从文件读参数 |

### 例子

```bat
:: 高强度压缩整个目录
7zx a -mx=9 -md=32m backup.7z D:\work

:: 可执行文件加 x86 过滤器
7zx a prog.7z prog -m0=BCJ -m1=LZMA2:d=16m

:: 加密 + 加密文件名
7zx a -pSECRET -mhe=on private.7z D:\secret

:: 解加密包（口令错会报 CRC Failed）
7zx x private.7z -pSECRET -oD:\out

:: 分卷 100 MB
7zx a -v100m big.7z D:\video
7zx x big.7z.001 -oD:\video        :: 只给第一卷，后续自动找

:: 自解压
7zx a -sfx setup.exe D:\payload

:: 从管道建包
type big.bin | 7zx a out.7z -si=big.bin

:: 只解 data 下的 txt
7zx x out.7z "data\*.txt" -oD:\dst
```

## 4. 资源管理器右键菜单

`7zx reg` 之后：

| 右键对象 | 菜单项 | 行为 |
| --- | --- | --- |
| `.7z` 文件 | `Extract with 7zx here` | 解到当前目录 |
| `.7z` 文件 | `Extract to "<包名>\"` | 解到以包名新建的子目录 |
| 文件夹 / 驱动器 / 任意文件 | `Add to "<名字>.7z"` | 在旁边建同名 7z 包 |

注册表位置：`HKCR\CLSID\{B7C1F0A2-9D31-4B6E-9E52-7A5C3F1D2B10}\InprocServer32`，
再挂到 `HKCR\*\shellex\ContextMenuHandlers\7zx`、`HKCR\Directory\shellex\…`、`HKCR\Drive\shellex\…`。
`7zx unreg` 会把这些键删干净。老系统上若装着别的 7-Zip，可能出现两条 7z 菜单，属正常。

## 5. 版本号注入

版本号不进源码，构建时注入，三个出口一次改完：

```
VERSION                 # 两行：1.7.0 / build=10
build/version_gen.py    # 唯一入口
  --set 1.8.0           # 改版本号并写回 VERSION（build 号自动 +1）
  --build 17            # 只改构建号
  --date 2026-12-25     # 只改构建日期（默认今天，UTC）
  --print               # 打印当前值
```

生成物：
- `src/version_gen.h` → `-version` 打印的 `Z7X_VERSION_STRING / BUILD_NUMBER / BUILD_DATE / ENGINE_VERSION`；
- `src/res/version_info.rc` → PE 的 `VERSIONINFO` 资源，资源管理器"属性 → 版本"里能看到。

同一个版本号同时出现在 CLI 输出和 PE 资源里，不会出现两处不一致。

## 6. 退出码

| 码 | 含义 |
| --- | --- |
| 0 | 成功 |
| 1 | 命令行用法错误 / 未知开关 |
| 2 | 操作失败（归档打不开、没有要压的文件、CRC 不过、写盘失败、口令错） |

## 7. 排错

| 现象 | 排查 |
| --- | --- |
| 双击没反应 | 确认四个文件在同一目录；`7zxui.exe` 需要 `7zx.exe` 同目录才能干活 |
| Win95/98 上提示缺导出 | 你用的是自己编的版本且没编 `src/os/win9x_compat.c`；官方发布包已处理 |
| 中文名变 `?` | 无 CRT 纯 ANSI 实现，非中文代码页下的已知限制 |
| 右键菜单不出现 | 重跑 `7zx reg`；确认 DLL 没被挪走；老系统建议注销再登录 |
| `-sfx` 报错 | 需要 `7zxsfs.exe` 和 `7zx.exe` 在同一目录 |
| 解加密包报 CRC Failed | 口令错（或包损坏）；确认没有多打空格 |
| `-v` 只生成一卷 | 数据量没超过 `-v` 的值，属正常 |
| 解出来的文件被覆盖吗 | 同名自动加序号，不覆盖 |
