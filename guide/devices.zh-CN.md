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
游戏模式下，Nanos-lite 在定时器中断时轮询输入，即使当前应用从不读取键盘，F1–F5 也能切换焦点。
普通键鼠事件只送到前台应用。在 NWM 模式下，由窗口管理器向客户程序转发事件。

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
| `write(fd, pcm, len)` | 写入本机字节序的 16 位有符号 PCM 数据。按返回的字节数推进指针，继续提交剩余部分。 |

Nanos-lite 的队列已满时，阻塞式写入等待空间，设置了 `O_NONBLOCK` 的写入返回 `EAGAIN`。
每个应用组共用一个 PCM 端点。AM 将前台组的采样写入与 SDL 音频回调共享的环形缓冲区。
后台组的队列按配置的采样率消耗，保持静音。切换焦点时丢弃过期采样，应用新前台组的音频格式。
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
`CLOCK_MONOTONIC` 使用运行时间。AM 的 `AM_TIMER_CPUTIME` 记录宿主模拟线程的 CPU 时间，
用于[调度器计费](../nanos-lite/THREADS.md#cpu-time-and-focus)。
三个 RISC-V 目标新构建的 Navy 程序都使用 64 位 `time_t`。旧 32 位程序仍沿用原来的布局及 2038 年限制。

Navy 的 [libam](../navy-apps/libs/libam/src/ioe.c) 通过 `gettimeofday()` 实现 `AM_TIMER_RTC` 和 `AM_TIMER_REALTIME`。
前者返回 UTC 日期和时间，后者返回自 Unix 纪元起经过的微秒数。
`AM_TIMER_UPTIME` 将 NDL 初始化以来经过的毫秒数换算成微秒。

以只写方式打开 `/dev/serial` 后即可输出字符，无需配置。
Nanos-lite 默认把标准输出和标准错误连接到串口，原生 Navy 把串口输出发往主机的标准错误流。

## 磁盘

临时运行时，可将 `NEMU_DISK_SNAPSHOT` 设为系统盘镜像的路径。镜像必须由完整的 512 字节扇区组成。
NEMU 以只读方式打开镜像，客户机写入在本次运行期间可见，退出后丢弃。
运行期间须保持原镜像不变。快照无效时启动失败。该设置只作用于系统盘，无法保护被 `make update` 替换的文件。

未设置该变量时，NEMU 优先打开 `$NAVY_HOME/build/ramdisk.img`，失败后再尝试 `CONFIG_DISK_IMG_PATH`。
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

## SD 卡

使用 `FS_MODE=fat32` 时，RV32、RV32E+A 和 RV64 上的 Nanos-lite
都能在启动时将第二个镜像挂载到 `/sd`。**SD 卡默认只读**，系统盘仍可正常写入。

### 通过 NEMU 菜单配置 SD 卡

在仓库根目录执行以下命令，进入 **Devices → Enable SD card controller**，保留默认 MMIO 地址。

```bash
source scripts/setup-env.sh
make -C nemu menuconfig
```

| 菜单选项 | 说明 |
| --- | --- |
| Default SD card image path | 填写完整的绝对路径，留空表示不插卡。 |
| Allow SD card writes by default | 默认关闭。开启后，客户机的修改直接写入镜像。 |
| Set a fixed SD card capacity | 默认关闭。NEMU 根据已有镜像长度识别容量，创建新卡时自动计算容量。 |
| SD card capacity in MiB | 开启固定容量后显示。可输入 64 到 32768，例如 8192 表示 8 GiB。 |

保存配置。已有镜像可跳过创建步骤。开启固定容量后，镜像大小必须与配置完全一致，
使用环境变量指定其他镜像时也一样。大小不匹配时卡槽保持为空，NEMU 不会调整镜像大小。

创建空白 FAT32 卡时，执行一次 `make -C nemu sdcard-image` 即可。命令使用配置中的镜像路径，
拒绝覆盖已有文件。如需预装文件，可在创建时指定源目录。

```bash
mkdir -p "$HOME/nemu-card"/{music,roms,documents}
make -C nemu sdcard-image SDCARD_SRC="$HOME/nemu-card"
```

修改菜单配置后需要重新编译 NEMU。安装好 [RV64 桌面](../README.zh-CN.md)后，
用以下命令即可编译模拟器并按保存的配置启动客户机。

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b run
```

### 临时覆盖菜单配置

也可以独立运行镜像生成脚本。**再次运行此脚本会覆盖整个镜像，包括客户机写入的存档。**

```bash
mkdir -p "$HOME/nemu-card"/{music,roms,documents}
python3 navy-apps/scripts/mkfat32.py --size 8G "$HOME/nemu-card" "$HOME/nemu-card.img"
```

`--size` 指定镜像总容量，包含 FAT32 元数据。支持 `64M` 到 `32G` 之间的整数容量，
按二进制单位计算，也可写成 `1500MiB` 或 `4GiB`。宿主机文件系统支持稀疏文件时，
镜像中的空闲空间无需立即分配。省略 `--size` 时自动计算容量，至少预留 64 MiB 可用空间。

即使菜单已开启写入，也可以用 `NEMU_SDCARD_MODE=ro` 临时以只读模式启动。
例如，在客户机中运行 `/bin/NavyMusicPlayer /sd/music` 可打开卡上的音乐目录。

```bash
NEMU_SDCARD="$HOME/nemu-card.img" NEMU_SDCARD_MODE=ro \
  make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b run
```

需要将修改直接写入镜像时，关闭 NEMU 后按以下方式启动。下次启动时继续使用同一个镜像即可保留修改。

```bash
NEMU_SDCARD="$HOME/nemu-card.img" NEMU_SDCARD_MODE=rw \
  make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b run
```

- 创建镜像和启动 NEMU 时，`NEMU_SDCARD` 都优先于 `CONFIG_SDCARD_IMG_PATH`。由于 Make 会切换工作目录，请使用绝对路径。
  设置 `NEMU_SDCARD=""` 可让卡槽保持为空。
- `NEMU_SDCARD_MODE` 可设为 `ro` 或 `rw`，未设置时使用菜单配置。写入需要独占锁。用宿主机工具修改镜像前请先关闭 NEMU。
  模式无效、锁冲突或指定的镜像已用作系统盘时，卡槽会保持为空。
- 挂载期间，系统盘中原有的 `/sd` 会被暂时遮盖。删除或重命名卡上的文件、目录前请先关闭它们，
  否则会返回 `EBUSY`。读写模式下跨卷重命名会返回 `EXDEV`。如需跨卷移动文件，请先复制，确认无误后再删除原文件。
- 镜像应从第 0 扇区直接开始存放 FAT32 卷，每扇区 512 字节。Nanos-lite 不挂载带分区表或无效的镜像。
  FAT32 单个文件最大为 4 GiB 减 1 字节。即使使用 32 GiB 的卡，使用有符号 32 位文件偏移量的应用
  仍受自身寻址范围限制。

## NEMU 以太网

启用 `CONFIG_DEVICE` 的原生 NEMU 通过 AM 收发以太网帧。
x86、MIPS32、RV32、RV32E 和 RV64 共用 `0xa0001000` 处的 MMIO 页。
在仓库根目录执行 `make -C nemu menuconfig`，进入 **Devices → Enable Ethernet controller**。
控制器默认编入，**Default Ethernet backend** 默认为 **Off**。
取消勾选控制器会省略宿主网络后端，AM 探测始终报告网卡缺席，环境变量也不能重新启用。
启用控制器时，启动参数 `NEMU_NET` 可覆盖菜单中的默认模式，未设置时沿用配置。

| 设置 | 行为 |
| --- | --- |
| 空值或 `off` | 控制器报告网卡缺席。 |
| `loopback` | 发送的帧会原样返回，收取后才能发送下一帧。 |
| `slirp` | 由用户态 IPv4 网关处理帧，无需 TAP 接口。 |
| `tap` | 通过 Linux TAP 接入以太网，客户机使用独立的 MAC 和局域网 DHCP 租约。 |

选择 **Linux TAP** 时还可设置端口名和客户机 MAC，默认端口为 `nemu0`，MAC 留空时每次启动随机生成。
`NEMU_TAP` 和 `NEMU_NET_MAC` 可单独覆盖这两项。手动切换到 TAP 时需提供端口名。
Nanos-lite 的 lwIP 仍由内核构建参数 `NANOS_NET=1` 启用。

构建时通过 `pkg-config` 探测 libslirp 4.7 或更高版本。Ubuntu 上可安装
`pkg-config` 和 `libslirp-dev` 后重新构建 NEMU。向 Make 传入 `NEMU_SLIRP=1`
可要求必须具备该依赖，传入 `NEMU_SLIRP=0` 可省略网关后端。未编入后端时，
启动时指定 `NEMU_NET=slirp` 会输出错误信息并退出。

回环和 slirp 使用 MAC 地址 `02:00:00:00:02:0f`。slirp 的首次 DHCP 租约为 `10.0.2.15/24`，
网关为 `10.0.2.2`，DNS 代理为 `10.0.2.3`。默认禁用宿主回环访问和端口转发。
仅在可信客户机需要通过 `10.0.2.2` 访问宿主机本地服务时设置
`NEMU_NET_HOST_LOOPBACK=1`。该选项对整个 slirp 实例生效，也会开放测试端口以外的宿主回环服务。

[AM 驱动](../abstract-machine/am/src/platform/nemu/ioe/net.c)收发的帧长为
14–1536 字节，不包含 FCS。收发前先查询 `AM_NET_STATUS`。接收区过小时，原帧会保留以便重试。
网关和 TAP 模式可同时收发，接收队列按顺序保留最多 8 帧，队满后丢弃新到的帧。回环模式保留单帧行为。
通过 `AM_NET_CONFIG` 确认设备存在后，读取 `AM_NET_MAC` 即可按以太网帧中的顺序取得六字节地址。
只读寄存器偏移为 `0x14` 和 `0x18`，每个字的低字节在前。

### 从宿主机访问 slirp 客户机服务

选择 **User-mode IPv4 gateway (slirp)** 后，可将常用规则保存到 **Host port forwards**。
也可在运行时用 `NEMU_NET_HOSTFWD` 替换整个列表，显式传入空值可临时关闭转发。
每条规则写成 `协议:宿主端口:客户机端口`，多条用英文逗号分隔，不加空格。
协议为小写 `tcp` 或 `udp`，端口为 1–65535 的十进制数。格式错误、同协议宿主端口重复或绑定失败会终止启动。

```bash
make -C nanos-lite run NANOS_NET=1 NEMU_NET=slirp NEMU_NET_HOSTFWD=tcp:8080:80,udp:5353:53
```

上例假设已准备好匹配的系统镜像，应用需自行监听对应端口。若客户机 HTTP 服务监听
`0.0.0.0:80`，宿主机可运行 `curl http://127.0.0.1:8080/`。宿主只监听 IPv4 回环地址，
目标为首个 DHCP 地址 `10.0.2.15`。无需开启反方向的 `NEMU_NET_HOST_LOOPBACK`。
可用 `make -C nemu/tests/net test-hostfwd` 验证 TCP 和 UDP 转发。

### 通过 TAP 接入局域网

原生 Linux 构建直接支持 [TAP](https://docs.kernel.org/networking/tuntap.html)，无需 libslirp。
要让同一局域网内的其他设备直接访问客户机，宿主必须有已启用并接入目标网络的
[Linux 网桥](https://docs.kernel.org/networking/bridge.html)。下例使用 `br0`，上行端口须允许额外的源 MAC，
局域网须提供 IPv4 DHCP 服务。仅创建一座空网桥即可组建隔离网络，接入物理局域网还需实际的二层上行。
[WSL 2 的 NAT 网络](https://learn.microsoft.com/en-us/windows/wsl/networking)本身不提供这样的物理上行。
请勿将承载当前管理连接的默认网卡直接移入网桥。

#### 专用网卡快捷配置

在仓库根目录使用以下命令。需要 Linux、iproute2、Python 3 和 `/dev/net/tun`。
先确认网卡专用、未被宿主网络管理器接管且未配置地址或路由。示例用 `eth1`，请按实际情况替换。

```bash
make -C nemu net-list
make -C nemu net-up eth1
make -C nemu net-status
make -C nanos-lite run NANOS_NET=1 NEMU_NET=tap NEMU_TAP=nemu0
make -C nemu net-down
```

[脚本](../tools/nemu-uplink.py)创建 `br-nemu` 和归当前用户所有的 `nemu0`，并将原本关闭的网卡接入网桥。
可反复执行 `run`。退出 NEMU 后，`net-down` 通过网桥标记识别网卡和 TAP，删除专用网络并恢复网卡关闭状态。
可用 `NEMU_BRIDGE` 和 `NEMU_TAP` 自定义名称。若存在多座受管网桥，需明确选择，如 `make -C nemu net-down NEMU_BRIDGE=br-nemu`。
仍兼容 `net-up IFACE=eth1` 和 `net-down IFACE=eth1`。

只用一次时，直接在 `run` 命令上指定网卡，无需另行执行 `net-up` 和 `net-down`。

```bash
make -C nanos-lite run NANOS_NET=1 NEMU_UPLINK=eth1
```

`NEMU_UPLINK` 自动选择 TAP，显式指定其他后端会报错。构建成功后，只有网络辅助进程使用 sudo，
NEMU 仍以当前用户运行。退出或中断后，辅助进程会清理本次创建的网络。若此前已用 `net-up`
建立匹配的网络，则直接复用并保留。异常断电或强制终止辅助进程后，可用 `net-status` 检查并用 `net-down` 清理。

#### 使用现有网桥或手动配置

已有网桥时跳过建桥步骤。若有一块**专用且闲置的有线网卡**，初始为关闭状态、无地址和路由、未受网络管理器接管，
可将下例的 `enp3s0` 换成该端口名，临时建立一座网桥。宿主无需在网桥上申请 IP。

```bash
sudo ip link add br0 type bridge &&
    sudo ip link set br0 up &&
    sudo ip link set enp3s0 master br0 up
```

网桥就绪后，在仓库根目录执行以下命令。只有创建和删除 TAP 端口需要网络管理权限。
[辅助脚本](../tools/nemu-tap.sh)将新端口的所有权交给调用 sudo 的用户，保留已有接口、IP 地址和路由。

```bash
bash tools/prepare-net-client.sh riscv64 --tap
sudo bash tools/nemu-tap.sh up br0 nemu0
```

进入打包命令打印的目录，以普通用户运行以下命令。示例 MAC 只供一个实例使用。

```bash
NEMU_NET=tap NEMU_TAP=nemu0 NEMU_NET_MAC=02:4e:45:4d:55:01 \
    NEMU_DISK_SNAPSHOT="$PWD/build/ramdisk.img" NEMU_SDCARD= \
    SDL_VIDEODRIVER=dummy ./nemu -b kernel.bin
```

每个实例需独占一个持久 TAP 端口和一个单播 MAC。省略 `NEMU_NET_MAC` 时，NEMU 每次启动随机生成本地管理地址。
需要保留 DHCP 身份时为该实例固定地址。NEMU 输出实际 MAC，启用 `NANOS_NET=1` 的内核在取得地址后
输出 `Network IPv4 …`。常驻包中的 Navy 进程等待事件，内核持续处理 DHCP、ARP 和 ICMP，不启动监听服务。
可从同一局域网内的另一台机器 ping 这个 IPv4 地址，用 `ip neigh` 核对 MAC，并在 DHCP 服务器上核对租约。
退出 NEMU 后回到仓库根目录运行 `sudo bash tools/nemu-tap.sh down br0 nemu0`。
若 `br0` 是本次新建的专用临时网桥，确认无其他使用者后，可用
`sudo ip link set enp3s0 nomaster down` 恢复原端口，再用 `sudo ip link delete br0 type bridge` 撤销网桥。

以下测试需要 Linux 的 `/dev/net/tun`、用户和网络命名空间、`iproute2`、`unshare`、`ping` 和 Python 3.10 以上。
测试使用临时网桥和独立网络命名空间中的对端，DHCP 报文仅在测试网段流动。

```bash
make -C nemu/tests/net test-config test-tap
bash tools/test-nemu-tap.sh
bash tools/test-nemu-uplink.sh
bash tools/check-net-tap.sh all
```

[端到端测试](../tools/check-net-tap.sh)关闭 libslirp，核对 DHCP、ARP、入站 ping、UDP 回显和三条出站 TCP 连接。
随后由 [Navy 服务端测试](../navy-apps/tests/net-api/thread_server.cpp)绑定 UDP 和 TCP 端口，接收对端主动发起的连接。
测试覆盖阻塞与取消、非阻塞、排队顺序和关闭监听器后的连接生命周期。测试地址 `192.0.2.15` 仅在隔离网段内生效。

### 不启动用户程序的网络验证

准备好交叉编译器后，在仓库根目录执行以下命令。RV32 和 RV64 分别运行解释器和 JIT，RV32E 使用解释器。
普通 RV32E 裸机检查关闭 A 扩展，Nanos-lite 内核和 Navy 客户端使用 RV32E+A。
x86 和 MIPS32 客户机的线程运行库移植留待后续。
[裸机测试](../am-kernels/tests/net-slirp/main.c)覆盖设备探测、帧回环和网关 ARP 应答。

```bash
make -C nemu/tests/net test test-slirp
for isa in riscv32 riscv64 riscv32e; do
    bash tools/check-net-loopback.sh "$isa" --slirp || exit 1
    bash tools/check-net-stack.sh "$isa" || exit 1
done
```

从设备和裸机检查命令中省略 `test-slirp` 与 `--slirp` 即可单独检查关闭与回环模式。

[内核测试](../tools/check-net-stack.sh)单独构建只有两个内核线程的 Nanos-lite 镜像，
不挂载用户磁盘。它检查 DHCP 配置、前台切换期间的定时器、DNS、UDP、TCP、描述符复用、
页访问权限和实际等待 10 秒的接收超时。脚本在 `127.0.0.1` 上临时启动 DNS 与回显服务，
仅为测试用 NEMU 开启宿主回环访问。核对 DHCP 下发的 DNS 地址后，测试镜像会改用本地
DNS 测试端口，客户机无需访问公网。

### 启动 Navy 用户态网络客户端

准备好各目标的交叉工具链和 [RV64 C++ 运行库](../navy-apps/runtime/cxx/README.md) 后，
在仓库根目录运行 [端到端测试](../tools/check-net-client.sh)。

```bash
bash tools/check-net-client.sh all
```

将 `all` 换成 `riscv64`、`riscv32` 或 `riscv32e` 即可单独复测。
五种执行组合各启动两次，分别关闭网卡和启用网关。
每次启动都对同一个 FAT32 镜像使用独立的写时复制映射，普通 Nanos-lite 内核从中加载 `/bin/net-api`。

脚本核对程序装载记录、串口输出、宿主端收到的数据和退出状态。JIT 模式还须报告非零的整机 JIT 指令数。

- 关闭网卡时，客户端应报告 `ENETDOWN`，以状态码 1 退出，宿主端收不到数据。
  只有这个用例预期出现一次 `HIT BAD TRAP`。
- 启用网关时，客户端通过 `10.0.2.2` 直连宿主回环服务的临时端口。它检查一次含零字节的 UDP 回显和
  三次独立的 TCP 连接，每条连接双向校验 6144 字节、确认 EOF，并在 C++ 对象析构后检查描述符已关闭。
- 同一次联网启动还会检查取消线程时 C++ 套接字的清理。宿主等待三个 DNS 查询全部到达后才开始应答，
  其中一个查询会在回复前被取消。两个线程分别建立 TCP 连接并交叉读取回显。UDP 测试覆盖取消接收、
  描述符复用和同一套接字上的两次错峰接收。第一个线程在 10 秒后超时，第二个线程仍能收到回显。
  正常退出须出现一次 `HIT GOOD TRAP`。

关于可选的 lwIP 依赖和 Navy 的 C 与 C++23 接口，请参阅
[Nanos-lite 网络说明](../nanos-lite/README.md#ipv4-networking)。
运行 `bash tools/prepare-net-client.sh riscv64` 可以生成可启动的独立目录，
包含 `nemu`、`kernel.bin` 和 `build/ramdisk.img`，不会启动客户机。
独立包沿用 DHCP 下发的 DNS 设置，只运行顺序收发用例。替换架构名即可
准备其他两个目标的镜像。三个 RISC-V 目标都使用 C 收发 UDP、C++23 管理 TCP 连接。
RV64 使用完整的 C++ 运行库。RV32 和 RV32E+A 使用 C 运行库及 C++ 内联工具。

客户机默认连接 `10.0.2.2` 的 18080 端口。后续联调时，可用
`python3 tools/net-test-server.py --port 18080` 在宿主机启动相应服务。
将 `NAVY_HOME` 指向准备好的独立目录，只为该 NEMU 进程设置 `NEMU_NET=slirp`
和 `NEMU_NET_HOST_LOOPBACK=1`。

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
| 以太网寄存器和帧缓冲区 | `0xa0001000`–`0xa0001fff` |
| 帧缓冲区 | `0xa1000000` |
| 音频采样缓冲区 | `0xa1400000` |
| SD 卡控制器 | `0xa3000000` |

## 测试

在仓库根目录运行以下命令。SDL 的 `dummy` 驱动让主机无需打开窗口或音频设备。
在 NEMU 中，`CONFIG_VGA_SHOW_SCREEN` 控制窗口显示。普通构建和独立网络包默认使用 SDL 音频输出。
**Devices → Enable audio → Use dummy audio backend** 默认关闭，启用后会丢弃待播放的音频。
无窗口测试预设可以显式启用它。实际播放时还需确保没有设置 `SDL_AUDIODRIVER=dummy`。

```bash
source scripts/setup-env.sh
SDL_VIDEODRIVER=dummy make -C navy-apps/tests/framebuffer-test ISA=native run
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C navy-apps/tests/audio-test ISA=native run
bash tools/check-input-devices.sh
bash tools/check-nemu-mouse-resize-axis.sh
make -C nemu/tests/sdcard test
for isa in riscv64 riscv32 riscv32e; do bash tools/check-sdcard.sh "$isa"; done
```

要复现一组鼠标操作，可在启动 NEMU 前设置 `NEMU_MOUSE_SCRIPT='move:42,17;down:left;wheel:-1,2;up:left'`。
