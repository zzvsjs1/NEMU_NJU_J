# Nanos-lite

Nanos-lite is the simplified version of Nanos (http://cslab.nju.edu.cn/opsystem).
It is ported to the [AM project](https://github.com/NJU-ProjectN/abstract-machine.git).
The original teaching kernel provides the following features:
* ramdisk device drivers
* ELF program loader
* memory management with paging
* a simple file system
  * with fix number and size of files
  * without directory
  * some device files
* 9 system calls
  * open, read, write, lseek, close, gettimeofday, brk, exit, execve
* scheduler with two tasks

This checkout also supports NWM with forked applications, per-process file
descriptors, pipes and shared canvases on RV32, RV64, x86 and MIPS32. See
[Running NWM on Nanos-lite](NWM.md) for the boot command, supported services and
verification checks.

## Running ONScripter

ONScripter is under `navy-apps/apps`, so build it through `NAVY_APPS` instead of
the default `NAVY_TESTS` path:

```sh
make -C nanos-lite ARCH=x86-nemu NANOS_INIT=onscripter NAVY_APPS=onscripter NAVY_TESTS="" FS_MODE=fat32 update run
```

`proc.c` passes the fixed `-r /share/games/ons` argv when booting
`/bin/onscripter`.

The default games image starts ONScripter in the foreground. Use F1 for
ONScripter, F2 for PAL (Chinese Paladin), F3 for FCEUX, F4 for Doom, and
F5 for Flappy Bird. Switching preserves each game's state.
