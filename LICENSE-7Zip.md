# 第三方组件、许可与商标说明

本项目（`7zx`）的自研代码以 **MIT** 协议发布，全文见 [LICENSE](LICENSE)。下面是与第三方相关的事实说明。

## 1. LZMA SDK 26.06（公有领域）

`third_party/lzma-sdk/` 是 Igor Pavlov 发布的 **LZMA SDK 26.06** 的纯 C 源码，**原样 vendor**，未改变许可，原始说明见 `third_party/lzma-sdk/License.txt`。

LZMA SDK 的许可是 **public domain**（公有领域），因此：

- 把它随本项目一起分发是允许的；
- 本项目在此之上以 MIT 分发**自研部分**是允许的；
- 公有领域代码不产生 MIT 的义务，但我们在 `LICENSE` 与本文件中如实标注了来源。

对 SDK 的唯一改动是两处带 `/* 7zx patch: … */` 标记的最小补丁（`C/7zDec.c` 里挂载 7zAES 与 BCJ2 folder 解码），补丁代码属于本项目，按 MIT 授权。

## 2. 与 7-Zip 官方的关系

- 7-Zip 官方应用的源码是 **LGPL-2.1+（含 unRAR 限制条款）**，且是 C++ / Unicode API / 现代 CRT。**本项目没有使用、没有修改、也没有分发 7-Zip 官方应用源码的任何部分。**
- 本项目只用到了官方发布的 **LZMA SDK**（公有领域，见上），并自行实现了 7z 容器的读写、命令行前端、图形界面、自解压桩与 Shell 扩展。
- 因此本项目**不是 7-Zip 的分支或衍生作品**，只是**文件格式兼容**的独立实现。互通性通过官方 `7zz` 的交叉验证来保证（见 `tests/run_tests.sh`）。
- **"7-Zip" 是 Igor Pavlov 的商标**。本项目名称是 **`7zx`**，不使用 7-Zip 的图标、不使用其商标作为产品标识，也不声称获得其背书；文档中出现 "7-Zip" 仅用于**指明兼容的格式与对照的官方实现**（nominative fair use）。
- 本项目不包含任何 RAR 解压代码（官方 7-Zip 的 unRAR 限制条款因此不适用）。

## 3. 其它

- `src/`、`tests/`、`docs/`、`Makefile`、`build/` 下的全部内容为本项目原创（AI 辅助生成，见 [docs/AI_DISCLOSURE.md](docs/AI_DISCLOSURE.md)）。
- 发布包中的 `7zx.exe` / `7zxui.exe` / `7zxsfs.exe` / `7zxshellext.dll` 均由本仓库源码构建，静态链接了 `libgcc`（GCC Runtime Library Exception，允许任意分发）。
- 未使用任何要求署名之外的第三方二进制。

## 4. 若你要再分发

1. 保留 [LICENSE](LICENSE)（MIT）与 `third_party/lzma-sdk/License.txt`；
2. 保留本文件，或在你自己的 NOTICE 中写明"包含 Igor Pavlov 的 LZMA SDK（public domain）"；
3. 不要用 "7-Zip" 给你的衍生作品命名或做商标性使用。
