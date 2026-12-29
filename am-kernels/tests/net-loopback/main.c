#include <am.h>
#include <klib.h>
#include <klib-macros.h>
#include <nemu.h>

static_assert(NEMU_NET_ADDR % PGSIZE == 0 && NEMU_NET_MMIO_SIZE == PGSIZE);

// TX has room for one oversized frame. RX has a guard byte at either end.
static uint8_t tx[NEMU_NET_CAPACITY + 1];
static uint8_t rx[NEMU_NET_CAPACITY + 2];

static void *allocate_page(int size)
{
    assert(size == PGSIZE);
    uintptr_t page = ROUNDUP(heap.start, PGSIZE);
    assert(page + PGSIZE <= (uintptr_t)heap.end);

    heap.start = (void *)(page + PGSIZE);
    return memset((void *)page, 0, PGSIZE);
}

static void free_page(void *page)
{
    panic("unexpected page release during VME initialisation");
}

static void check_mapping(void)
{
    assert(vme_init(allocate_page, free_page));

#if defined(__riscv)
    /*
     * Machine-mode loads can bypass translation. Walk the kernel page table
     * to verify that the device page is identity-mapped and supervisor-only.
     */
    uintptr_t satp;
    asm volatile("csrr %0, satp" : "=r"(satp));

#if __riscv_xlen == 64
    const int levels = 3;
    const int vpn_bits = 9;
    const uintptr_t ppn_mask = (1ul << 44) - 1;
    assert(satp >> 60 == 8);
#else
    const int levels = 2;
    const int vpn_bits = 10;
    const uintptr_t ppn_mask = (1ul << 22) - 1;
    assert(satp >> 31 == 1);
#endif

    const PTE *table = (const PTE *)((satp & ppn_mask) * PGSIZE);
    const uintptr_t page = NEMU_NET_ADDR / PGSIZE;

    for (int level = levels - 1; level >= 0; --level)
    {
        const uintptr_t index = (page >> (level * vpn_bits)) & ((1ul << vpn_bits) - 1);
        const PTE entry = table[index];
        assert(entry & PTE_V);

        if (level == 0)
        {
            assert((entry & (PTE_R | PTE_W | PTE_U)) == (PTE_R | PTE_W));
            assert((entry >> 10) == page);
        }
        else
        {
            assert(!(entry & (PTE_R | PTE_W | PTE_X)));
            table = (const PTE *)((entry >> 10) * PGSIZE);
        }
    }
#elif defined(__ISA_X86__)
    assert(get_cr0() & CR0_PG);

    const uintptr_t page_mask = ~(PGSIZE - 1u);
    const PTE *directory = (const PTE *)(get_cr3() & page_mask);
    const PTE pde = directory[NEMU_NET_ADDR >> 22];
    assert((pde & (PTE_P | PTE_W | PTE_U | PTE_PS)) == (PTE_P | PTE_W));

    const PTE *table = (const PTE *)(pde & page_mask);
    const PTE leaf = table[(NEMU_NET_ADDR >> 12) & 0x3ffu];
    assert((leaf & (PTE_P | PTE_W | PTE_U)) == (PTE_P | PTE_W));
    assert((leaf & page_mask) == NEMU_NET_ADDR);
#elif defined(__ISA_MIPS32__)
    // NEMU accesses kseg1 directly, including after the software TLB is reset.
    static_assert(NEMU_NET_ADDR >= 0xa0000000u && NEMU_NET_ADDR + NEMU_NET_MMIO_SIZE <= 0xc0000000u);
#endif
}

static void check_status(int pending, int available)
{
    const AM_NET_STATUS_T status = io_read(AM_NET_STATUS);
    assert(status.rx_len == pending);
    assert(status.tx_len == available);
}

static void check_untouched(size_t first)
{
    for (size_t i = first; i < sizeof(rx); ++i)
    {
        assert(rx[i] == 0xa5);
    }
}

static void check_received(size_t length)
{
    assert(rx[0] == 0xa5);
    assert(memcmp(rx + 1, tx, length) == 0);
    check_untouched(length + 1);
    check_status(0, NEMU_NET_CAPACITY);
}

static void check_frame(size_t length)
{
    const size_t retry_length = 42;

    memset(rx, 0xa5, sizeof(rx));
    io_write(AM_NET_TX, RANGE(tx, tx + length));
    check_status(length, 0);

    // Overwrite the source to prove the device owns a copy while it is busy.
    tx[5] ^= 0xff;
    io_write(AM_NET_TX, RANGE(tx, tx + retry_length));

    // Polling the status twice must leave the same frame at the head.
    check_status(length, 0);
    check_status(length, 0);

    // A rejected receive must neither acknowledge the slot nor copy a prefix.
    io_write(AM_NET_RX, RANGE(rx + 1, rx + length));
    io_write(AM_NET_RX, RANGE(rx + 1, rx));
    io_write(AM_NET_RX, RANGE(NULL, rx + length));
    check_untouched(0);
    check_status(length, 0);

    // Use an unaligned destination with room beyond the end of shorter frames.
    io_write(AM_NET_RX, RANGE(rx + 1, rx + 1 + NEMU_NET_CAPACITY));
    tx[5] ^= 0xff;
    check_received(length);

    // The acknowledged frame must not be delivered a second time.
    memset(rx, 0xa5, sizeof(rx));
    io_write(AM_NET_RX, RANGE(rx + 1, rx + 1 + length));
    check_untouched(0);

    // Retry the second frame now that the first has been consumed.
    tx[5] ^= 0xff;
    io_write(AM_NET_TX, RANGE(tx, tx + retry_length));
    check_status(retry_length, 0);
    io_write(AM_NET_RX, RANGE(rx + 1, rx + 1 + retry_length));
    check_received(retry_length);
    tx[5] ^= 0xff;
}

static void check_loopback(void)
{
    check_status(0, NEMU_NET_CAPACITY);
    io_write(AM_NET_TX, RANGE(tx, tx));
    io_write(AM_NET_TX, RANGE(tx, tx + NEMU_NET_MIN_FRAME - 1));
    io_write(AM_NET_TX, RANGE(tx, tx + sizeof(tx)));
    io_write(AM_NET_TX, RANGE(tx + 1, tx));
    io_write(AM_NET_TX, RANGE(NULL, tx + 61));
#if UINTPTR_MAX > UINT32_MAX
    // A driver narrowing the length before validation would accept 61 bytes.
    io_write(AM_NET_TX, RANGE(tx, (uintptr_t)tx + (1ull << 32) + 61));
#endif
    check_status(0, NEMU_NET_CAPACITY);

    // Cover the header alone, an ARP-sized frame, an odd length and both upper limits.
    const size_t lengths[] = {NEMU_NET_MIN_FRAME, 42, 61, 1514, NEMU_NET_CAPACITY};

    for (size_t i = 0; i < LENGTH(lengths); ++i)
    {
        tx[11] = i + 1;
        check_frame(lengths[i]);
    }
}

int main(const char *args)
{
    assert(ioe_init());

    if (!io_read(AM_NET_CONFIG).present)
    {
        check_status(0, 0);
        memset(rx, 0xa5, sizeof(rx));
        io_write(AM_NET_TX, RANGE(tx, tx + 61));
        io_write(AM_NET_RX, RANGE(rx, rx + 61));
        check_untouched(0);
        check_status(0, 0);
        printf("NET ABSENT PASS\n");
        return 0;
    }

    // Locally administered MAC addresses and the experimental EtherType 0x88b5.
    tx[0] = 0x02;
    tx[6] = 0x02;
    tx[5] = 0x80;
    tx[12] = 0x88;
    tx[13] = 0xb5;

    for (size_t i = NEMU_NET_MIN_FRAME; i < sizeof(tx); ++i)
    {
        tx[i] = (uint8_t)i;
    }

    check_loopback();
    check_mapping();
    check_loopback();
    printf("NET LOOPBACK PASS\n");
    return 0;
}
