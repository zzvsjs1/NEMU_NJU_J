#include <isa.h>
#include <memory/atomic.h>
#include "local-include/reg.h"
#include <stdio.h> // printf
#include <string.h>

#define REG_FMT ("%-8s " FMT_WORD "%-5s" FMT_DECIMAL_WORD "%-5s" FMT_DECIMAL_WORD_SIGN "\n")

const char *regs[] = {"$0", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0",  "a1",  "a2", "a3", "a4", "a5",
                      "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};

typedef struct
{
    word_t addr;      // CSR address.
    const char *name; // Display and debugger name.
} csr_disp_t;

static const csr_disp_t csr_list[] = {
#ifdef CONFIG_RISCV_FPU
    {RISCV_CSR_FFLAGS, "fflags"}, {RISCV_CSR_FRM, "frm"},           {RISCV_CSR_FCSR, "fcsr"},
#endif
    {RISCV_CSR_SATP, "satp"},     {RISCV_CSR_MSTATUS, "mstatus"},
    {RISCV_CSR_MISA, "misa"},
    {RISCV_CSR_MTVEC, "mtvec"},   {RISCV_CSR_MSCRATCH, "mscratch"}, {RISCV_CSR_MEPC, "mepc"},
    {RISCV_CSR_MCAUSE, "mcause"}, {RISCV_CSR_MTVAL, "mtval"},
};

/** @brief Keep the CSR table length derived from the table itself to avoid drift. */
static size_t csr_list_len(void)
{
    return sizeof(csr_list) / sizeof(csr_list[0]);
}

/** @brief Small equality wrapper keeps NULL handling explicit at the call sites. */
static bool str_eq(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

/**
 * @brief Resolve an ABI register name or an architectural xN name to a GPR index.
 * @return An index in the configured register file or -1 for an unknown name.
 */
static int reg_name_to_index(const char *name)
{
    if (name == NULL)
    {
        return -1;
    }

    if (str_eq(name, "0"))
    {
        return 0;
    }

    for (int i = 0; i < RISCV_GPR_NUM; i++)
    {
        if (str_eq(regs[i], name))
        {
            return i;
        }
    }

    // Bound each architectural xN alias by the configured register count.
    // The same parser serves the full and reduced register files.
    if (name[0] == 'x' && name[1] >= '0' && name[1] <= '9')
    {
        int idx = 0;

        for (const char *p = name + 1; *p != '\0'; p++)
        {
            if (*p < '0' || *p > '9')
            {
                return -1;
            }

            idx = idx * 10 + (*p - '0');

            if (idx >= RISCV_GPR_NUM)
            {
                return -1;
            }
        }

        if (idx >= 0)
        {
            return idx;
        }
    }

    return -1;
}

/**
 * @brief Convert a supported CSR display name to its numeric address.  Only CSRs that
 * are modelled in CPU_state are accepted, so the monitor never fabricates state
 * for unimplemented registers.
 */
static bool csr_name_to_address(const char *name, word_t *addr)
{
    if (name == NULL || addr == NULL)
    {
        return false;
    }

    for (size_t i = 0; i < csr_list_len(); i++)
    {
        if (str_eq(csr_list[i].name, name))
        {
            *addr = csr_list[i].addr;
            return true;
        }
    }

    return false;
}

/**
 * @brief Read a CSR by architectural value.  FP control CSRs are overlapping views of
 * one fcsr slot, so a pointer API cannot represent them without duplicated
 * state.  Ordinary CSRs continue to use their direct backing storage below.
 */
word_t getCSRValue(const word_t address)
{
    switch (address)
    {
#ifdef CONFIG_RISCV_FPU
    case RISCV_CSR_FFLAGS:
        return cpu.fcsr & RISCV_FFLAGS_MASK;
    case RISCV_CSR_FRM:
        return (cpu.fcsr & RISCV_FRM_MASK) >> RISCV_FRM_SHIFT;
    case RISCV_CSR_FCSR:
        return cpu.fcsr & RISCV_FCSR_MASK;
#endif
    case RISCV_CSR_MISA:
    {
        // All supported NEMU RISC-V profiles implement A. RV32E changes
        // the base register set advertised below while retaining word atomics.
        word_t misa = ((word_t)RISCV_MISA_MXL_ENCODING << RISCV_MISA_MXL_SHIFT) |
                      (1u << ('A' - 'A')) | (1u << ('M' - 'A')) | (1u << ('S' - 'A')) | (1u << ('U' - 'A'));
#ifdef CONFIG_RVE
        misa |= 1u << ('E' - 'A');
#else
        misa |= 1u << ('I' - 'A');
#endif
#ifdef CONFIG_RISCV_FPU
        misa |= 1u << ('F' - 'A');
#endif
#ifdef CONFIG_RISCV_D
        misa |= (word_t)1u << ('D' - 'A');
#endif
        return misa;
    }
    default:
        break;
    }

    return (word_t)(*getCSRAddress(address));
}

/**
 * @brief Write one implemented CSR after the instruction path has checked privilege,
 * read-only status, and FS permission.  FP alias writes update only their
 * visible field and mark the shared floating-point state Dirty.
 */
void setCSRValue(const word_t address, word_t value)
{
#ifdef CONFIG_RV64
    if (address == RISCV_CSR_SATP)
    {
        const word_t mode = (value & RISCV64_SATP_MODE_MASK) >> RISCV64_SATP_MODE_SHIFT;

        // Sv39 and Bare are the only implemented modes. An unsupported MODE
        // leaves the entire CSR unchanged, including its ASID and root PPN.
        if (mode != RISCV_SATP_MODE_BARE && mode != RISCV64_SATP_MODE_SV39)
        {
            return;
        }
    }
#endif

    if (address == RISCV_CSR_SATP)
        pmem_clear_reservation();

    if (address == RISCV_CSR_MEPC)
        value = riscv_mepc_value(value);

    // The implemented extensions are fixed. Ignore WARL attempts to change them.
    if (address == RISCV_CSR_MISA)
        return;

#ifdef CONFIG_RISCV_FPU
    switch (address)
    {
    case RISCV_CSR_FFLAGS:
        cpu.fcsr = (cpu.fcsr & ~RISCV_FFLAGS_MASK) | ((uint32_t)value & RISCV_FFLAGS_MASK);
        cpu.csr.mstatus = riscv_mstatus_mark_fp_dirty(cpu.csr.mstatus);
        return;
    case RISCV_CSR_FRM:
        cpu.fcsr = (cpu.fcsr & ~RISCV_FRM_MASK) | (((uint32_t)value & RISCV_FRM_VALUE_MASK) << RISCV_FRM_SHIFT);
        cpu.csr.mstatus = riscv_mstatus_mark_fp_dirty(cpu.csr.mstatus);
        return;
    case RISCV_CSR_FCSR:
        cpu.fcsr = (uint32_t)value & RISCV_FCSR_MASK;
        cpu.csr.mstatus = riscv_mstatus_mark_fp_dirty(cpu.csr.mstatus);
        return;
    default:
        break;
    }
#endif

    rtlreg_t *csr = getCSRAddress(address);
    *csr = address == RISCV_CSR_MSTATUS ? riscv_mstatus_normalise(value) : value;
}

/**
 * @brief Return the storage location for an implemented CSR.  Instruction execution
 * should use value-based get/set helpers.  This legacy accessor remains for
 * ordinary storage-backed CSRs. An assertion catches attempts to represent
 * an aliased FP CSR as a standalone pointer.
 */
rtlreg_t *getCSRAddress(const word_t address)
{
    switch (address)
    {
    case RISCV_CSR_SATP:
        return &cpu.csr.satp;
    case RISCV_CSR_MSTATUS:
        return &cpu.csr.mstatus;
    case RISCV_CSR_MTVEC:
        return &cpu.csr.mtvec;
    case RISCV_CSR_MSCRATCH:
        return &cpu.csr.mscratch;
    case RISCV_CSR_MEPC:
        return &cpu.csr.mepc;
    case RISCV_CSR_MCAUSE:
        return &cpu.csr.mcause;
    case RISCV_CSR_MTVAL:
        return &cpu.csr.mtval;
    default:
        Assert(false, "Invalid csr address: " FMT_WORD "\n", address);
        return NULL; // Keep the compiler happy after Assert().
    }
}

/** @brief Check whether the CSR exists in this simplified RISC-V model. */
bool isCSRImplemented(const word_t address)
{
    for (size_t i = 0; i < csr_list_len(); i++)
    {
        if (csr_list[i].addr == address)
        {
            return true;
        }
    }

    return false;
}

/** @brief Check whether the access class encoded in a CSR address permits writes. */
bool isCSRWriteable(const word_t csrAddr)
{
    // The instruction path has already checked privilege using the
    // neighbouring address field. Only the access class remains to check.
    const uint32_t access_type = (csrAddr >> RISCV_CSR_ACCESS_SHIFT) & RISCV_CSR_ACCESS_MASK;
    return access_type != RISCV_CSR_ACCESS_READ_ONLY;
}

/**
 * @brief Print GPRs, pc, and modelled CSRs in hexadecimal plus signed/unsigned decimal.
 * @note Diagnostic reads must leave x0 and CSR state unchanged.
 */
void isa_reg_display()
{
    printf("\n");

    for (int i = 0; i < RISCV_GPR_NUM; i++)
    {
        const word_t v = gpr(i);
        printf(REG_FMT, reg_name(i, 8), v, " ", v, " ", (sword_t)v);
    }

    {
        const word_t pc = ((riscv_CPU_state *)&cpu)->pc;
        printf(REG_FMT, "pc", pc, " ", pc, " ", (sword_t)pc);
    }

    printf("\n\n");

    for (size_t i = 0; i < csr_list_len(); i++)
    {
        const word_t v = getCSRValue(csr_list[i].addr);
        printf(REG_FMT, csr_list[i].name, v, " ", v, " ", (sword_t)v);
    }

    printf("\n\n");
}

/**
 * @brief Resolve a monitor expression token such as "$a0", "pc", or "mstatus" to the
 * current value.  Unknown names report failure through the success flag and keep
 * the sentinel return value for legacy callers.
 */
word_t isa_reg_str2val(const char *s, bool *success)
{
    if (success == NULL)
    {
        return (word_t)-1;
    }

    if (s == NULL)
    {
        *success = false;
        PRI_ERR_E("Unknown register or CSR: NULL.\n");
        return (word_t)-1;
    }

    if (str_eq(s, "pc"))
    {
        *success = true;
        return ((riscv_CPU_state *)&cpu)->pc;
    }

    const int reg_idx = reg_name_to_index(s);

    if (reg_idx >= 0)
    {
        *success = true;
        return gpr(reg_idx);
    }

    word_t csr_addr = 0;

    if (csr_name_to_address(s, &csr_addr))
    {
        *success = true;
        return getCSRValue(csr_addr);
    }

    *success = false;
    PRI_ERR("Unknown register or CSR %s.\n", s);
    return (word_t)-1;
}

/**
 * @brief Debugger-side register write.  It accepts the same names as reads, preserves
 * x0 as the hard-wired zero register, and applies mstatus normalisation for CSR
 * writes so monitor changes obey the same WARL rule as guest instructions.
 */
void isa_set_reg_val(const char *name, const word_t val)
{
    if (name == NULL)
    {
        PRI_ERR_E("Failed to set value, register name is NULL.\n");
        return;
    }

    if (str_eq("pc", name))
    {
        ((riscv_CPU_state *)&cpu)->pc = val;
        return;
    }

    const int reg_idx = reg_name_to_index(name);

    if (reg_idx >= 0)
    {
        // RISC-V x0 is hard-wired to zero, so debugger writes are ignored.
        if (reg_idx == 0)
        {
            return;
        }

        gpr(reg_idx) = val;
        return;
    }

    word_t csr_addr = 0;

    if (csr_name_to_address(name, &csr_addr))
    {
        setCSRValue(csr_addr, val);
        return;
    }

    PRI_ERR("Failed to set value, unknown register or CSR %s.\n", name);
}
