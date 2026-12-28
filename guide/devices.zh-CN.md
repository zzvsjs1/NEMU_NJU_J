# NEMU 和 Navy 的设备

[项目首页](../README.zh-CN.md) · [English](devices.md)

NEMU 模拟硬件，抽象机（AM）负责读写设备寄存器，Nanos-lite 把设备作为文件提供给 Navy 应用。
在 Linux 上直接运行应用时，[Navy 适配层](../navy-apps/libs/libos/src/native.cpp)提供相同的输入、显示和 PCM 音频接口。

大多数应用使用 [NDL](../navy-apps/libs/libndl/include/NDL.h) 即可。
如果要直接控制设备，请引入 `<sys/ioctl.h>` 和下文对应的设备头文件。

## 键盘和鼠标

`/dev/keyboard` 和 `/dev/mouse` 各有一个独立的只读队列。
用 64 字节的缓冲区读取时，每次返回一条以换行符结尾的事件，没有事件时返回 0 字节。
`NDL_PollKeyboard()` 和 `NDL_PollMouse()` 只读取对应的队列。
独立运行时，`NDL_PollEvent()` 轮流优先检查键盘和鼠标。

| 记录 | 含义 |
| --- | --- |
| `kd RETURN`、`ku A` | 按下回车键、松开 A 键 |
| `mm X Y BUTTONS` | 移动指针 |
| `md BUTTON X Y BUTTONS` | 按下鼠标键 |
| `mu BUTTON X Y BUTTONS` | 松开鼠标键 |
| `mw DX DY X Y BUTTONS` | 滚动滚轮，`DX DY` 表示水平和垂直滚动量 |

`BUTTON` 可以是 `LEFT`、`MIDDLE` 或 `RIGHT`，对应的按下状态掩码分别为 1、2 和 4。
`X Y` 通常是屏幕坐标，[向 NWM 申请鼠标事件的应用](../navy-apps/apps/nwm/README.md#mouse-and-cursor)收到的是画布内坐标。
游戏模式下，Nanos-lite 读取键盘时会处理 F1–F5 切换应用的快捷键，因此只用鼠标的应用也要轮询键盘。

升级设备接口后请重新编译链接旧版 NDL 的程序。原先直接打开合并事件文件的程序应改用这两个队列或 `NDL_PollEvent()`。

## 显示

用 `O_WRONLY | O_CLOEXEC` 打开 `/dev/framebuffer`。接口定义见 [framebuffer.h](../navy-apps/libs/libos/include/sys/framebuffer.h)。

1. 用 `ioctl(fd, FRAMEBUFFER_GET_INFO, &info)` 查询可见区域的宽和高，结果写入 `FramebufferInfo`。
2. 每次写入前，用 `lseek` 定位到 `((off_t)y * info.width + x) * 4`。像素按行排列，格式为 `0x00RRGGBB`。
   如果矩形比屏幕窄，需要逐行定位和写入。查询和写入都不会改变偏移量。
3. 用 `NDL_SetCursor(shape)` 或 `ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape)` 切换鼠标指针。
   `shape` 是 `uint32_t` 类型的 `FRAMEBUFFER_CURSOR_*` 值，`FRAMEBUFFER_CURSOR_DEFAULT` 恢复主机默认指针。

非空写入超出可见区域，或偏移量、长度没有按 4 字节对齐时，写入失败并返回 `EINVAL`。
AM 可以通过 `AM_GPU_FBDRAW` 复制矩形区域。客户机分辨率为 400×300 或 800×600。
调整主机窗口大小或恢复窗口时，NEMU 保持客户机分辨率和画面比例，居中重绘最后一帧，即使应用没有提交新画面。

## 声音

### PCM 播放

用 `O_RDWR | O_CLOEXEC` 打开 `/dev/audio`，再用同一个文件描述符完成以下操作。
`AudioConfig` 的定义见 [audio.h](../navy-apps/libs/libos/include/sys/audio.h)。

| 调用 | 作用 |
| --- | --- |
| `ioctl(fd, AUDIO_SET_CONFIG, &cfg)` | 设置采样率 `freq`（Hz）、声道数 `channels`（1–8）和每次回调的帧数 `samples`（1–65,535）。成功后清空队列。 |
| `read(fd, &free_bytes, sizeof(free_bytes))` | 读取一个 `int32_t` 值，表示剩余空间的字节数。 |
| `write(fd, pcm, len)` | 写入本机字节序的 16 位有符号 PCM 数据，直到所有数据进入队列才返回。 |

AM 把采样数据写入与 SDL 音频回调共享的环形缓冲区。
切换前台应用时，恢复音频格式可能会丢弃排队中的数据。
排查卡顿时，可在启动前设置 `NEMU_AUDIO_STATS=1`，观察连续播放期间的 `underruns` 计数。

### MIDI 合成

NEMU 上的 Nanos-lite 为每台音源提供独立设备。参见[音源配置](../navy-apps/apps/NavyMusicPlayer/README.zh-CN.md#在-nemu-上播放)
和 [synth.h](../navy-apps/libs/libos/include/sys/synth.h)。已有 SC-55 程序仍可使用 [sc55.h](../navy-apps/libs/libos/include/sys/sc55.h)。

| 设备路径 | 型号 | 采样率 | MIDI 输入 |
| --- | --- | --- | --- |
| `/dev/sc55` | SC-55 | 默认 32,000 Hz，支持 8,000 到 `INT32_MAX` Hz | A |
| `/dev/sc88pro` | SC-88Pro | 32,000 Hz | A、B |
| `/dev/sd90` | SD-90 | 44,100 Hz | A、B |

1. 用 `O_RDWR | O_CLOEXEC` 打开对应路径。不同型号可以同时使用，重复独立打开同一设备返回 `EBUSY`。
2. 每个会话调用一次 `ioctl(fd, SYNTH_SET_SAMPLE_RATE, &rate)` 设置采样率。可用 `synth_model_path(model)`
   和 `synth_model_rate(model)` 获取设备路径和建议采样率。确认返回值为 0 后再传输数据。若遇到 `EIO`，请检查主机后端和对应型号的 ROM。
3. MIDI 默认写入 A 端口。双端口机型可用 `ioctl(fd, SYNTH_SET_PORT, &port)` 将后续写入切换到 A（0）或 B（1）。
   读取 16 位有符号立体声 PCM，每次读取的长度应是 4 字节的整数倍。
4. 各设备时钟独立。读取一台设备的 PCM 只会推进该设备的时钟，包括它的两个输入端口。读到下一事件边界再发送对应消息。
   `ioctl(fd, SYNTH_GET_PENDING, &count)` 返回本设备待接收的 MIDI 字节总数。旧版 SC-55 驱动对该查询可能返回 `ENOTTY`。
5. 三个 ioctl 的参数都指向 `uint32_t` 值。`fork()` 继承或 `dup()` 复制的描述符共享会话和端口选择。
   关闭最后一个描述符只会释放对应音源。更改采样率需要重新打开。

两种新音源都会模拟 MIDI 字节的串行传输。在第 *N* 帧入队的事件最早从该帧开始传输，还要等同一端口先前的字节发完。实际起音也取决于音色和包络。
发送较长的 SysEx 时要检查实际写入的字节数，读取 PCM 腾出队列空间后再继续。待接收字节数为零表示输入队列已清空，
此时固件仍可能在处理模式切换。

旧版 Doom 在首次写入时发送采样率，升级后请重新编译并更新镜像。
Doom 会把合成的音乐和音效混合后送到 `/dev/audio`。

## 时钟和串口

测量耗时用单调时钟，记录时间戳用实时时钟。RTC 提供 64 位运行时间计数器，以及自 Unix 纪元起经过的秒数和微秒数。
Nanos-lite 的 `time()`、`gettimeofday()` 和 `clock_gettime(CLOCK_REALTIME)` 使用 UTC，
`CLOCK_MONOTONIC` 使用运行时间。

Navy 的 [libam](../navy-apps/libs/libam/src/ioe.c) 通过 `gettimeofday()` 实现 `AM_TIMER_RTC` 和 `AM_TIMER_REALTIME`。
前者返回 UTC 日期和时间，后者返回自 Unix 纪元起经过的微秒数。
`AM_TIMER_UPTIME` 将 NDL 初始化以来经过的毫秒数换算成微秒。

以只写方式打开 `/dev/serial` 后即可输出字符，无需配置。
Nanos-lite 默认把标准输出和标准错误连接到串口，原生 Navy 把串口输出发往主机的标准错误流。

## 磁盘

NEMU 优先打开 `$NAVY_HOME/build/ramdisk.img`，失败后再尝试 `CONFIG_DISK_IMG_PATH`。
控制器以 512 字节为一块，通过客户机物理内存传输数据。最后一块不足 512 字节时，超出文件的部分读为零。
没有可用磁盘时，Nanos-lite 改用内嵌镜像。参见[如何生成镜像](../navy-apps/README.md#文件系统镜像)。

如果只改动了 `navy-apps/fsimg/share/music/` 下的曲库，请先退出 NEMU，再从仓库根目录重新打包 FAT32 镜像。
这样可以保留 `fsimg/bin/` 里的应用。只写入过旧镜像的文件会留在 `ramdisk.img` 旁边的编号备份中，
不会自动复制到新镜像。

```bash
(
  set -e
  cd navy-apps
  image=$(mktemp build/music.XXXXXXXX)
  trap 'rm -f -- "$image"' EXIT
  python3 scripts/mkfat32.py fsimg "$image"
  mv --backup=numbered "$image" build/ramdisk.img
)
```

重新启动配套内核时，去掉命令中的 `update`。

## RISC-V 设备地址

[AM 平台头文件](../abstract-machine/am/src/platform/nemu/include/nemu.h)定义了客户机可见的地址。
x86 上的部分设备使用端口 I/O。

| 寄存器或缓冲区 | 地址 |
| --- | --- |
| RTC | `0xa0000048` |
| 键盘 | `0xa0000060` |
| 鼠标 | `0xa0000070` |
| VGA 控制 | `0xa0000100` |
| 音频控制 | `0xa0000200` |
| SC-55 | `0xa0000240` |
| SC-88Pro | `0xa0000250` |
| SD-90 | `0xa0000260` |
| 磁盘 | `0xa0000300` |
| 串口 | `0xa00003f8` |
| 帧缓冲区 | `0xa1000000` |
| 音频采样缓冲区 | `0xa1400000` |

## 测试

在仓库根目录运行以下命令。SDL 的 `dummy` 驱动让主机无需打开窗口或音频设备。
在 NEMU 中，`CONFIG_VGA_SHOW_SCREEN` 控制窗口显示，`CONFIG_AUDIO_DUMMY` 会丢弃待播放的音频。
交互使用时请打开窗口并关闭虚拟音频输出。

```bash
source scripts/setup-env.sh
SDL_VIDEODRIVER=dummy make -C navy-apps/tests/framebuffer-test ISA=native run
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C navy-apps/tests/audio-test ISA=native run
bash tools/check-input-devices.sh
bash tools/check-nemu-mouse-resize-axis.sh
```

要复现一组鼠标操作，可在启动 NEMU 前设置 `NEMU_MOUSE_SCRIPT='move:42,17;down:left;wheel:-1,2;up:left'`。
