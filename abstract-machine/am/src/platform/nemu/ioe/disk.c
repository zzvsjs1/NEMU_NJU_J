#include <am.h>
#include <nemu.h>
#include <nemu-storage.h>

// The NEMU disk model exposes a compact MMIO register file at DISK_ADDR.
// These enum values are register indices, not byte offsets; DISK_REG() scales
// them to 32-bit addresses so the C side stays tied to the device contract.
#define DISK_REG(offset) (DISK_ADDR + (offset) * sizeof(uint32_t))

void __am_disk_config(AM_DISK_CONFIG_T *cfg)
{
    // AM reports an absent disk as a zero-sized block device. Callers should use
    // present before trusting blksz or blkcnt, matching the other AM config APIs.
    cfg->present = inl(DISK_REG(reg_present)) != 0;
    cfg->blksz = cfg->present ? (int)inl(DISK_REG(reg_blksz)) : 0;
    cfg->blkcnt = cfg->present ? (int)inl(DISK_REG(reg_blkcnt)) : 0;
}

void __am_disk_status(AM_DISK_STATUS_T *stat)
{
    stat->ready = inl(DISK_REG(reg_ready)) != 0;
}

void __am_disk_blkio(AM_DISK_BLKIO_T *io)
{
    // A non-positive request is treated as a no-op, so higher layers can pass
    // calculated lengths without needing an extra guard at every call site.

    if (io->blkcnt <= 0)
    {
        return;
    }

    // NEMU's disk command is synchronous from the AM point of view: wait for any
    // previous command, publish all request registers, issue GO, then wait until
    // the model has copied data to or from the guest buffer.
    while (inl(DISK_REG(reg_ready)) == 0)
    {
    }

    outl(DISK_REG(reg_write), io->write ? 1 : 0);
    outl(DISK_REG(reg_buf), (uintptr_t)io->buf);
    outl(DISK_REG(reg_blkno), (uint32_t)io->blkno);
    outl(DISK_REG(reg_io_blkcnt), (uint32_t)io->blkcnt);

    /*
     * blkcnt is part of the request, not a loop hint for AM.  Letting NEMU copy
     * several adjacent blocks per command is what makes the Nanos bounce-buffer
     * batching useful for large asset reads.
     */
    outl(DISK_REG(reg_cmd), DISK_CMD_GO);

    while (inl(DISK_REG(reg_ready)) == 0)
    {
    }
}

/* The SD host uses memory-mapped PIO on every ISA, including x86 where the
 * primary disk uses port I/O. Commands complete before the response is read. */
enum
{
    SD_WORDS = AM_SDCARD_SECTOR_SIZE / sizeof(uint32_t),
    SD_SEND_EXT_CSD = 8,
    SD_SEND_CSD = 9,
    SD_READ_SINGLE_BLOCK = 17,
    SD_WRITE_SINGLE_BLOCK = 24,
    SD_CMD_FAILED = 1u << 14,
    SD_CSD_WRITE_PROTECT = (1u << 13) | (1u << 12),
    SD_READY = 0x900,
};

static volatile uint32_t *const sd = (volatile uint32_t *)(uintptr_t)SDCARD_ADDR;

static bool sd_host_available(void)
{
    return inl(DISK_REG(reg_sdcard_mmio)) == SDCARD_ADDR;
}

void __am_sdcard_config(AM_SDCARD_CONFIG_T *cfg)
{
    cfg->sectors = 0;
    cfg->writable = false;
    if (!sd_host_available())
        return;

    sd[SDCMD] = SD_SEND_EXT_CSD;
    if (sd[SDRSP0] != SD_READY)
        return;

    /* Drain the whole EXT_CSD transfer. SEC_COUNT occupies bytes 212..215. */
    for (unsigned i = 0; i < SD_WORDS; i++)
    {
        uint32_t word = sd[SDDATA];
        if (i == 212 / 4)
            cfg->sectors = word;
    }

    /* Keep the card read-only unless CMD9 confirms that both the permanent
     * and temporary write-protection bits are clear. */
    sd[SDCMD] = SD_SEND_CSD;
    if (!(sd[SDCMD] & SD_CMD_FAILED))
        cfg->writable = (sd[SDRSP0] & SD_CSD_WRITE_PROTECT) == 0;
}

void __am_sdcard_read(AM_SDCARD_READ_T *io)
{
    io->ok = false;
    if (!io->buf || !sd_host_available())
        return;

    sd[SDARG] = io->sector;
    sd[SDCMD] = SD_READ_SINGLE_BLOCK;
    io->ok = sd[SDRSP0] == SD_READY;
    if (!io->ok)
        return;

    for (unsigned i = 0; i < SD_WORDS; i++)
        io->buf[i] = sd[SDDATA];
}

void __am_sdcard_write(AM_SDCARD_WRITE_T *io)
{
    io->ok = false;
    if (!io->buf || !sd_host_available())
        return;

    sd[SDARG] = io->sector;
    sd[SDCMD] = SD_WRITE_SINGLE_BLOCK;
    if (sd[SDRSP0] != SD_READY)
        return;

    for (unsigned i = 0; i < SD_WORDS; i++)
        sd[SDDATA] = io->buf[i];

    /* The last word triggers the backing file write, which can still fail. */
    io->ok = sd[SDRSP0] == SD_READY;
}
