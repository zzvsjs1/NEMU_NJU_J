#define _FILE_OFFSET_BITS 64
#include <device/map.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

void init_sdcard(void);

/* Replace only the MMIO bus. NEMU invokes the device before a load and after a store. */
static uint32_t registers[0x80 / 4];
static io_callback_t callback;

uint8_t *new_space(int size)
{
    assert(size == sizeof(registers));
    return (uint8_t *)registers;
}

void add_mmio_map(const char *name, paddr_t addr, void *space, uint32_t len, io_callback_t handler)
{
    assert(space == registers && addr == 0xa3000000u && len == sizeof(registers));
    callback = handler;
}

enum
{
    CMD = 0,
    ARG = 4,
    RESP = 0x10,
    DATA = 0x40
};

static uint32_t read_reg(unsigned offset)
{
    callback(offset, 4, false);
    return registers[offset / 4];
}

static void write_reg(unsigned offset, uint32_t value)
{
    registers[offset / 4] = value;
    callback(offset, 4, true);
}

static uint32_t command(uint32_t cmd, uint32_t arg)
{
    write_reg(ARG, arg);
    write_reg(CMD, 0x8000 | cmd);
    return read_reg(RESP);
}

static void check_sector(uint32_t first_word)
{
    for (unsigned i = 0; i < 128; i++)
    {
        assert(read_reg(DATA) == first_word + i);
    }
}

static void test_card_info(uint32_t sectors, bool read_only)
{
    assert(command(1, 0) & (1u << 30)); /* Sector addressing */
    assert(((command(9, 0) & (1u << 13)) != 0) == read_only);
    assert(((read_reg(RESP + 8) & (1u << 24)) != 0) == !read_only); /* CCC_BLOCK_WRITE */
    assert(command(8, 0) == 0x900);
    for (unsigned i = 0; i < 128; i++)
    {
        uint32_t value = read_reg(DATA);
        if (i == 53)
        {
            assert(value == sectors);
        }
    }
    assert(read_reg(DATA) == 0);
}

static void write_sector(uint32_t first_word)
{
    for (unsigned i = 0; i < 128; i++)
    {
        write_reg(DATA, first_word + i);
    }
    assert(read_reg(RESP) == 0x900);
}

static void test_writes(const char *path)
{
    /* Sparse 32 GiB card. Truncating offsets to 32 bits would alias its last
     * sector to one much closer to the beginning of the image. */
    const uint32_t sectors = 67108864;
    const off_t size = (off_t)sectors * 512;
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(fd >= 0 && ftruncate(fd, size) == 0);
    init_sdcard();
    test_card_info(sectors, false);
    assert(flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK);

    /* An incomplete block is never visible on the host, even after CMD12. */
    assert(command(24, 0) == 0x900);
    for (unsigned i = 0; i < 127; i++)
    {
        write_reg(DATA, i + 1);
    }

    uint32_t word;
    assert(pread(fd, &word, 4, 0) == 4 && word == 0);
    assert(command(12, 0) == 0x900);
    assert(pread(fd, &word, 4, 0) == 4 && word == 0);

    assert(command(24, 0) == 0x900);
    write_reg(DATA, 0xdeadbeef);
    assert(read_reg(DATA) == 0 && read_reg(RESP) != 0x900);
    assert(pread(fd, &word, 4, 0) == 4 && word == 0);

    assert(command(24, sectors - 1) == 0x900);
    write_sector(513);
    assert(pread(fd, &word, 4, size - 4) == 4 && word == 640);
    assert(command(17, sectors - 1) == 0x900);
    check_sector(513);
    assert(command(24, sectors) & 0x80000000u);
    assert(command(24, UINT32_MAX) & 0x80000000u);

    /* An overflowing count must not turn into an unbounded write. */
    assert(command(23, 0x10000) != 0x900);
    assert(command(23, 2) == 0x900);
    assert(command(25, sectors - 1) & 0x80000000u);
    assert(command(23, 2) == 0x900);
    assert(command(25, 0) == 0x900);
    write_sector(1);
    write_sector(129);
    write_reg(DATA, 0xdeadbeef);
    assert(read_reg(RESP) != 0x900);
    assert(command(18, 0) == 0x900);
    check_sector(1);
    check_sector(129);
    assert(read_reg(DATA) == 0);

    assert(command(25, 2) == 0x900);
    write_sector(257);
    write_reg(DATA, 0xdeadbeef);
    assert(command(17, 2) == 0x900);
    check_sector(257);
    assert(read_reg(DATA) == 0);
    assert(pread(fd, &word, 4, 3 * 512) == 4 && word == 0);
    assert(lseek(fd, 0, SEEK_END) == size);

    /* Out-of-band truncation must not let a later write grow the file. */
    assert(command(24, 1) == 0x900);
    assert(ftruncate(fd, 512) == 0);
    for (unsigned i = 0; i < 128; i++)
    {
        write_reg(DATA, i);
    }
    assert(read_reg(RESP) & (1u << 19));
    assert(lseek(fd, 0, SEEK_END) == 512);
    assert(close(fd) == 0);
}

static void test_reads(void)
{
    assert(command(17, 2) == 0x900);
    check_sector(257);
    assert(read_reg(DATA) == 0);

    assert(command(23, 2) == 0x900);
    assert(command(18, 0) == 0x900);
    check_sector(1);
    check_sector(129);
    assert(read_reg(DATA) == 0);

    /* Without CMD23 a multiple-block read continues until CMD12 or end of media. */
    assert(command(18, 1) == 0x900);
    assert(read_reg(DATA) == 129);
    (void)read_reg(CMD);
    assert(read_reg(DATA) == 130);
    assert(command(12, 0) == 0x900);
    assert(read_reg(DATA) == 0);
}

static void test_errors(const char *path)
{
    assert(command(16, 256) & (1u << 29));
    assert(command(16, 512) == 0x900);
    assert(command(23, 2) == 0x900);
    assert(command(18, 2) & 0x80000000u);
    assert(read_reg(DATA) == 0);
    assert(command(17, UINT32_MAX) & 0x80000000u);
    assert(command(17, 3) & 0x80000000u);
    assert(command(63, 0) & (1u << 22));
    assert(read_reg(CMD) & 0x4000);
    assert(read_reg(DATA) == 0);

    for (unsigned cmd = 24; cmd <= 25; cmd++)
    {
        assert(command(cmd, 0) & (1u << 26));
        write_reg(DATA, 0xdeadbeef);
        assert(read_reg(DATA) == 0);
    }

    assert(command(17, 0) == 0x900);
    assert((read_reg(CMD) & 0x4000) == 0);
    check_sector(1);

    /* A failed host read must not expose the preceding successful transfer. */
    assert(chmod(path, 0600) == 0);
    assert(truncate(path, 512) == 0);
    assert(command(17, 1) & (1u << 19));
    assert(read_reg(DATA) == 0);
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[2], "writable") == 0)
    {
        test_writes(argv[1]);
        return 0;
    }

    if (argc == 2 && strcmp(argv[1], "protected") == 0)
    {
        /* Explicit ro overrides a writable build without changing capacity. */
        init_sdcard();
        test_card_info(67108864, true);
        assert(command(24, 0) & (1u << 26));
        return 0;
    }

    if (argc == 2 && strcmp(argv[1], "persisted") == 0)
    {
        /* The previous process kept only the first sector after testing
         * external truncation. Reopen that sector with the default mode. */
        init_sdcard();
        test_card_info(1, true);
        assert(command(17, 0) == 0x900);
        check_sector(1);
        return 0;
    }

    if (argc == 1 || strcmp(argv[1], "reader-lock") == 0 || strcmp(argv[1], "writer-lock") == 0)
    {
        int peer = -1;
        if (argc != 1)
        {
            peer = open("default.img", O_RDWR);
            assert(peer >= 0);
            assert(flock(peer, strcmp(argv[1], "reader-lock") == 0 ? LOCK_SH : LOCK_EX) == 0);
        }

        init_sdcard();
        assert(command(8, 0) != 0x900);
        assert(read_reg(DATA) == 0);
        assert(command(17, 0) != 0x900);
        assert(read_reg(DATA) == 0);
        if (peer >= 0)
        {
            assert(close(peer) == 0);
        }
        return 0;
    }

    const char *path = argv[1];
    FILE *file = fopen(path, "wbx");
    assert(file != NULL);
    for (uint32_t word = 1; word <= 384; word++)
    {
        assert(fwrite(&word, 4, 1, file) == 1);
    }
    assert(fclose(file) == 0);
    assert(chmod(path, 0400) == 0);

    init_sdcard();
    test_card_info(3, true);
    int peer = open(path, O_RDONLY);
    assert(peer >= 0 && flock(peer, LOCK_SH | LOCK_NB) == 0);
    assert(flock(peer, LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK);
    assert(close(peer) == 0);
    test_reads();
    test_errors(path);
}
