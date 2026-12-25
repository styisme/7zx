# 贡献指南

## 开发环境

本仓库的构建与测试全部在 Linux 上完成，Windows 侧产物由交叉编译器生成：

```bash
sudo apt-get install gcc-mingw-w64-i686 binutils-mingw-w64-i686 zip make python3
make all && make test
```

如果要在 Windows 本机编译，用 MSYS2 的 `mingw-w64-i686-gcc`，`make win32` 同样可用。
运行时的冒烟测试在 Wine 6.0+ 下进行（`wine dist/7zx.exe`），GUI 用 `wine dist/7zxui.exe`。

## 源码分层

| 目录 / 文件 | 职责 |
| --- | --- |
| `third_party/lzma-sdk/C/` | 官方 LZMA SDK 26.06 纯 C 源码，**原样 vendor**，只允许编译适配 |
| `src/create.c` | 7z 容器写入：签名头、PackInfo/UnpackInfo/SubStreamsInfo/FilesInfo、32 字节头回填 |
| `src/extract.c` | 容器读取 + 解包 + 跨卷流拼接 |
| `src/update.c` | `u/d/rn`：解包到临时树 → 改树 → 重建，失败不动原包 |
| `src/aes7z.c` | 7zAES 属性解析、SHA-256 迭代 KDF、AES-256-CBC（编解码两侧） |
| `src/sfx.c` | 自解压打包与桩逻辑（签名扫描 + 起始头 CRC 校验） |
| `src/main.c` | 命令行解析与命令分派 |
| `src/os/plat_win.c` | Win32 无 CRT 平台层：入口、内存、控制台、文件、argv |
| `src/os/plat_posix.c` | Linux 主机平台层（只为跑测试存在） |
| `src/os/win9x_compat.c` | Win9x 缺失导出的兜底与原子操作内联汇编 |
| `src/ui/winui.c`, `src/ui/dragout.c` | 图形前端与拖出实现 |
| `src/shell/shellext.c` | 右键菜单 Shell 扩展 |

**修改 `third_party/lzma-sdk/` 的规则**：只允许加 `/* 7zx patch: … */` 标记的最小补丁（目前 `7zDec.c` 里挂了 7zAES 与 BCJ2），补丁必须有注释说明原因，且不能让该目录的代码依赖 `src/` 里的东西。

## 硬性约束（不要为了省事破坏）

1. **CLI 与 SFX 桩的导入表只能有 `KERNEL32.dll`**。新增 API 前先查 [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md)，Win95 没有的一律走 `LoadLibraryA` + `GetProcAddress`。
2. **不链 CRT**：没有 `malloc`/`printf`/`memcpy` 的 CRT 版本，用 `zx_alloc`/`zx_outs`/`zx_memcpy`。
3. **不用 W 版 API**，文件名走 ANSI + `MultiByteToWideChar(CP_ACP)`。
4. **PE 子系统版本保持 4.00**，`-march=i386`，不引入 CMOV/SSE。
5. **默认构建单线程**（`-DZ7_ST`）；多线程只加在 `SDK_MT` 那套源集上。
6. **界面文字全 ASCII**，中文只出现在文档里（Win9x OEM 代码页会打乱）。

## 测试要求

任何改动都必须 `make test` 全绿（当前 **130 项**，不设 `REF7Z` 时为 91 项）。涉及容器格式或 coder 链的改动，还要做官方交叉验证：

```bash
REF7Z=/path/to/official/7zz make test
```

约定：
- 新能力 → 在 `tests/run_tests.sh` 里加至少一条正例 + 一条反例（坏包 / 错口令 / 缺文件）。
- 格式相关 → 必须双向：我们建的包官方能解，官方建的包我们能解，且**字节完全一致**。
- 修 bug → 加一条能复现该 bug 的用例。
- 触到 GUI / Shell 扩展 → 附上 Wine 截图或 `tests/shellext_probe.cpp` 的输出。

## 版本号

不要手改 `src/version_gen.h` 或 `src/res/version_info.rc`，它们由脚本生成：

```bash
python3 build/version_gen.py --set 1.7.1    # 改版本号，build 号自动 +1
python3 build/version_gen.py --print
```

版本变更同时写进 [CHANGELOG.md](CHANGELOG.md)，`versionCode = MAJOR*10000 + MINOR*100 + PATCH`。

## 提交规范

- 一个提交只做一件事；格式相关改动单独成提交，方便回滚。
- 提交信息：`<范围>: <做了什么>`，范围用 `create` / `extract` / `ui` / `shell` / `sdk` / `build` / `docs`。
- 涉及行为变化时在提交信息里写清楚"旧行为 → 新行为"。
- 不要提交 `dist/`、`obj/`、临时归档（`.gitignore` 已覆盖）。

## 报告问题

请说明：Windows 版本（尤其 95/98/ME 与 XP）、命令行原文、归档能否用官方 7-Zip 正常处理、以及 `-bb=3` 的输出。
