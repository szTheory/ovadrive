/* Port addresses shared by the machine and the diagnostic guest. Private. */
#ifndef PCFX_PORTS_H
#define PCFX_PORTS_H

#include <stdint.h>

#define PCFX_PORT_KING_SELECT UINT32_C(0x0600)
#define PCFX_PORT_KING_DATA UINT32_C(0x0604)
#define PCFX_PORT_VCE_SELECT UINT32_C(0x0300)
#define PCFX_PORT_VCE_DATA UINT32_C(0x0304)
#define PCFX_PORT_PSG_BASE UINT32_C(0x0100)
#define PCFX_PORT_PAD_CONTROL UINT32_C(0x0000)
#define PCFX_PORT_PAD_LOW UINT32_C(0x0040)
#define PCFX_PORT_PAD_HIGH UINT32_C(0x0042)

#endif
