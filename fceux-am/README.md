# FCEUX

Nintendo Entertainment System emulator that can correctly run most ROMs.  
Ported from https://github.com/TASVideos/fceux,  
using git commit version `ed4f5d0000e17b6ae88c4e93e2f9e0695dbceac0`.

This project ports it to the [AM](https://github.com/NJU-ProjectN/abstract-machine) environment.  
Different IOE level can support different features:
* Clock only: Can run in character mode by commenting out the `HAS_GUI` macro in `src/config.h`
* Keyboard added: Can be operated in character mode
* Graphics added: Can run in graphical mode
* Sound added: Can play game sound effects

## How to Run

Copy your `.nes` files into `nes/rom/`. In a graphical build, start FCEUX
without a ROM argument to open the list. Use ↑ and ↓ to select a game, Enter
to play, and Esc or Q to quit. The list uses the port's ASCII font.
Run Make again after adding, replacing or removing ROMs. Bare-metal NEMU
includes the games in the new image.

For example, from the repository root:

```bash
source scripts/setup-env.sh
make -C fceux-am ARCH=riscv64-nemu NEMU_DEFCONFIG=riscv64-am-sdl_defconfig run
```

To launch a specific game directly from the `fceux-am` directory, use `mainargs`:
```
make ARCH=native run mainargs=mario
```

or 

```
make ARCH=$ISA-nemu run mainargs=mario
```

## Controls

* U — SELECT  
* I — START  
* J — A button  
* K — B button  
* W/S/A/D — UP/DOWN/LEFT/RIGHT  
* Q — Quit

# FCEUX

Nintendo Entertainment System模拟器, 可以正确运行大多数ROM.
移植自 https://github.com/TASVideos/fceux ,
git commit版本为`ed4f5d0000e17b6ae88c4e93e2f9e0695dbceac0`.

本项目将其移植到[AM](https://github.com/NJU-ProjectN/abstract-machine)环境中,
完整程度不同的IOE可以支持不同的功能:
* 只有时钟: 可通过注释`src/config.h`中的`HAS_GUI`宏来运行字符模式
* 添加键盘: 可在字符模式下操作
* 添加绘图: 可运行图形模式
* 添加声音: 可播放游戏音效

## 运行方式

把 `.nes` 文件复制到 `nes/rom/`。图形模式下，不传游戏名就会显示列表。
用 ↑ 和 ↓ 选择游戏，按 Enter 启动，按 Esc 或 Q 退出。菜单使用移植版已有的
ASCII 字体。添加、替换或删除 ROM 后重新运行 Make，裸机 NEMU 会把游戏打入新镜像。

例如，在仓库根目录运行：

```bash
source scripts/setup-env.sh
make -C fceux-am ARCH=riscv64-nemu NEMU_DEFCONFIG=riscv64-am-sdl_defconfig run
```

要直接启动指定的游戏，在 `fceux-am` 目录下传入 `mainargs`：
```
make ARCH=native run mainargs=mario
```

或者

```
make ARCH=$ISA-nemu run mainargs=mario
```

## 操作方式

* U — SELECT
* I — START
* J — A键
* K — B键
* W/S/A/D — UP/DOWN/LEFT/RIGHT
* Q — 退出
