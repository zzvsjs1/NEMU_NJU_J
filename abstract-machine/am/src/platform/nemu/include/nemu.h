/// @file
/// @brief Register layouts and platform constants shared by AM and NEMU.

#pragma once

#ifndef NEMU_PLATFORM_CONSTANTS_ONLY
#include <klib-macros.h>

#include ISA_H // the macro `ISA_H` is defined in CFLAGS
               // it will be expanded as "x86/x86.h", "mips/mips32.h", ...

#if defined(__ISA_X86__)
#define nemu_trap(code) asm volatile(".byte 0xd6" : : "a"(code))
#elif defined(__ISA_MIPS32__)
#define nemu_trap(code) asm volatile("move $v0, %0; .word 0xf0000000" : : "r"(code))
#elif defined(__ISA_RISCV32__) || defined(__ISA_RISCV64__) || defined(__riscv)
#define nemu_trap(code) asm volatile("mv a0, %0; .word 0x0000006b" : : "r"(code))
#else
#error unsupported ISA __ISA__
#endif
#endif

#if defined(__ARCH_X86_NEMU)
#define DEVICE_BASE 0x0
#else
#define DEVICE_BASE 0xa0000000
#endif

#define MMIO_BASE 0xa0000000

// AM and NEMU share these fixed register addresses. Keep framebuffer and
// sample storage outside the control page to avoid overlapping registers.
#define KBD_ADDR (DEVICE_BASE + 0x0000060)
#define MOUSE_ADDR (DEVICE_BASE + 0x0000070)
#define RTC_ADDR (DEVICE_BASE + 0x0000048)
#define VGACTL_ADDR (DEVICE_BASE + 0x0000100)

#define SERIAL_PORT (DEVICE_BASE + 0x00003f8)
/// UART byte offsets and line-status masks shared by AM and the device model.
/// NEMU retains the 16550 data port and line-status bits 0, 5 and 6.
enum
{
    NEMU_UART_DATA = 0,         ///< Read one queued byte or write one console byte.
    NEMU_UART_LSR = 5,          ///< Read the line status without consuming input.
    NEMU_UART_RX_READY = 0x01,  ///< A DATA read will consume a valid byte.
    NEMU_UART_RX_ERROR = 0x02,  ///< The host input stream failed.
    NEMU_UART_RX_EOF = 0x80,    ///< Input ended or was disabled.
    NEMU_UART_TX_EMPTY = 0x60,  ///< Synchronous output leaves both transmit stages empty.
    NEMU_UART_TX_SRC = 8,       ///< Stage a 32-bit guest virtual source address.
    NEMU_UART_TX_SIZE = 12,     ///< Write a 32-bit count to submit, then read back bytes accepted.
    NEMU_UART_REG_BYTES = 16,   ///< Size of the entire mapped register bank.
    NEMU_UART_MAX_WRITE = 4096, ///< Byte limit for a single bulk submission.
};

enum
{
    NEMU_RTC_UPTIME_US_LO = 0x00u,
    NEMU_RTC_UPTIME_US_HI = 0x04u,
    NEMU_RTC_EPOCH_SEC_LO = 0x08u,
    NEMU_RTC_EPOCH_SEC_HI = 0x0cu,
    NEMU_RTC_EPOCH_US_LO = 0x10u,
    NEMU_RTC_EPOCH_US_HI = 0x14u,
    NEMU_RTC_MMIO_SIZE = 0x18u,
    NEMU_RTC_CPU_US_LO = 0x20u, // A separate 8-byte range after the keyboard.
};

// The registers below are NEMU-private extensions in the VGA control page.
// They are shared between the NEMU platform implementation in AM and the NEMU
// device model so both sides agree on the same compact register layout.
//
// Portable AM code uses the AM_GPU_* interfaces. Only the NEMU platform
// issues these commands to batch framebuffer copies or capture a hidden buffer.
enum
{
    NEMU_VGACTL_INFO = 0u,
    NEMU_VGACTL_SYNC = 1u,
    NEMU_VGACTL_BLIT_SRC = 2u,
    NEMU_VGACTL_BLIT_POS = 3u,
    NEMU_VGACTL_BLIT_SIZE = 4u,
    NEMU_VGACTL_BLIT_CMD = 5u,
    NEMU_VGACTL_CAPTURE_DST = 6u,
    NEMU_VGACTL_CAPTURE_CMD = 7u,
};

#define NEMU_VGACTL_BLIT_CMD_COPY 1u
// CURSOR uses BLIT_SRC as a shape number, never as a guest address.
// Keeping the command in the existing block lets older devices ignore it.
#define NEMU_VGACTL_BLIT_CMD_CURSOR 2u
// BACKING copies a single page-bounded byte range between guest mappings.
// SRC and POS are source and destination addresses. SIZE is the byte count.
// Only an explicit acknowledgement permits skipping the guest fallback.
#define NEMU_VGACTL_BLIT_CMD_BACKING 3u
#define NEMU_VGACTL_BLIT_BACKING_DONE 4u
#define NEMU_VGACTL_CAPTURE_CMD_COPY 1u

#define AUDIO_ADDR (DEVICE_BASE + 0x0000200)
#define DISK_ADDR (DEVICE_BASE + 0x0000300)
#define FB_ADDR (MMIO_BASE + 0x1000000)

// Ethernet uses MMIO on every ISA. Control offsets are in bytes, accessed as
// aligned 32-bit words. The two data windows use byte accesses, without FCS.
// TX_LEN advertises available capacity. RX_LEN remains stable until RX_ACK.
#define NEMU_NET_ADDR (MMIO_BASE + 0x1000u)

enum
{
    NEMU_NET_PRESENT = 0x00,
    NEMU_NET_RX_LEN = 0x04,
    NEMU_NET_TX_LEN = 0x08,
    NEMU_NET_TX_SUBMIT = 0x0c,
    NEMU_NET_RX_ACK = 0x10,
    NEMU_NET_MAC_LOW = 0x14,
    NEMU_NET_MAC_HIGH = 0x18,
    NEMU_NET_MIN_FRAME = 14,
    NEMU_NET_CAPACITY = 1536,
    NEMU_NET_TX_BUF = 0x400,
    NEMU_NET_RX_BUF = NEMU_NET_TX_BUF + NEMU_NET_CAPACITY,
    NEMU_NET_MMIO_SIZE = 0x1000,
};

// Loopback and slirp retain this default MAC. Read AM_NET_MAC for the
// actual station address. The IPv4 constants describe slirp only.
#define NEMU_NET_GUEST_MAC \
    { \
        0x02, 0x00, 0x00, 0x00, 0x02, 0x0f \
    }

enum
{
    NEMU_NET_NETWORK = 0x0a000200, // 10.0.2.0/24
    NEMU_NET_GATEWAY = NEMU_NET_NETWORK + 2,
    NEMU_NET_DNS = NEMU_NET_NETWORK + 3,
    NEMU_NET_GUEST_IP = NEMU_NET_NETWORK + 15,
};

// Each synthesiser has a separate MMIO bank, even on x86. The first
// bank retains the original SC-55 address, register layout and commands.
enum
{
    NEMU_SYNTH_SC55,
    NEMU_SYNTH_SC88PRO,
    NEMU_SYNTH_SD90,
    NEMU_SYNTH_COUNT
};

#define NEMU_SYNTH_ADDR(model) (MMIO_BASE + 0x240u + (model) * NEMU_SYNTH_MMIO_SIZE)

// OPEN takes the sample rate in ARG. Both MIDI inputs and RENDER take a
// byte count in ARG and a block-aligned guest physical address in DMA.
// RENDER writes complete stereo frames. CMD completes before OK is read.
enum
{
    NEMU_SYNTH_DMA = 0,
    NEMU_SYNTH_ARG = 4,
    NEMU_SYNTH_CMD = 8,
    NEMU_SYNTH_OK = 12,
    NEMU_SYNTH_MMIO_SIZE = 16,
};

enum
{
    NEMU_SYNTH_OPEN = 1,
    NEMU_SYNTH_CLOSE = 2,
    NEMU_SYNTH_MIDI = 3, // Port A
    NEMU_SYNTH_RENDER = 4,
    NEMU_SYNTH_STATUS = 5, // Returns outstanding bytes across both ports in ARG.
    NEMU_SYNTH_MIDI_B = 8,
};

enum
{
    NEMU_SYNTH_FRAME_BYTES = 4, // signed 16-bit stereo
    NEMU_SYNTH_BLOCK_BYTES = 4096,
    NEMU_SYNTH_MIN_RATE = 8000, // At most 128 ms of firmware time per DMA block.
};

#define NEMU_MAX_SCREEN_W 1024
#define NEMU_MAX_SCREEN_H 768
#define NEMU_FB_SIZE_MAX (NEMU_MAX_SCREEN_W * NEMU_MAX_SCREEN_H * 4)
#define AUDIO_SBUF_ADDR (MMIO_BASE + 0x1400000)
#define SDCARD_ADDR (MMIO_BASE + 0x3000000)

extern char _pmem_start;
#define PMEM_SIZE (128 * 1024 * 1024)
#define PMEM_END ((uintptr_t) & _pmem_start + PMEM_SIZE)

#define AUDIO_SBUF_SIZE 0x10000

// The network controller immediately follows the common I/O page.
#define NEMU_CONTROL_END (NEMU_NET_ADDR + NEMU_NET_MMIO_SIZE)

// The final three mappings cover the device registers and network buffers,
// the audio sample buffer and the SD host registers, in that order.
#define NEMU_PADDR_SPACE \
    RANGE(&_pmem_start, PMEM_END), RANGE(FB_ADDR, FB_ADDR + NEMU_FB_SIZE_MAX), \
        RANGE(MMIO_BASE, NEMU_CONTROL_END),                          \
        RANGE(AUDIO_SBUF_ADDR, AUDIO_SBUF_ADDR + AUDIO_SBUF_SIZE),   \
        RANGE(SDCARD_ADDR, SDCARD_ADDR + 0x1000)

typedef uintptr_t PTE;

#define PGSIZE 4096
