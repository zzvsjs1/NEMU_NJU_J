# NavyMusicPlayer

[English](README.md) · 简体中文

NavyMusicPlayer 可以在同一个播放列表中播放 WAV、FLAC 和 MIDI 文件。
Linux 和 Nanos-lite 都能播放 WAV 和 FLAC。在 NEMU 上播放 MIDI 可以选择 SC-55、SC-88Pro 或 SD-90。
播放器启动时音量为 100%。按 **M** 可静音，再按一次恢复静音前的音量。

## 在 Linux 上播放

把音乐放进 `navy-apps/fsimg/share/music/`，可以保留子目录和中文文件名。
准备好 GCC、G++、Make、Git 和 SDL2 开发包后，在仓库根目录的 Bash 中运行以下命令。
首次编译会下载 [libFLAC 1.5.0](../../libs/libflac/Makefile)。

```bash
source scripts/setup-env.sh
make -C navy-apps/apps/NavyMusicPlayer ISA=native run
```

点击文件即可播放，拖动进度条可以跳转。播放器按当前曲目所在目录的文件名顺序播放，浏览其他目录不会改变播放列表。
按 **H** 查看全部快捷键。

| 按键 | 操作 |
| --- | --- |
| ↑ / ↓、回车、退格 | 选择、打开、返回上级目录 |
| 空格、S | 播放或暂停、停止 |
| P / N、← / → | 上一首或下一首、后退或前进 5 秒 |
| R | 切换顺序播放、单曲循环和目录循环 |
| `-` / `=`、M | 调节音量、切换静音 |
| `[` / `]`、0 | 调节速度、恢复原速 |
| Q | 退出 |

## 在 NEMU 上播放

只播放 WAV 和 FLAC 时，可以直接跳到[启动播放器](#启动播放器)。

### 配置 MIDI 音源（可选）

**只有播放 MIDI 才需要准备音源。** 两种后端均可选，也可以同时安装。ROM 只保存在主机上。

| 按键 | 音源 | 客户机设备 | 采样率 | MIDI 输入 |
| --- | --- | --- | --- | --- |
| **1** | SC-55（默认） | `/dev/sc55` | 32 kHz | A |
| **2** | SC-88Pro | `/dev/sc88pro` | 32 kHz | A、B |
| **3** | SD-90 | `/dev/sd90` | 44.1 kHz | A、B |

点击标题栏中的型号或按 **D** 可循环切换音源。播放 WAV 或 FLAC 时切换只影响下一首 MIDI。
播放 MIDI 时，旧音源已排队的音频会在新音源启动期间继续播放。首次启动固件可能需要稍等片刻。
切换音源或跳转时，播放器会恢复通道设置，并重新触发目标位置仍在持续的音符。包络和效果器会重新开始，长音的衔接可能听得出来。

SC-55 使用自备的 v1.21 ROM，编译 NEMU 前运行 `bash scripts/setup-doom-sc55.sh --rom-dir /path/to/roms`。
SC-88Pro 和 SD-90 需要 Git、CMake 3.16 或更高版本、支持 C++20 的编译器和 zlib 开发包。在仓库根目录运行以下命令。

```bash
bash scripts/setup-scemu.sh --rom-dir "/path/to/Complete - Emulator"
```

目录中可只放其中一套，也可两套都放。波形文件需要按[音源芯片的地址顺序](https://github.com/superctr/sound-carcass/blob/master/docs/roms.md#descrambled-wave-roms)合并。

| 目录 | 程序 | 波形 |
| --- | --- | --- |
| `SC-88Pro/` | `sc88pro_control.bin` | `Combined Wave/sc88pro_wave.bin`（20 MiB） |
| `SD-90/` | `sd90_v1.03.bin` | `sd80wave.bin`（32 MiB，与 SD-80 共用） |

安装脚本校验后将 ROM 复制到 Git 忽略的 `nemu/tools/scemu/roms/`。在 WSL 下，只有安装时才需要访问 Windows 源目录。
如需临时改用其他目录，可设置 `NEMU_SCEMU_ROM_DIR`，目录结构同上。

两个安装脚本都会直接从 GitHub 拉取对应项目默认分支的最新提交。SC-55 使用
[Nuked-SC55](https://github.com/jcmoyer/Nuked-SC55)，SC-88Pro 和 SD-90 使用
[Sound Carcass](https://github.com/superctr/sound-carcass) 及该提交指定的 SLJIT 版本。
在配置好的环境中按需运行对应的安装脚本，再重新编译 NEMU，无需重新复制 ROM。

```bash
bash scripts/setup-doom-sc55.sh --source-only
bash scripts/setup-scemu.sh --source-only
make -C nemu
```

更新要求源码目录没有本地改动，并且可以快进到最新版本。脚本会先验证 SC-55 所需的补丁或下载匹配的 SLJIT 提交，再更新对应的模拟器源码。
首次在线更新会将 SC-55 旧版保留在 `navy-apps/apps/doom/sc55/upstream.0.7.0/`，
将此前解压安装的 Sound Carcass 源码保留在 `nemu/tools/scemu/upstream.archive/`。正常编译 NEMU 无需联网。

首次离线安装 Sound Carcass 时，可将 `SCEMU_ARCHIVE_DIR` 指向存有指定版本源码包 `sound-carcass.tar.gz` 和 `sljit.tar.gz` 的目录。
脚本会校验 SHA-256 摘要。设置此变量且已安装源码时，会沿用本地版本。

### 启动播放器

按[快速开始](../../../README.zh-CN.md#快速开始)配置 RV64，安装[交叉编译工具链](../../tests/toolchain-test/README.md)。
运行时需要能显示 SDL 窗口的图形环境，`python` 和 `python3` 都应指向 Python 3。部分应用依赖通过 SSH 拉取。

**请先备份客户机数据。** `update` 会[替换磁盘镜像并重建部分目录](../../README.md#文件系统镜像)。
将音乐放到 `navy-apps/fsimg/share/music/` 后，在同一个 Bash 终端中从仓库根目录运行以下命令，重建 FAT32 镜像并启动播放器。

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=NavyMusicPlayer FS_MODE=fat32 NEMUFLAGS=-b update run
```

从单一 MIDI 设备的版本升级时，需要重新编译 Nanos-lite，并替换镜像中的播放器。
沿用已有匹配的镜像时可去掉 `update`。如果只改了曲库，可[重新打包镜像](../../../guide/devices.zh-CN.md#磁盘)，保留已安装的应用。

要保存这些[内核设置](../../../nanos-lite/README.md#kernel-configuration)，运行 `make -C nanos-lite menuconfig`。
选择 **RV64**、**Single Navy application or test** 和 **FAT32**，将程序名设为 `NavyMusicPlayer`。
用 `make -C nanos-lite showconfig` 查看保存的设置。

## 支持的文件

- **MIDI** 支持不超过 2 MiB 的 SMF 0 和 1 格式文件（`.mid`、`.midi`）。
  左键点击通道可静音，右键点击可独奏，按 **C** 恢复全部通道。
  双端口音源可点击端口标签或按 **B** 查看 A、B 各 16 个通道，两组同时播放。
  每条音轨默认使用端口 A，MIDI 端口元事件（`FF 21 01 pp`）将该音轨后续事件路由到 0 或 1。
  双端口音源忽略其他端口号，SC-55 保留原有的单端口合并方式。
- **WAV 和 FLAC** 支持 8–192 kHz 的单声道和立体声。WAV 支持未压缩的整数 PCM 和 32 位浮点采样，
  FLAC 支持原生 `.flac` 文件。

播放器的第一个参数可以是目录或完整文件路径，传入文件路径即可直接播放。
在 Nanos-lite 中浏览目录需要 FAT32。

## 测试与许可

在主机运行 `make -C navy-apps/apps/NavyMusicPlayer/tests check`，无需 ROM 或音乐文件。
装好两套新 ROM 并启用 NEMU 设备后，可运行 `make -C nemu check-scemu`，对比两台设备同时运行、分别运行以及不同分块下的 PCM 输出。
SC-55 可用 `make -C navy-apps/apps/doom -f tests/firmware_timing.mk check` 检查固件时序。
将命令中的测试文件分别换成 `tests/h8.mk` 和 `tests/pcm_voice.mk` 可检查指令和 PCM 实现。

可选的 [Sound Carcass](https://github.com/superctr/sound-carcass)
后端使用 [SLJIT](https://github.com/zherczeg/sljit)。
发布链接了该后端的 NEMU 时，请附上 `nemu/tools/scemu/upstream/LICENSE` 和
`nemu/tools/scemu/upstream/thirdparty/sljit/LICENSE` 中的许可声明。请勿随包分发专有 ROM。

[DM Sans 和 Noto Sans CJK JP 点阵](assets/README.md)沿用 [SIL 开放字体许可证 1.1](assets/OFL.txt)。
请随字体保留版权声明和许可全文。发布播放器或磁盘镜像时，请随包附上可直接阅读的
`OFL.txt` 和 [`COPYING.Xiph`](assets/COPYING.Xiph)。
