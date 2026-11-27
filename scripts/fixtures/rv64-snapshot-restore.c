#include <isa.h>
#include <isa-jit.h>
#include <memory/paddr.h>
#include <utils.h>
#include <sys/stat.h>
#include <unistd.h>

CPU_state cpu;
NEMUState nemu_state;
uint64_t g_nr_guest_instr;
static unsigned jit_flushes;
static bool fail_close;

void isa_jit_flush_all(void)
{
    jit_flushes++;
}

int __real_fclose(FILE *fp);
int __wrap_fclose(FILE *fp)
{
    int result = __real_fclose(fp);
    return fail_close ? EOF : result;
}

static void set_state(uint8_t value)
{
    cpu.pc = CONFIG_MBASE + value * 4;
    nemu_state.halt_ret = value;
    g_nr_guest_instr = value;
    memset(guest_to_host(CONFIG_MBASE), value, CONFIG_MSIZE);
}

static void check_state(uint8_t value, const uint8_t *pmem_base, unsigned expected_flushes)
{
    assert(cpu.pc == CONFIG_MBASE + value * 4u);
    assert(nemu_state.halt_ret == value);
    assert(g_nr_guest_instr == value);
    assert(jit_flushes == expected_flushes);
    assert(guest_to_host(CONFIG_MBASE) == pmem_base);
    for (size_t i = 0; i < CONFIG_MSIZE; i++)
    {
        assert(pmem_base[i] == value);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *path = argv[1];
    const uint8_t *pmem_base = guest_to_host(CONFIG_MBASE);
    const uint8_t saved = 0x12;
    const uint8_t live = 0x34;

    set_state(saved);
    save_snapshot(path);
    struct stat info;
    /* Low-RAM v1 files encode the magic, version, base and size as four
     * 32-bit words, followed by two host sizes and the instruction count. */
    const size_t header_size = 4 * sizeof(uint32_t) + 2 * sizeof(size_t) + sizeof(uint64_t);
    assert(stat(path, &info) == 0);
    assert((size_t)info.st_size == header_size + sizeof(cpu) + sizeof(nemu_state) + CONFIG_MSIZE);
    assert(truncate(path, info.st_size - CONFIG_MSIZE / 2) == 0);
    set_state(live);
    load_snapshot(path);
    check_state(live, pmem_base, 0);

    set_state(saved);
    save_snapshot(path);
    set_state(live);
    fail_close = true;
    load_snapshot(path);
    fail_close = false;
    check_state(live, pmem_base, 0);

    load_snapshot(path);
    check_state(saved, pmem_base, 1);
    puts("RV64 snapshot restore passed");
    return 0;
}
