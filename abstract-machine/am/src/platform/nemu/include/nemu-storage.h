#ifndef NEMU_STORAGE_H
#define NEMU_STORAGE_H

/* Shared by the AM driver and both NEMU storage devices. All register
 * indices address 32-bit words. Keep the original disk registers in order. */
enum
{
    reg_present,
    reg_blksz,
    reg_blkcnt,
    reg_ready,
    reg_write,
    reg_buf,
    reg_blkno,
    reg_io_blkcnt,
    reg_cmd,
    reg_sdcard_mmio, /* SD host address, or zero when the controller is disabled */
    nr_reg,
};

#define DISK_CMD_GO 1u

/* Offsets in the BCM2835-style SD host used by the bundled Linux driver. */
enum
{
    SDCMD = 0x00 / 4,
    SDARG = 0x04 / 4,
    SDRSP0 = 0x10 / 4,
    SDRSP1 = 0x14 / 4,
    SDRSP2 = 0x18 / 4,
    SDRSP3 = 0x1c / 4,
    SDDATA = 0x40 / 4,
};

#endif
