/***************************************************************************************
 * Copyright (c) 2014-2024 Zihao Yu, Nanjing University
 *
 * NEMU is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 *
 * See the Mulan PSL v2 for more details.
 ***************************************************************************************/

#define _FILE_OFFSET_BITS 64
#include <device/map.h>
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu-storage.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "mmc.h"

/* The bundled Linux sdhost driver issues synchronous PIO commands. Both
 * SDARG and EXT_CSD_SEC_CNT use 512-byte sectors, even for small images. */
#define READ_BL_LEN 9u
#define SECTOR_SIZE (1u << READ_BL_LEN)
#define SECTOR_WORDS (SECTOR_SIZE / sizeof(uint32_t))
#define SDCARD_MMIO_SIZE 0x80u
#define SDCMD_NEW_FLAG 0x8000u
#define SDCMD_FAIL_FLAG 0x4000u

static int image_fd = -1;
static bool write_enabled;
static uint32_t sector_count;
static uint32_t *base = NULL;
static uint32_t block_count; /* CMD23 applies to the next transfer only. */
static uint32_t next_sector;
static uint32_t sectors_left;
static uint32_t data[SECTOR_WORDS];
static bool writing;
static uint32_t words_left;

static void end_transfer(void)
{
    writing = false;
    words_left = sectors_left = block_count = 0;
    base[SDDATA] = 0;
}

static void fail_command(uint32_t status)
{
    end_transfer();
    base[SDRSP0] = status;
    base[SDCMD] |= SDCMD_FAIL_FLAG;
}

/* Read a complete sector before exposing any of it. In the other direction
 * wait until all 128 words arrive, so a cancelled command never writes a
 * partial sector. The file offset must be wide even for a 32-bit guest. */
static void transfer_sector(void)
{
    const off_t offset = (off_t)next_sector * SECTOR_SIZE;
    if (writing)
    {
        /* flock coordinates NEMU instances. Reject an externally resized
         * image too, since pwrite would otherwise silently extend it. */
        struct stat st;
        if (fstat(image_fd, &st) != 0 || st.st_size != (off_t)sector_count * SECTOR_SIZE)
        {
            Log("sdcard: cannot verify the original image size before writing sector %u", next_sector);
            fail_command(R1_ERROR);
            return;
        }
    }

    ssize_t bytes;
    do
    {
        bytes = writing ? pwrite(image_fd, data, sizeof(data), offset) : pread(image_fd, data, sizeof(data), offset);
    } while (bytes < 0 && errno == EINTR);

    if (bytes != sizeof(data))
    {
        Log("sdcard: cannot %s sector %u: %s", writing ? "write" : "read", next_sector, bytes < 0 ? strerror(errno) : "short transfer");
        fail_command(R1_ERROR);
        return;
    }

    next_sector++;
    sectors_left--;
    if (writing && sectors_left == 0)
    {
        end_transfer();
        return;
    }

    words_left = SECTOR_WORDS;
}

static void start_transfer(uint32_t first, uint32_t count, bool write)
{
    if (write && !write_enabled)
    {
        fail_command(R1_WP_VIOLATION);
        return;
    }

    if (first >= sector_count || count > sector_count - first)
    {
        fail_command(R1_OUT_OF_RANGE);
        return;
    }

    /* CMD18 and CMD25 without a preceding CMD23 run until CMD12 or EOF. */
    next_sector = first;
    sectors_left = count == 0 ? sector_count - first : count;
    writing = write;
    if (writing)
    {
        words_left = SECTOR_WORDS;
    }
    else
    {
        transfer_sector();
    }
}

static void send_csd(void)
{
    /* Legacy MMC CSD has a 12-bit C_SIZE and a 3-bit C_SIZE_MULT. Select
     * the smallest multiplier that fits. EXT_CSD carries the exact size. */
    uint32_t mult = 0;
    while (mult < 7 && (sector_count >> (mult + 2)) > 4096)
    {
        mult++;
    }

    const uint32_t units = sector_count >> (mult + 2);
    uint32_t size = units == 0 ? 0 : units - 1;
    if (size > 4095)
    {
        size = 4095;
    }

    base[SDRSP0] = 0x92404001;
    base[SDRSP1] = 0x124817e3 | (mult << 15) | ((size & 3u) << 30);
    base[SDRSP2] = ((CCC_BASIC | CCC_BLOCK_READ) << 20) | (READ_BL_LEN << 16) | (size >> 2);
    base[SDRSP3] = 0x9026012a;

    if (write_enabled)
    {
        base[SDRSP2] |= CCC_BLOCK_WRITE << 20;
    }
    else
    {
        base[SDRSP0] |= 1u << 13; /* PERM_WRITE_PROTECT */
    }
}

static void sdcard_handle_cmd(uint32_t cmd)
{
    const uint32_t count = block_count;
    const uint32_t arg = base[SDARG];
    end_transfer();
    base[SDCMD] &= ~(SDCMD_NEW_FLAG | SDCMD_FAIL_FLAG);
    base[SDRSP1] = base[SDRSP2] = base[SDRSP3] = 0;

    if (image_fd < 0)
    {
        fail_command(R1_ERROR);
        return;
    }

    base[SDRSP0] = (R1_STATE_TRAN << 9) | R1_READY_FOR_DATA;
    switch (cmd)
    {
    case MMC_GO_IDLE_STATE:
    case MMC_SLEEP_AWAKE:
    case MMC_APP_CMD:
    case MMC_SET_RELATIVE_ADDR:
    case MMC_SELECT_CARD:
    case MMC_SEND_STATUS:
    case MMC_STOP_TRANSMISSION:
        break;
    case MMC_SEND_OP_COND:
        base[SDRSP0] = 0xc0ff8000; /* Ready, sector addressing */
        break;
    case MMC_ALL_SEND_CID:
    case MMC_SEND_CID:
        base[SDRSP0] = 0x00000001;
        base[SDRSP3] = 0x15000000;
        break;
    case MMC_SEND_CSD:
        send_csd();
        break;
    case MMC_SEND_EXT_CSD:
        memset(data, 0, sizeof(data));
        data[EXT_CSD_REV / 4] = 2;
        data[EXT_CSD_SEC_CNT / 4] = sector_count;
        words_left = SECTOR_WORDS;
        break;
    case MMC_SET_BLOCKLEN:
        if (arg != SECTOR_SIZE)
        {
            fail_command(R1_BLOCK_LEN_ERROR);
        }
        break;
    case MMC_SET_BLOCK_COUNT:
        /* Only simple 16-bit counts are supported. Masking a larger value
         * could accidentally turn a bounded request into a stream. */
        if (arg > UINT16_MAX)
        {
            fail_command(R1_BLOCK_LEN_ERROR);
            break;
        }

        block_count = arg;
        break;
    case MMC_READ_SINGLE_BLOCK:
    case MMC_WRITE_BLOCK:
        start_transfer(arg, 1, cmd == MMC_WRITE_BLOCK);
        break;
    case MMC_READ_MULTIPLE_BLOCK:
    case MMC_WRITE_MULTIPLE_BLOCK:
        start_transfer(arg, count, cmd == MMC_WRITE_MULTIPLE_BLOCK);
        break;
    case MMC_ERASE:
        fail_command(write_enabled ? R1_ILLEGAL_COMMAND : R1_WP_VIOLATION);
        break;
    default:
        fail_command(R1_ILLEGAL_COMMAND);
    }
}

static void sdcard_io_handler(uint32_t offset, int len, bool is_write)
{
    if (len != 4 || offset % 4 != 0)
    {
        memset((uint8_t *)base + offset, 0, len);
        fail_command(R1_ILLEGAL_COMMAND);
        return;
    }

    switch (offset / 4)
    {
    case SDCMD:
        if (is_write)
        {
            sdcard_handle_cmd(base[SDCMD] & 0x3f);
        }
        break;
    case SDDATA:
        if (is_write != writing)
        {
            fail_command(write_enabled ? R1_ILLEGAL_COMMAND : R1_WP_VIOLATION);
            break;
        }

        if (writing)
        {
            data[SECTOR_WORDS - words_left] = base[SDDATA];
            words_left--;
            if (words_left == 0)
            {
                transfer_sector();
            }
            break;
        }

        if (words_left == 0 && sectors_left != 0)
        {
            transfer_sector();
        }

        if (words_left == 0)
        {
            base[SDDATA] = 0;
            break;
        }

        base[SDDATA] = data[SECTOR_WORDS - words_left];
        words_left--;
        break;
    }
}

void init_sdcard(void)
{
    base = (uint32_t *)new_space(SDCARD_MMIO_SIZE);
    memset(base, 0, SDCARD_MMIO_SIZE);
    add_mmio_map("sdhci", CONFIG_SDCARD_CTL_MMIO, base, SDCARD_MMIO_SIZE, sdcard_io_handler);

    const char *path = getenv("NEMU_SDCARD");
    if (path == NULL)
    {
        path = CONFIG_SDCARD_IMG_PATH;
    }

    if (*path == '\0')
    {
        return;
    }

    const char *mode = getenv("NEMU_SDCARD_MODE");
    if (mode == NULL)
    {
        mode = MUXDEF(CONFIG_SDCARD_WRITABLE, "rw", "ro");
    }

    const bool writable = strcmp(mode, "rw") == 0;
    if (!writable && strcmp(mode, "ro") != 0)
    {
        Log("sdcard: invalid NEMU_SDCARD_MODE '%s', expected ro or rw", mode);
        return;
    }

    /* O_NONBLOCK prevents a misconfigured FIFO from hanging the emulator
     * before fstat can reject it. Hold the lock for the lifetime of the image. */
    int fd = open(path, (writable ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        Log("sdcard: cannot open '%s': %s", path, strerror(errno));
        return;
    }

    if (flock(fd, (writable ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
    {
        Log("sdcard: cannot obtain %s lock on '%s': %s", writable ? "exclusive" : "shared", path, strerror(errno));
        close(fd);
        return;
    }

    struct stat st;
    if (fstat(fd, &st) != 0)
    {
        Log("sdcard: cannot inspect '%s': %s", path, strerror(errno));
        close(fd);
        return;
    }

    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size % SECTOR_SIZE != 0 || st.st_size / SECTOR_SIZE > UINT32_MAX)
    {
        Log("sdcard: '%s' must be a regular image with 1 to %u whole 512-byte sectors", path, UINT32_MAX);
        close(fd);
        return;
    }

#ifdef CONFIG_SDCARD_FIXED_SIZE
    /* The filesystem already describes the layout of the backing image.
     * Resizing it or advertising fewer sectors could make data inaccessible. */
    const off_t expected = (off_t)CONFIG_SDCARD_SIZE_MIB * 1024 * 1024;
    if (st.st_size != expected)
    {
        Log("sdcard: '%s' is %jd bytes, expected %d MiB. Select a matching image or disable fixed capacity in menuconfig",
            path, (intmax_t)st.st_size, CONFIG_SDCARD_SIZE_MIB);
        close(fd);
        return;
    }
#endif

#ifdef CONFIG_HAS_DISK
    /* The system disk is writable independently of the card's access mode.
     * Compare open files so aliases cannot attach it a second time. */
    extern bool disk_uses_image(int fd);
    if (disk_uses_image(fd))
    {
        Log("sdcard: '%s' is already in use as the system disk", path);
        close(fd);
        return;
    }
#endif

    image_fd = fd;
    write_enabled = writable;
    sector_count = (uint32_t)(st.st_size / SECTOR_SIZE);
    Log("sdcard: using '%s' %s, %u sectors", path, writable ? "read-write" : "read-only", sector_count);
}
