# Navy Application Framework

## Build Instructions

To compile an application in its directory (e.g., `tests/hello/`), run:
```bash
make ISA=xxx
```

To compile and install the application into the file system image under `fsimg/bin/`, run:
```bash
make ISA=xxx install
```

To compile a library alone (e.g., `libs/libbmp`), run:
```bash
make ISA=xxx archive
```

To clean the build output of an application or library, run:
```bash
make clean
```
Alternatively, from the project root directory, run:
```bash
make clean-all
```
to clean all application and library build results.

## File System Image

The `fsimg/` directory contains the file system image contents:
```
bin/ -- Binary files (this directory is not created by default)
share/ -- Platform-independent files
  files/ -- For file system tests
  fonts/ -- Font files
  music/ -- Sample music
  pictures/ -- Sample images
  games/ -- Game data (this directory is not created by default)
    nes/ -- NES ROMs
    pal/ -- Data files for Chinese Paladin
```

The `Makefile` in the project root contains the rules to build the file system image.
You can modify the `APPS` and `TESTS` variables to specify which applications to install into the image, then run:
```bash
make ISA=xxx fsimg
```
to build and install the specified applications.

You can also run:
```bash
make ISA=xxx ramdisk
```
to sequentially pack the contents of `fsimg/` into a simple image file `build/ramdisk.img`, and generate the corresponding metadata file `build/ramdisk.h`.
Operating systems with basic file system support (e.g., Nanos-lite) can use this image.

## Supported ISA / Operating Systems

### native (run on local Linux)

When compiling natively, `libc` and `libos` are not linked. Instead, the system uses the host glibc/glibstdc++ (linked via `g++` without extra flags).

The native runtime uses `LD_PRELOAD` to simulate devices such as `/dev/keyboard`, `/dev/mouse` and `/dev/framebuffer`.
It routes SDL keyboard and mouse events to separate queues in `libs/libos/src/native.cpp`.
The native environment emulates a Navy-compatible runtime and allows running native programs with:
```bash
make ISA=native run mainargs="arg1 arg2 ..."
```

### x86, mips32, riscv32, am_native (Nanos, Nanos-lite)

`am_native` refers to running the OS on the `native` mode of the [AM project](https://github.com/NJU-ProjectN/abstract-machine).

## Runtime Environment

### System Calls

The Navy runtime provides a subset of POSIX system calls. See `libs/libos/src/syscall.c` for the list, and feel free to add more.
More implemented system calls means more runnable applications.
If an unimplemented syscall is called, it triggers an assertion failure.
If assertion failure is not suitable, you can have it call `exit()` instead.

### Special Files

Nanos-lite and native Navy provide separate read-only keyboard and mouse files.
With a 64-byte buffer, each read returns one newline-terminated record or zero
bytes if no event is ready. Reading one queue leaves the other untouched.

Rebuild applications linked against the old version of NDL. Programs that opened
the former combined event file directly must switch to the appropriate device or
call `NDL_PollEvent()` to receive both kinds of input.

1. Device files:
 * `/dev/keyboard` reports key presses and releases using uppercase key names.
   Pressing Enter produces `kd RETURN` and releasing A produces `ku A`.
 * `/dev/mouse` reports motion, button presses, button releases and wheel movement.

   ```text
   mm X Y BUTTONS
   md BUTTON X Y BUTTONS
   mu BUTTON X Y BUTTONS
   mw DX DY X Y BUTTONS
   ```

   `X Y` are framebuffer coordinates. `BUTTON` identifies the left, middle or
   right button as `LEFT`, `MIDDLE` or `RIGHT`. `BUTTONS` is the held-button
   bitmask (left 1, middle 2, right 4). `DX DY` are the wheel deltas.
 * `/dev/serial` is write-only. Open it with `O_WRONLY | O_CLOEXEC` and use
   `write()` without any `ioctl()` setup. Nanos-lite also connects stdout and
   stderr to the serial port by default. Native Navy sends serial output to
   host stderr. Closing the serial descriptor leaves stdout and stderr open.
 * `/dev/framebuffer` is write-only on Nanos-lite and native Navy. Include
   `<sys/framebuffer.h>` and `<sys/ioctl.h>` and open it with `O_WRONLY | O_CLOEXEC`.
   * `ioctl(fd, FRAMEBUFFER_GET_INFO, &info)` returns zero on success and fills
     the `uint32_t` fields `width` and `height` of `FramebufferInfo` without clearing the display.
   * `ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape)` selects a host pointer using a
     `uint32_t` value from `FRAMEBUFFER_CURSOR_*`. Restore the desktop cursor
     with `FRAMEBUFFER_CURSOR_DEFAULT`. NDL clients use `NDL_SetCursor(shape)`
     so NWM can apply the focused window's pointer.
   * The visible framebuffer holds `width * height * 4` bytes of row-major
     `0x00RRGGBB` pixels. Before each `write()`, seek to the first pixel with
     `lseek(fd, ((off_t)y * info.width + x) * 4, SEEK_SET)`. Write a partial-width
     rectangle one row at a time. Neither a query nor a write advances the
     offset. A non-empty write fails with `EINVAL` if its offset or length
     is not a multiple of four bytes, or if it exceeds the visible area.
 * `/dev/audio` replaces the separate playback and control files on Nanos-lite and
   native Navy. Include `<sys/audio.h>` and `<sys/ioctl.h>`, open the device with
   `O_RDWR | O_CLOEXEC` and use the same descriptor for all three operations.
   * `ioctl(fd, AUDIO_SET_CONFIG, &cfg)` configures playback and returns zero on
     success. The three `uint32_t` fields of `AudioConfig` are `freq` (Hz),
     `channels` (1–8) and `samples` (1–65,535 frames per callback). A valid
     configuration replaces the shared playback format and clears the queue.
   * `read(fd, &free_bytes, sizeof(free_bytes))` reads one binary `int32_t` giving
     the number of bytes available for writing.
   * After configuration, `write(fd, pcm, len)` blocks until all bytes are queued.
     Every write carries signed 16-bit PCM in native byte order (`AUDIO_S16SYS`),
     including a 12-byte write.
 * `/dev/sc55` is available on Nanos-lite under NEMU only. Native Navy has no
   SC-55 emulation. Include `<sys/sc55.h>` and `<sys/ioctl.h>`, then open with
   `O_RDWR | O_CLOEXEC`. A second independent open fails with `EBUSY`.
   * Set a `uint32_t rate` in Hz and call `ioctl(fd, SC55_SET_SAMPLE_RATE, &rate)`
     once per session. Check for a zero return value before transferring data.
     Rates outside 8,000 to `INT32_MAX` Hz fail with `EINVAL`. If NEMU cannot
     start the synthesiser, check for `EIO` and verify the optional backend and ROMs.
   * `write()` accepts MIDI bytes only. `read()` returns signed 16-bit stereo
     PCM in whole frames. Request a multiple of four bytes.
   * `ioctl(fd, SC55_GET_PENDING, &count)` writes the number of MIDI bytes
     awaiting firmware reception to a `uint32_t`. Only rendering PCM advances
     the receiver. Older devices may return `ENOTTY` for this query.
   * Descriptors shared through `dup()` or `fork()` use the same session. The
     last close releases the synthesiser. To change the rate, start a new session.
   * Rebuild Doom and update the guest image. Older binaries send the sample
     rate in the first write, which no longer configures the device.
 * `/dev/null`, `/dev/zero` (optional): Return nothing or infinite zeros.
 * `/dev/tty` (optional): Debug console.

2. procfs filesystem: All files are key-value pairs in the format `[key] : [value]`. Whitespace around the colon is allowed.
 * `/proc/cpuinfo` (optional): CPU info.
 * `/proc/meminfo` (optional): Memory info.

### Runtime Libraries

* `libc`: C runtime library, ported from newlib 3.3.0. Also includes a minimal handwritten C++ runtime (no libstdc++ support).
* `libos`: System call interface.
* `compiler-rt`: Ported from LLVM, provides 64-bit division support on 32-bit ISAs.
* `libfixedptc`: Fixed-point math library, includes `sin`, `pow`, `log`, and other elementary functions. Can replace floating-point within small ranges.
* `libndl` (NJU DirectMedia Layer) provides clock, keyboard, mouse, graphics and audio access.
  In standalone applications, `NDL_PollKeyboard(buf, len)` and `NDL_PollMouse(buf, len)`
  read only the requested device. `NDL_PollEvent(buf, len)` alternates which device it
  checks first and tries the other when the first has no event. Each call returns
  the number of bytes read or zero if no event is available.
  `NDL_GetDisplaySize(&w, &h)` queries the display dimensions without clearing
  the screen and returns zero on success. Under NWM, it uses the limits supplied
  by the manager in `NWM_DISPLAY_SIZE`. Use `NDL_OpenCanvas(&w, &h)` to negotiate
  the actual canvas size.
* `libbmp`: 32-bit BMP file loader.
* `libbdf`: BDF font loader.
* `libscore` decodes MUS and Standard MIDI files for Doom and NMidi.
* `libminiSDL`: SDL-like multimedia library based on NDL.
* `libvorbis`: OGG decoder (outputs `s16le` PCM). Ported from [stb project][stb].
* `libam`: AM API implemented via Navy runtime, supports AM programs. Currently supports TRM and IOE.
* `libSDL_ttf`: TrueType rasterizer using `libminiSDL` and stb's TTF parser.
* `libSDL_image`: Image decoder using `libminiSDL` and stb’s image decoders. Supports JPG, PNG, BMP, and GIF.
* `libSDL_mixer`: OGG audio mixer using `libminiSDL` and `libvorbis`. Supports multichannel mixing.

[stb]: https://github.com/nothings/stb

## Application List

Applications included in the `apps/` directory:
* `nslider`: NJU slideshow viewer for 4:3 slides.
* `menu`: Startup menu to select which app to run.
* `nterm`: NJU terminal with basic shell and external shell support.
* `bird`: Flappy Bird clone, ported from sdlbird.
* `pal`: Chinese Paladin RPG with sound support, ported from SDLPAL.
* `am-kernels`: AM applications supported via `libam`. Includes CoreMark, Dhrystone, typing game.
* `fceux`: NES emulator supported via `libam`.
* `oslab0`: Student-written game collection running under `libam`.
* `nplayer`: NJU audio player with volume control and visualization. Supports OGG format only.
* [`nmidi`](apps/nmidi/README.md) browses folders and plays MIDI files through the SC-55 on NEMU.
* `lua`: LUA script interpreter.
* `busybox`: BusyBox 1.32.0. Only a few tools work if system calls are limited.
* `onscripter`: NScripter interpreter for running visual novels like Planetarian, Clannad in Navy.
* `nwm`: NJU window manager. Guest builds require Nanos-lite's process, pipe, descriptor and shared-memory support; see [the NWM guide](apps/nwm/README.md).

## Application Development Guide

### ANSI C Applications

In principle, ANSI C applications can be compiled and run directly. `stdin` accepts input, `stdout` and `stderr` handle output.

#### NTerm Terminal Applications

Output to `stdout` or `stderr` to display in the terminal. ANSI escape sequences are supported:
* `\033[s`: Save cursor state
* `\033[u`: Restore cursor state
* `\033[J`/`\033[2J`: Clear screen
* `\033[K`: Clear from cursor to end of line (inclusive)
* `\033[#;#H`/`\033[#;#f]`: Move cursor to row/column (`#` starts from 1)
* `\033[H`/`\033[f`: Move cursor to top-left
* `\033[#A`: Move cursor up `#` lines
* `\033[#B`: Move cursor down `#` lines
* `\033[#C`: Move cursor right `#` columns
* `\033[#D`: Move cursor left `#` columns
* `\033[#;#;...;#m`: Set display modes (partial support)

NTerm-specific sequences:

* `\033[1t`: Cooked input mode
* `\033[2t`: Raw input mode

See `apps/nterm/src/term.cpp` for details.

#### NWM Graphical Applications

Applications created via NWM communicate with NWM using the following file descriptors:
* File descriptor `3` carries the initial canvas acknowledgement and key events in
  `/dev/keyboard` format. Only NMidi currently sets `NDL_INIT_NWM_MOUSE` to also
  receive `/dev/mouse` records in canvas coordinates. NWM handles launcher clicks.
* File descriptor `4`: Graphics control pipe. Write two integers (width and height) separated by a space to request a window. Then poll FD 3 for response. If successful, FD 3 returns `mmap ok`. A `0 0` request asks NWM to choose an area that fits the display and its decorations; the reply is `mmap ok WIDTH HEIGHT`, and NDL returns those dimensions to the caller.
* File descriptor `5`: Shared memory canvas, accessible after window creation confirmation. Its size matches the requested window.



# Navy Application Framework

## 编译方法

在应用程序目录(如`tests/hello/`)下通过
```bash
make ISA=xxx
```
编译程序, 通过
```bash
make ISA=xxx install
```
编译程序并将程序安装到文件系统镜像`fsimg/bin/`目录下.

若要单独编译函数库(如`libs/libbmp`), 则需要运行
```bash
make ISA=xxx archive
```

通过
```bash
make clean
```
清除应用程序或函数库的编译结果, 也可在工程根目录下运行
```bash
make clean-all
```
清除所有应用程序和函数库的编译结果.

## 文件系统镜像

`fsimg/`目录包含文件系统镜像的内容:
```
bin/ -- 二进制文件(该目录默认未创建)
share/  -- 平台无关文件
  files/ -- 用于文件测试
  fonts/ -- 字体文件
  music/ -- 示例音乐
  pictures/ -- 示例图像
  games/ -- 游戏数据(该目录默认未创建)
    nes/ -- NES Roms
    pal/ -- 仙剑奇侠传相关数据文件
```

工程根目录下的`Makefile`中包含构建文件系统镜像的规则,
可以修改`APPS`和`TESTS`变量指定安装到文件系统镜像的应用程序,
然后通过
```bash
make ISA=xxx fsimg
```
来编译并安装指定的应用程序.

此外可以通过
```bash
make ISA=xxx ramdisk
```
来将`fsimg/`中的内容顺序打包成一个简单的镜像文件`build/ramdisk.img`,
并生成相应的文件信息`build/ramdisk.h`.
支持简单文件系统的操作系统(如Nanos-lite)可以使用这一镜像.

## 支持的ISA/操作系统

### native (编译到本地Linux执行)

编译在本地时不链接libc和libos，使用本地的glibc/glibstdc++ (用g++不带参数链接)。

本地运行时通过 `LD_PRELOAD` 模拟 `/dev/keyboard`、`/dev/mouse` 和 `/dev/framebuffer` 等设备文件。
`libs/libos/src/native.cpp` 将 SDL 键盘和鼠标事件分别存入两个队列。
代码模拟了与Navy兼容的运行时环境, 使用以下命令运行native程序:
```bash
make ISA=native run mainargs="参数1 参数2 ..."
```

### x86, mips32, riscv32, am_native (Nanos, Nanos-lite)

其中`am_native`是指在[AM项目](https://github.com/NJU-ProjectN/abstract-machine)的`native`上运行操作系统.

## 运行时环境

### 系统调用

Navy的运行时环境会提供一部分POSIX系统调用, 具体见`libs/libos/src/syscall.c`, 可以往其中添加更多的系统调用.
实现的系统调用越多, 可以运行的程序就越多.
若调用了未实现的系统调用, 则会触发assertion fail;
若一个未实现的系统调用不便触发assertion fail, 则会调用`exit()`结束运行.

### 特殊文件

Nanos-lite 和本地运行的 Navy 都为键盘和鼠标提供独立的只读设备文件。
使用 64 字节的缓冲区时，每次读取返回一条以换行符结尾的记录，没有事件时返回 0 字节。
读取其中一个设备不会消耗另一个设备的事件。

链接了旧版 NDL 的应用程序需要重新编译。原先直接打开合并事件文件的程序应改用对应的
设备文件，也可以调用 `NDL_PollEvent()` 同时接收两种输入。

1. 设备文件
 * `/dev/keyboard` 提供键盘事件，键名使用大写字母。例如，`kd RETURN` 表示按下回车键，`ku A` 表示松开 A 键。
 * `/dev/mouse` 依次用以下四种格式表示移动、按下、松开和滚动。

   ```text
   mm X Y BUTTONS
   md BUTTON X Y BUTTONS
   mu BUTTON X Y BUTTONS
   mw DX DY X Y BUTTONS
   ```

   `X Y` 是帧缓冲区坐标。`BUTTON` 为 `LEFT`、`MIDDLE` 或 `RIGHT`，分别对应左键、中键和右键。
   `BUTTONS` 是当前按下的按键位掩码（左键 1、中键 2、右键 4）。`DX DY` 表示滚轮的水平和垂直滚动量。
 * `/dev/serial` 是只写设备。用 `O_WRONLY | O_CLOEXEC` 打开后即可调用 `write()`，
   无需调用 `ioctl()` 配置。Nanos-lite 默认也将标准输出和标准错误输出连接到串口。
   本地运行的 Navy 将串口输出写到宿主机的标准错误流。关闭串口描述符不会关闭标准输出或标准错误输出。
 * 在 Nanos-lite 和本地运行的 Navy 中，`/dev/framebuffer` 是只写设备。
   引入 `<sys/framebuffer.h>` 和 `<sys/ioctl.h>`，用 `O_WRONLY | O_CLOEXEC` 打开设备。
   * `ioctl(fd, FRAMEBUFFER_GET_INFO, &info)` 成功时返回 0，将屏幕宽度和高度写入
     `FramebufferInfo` 的两个 `uint32_t` 字段 `width` 和 `height`，不会清空屏幕。
   * `ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape)` 用 `uint32_t` 类型的 `FRAMEBUFFER_CURSOR_*`
     值设置宿主鼠标指针，传入 `FRAMEBUFFER_CURSOR_DEFAULT` 可恢复默认指针。
     NDL 应用应使用 `NDL_SetCursor(shape)`，以便 NWM 根据窗口焦点切换指针。
   * 可见帧缓冲区占 `width * height * 4` 字节，按行存储 `0x00RRGGBB` 格式的像素。
     每次 `write()` 前，先用 `lseek(fd, ((off_t)y * info.width + x) * 4, SEEK_SET)`
     定位到起始像素。矩形宽度小于屏幕宽度时，逐行定位并写入。
     查询和写入都不会改变当前偏移量。写入非空数据时，若偏移量或长度不是 4 字节的整数倍，
     或写入范围超出可见区域，`write()` 将失败并设置 `errno` 为 `EINVAL`。
 * 在 Nanos-lite 和本地运行的 Navy 中，`/dev/audio` 取代了原先独立的音频播放和控制文件。
   引入 `<sys/audio.h>` 和 `<sys/ioctl.h>`，用 `O_RDWR | O_CLOEXEC` 打开设备，
   在同一个文件描述符上完成以下三种操作。
   * `ioctl(fd, AUDIO_SET_CONFIG, &cfg)` 配置播放参数，成功时返回 0。
     `AudioConfig` 的三个 `uint32_t` 字段分别是采样率 `freq`（Hz）、声道数 `channels`
     （1 到 8）和每次回调的采样帧数 `samples`（1 到 65535）。
     配置成功后，将更新共享设备的播放格式并清空播放队列。
   * `read(fd, &free_bytes, sizeof(free_bytes))` 读取一个二进制 `int32_t`，表示缓冲区的空闲字节数。
   * 配置完成后，`write(fd, pcm, len)` 会阻塞，直到全部数据进入队列。
     每次写入的数据都按本机字节序的 16 位有符号 PCM（`AUDIO_S16SYS`）处理，写入 12 字节时也一样。
 * 只有运行在 NEMU 上的 Nanos-lite 提供 `/dev/sc55`，本地运行的 Navy 不模拟 SC-55。
   引入 `<sys/sc55.h>` 和 `<sys/ioctl.h>`，用 `O_RDWR | O_CLOEXEC` 打开设备。
   同一时间只能打开一个独立会话，再次打开会返回 `EBUSY` 错误。
   * 将采样率（单位为 Hz）存入 `uint32_t rate`，每个会话调用一次
     `ioctl(fd, SC55_SET_SAMPLE_RATE, &rate)`。确认返回值为 0 后再传输数据。
     采样率低于 8000 Hz 或高于 `INT32_MAX` Hz 时会返回 `EINVAL` 错误。
     如果遇到 `EIO` 错误，说明 NEMU 无法启动合成器，请检查可选的合成器后端及其 ROM。
   * `write()` 只接收 MIDI 字节。使用 `read()` 按整帧读取 16 位有符号立体声 PCM 数据，
     每次请求的字节数必须是 4 的整数倍。
   * `ioctl(fd, SC55_GET_PENDING, &count)` 将等待固件接收的 MIDI 字节数写入
     `uint32_t count`。读取 PCM 时接收器才会继续运行。旧版设备查询时可能返回 `ENOTTY`。
   * 通过 `dup()` 复制或 `fork()` 继承的描述符共享同一会话。关闭最后一个描述符后，合成器才会释放。
     更改采样率时需要新建会话。
   * 请重新编译 Doom 并更新客户机镜像。旧版程序在第一次写入时发送采样率，新接口已不再用写入操作配置设备。
 * `/dev/null`, `/dev/zero`(可选): 永远返回空, 和永远返回0的虚拟设备.
 * `/dev/tty`(可选): 调试用的控制台.

2. procfs文件系统: 所有的文件都是key-value pair, 格式为` [key] : [value]`, 冒号左右可以有任意多(0个或多个)的空白字符(whitespace).
 * `/proc/cpuinfo`(可选): CPU信息.
 * `/proc/meminfo`(可选): 内存信息.

### 运行库

* `libc`: C运行库, 移植自newlib 3.3.0, 同时包含最小的手写C++运行库(但不支持libstdc++)
* `libos`: 系统调用接口
* `compiler-rt`: 移植自llvm, 主要用于在32位ISA上提供64位除法的支持
* `libfixedptc`: 提供定点数计算的支持, 包含`sin`, `pow`, `log`等初等函数功能, 可以替代范围不大的浮点数
* `libndl`（NJU DirectMedia Layer）提供时钟、键盘、鼠标、绘图和音频接口。
  独立运行的应用程序可调用 `NDL_PollKeyboard(buf, len)` 和 `NDL_PollMouse(buf, len)` 分别读取键盘和鼠标事件。
  `NDL_PollEvent(buf, len)` 交替优先检查键盘和鼠标，第一个设备没有事件时会检查另一个设备。
  这三个函数都返回读取的字节数，没有事件时返回 0。
  `NDL_GetDisplaySize(&w, &h)` 查询屏幕尺寸，不会清空屏幕，成功时返回 0。
  在 NWM 下，该函数从窗口管理器设置的 `NWM_DISPLAY_SIZE` 中获取尺寸上限。
  应用程序通过 `NDL_OpenCanvas(&w, &h)` 与窗口管理器协商实际画布大小。
* `libbmp`: 支持32位BMP格式文件的读取
* `libbdf`: 支持BDF字体格式的读取
* `libscore` 为 Doom 和 NMidi 解析 MUS 和标准 MIDI 文件。
* `libminiSDL`: 基于NDL的多媒体库, 提供部分兼容SDL库的API
* `libvorbis`: OGG音频解码器, 仅支持解码成`s16le`格式的PCM编码, 移植自[stb项目][stb]
* `libam`: 通过Navy的运行时环境实现的AM API, 可以运行AM程序, 目前仅支持TRM和IOE
* `libSDL_ttf`: 基于libminiSDL和[stb项目][stb]中的truetype字体解析器, 支持truetype字体的光栅化
* `libSDL_image`: 基于libminiSDL和[stb项目][stb]中的图像解码器, 支持JPG, PNG, BMP, GIF的解码
* `libSDL_mixer`: 基于libminiSDL和libvorbis, 支持多通道混声, 目前仅支持OGG格式

[stb]: https://github.com/nothings/stb

## 应用程序列表

Navy目前收录的应用程序位于`apps/`目录下, 包括
* `nslider`: NJU幻灯片播放器, 可以播放4:3的幻灯片
* `menu`: 启动菜单, 可以选择需要运行的应用程序
* `nterm`: NJU终端, 包含一个简易內建Shell, 也支持外部Shell
* `bird`: flappy bird, 移植自sdlbird
* `pal`: 仙剑奇侠传, 支持音效, 移植自SDLPAL
* `am-kernels`: 可在libam的支持下运行部分AM应用, 目前支持coremark, dhrystone和打字小游戏
* `fceux`: 可在libam的支持下运行的红白机模拟器
* `oslab0`: 学生编写的游戏集合, 可在libam的支持下运行
* `nplayer`: NJU音频播放器, 支持音量调节和可视化效果, 目前仅支持OGG格式
* [`nmidi`](apps/nmidi/README.zh-CN.md) 可浏览文件系统，在 NEMU 上通过 SC-55 播放 MIDI 文件。
* `lua`: LUA脚本解释器
* `busybox`: BusyBox套件(版本1.32.0), 系统调用较少时只能运行少量工具
* `onscripter`: NScripter脚本解释器, 在Navy环境中可支持Planetarian, Clannad等游戏的运行
* `nwm`: NJU窗口管理器，需要Nanos-lite的进程、管道、文件描述符和共享内存支持；详见[运行指南](apps/nwm/README.md)。

## 应用程序编写指南

### ANSI C应用程序

原则上, ANSI C程序可以直接编译运行. `stdin`可以读取输入, `stdout`, `stderr`能接受输出.

#### NTerm终端应用程序

向`stdout`, `stderr`输出字符序列显示在终端上，接受ANSI escape sequences (`#`表示数字):
* `\033[s`: 保存光标状态
* `\033[u`: 恢复上次保存的光标状态
* `\033[J`/`\033[2J`: 清除屏幕
* `\033[K`: 清除光标后到行末的字符（含光标处的字符）
* `\033[#;#H`/`\033[#;#f]`: 移动光标到数字所在行/列（行/列从1开始编号）
* `\033[H`/`\033[f`: 将移动光标到左上角
* `\033[#A`: 光标向上移动数字行
* `\033[#B`: 光标向下移动数字行
* `\033[#C`: 光标向右移动数字列
* `\033[#D`: 光标向左移动数字列
* `\033[#;#;...;#m`: 设置显示模式, 只提供部分ANSI escape sequence的支持

NTerm-specific:

* `\033[1t`: cookmode
* `\033[2t`: rawmode

具体可参考`apps/nterm/src/term.cpp`.

#### NWM图形程序

通过NWM创建的应用程序可以通过以下文件描述符与NWM通信:
* 文件描述符 `3` 是事件管道，用于接收画布创建确认和与 `/dev/keyboard` 格式相同的按键事件。
  目前仅 NMidi 设置了 `NDL_INIT_NWM_MOUSE`，还可收到以画布为坐标原点的 `/dev/mouse` 格式事件。
  NWM 自行处理应用启动器中的鼠标点击。
* `4`号文件是图形控制管道, 应用程序在绘图前向该文件写入两个整数, 表示应用程序期望创建的窗口宽度和高度, 整数之间由空格分隔, 写入后, 需要轮询`3`号文件, 等待NWM的应答. NWM收到上述两个整数后, 创建相应大小的窗口和画布canvas, 创建成功后往`3`号文件写入`mmap ok`(暂定), 通知应用程序窗口创建成功.
* `5`号文件是画布共享内存, 在应用程序收到窗口创建成功的消息后可以访问, 其大小与窗口大小一致. NWM可以从中直接读出应用程序绘制的内容.
