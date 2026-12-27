# NavyMusicPlayer

[English](README.md) · 简体中文

NavyMusicPlayer 可以在同一个播放列表中播放 WAV、FLAC 和 MIDI 文件。
Linux 和 Nanos-lite 都能播放 WAV 和 FLAC。播放 MIDI 需要 NEMU 的 SC-55 合成器。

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

**只有播放 MIDI 才需要这一步。** 请自备 SC-55 v1.21 ROM，编译 NEMU 前先在主机上运行
`bash scripts/setup-doom-sc55.sh --rom-dir /path/to/roms`。ROM 无需放入客户机镜像。

按[快速开始](../../../README.zh-CN.md#快速开始)配置 RV64，安装[交叉编译工具链](../../tests/toolchain-test/README.md)。
将音乐放到 `navy-apps/fsimg/share/music/` 并[备份原有数据](../../README.md#文件系统镜像)后，
用以下命令重建 FAT32 镜像并直接启动播放器。

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=NavyMusicPlayer FS_MODE=fat32 NEMUFLAGS=-b update run
```

如需用 `NANOS_INIT=nwm` 启动，请按[桌面启动说明](../../../README.zh-CN.md#启动桌面)操作。
沿用已有镜像时可去掉 `update`。如果只改了曲库，可[重新打包镜像](../../../guide/devices.zh-CN.md#磁盘)，保留已安装的应用。

## 支持的文件

- **MIDI** 支持不超过 2 MiB 的 SMF 0 和 1 格式文件（`.mid`、`.midi`）。
  左键点击通道可静音，右键点击可独奏，按 **C** 恢复全部通道。
- **WAV 和 FLAC** 支持 8–192 kHz 的单声道和立体声。WAV 支持未压缩的整数 PCM 和 32 位浮点采样，
  FLAC 支持原生 `.flac` 文件。

在客户机终端中运行 `/bin/NavyMusicPlayer /share/music` 可打开目录，传入完整文件路径即可直接播放。
在 Nanos-lite 中浏览目录需要 FAT32。

## 测试与许可

在主机运行 `make -C navy-apps/apps/NavyMusicPlayer/tests check`，无需 ROM 或音乐文件。

[DM Sans 和 Noto Sans CJK JP 点阵](assets/README.md)沿用 [SIL 开放字体许可证 1.1](assets/OFL.txt)。
请随字体保留版权声明和许可全文。发布播放器或磁盘镜像时，请随包附上可直接阅读的
`OFL.txt` 和 [`COPYING.Xiph`](assets/COPYING.Xiph)。
