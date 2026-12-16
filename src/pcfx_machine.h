#ifndef PCFX_MACHINE_H
#define PCFX_MACHINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PCFX_RAM_SIZE UINT32_C(0x00200000)
#define PCFX_ROM_BASE UINT32_C(0xfff00000)
#define PCFX_ROM_SIZE UINT32_C(0x00100000)
#define PCFX_RESET_PC UINT32_C(0xfffffff0)

enum pcfx_fault_cause {
    PCFX_FAULT_NONE = 0,
    PCFX_FAULT_UNALIGNED_FETCH,
    PCFX_FAULT_UNMAPPED_FETCH,
    PCFX_FAULT_UNSUPPORTED_OPCODE,
    PCFX_FAULT_UNMAPPED_STORE
};

enum pcfx_step_result {
    PCFX_STEP_OK = 0,
    PCFX_STEP_STOPPED
};

struct pcfx_stop {
    enum pcfx_fault_cause cause;
    uint32_t pc;
    bool has_address;
    uint32_t address;
};

/* Internal per-instance state. ROM bytes are borrowed and immutable. */
struct pcfx_machine {
    const uint8_t *rom;
    size_t rom_size;
    uint32_t pc;
    uint32_t gpr[32];
    bool stopped;
    struct pcfx_stop stop;
    uint8_t ram[PCFX_RAM_SIZE];
};

bool pcfx_machine_reset(struct pcfx_machine *machine,
                        const uint8_t *rom,
                        size_t rom_size);
enum pcfx_step_result pcfx_machine_step(struct pcfx_machine *machine);
bool pcfx_machine_read_ram_word(const struct pcfx_machine *machine,
                                uint32_t address,
                                uint32_t *value);

#endif
