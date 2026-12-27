# NMidi · SC-55 MIDI 播放器

[English](README.md) · 简体中文

NMidi 是独立的 Navy 图形应用，可以浏览和播放客户机文件系统中的 MIDI 文件。
它通过 `/dev/sc55` 发送 MIDI 事件并读取合成的立体声 PCM，再通过 `/dev/audio` 播放。
它和 Doom 共用 `libscore` 中的乐谱解析代码，运行时无需 Doom 或 WAD 文件。

## 直接运行已有的 RV64 镜像

如果已构建相互匹配的 NEMU 可执行文件、Nanos-lite 内核和包含 NMidi 的 FAT32 镜像，
在仓库根目录运行以下命令即可启动。这样会沿用现有镜像和已安装的应用，无需重新构建。

```bash
source scripts/setup-env.sh
unset NEMU_DISABLE_JIT
"$NEMU_HOME/build/riscv64-nemu-interpreter" -b \
  "$PWD/nanos-lite/build/nanos-lite-riscv64-nemu.bin"
```

环境脚本设置 `NAVY_HOME`，NEMU 据此打开 `navy-apps/build/ramdisk.img`。
启动入口由内核决定。用 `NANOS_INIT=nmidi` 构建的内核会直接启动播放器，
用 `NANOS_INIT=nwm` 构建的内核则会打开启动器，请选择 **SC55 MIDI**。

启用 JIT 后，可执行文件仍叫 `riscv64-nemu-interpreter`。
启动日志中出现 `jit: RISC-V64 native code arena` 表示 JIT 已启用。

## 首次配置或重建

以下命令均在仓库根目录的 Bash 中运行。请准备匹配的 RV64 工具链，启用 SDL 图形显示、
鼠标输入和音频输出，并关闭 `CONFIG_AUDIO_DUMMY`。

### 准备合成器

每次打开新终端后，先执行第一行。如果尚未配置 SC-55 后端，
请在**构建 NEMU 之前**运行第二行，将路径替换为你自己的 SC-55 v1.21 ROM 目录。

```bash
source scripts/setup-env.sh
bash scripts/setup-doom-sc55.sh --rom-dir /path/to/roms
```

[配置脚本](../../../scripts/setup-doom-sc55.sh) 会获取缺少的源码并校验 ROM。
NEMU 默认从主机上的 `navy-apps/apps/doom/game/sc55/` 读取 ROM。
已有后端时，也可以将 `NEMU_SC55_ROM_DIR` 指向主机上的其他 ROM 目录。
ROM 无需放进客户机镜像。

### 配置 NEMU

已有匹配配置时可跳过以下两条命令。加载 SDL 预设会覆盖当前配置，且默认不开启 JIT。

```bash
make -C nemu riscv64-am-sdl_defconfig
make -C nemu menuconfig
```

在 x86-64 主机上，建议在 `menuconfig` 的 **RISC-V64 execution acceleration** 中启用
**Enable RISC-V64 x86-64 JIT**（`CONFIG_RV64_JIT=y`）。
环境脚本打印的是 RV32 默认值，下面的构建命令会显式选择 RV64。

### 添加音乐并构建客户机镜像

将 `.mid` 或 `.midi` 文件复制到 `navy-apps/fsimg/share/music/`，目录不存在时请先创建。
压缩包请先解压，可以保留原有的子目录结构和中文、日文名称。
添加、移除或替换文件后，需要重新运行 `update`。

**运行 `update` 前**，请另存 `navy-apps/fsimg/` 下 `bin/`、`share/games/`、
`share/slides/` 和 `tmp/` 中手工添加的文件。Navy 会重建这些目录，按选定的应用列表
重新安装程序，并替换磁盘镜像。`share/music/` 会保留。只存在于旧磁盘镜像中的改动会丢失。

要直接进入播放器，构建只包含 NMidi 的应用镜像。

```bash
unset NEMU_DISABLE_JIT
make -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nmidi FS_MODE=fat32 NEMUFLAGS=-b update run
```

要和其他应用一起使用 NMidi，请改用下面的命令构建默认 [NWM 镜像](../../../nanos-lite/NWM.md)。

```bash
unset NEMU_DISABLE_JIT
make -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b update run
```

自定义应用列表时，请将 `nmidi` 加入 `NAVY_APPS`。播放器内置界面字体，
NWM 自身还需要客户机里的 `/share/fonts/Courier-7.bdf` 和 `/share/fonts/Courier-8.bdf`。

## 浏览和播放

启动时优先打开 `/share/music`，无法打开时回到根目录 `/`。点击目录进入，点击文件播放。
界面显示已播放时间、总时长、SMF 格式、音轨数和时间基准。右上角的键盘图标可打开快捷键帮助。

- **文件列表**　在列表上滚动滚轮，每次滚动三行，保留当前选择和播放曲目。
  用导航键可将选中行带回视野。紫色底标记当前选择，绿色曲名标记已加载的文件，播放时左边的四根绿柱会跳动。
- **跳转预览**　指向进度条可预览时间。按住左键拖动，绿色进度条、手柄和时间会跟随鼠标，
  移出轨道仍可拖动。松开左键才会跳转一次，按 **Esc** 取消。预览期间原曲继续播放，暂停时跳转会保持暂停。
- **鼠标与控件**　按钮和列表项会在悬停和按下时高亮。空白处显示箭头，控件上显示指向手，
  进度条上显示张开的手掌，拖动时变成握拳。点击音量数字可静音或恢复，点击速度数字可恢复原速。
- **通道控制**　上方的 16 根指示条显示各 MIDI 通道最近的音符力度。左键点击某个通道可静音或取消静音，
  右键点击可独奏，再次右键点击同一通道可恢复全部通道。切歌时保留静音设置。
  点击 **Channels** 旁的复位图标或按 **C** 可清除设置。取消静音后，该通道从下一个音符开始发声。

播放列表取自当前曲目所在目录，按文件名排序。浏览其他目录不会改变播放列表。
顺序播放到最后一首时停止，手动切歌可以首尾循环。文件读取或解析失败时会显示错误，保留已加载的曲目。

也可以在客户机终端中传入一个目录或文件路径，例如 `/bin/nmidi /share/music` 或
`/bin/nmidi /share/music/test.mid`。扁平文件系统只能用完整路径打开文件。
要浏览目录和按目录连续播放，请使用 FAT32。

### 键盘快捷键

| 按键 | 操作 |
| --- | --- |
| ↑ / ↓，Page Up / Page Down，Home / End | 移动选择、翻页、跳到首尾 |
| Enter / Backspace / F6 | 打开所选条目、返回上级、刷新目录 |
| 空格 / S | 播放或暂停、停止并回到曲首 |
| P / N | 上一首、下一首 |
| ← / → | 后退或前进 5 秒 |
| R | 依次切换顺序播放、单曲循环和目录循环 |
| `-` / `=`，M | 每次调节 5% 音量、静音或恢复 |
| `[` / `]`，0 | 每次调节 10% 速度、恢复原速 |
| C | 恢复全部通道 |
| H / Q | 开关帮助、直接退出 |
| Esc | 优先取消拖动，其次关闭帮助，其他情况下退出 |

## 支持的格式和 UTF-8 文件名

支持不超过 2 MiB、时长非零的标准 MIDI 文件（SMF 0 和 1），包括变速、
PPQN 和 SMPTE 时间基准，以及 SysEx。播放速度可在 50% 到 200% 之间调节，变速不改变音高。

Nanos-lite 枚举和查找 FAT32 镜像中的文件时会把长文件名从 UTF-16LE 转成 UTF-8。
播放器按字符测量和裁剪显示文字，保留完整路径用于打开文件。
字库覆盖常用汉字、日文假名和韩文。缺少字形的字符显示为 `?`，仍能用原路径打开。

- 每个文件名或目录名最多 260 个 UTF-8 字节。损坏或超出上限的长名称回退到 8.3 短名，
  旧短名仍可用于查找。
- 播放器的完整路径最多 511 字节。文件系统只对 ASCII 字母忽略大小写。
  请在主机上整理多语言文件名后再生成镜像。客户机内新建文件或改名时仍需使用 ASCII 名称。

## 音频和显示

播放器按每块 512 帧提交 32 kHz、16 位有符号立体声 PCM，目标缓冲量最多三块（48 毫秒）。
暂停时保留合成器状态。跳转后，固件先接收音色和控制器设置，再重新触发持续音。
包络与混响可能和连续播放略有差异。

界面最小为 380×240 像素，画布达到 760×480 时自动使用两倍尺寸。
调整大小、最大化或恢复 NEMU 窗口时，即使 NMidi 处于空闲状态，也会自动重绘上一次提交的画面。
NEMU 按客户机的宽高比缩放并居中显示，客户机分辨率和主机鼠标指针的尺寸保持固定。

播放时约每 33 毫秒检查一次进度和通道变化。鼠标和键盘操作会立即触发检查。
播放器通常只提交有变化的水平区域或列表行，画面不变时无需写入帧缓冲。

### 如何读懂代码中的常量

| 示例 | 含义 | 定义位置 |
| --- | --- | --- |
| `mint = 0x70e6c4` | 当前曲目和跳转预览使用的薄荷绿。红、绿、蓝三个分量依次为 `70`、`e6`、`c4`，边缘透明度由画布单独计算。 | [界面调色板](view.cpp) |
| `0x91` | 高四位表示消息类型。这里是按键消息 `MIDI_NOTE_ON`（`0x90`）。低四位是通道索引 1，对应界面上的第 2 通道。力度为零时表示松键。 | [MIDI 消息类型](../../libs/libscore/include/navy_score.h) |
| `FRAMEBUFFER_SET_CURSOR` | 应用向设备写入一个 4 字节的光标编号。请求号 `0x40044e04` 依次编码了写入方向、长度 4、Navy 组名 `N` 和请求序号 4。 | [光标命令](../../libs/libos/include/sys/framebuffer.h) 和 [请求号布局](../../libs/libos/include/sys/ioctl_request.h) |

## 故障排查与测试

| 现象 | 处理方法 |
| --- | --- |
| `SC-55 busy` | 停止或退出占用设备的播放器。暂停仍会占用合成器。 |
| `Check SC-55 backend and ROMs` | 检查主机上的后端、ROM 目录和 NEMU 日志。如果在编译后才配置后端，请重新构建 NEMU。 |
| `No /dev/sc55 - run on NEMU` | 原生 Navy（`ISA=native`）可检查界面和文件浏览。完整播放请使用运行在 NEMU 上的 Nanos-lite。 |
| 没有声音 | 检查主机 SDL 音频输出、`CONFIG_AUDIO_DUMMY`，以及 `SDL_AUDIODRIVER` 是否设为了 `dummy`。 |
| 个别曲目接近结尾时无声 | 进度条包含休止时间，最后一个音符结束后可能还有一段静音。可从曲首连续播放到同一位置进行对照。 |
| 放大后画面停在左上角，点击才刷新 | 在仓库根目录运行 `make -C nemu` 重新编译主机端，退出后重新启动 NEMU。可运行 `bash tools/check-nemu-mouse-resize-axis.sh` 检查静止画面重绘和鼠标坐标。 |
| 找不到新加入的曲目 | 核对 `fsimg/share/music/` 下的文件位置，并用 `update` 重建镜像。 |

排查卡顿时，在启动 NEMU 前执行 `export NEMU_AUDIO_STATS=1`。
观察连续播放期间一个完整的 5 秒统计周期内的 `underruns` 计数。
暂停时播放器会停止送出音频，切歌和跳转时会重新初始化 SC-55。这些间隔也可能计入 `underruns`。

在仓库根目录运行以下主机测试，覆盖目录浏览、MIDI 解析、播放时序、跳转、设备异常、
快捷键、鼠标操作和不同尺寸下的界面。测试使用合成数据，无需 ROM 或音乐文件。

```bash
make -C navy-apps/apps/nmidi/tests check
```

## 重新生成字体资源（可选）

常规构建直接使用内置的两份点阵。[DM Sans 可变字体](https://github.com/googlefonts/dm-fonts/blob/d0520ba03bd780f5dccb3024854463d44f699b78/Sans/fonts/variable/DMSans%5Bopsz,wght%5D.ttf)
提供可打印的 ASCII 字形，[Noto Sans CJK JP 2.004](https://github.com/notofonts/noto-cjk/blob/Sans2.004/Sans/OTF/Japanese/NotoSansCJKjp-Regular.otf)
提供基本多文种平面内的补充字形。后者以 16×16、每像素 2 位的格式存储，按码位直接查找。
[SIL Open Font License 1.1](assets/OFL.txt) 随字形一起嵌入程序。

只有重新生成时才需要在主机安装 FreeType 开发包和 `pkg-config`。
在 `navy-apps/apps/nmidi/` 目录运行以下命令，传入上面链接的字体文件。

```bash
cc -std=c17 -O2 assets/pack.c $(pkg-config --cflags --libs freetype2) -o /tmp/nmidi-pack
/tmp/nmidi-pack /path/to/DMSans.ttf > /tmp/nmidi.4bpp && cp /tmp/nmidi.4bpp assets/dm-sans.4bpp
cc -std=c17 -O2 assets/pack-unicode.c $(pkg-config --cflags --libs freetype2) -o /tmp/nmidi-pack-unicode
/tmp/nmidi-pack-unicode /path/to/NotoSansCJKjp-Regular.otf > /tmp/nmidi.2bpp && cp /tmp/nmidi.2bpp assets/noto.2bpp
```
