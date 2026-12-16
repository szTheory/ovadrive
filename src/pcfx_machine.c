#include "pcfx_machine.h"

#include <string.h>

#define PCFX_RAM_BASE UINT32_C(0x00000000)

static bool span_fits(uint32_t address,
                      size_t width,
                      uint32_t base,
                      uint32_t size)
{
    uint32_t offset;
    if (address < base) {
        return false;
    }
    offset = address - base;
    return offset <= size && width <= (size_t)(size - offset);
}

static bool span_is_mapped(const struct pcfx_machine *machine,
                           uint32_t address,
                           size_t width)
{
    return span_fits(address, width, PCFX_RAM_BASE, PCFX_RAM_SIZE) ||
           (span_fits(address, width, PCFX_ROM_BASE, PCFX_ROM_SIZE) &&
            machine->rom_size == PCFX_ROM_SIZE);
}

static bool read_bus(const struct pcfx_machine *machine,
                     uint32_t address,
                     size_t width,
                     uint32_t *value)
{
    const uint8_t *bytes;
    size_t offset;
    size_t index;
    uint32_t assembled = 0U;
    if (machine == NULL || value == NULL ||
        !span_is_mapped(machine, address, width)) {
        return false;
    }
    if (address < PCFX_RAM_SIZE) {
        bytes = machine->ram;
        offset = (size_t)address;
    } else {
        bytes = machine->rom;
        offset = (size_t)(address - PCFX_ROM_BASE);
    }
    for (index = 0U; index < width; ++index) {
        assembled |= (uint32_t)bytes[offset + index]
                     << (unsigned)(index * 8U);
    }
    *value = assembled;
    return true;
}

static bool write_ram_word(struct pcfx_machine *machine,
                           uint32_t address,
                           uint32_t value)
{
    size_t offset;
    if (machine == NULL ||
        !span_fits(address, 4U, PCFX_RAM_BASE, PCFX_RAM_SIZE)) {
        return false;
    }
    offset = (size_t)address;
    machine->ram[offset] = (uint8_t)(value & UINT32_C(0x000000ff));
    machine->ram[offset + 1U] = (uint8_t)((value >> 8) & UINT32_C(0xff));
    machine->ram[offset + 2U] = (uint8_t)((value >> 16) & UINT32_C(0xff));
    machine->ram[offset + 3U] = (uint8_t)((value >> 24) & UINT32_C(0xff));
    return true;
}

static uint32_t sign_extend_16(uint16_t immediate)
{
    uint32_t value = (uint32_t)immediate;
    return (immediate & UINT16_C(0x8000)) != 0U
               ? value | UINT32_C(0xffff0000)
               : value;
}

static uint32_t sign_extend_26(uint32_t displacement)
{
    displacement &= UINT32_C(0x03ffffff);
    return (displacement & UINT32_C(0x02000000)) != 0U
               ? displacement | UINT32_C(0xfc000000)
               : displacement;
}

static uint32_t read_register(const struct pcfx_machine *machine,
                              unsigned index)
{
    return index == 0U ? 0U : machine->gpr[index];
}

static void write_register(struct pcfx_machine *machine,
                           unsigned index,
                           uint32_t value)
{
    if (index != 0U) {
        machine->gpr[index] = value;
    }
}

static enum pcfx_step_result stop_at(struct pcfx_machine *machine,
                                     enum pcfx_fault_cause cause,
                                     uint32_t pc,
                                     bool has_address,
                                     uint32_t address)
{
    if (!machine->stopped) {
        machine->stopped = true;
        machine->stop.cause = cause;
        machine->stop.pc = pc;
        machine->stop.has_address = has_address;
        machine->stop.address = address;
    }
    return PCFX_STEP_STOPPED;
}

bool pcfx_machine_reset(struct pcfx_machine *machine,
                        const uint8_t *rom,
                        size_t rom_size)
{
    if (machine == NULL || rom == NULL || rom_size != PCFX_ROM_SIZE) {
        return false;
    }
    memset(machine, 0, sizeof(*machine));
    machine->rom = rom;
    machine->rom_size = rom_size;
    machine->pc = PCFX_RESET_PC;
    return true;
}

enum pcfx_step_result pcfx_machine_step(struct pcfx_machine *machine)
{
    uint32_t instruction_pc;
    uint32_t first_value;
    uint32_t second_value = 0U;
    uint16_t first;
    uint16_t second;
    unsigned opcode;
    unsigned reg1;
    unsigned reg2;
    uint32_t next_pc;
    bool extended;

    if (machine == NULL || machine->rom == NULL || machine->stopped) {
        return PCFX_STEP_STOPPED;
    }
    instruction_pc = machine->pc;
    if ((instruction_pc & 1U) != 0U) {
        return stop_at(machine, PCFX_FAULT_UNALIGNED_FETCH, instruction_pc,
                       true, instruction_pc);
    }
    if (!read_bus(machine, instruction_pc, 2U, &first_value)) {
        return stop_at(machine, PCFX_FAULT_UNMAPPED_FETCH, instruction_pc,
                       true, instruction_pc);
    }
    first = (uint16_t)first_value;
    opcode = (unsigned)(first >> 10);
    reg1 = (unsigned)(first & UINT16_C(0x001f));
    reg2 = (unsigned)((first >> 5) & UINT16_C(0x001f));
    extended = opcode >= 0x28U;
    if (extended) {
        if (instruction_pc > UINT32_MAX - 2U ||
            !span_is_mapped(machine, instruction_pc, 4U) ||
            !read_bus(machine, instruction_pc + 2U, 2U, &second_value)) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_FETCH,
                           instruction_pc, true, instruction_pc);
        }
        second = (uint16_t)second_value;
    } else {
        second = 0U;
    }

    next_pc = instruction_pc + (extended ? 4U : 2U);
    switch (opcode) {
    case 0x2aU: {
        uint32_t displacement =
            ((uint32_t)(first & UINT16_C(0x03ff)) << 16) |
            (uint32_t)second;
        displacement &= UINT32_C(0x03fffffe);
        next_pc = instruction_pc + sign_extend_26(displacement);
        break;
    }
    case 0x2fU:
        write_register(machine, reg2,
                       read_register(machine, reg1) +
                           ((uint32_t)second << 16));
        break;
    case 0x28U:
        write_register(machine, reg2,
                       read_register(machine, reg1) +
                           sign_extend_16(second));
        break;
    case 0x37U: {
        uint32_t address = read_register(machine, reg1) +
                           sign_extend_16(second);
        address &= UINT32_C(0xfffffffc);
        if (!write_ram_word(machine, address, read_register(machine, reg2))) {
            return stop_at(machine, PCFX_FAULT_UNMAPPED_STORE,
                           instruction_pc, true, address);
        }
        break;
    }
    default:
        return stop_at(machine, PCFX_FAULT_UNSUPPORTED_OPCODE,
                       instruction_pc, true, instruction_pc);
    }
    machine->pc = next_pc;
    machine->gpr[0] = 0U;
    return PCFX_STEP_OK;
}

bool pcfx_machine_read_ram_word(const struct pcfx_machine *machine,
                                uint32_t address,
                                uint32_t *value)
{
    return machine != NULL && value != NULL &&
           span_fits(address, 4U, PCFX_RAM_BASE, PCFX_RAM_SIZE) &&
           read_bus(machine, address, 4U, value);
}
