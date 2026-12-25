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

窗口照 7-Zip 文件管理器排：菜单 + 工具栏 + `归档:` 地址行 + 条目列表 + 状态条。

```
文件(F) 编辑(E) 查看(V) 书签(A) 工具(T) 帮助(H)
[添加] [解压] [测试] [复制] [移动] [删除] [信息]
归档: C:\downloads\out.7z                    [v] [...]
名称                大小      压缩后    修改时间          属性
..                                      2026-12-25 23:00
sub                             0  ...
a.txt                          12  ...  2026-12-25 23:00  ...A.
就绪 | 3 个对象
```

| 操作 | 怎么做 |
| --- | --- |
| 打开归档 | `文件 → 打开`（`Ctrl+O`），或把归档拖到窗口上；支持 7z/zip/tar/gz/bz2/xz/lzma/iso/.001 |
| 浏览子目录 | 双击目录进入，双击 `..` 或按 `Backspace` 回上一级 |
| 打开文件 | 双击文件：先解到 `%TEMP%\7zx`，再交给系统为该类型登记的程序 |
| 解压 | `解压`：默认目标在归档旁边、以归档名建文件夹，弹框可另选；只解选中项时先多选 |
| 校验 | `测试`：跑全量 CRC（7z 与只读格式都支持） |
| 建包 / 追加 | `添加`：选一个文件夹，整树压进当前归档（默认 7z，包已存在则更新） |
| 删除条目 | 选中后 `编辑 → 删除`（`Del`） |
| 输口令 | `编辑 → 密码`，作用于 7zAES 加密包与 `-mhe` 加密头 |
| 刷新 / 排序 | `查看 → 刷新`（`F5`）、按名称/大小/时间排序 |
| 全选 / 反选 | `编辑 → 全选`（`Ctrl+A`）、`全部不选`、`反向选择` |
| 书签 | `书签 → 添加书签`（`Ctrl+B`）/ `清除书签`，最多 8 条，存在注册表 |
| 选项 | `工具 → 选项`：系统 / 7-Zip / 文件夹 / 编辑器 / 设置 / 语言 六页 |
| 语言 | `工具 → 选项 → 语言`：自动（跟随系统）/ 简体中文 / English，立即重建窗口 |
| 右键菜单 | `帮助 → 安装资源管理器菜单` / `卸载…`，等价 `7zx reg` / `7zx unreg` |
| 看版本 | `帮助 → 关于 7zx` |
| 中断 | 状态条的取消键或关窗口；已解出的文件保留 |

**中文界面说明**：界面字符串内置简体中文，但 Win32 的 ANSI 窗口管理器按系统代码页绘制文本，所以中文界面要求系统 ANSI 代码页为 936（即中文版 Windows 95/98/ME/2000/XP/Vista/7/8/10/11）。英文系统上会自动使用英文界面，也可以在「选项 → 语言」里手动切。

**列表控件**：优先在运行时 `LoadLibraryA("comctl32.dll")` 取 `SysListView32`（XP 那种带列头的外观）；Win95 初版等没有 comctl32 的系统自动退回 `LISTBOX` 平铺模式，功能不受影响。

## 3. 命令行## 3. 命令行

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

### 只读格式（zip / tar / gz / bz2 / xz / lzma / ISO / .001）

`l`、`t`、`x`、`e` 对下列容器与 7z 同语义，命令格式完全一样：

| 扩展名 | 内容 | 说明 |
| --- | --- | --- |
| `.zip` | stored / deflate / zip64 | 读中央目录；不支持 zipcrypto/AES 加密项（会明确报错） |
| `.tar` | 标准 tar | 含 GNU 长名与 pax 头 |
| `.gz` `.tgz` | gzip | `.tgz` 自动按 tar 继续解开 |
| `.bz2` `.tbz` `.tbz2` | bzip2 | `.tbz2`/`.tbz` 自动按 tar 继续解开 |
| `.xz` `.txz` | xz（CRC32/CRC64/SHA-256/none） | `.txz` 自动按 tar 继续解开 |
| `.lzma` | 裸 LZMA 流 | 解出的名字取归档名去掉 `.lzma` |
| `.iso` | ISO 9660（含 Joliet） | 目录树按原样展开 |
| `.001` | 分卷 | 自动枚举 `.001…` 拼接，再按内容识别内层格式（7z 交给主引擎） |
| `.z` `.cpio` | 探测 | 解出单文件流 |

```bat
7zx l  photos.zip                  :: 列目录
7zx t  photos.zip                  :: 校验 CRC
7zx x  photos.zip -oD:\out          :: 解包（保留目录结构）
7zx e  dist.tar.gz -oD:\flat        :: 摊平解包
7zx l  disc.iso                    :: ISO 目录
7zx x  backup.7z.001 -oD:\restore   :: 分卷
```

建包仍然只有 7z 一种格式（`a` / `u` / `d` / `rn` 只认 7z）。只读打开的范围这次扩到了：**ZIP、TAR、gz、bz2、xz、lzma、Zstandard、ISO、CAB（store/MSZIP/LZX）、RAR 4.x、LHA/LZH、ar/.deb、cpio、.Z** 与 `.001` 分卷。

```bat
7zx l  setup.cab                    :: CAB 目录
7zx x  old.rar   -oD:\old           :: RAR 4.x 解包
7zx x  pkg.deb   -oD:\pkg           :: deb 里的成员
7zx t  log.txt.zst                  :: Zstandard 校验
7zx x  initrd.cpio -oD:\initrd       :: cpio（newc / crc / odc）
7zx x  old.log.Z   -oD:\log          :: Unix compress
```

**RAR5 的压缩成员（`-m1..-m5`）、MSI、CHM、WIM、RPM、XAR 与各类磁盘镜像仍未实现**（RAR5 的容器与 `-m0` store 成员已经能打开），这些请用 7-Zip 本身打开。RAR 里用 PPMd 压缩的成员、加密头（`-hp`）会给明确提示而不是静默出错。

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
