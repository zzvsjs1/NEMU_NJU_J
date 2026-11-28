#include "navy_h8.h"

// Use the original opcode handlers, including all MMIO and trap side effects.
#define MCU_ReadCodeAdvance Navy_ReadCodeAdvance
#include "generated/h8_opcodes.cpp"
#undef MCU_ReadCodeAdvance

namespace
{
enum class NavyAddressMode : uint8_t
{
    simple,
    direct,
    indirect,
    absolute_br,
    absolute_dp,
    immediate
};

using NavySimpleHandler = void (*)(mcu_t &, uint8_t);
using NavyGeneralHandler = void (*)(mcu_t &, uint8_t, uint8_t);

struct NavyDecodedInstruction
{
    const uint8_t *code = nullptr;

    union
    {
        NavySimpleHandler simple;
        NavyGeneralHandler general;
    } handler{};

    uint16_t constant = 0;
    NavyAddressMode mode = NavyAddressMode::simple;
    MCU_Operand_Size size = MCU_Operand_Size::BYTE;
    uint8_t operand = 0;
    uint8_t operand_reg = 0;
    uint8_t opcode = 0;
    uint8_t opcode_reg = 0;
    uint8_t length = 0;
    int8_t pre_adjustment = 0;
    int8_t post_adjustment = 0;
    bool extended = false;
};

// Doom serialises its synth. Its MCU ROM arrays are loaded before MCU_Reset,
// stay read-only until destruction, and may be reused by a later open().
constexpr unsigned navy_cache_size = 4096;
static_assert((navy_cache_size & (navy_cache_size - 1)) == 0);
NavyDecodedInstruction navy_rom_instructions[navy_cache_size];

void decode_instruction(NavyDecodedInstruction &entry, const uint8_t *code)
{
    entry = {};
    entry.code = code;
    entry.length = 1;

    const uint8_t operand = code[0];
    entry.operand = operand;

    const auto operand_handler = MCU_Operand_Table[operand];

    if (operand_handler != MCU_Operand_General)
    {
        entry.handler.simple = operand_handler;
        return;
    }

    // Only addressing and dispatch are decoded here. Register values, bank
    // selection, exception handling and operation-specific immediates stay live.
    unsigned position = 1;
    auto read_byte = [&]() { return code[position++]; };

    auto read_word = [&]()
    {
        const uint16_t high = read_byte();
        return static_cast<uint16_t>((high << 8) | read_byte());
    };

    entry.operand_reg = operand & 7;
    entry.size = (operand & 8) ? MCU_Operand_Size::WORD : MCU_Operand_Size::BYTE;
    const int step = entry.size == MCU_Operand_Size::WORD || entry.operand_reg == 7 ? 2 : 1;
    entry.mode = NavyAddressMode::direct;

    const unsigned prefix = operand >> 4;

    switch (prefix)
    {
    case 0:
        if (entry.operand_reg == 5)
        {
            entry.mode = NavyAddressMode::absolute_br;
            entry.constant = read_byte();
        }
        else if (entry.operand_reg == 4)
        {
            entry.mode = NavyAddressMode::immediate;
            entry.constant = entry.size == MCU_Operand_Size::WORD ? read_word() : read_byte();
        }

        break;

    case 1:
        if (entry.operand_reg == 5)
        {
            entry.mode = NavyAddressMode::absolute_dp;
            entry.constant = read_word();
        }

        break;

    case 0xb:
    case 0xc:
    case 0xd:
    case 0xe:
    case 0xf:
        entry.mode = NavyAddressMode::indirect;

        if (prefix == 0xb)
            entry.pre_adjustment = -step;

        if (prefix == 0xc)
            entry.post_adjustment = step;

        if (prefix == 0xe)
            entry.constant = static_cast<int8_t>(read_byte());

        if (prefix == 0xf)
            entry.constant = read_word();

        break;
    }

    uint8_t opcode = read_byte();
    entry.extended = opcode == 0;

    if (entry.extended)
        opcode = read_byte();

    entry.opcode = opcode >> 3;
    entry.opcode_reg = opcode & 7;
    entry.length = position;
    entry.handler.general = MCU_Opcode_Table[entry.opcode];
}
} // namespace

void Navy_ClearROMInstructions()
{
    for (auto &entry : navy_rom_instructions)
        entry.code = nullptr;
}

void Navy_ExecuteROMInstruction(mcu_t &mcu)
{
    // Five bytes cover the longest addressing prefix and extended opcode.
    // Immediate bytes read inside the opcode handler still use the legacy path.
    const uint8_t *code = Navy_CodeROM<5>(mcu, mcu.cp, mcu.pc);

    if (!code)
    {
        const uint8_t operand = Navy_ReadCodeAdvance(mcu);
        MCU_Operand_Table[operand](mcu, operand);
        return;
    }

    auto &entry = navy_rom_instructions[mcu.pc & (navy_cache_size - 1)];

    if (entry.code != code)
        decode_instruction(entry, code);

    mcu.pc += entry.length;

    if (entry.mode == NavyAddressMode::simple)
    {
        entry.handler.simple(mcu, entry.operand);
        return;
    }

    uint16_t effective_address = 0;
    uint16_t operand_data = 0;
    uint8_t effective_page = 0;
    unsigned operand_type = GENERAL_DIRECT;

    switch (entry.mode)
    {
    case NavyAddressMode::indirect:
    {
        operand_type = GENERAL_INDIRECT;
        uint16_t &address_reg = mcu.r[entry.operand_reg];

        // R7 always moves by two, including a byte predecrement or postincrement.
        address_reg += entry.pre_adjustment;
        effective_address = address_reg + entry.constant;
        address_reg += entry.post_adjustment;
        effective_page = MCU_GetPageForRegister(mcu, entry.operand_reg);
        break;
    }

    case NavyAddressMode::absolute_br:
        operand_type = GENERAL_ABSOLUTE;
        effective_address = (unsigned(mcu.br) << 8) | entry.constant;
        break;

    case NavyAddressMode::absolute_dp:
        operand_type = GENERAL_ABSOLUTE;
        effective_address = entry.constant;
        effective_page = mcu.dp;
        break;

    case NavyAddressMode::immediate:
        operand_type = GENERAL_IMMEDIATE;
        operand_data = entry.constant;
        break;

    default:
        break;
    }

    mcu.opcode_extended = entry.extended;
    mcu.operand_type = operand_type;
    mcu.operand_ea = effective_address;
    mcu.operand_ep = effective_page;
    mcu.operand_size = entry.size;
    mcu.operand_reg = entry.operand_reg;
    mcu.operand_data = operand_data;
    mcu.operand_status = 0;

    entry.handler.general(mcu, entry.opcode, entry.opcode_reg);
}
