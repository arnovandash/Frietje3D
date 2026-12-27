// DS geometry engine registers and command numbers (after GBATEK).
#ifndef F3D_NDS_GX_REGS_H
#define F3D_NDS_GX_REGS_H

#include <stdint.h>

#define GX_REG32(addr) (*(volatile uint32_t *)(addr))
#define GX_REG16(addr) (*(volatile uint16_t *)(addr))

#define REG_F3D_DISPCNT GX_REG32(0x04000000)
#define REG_F3D_VCOUNT GX_REG16(0x04000006)
#define REG_F3D_DISP3DCNT GX_REG16(0x04000060)
#define REG_F3D_POWCNT1 GX_REG16(0x04000304)
#define REG_F3D_CLEAR_COLOR GX_REG32(0x04000350)
#define REG_F3D_CLEAR_DEPTH GX_REG16(0x04000354)
#define REG_F3D_FOG_COLOR GX_REG32(0x04000358)
#define REG_F3D_FOG_OFFSET GX_REG16(0x0400035C)
#define REG_F3D_FOG_TABLE ((volatile uint32_t *)0x04000360)
#define REG_F3D_GXFIFO_ADDR 0x04000400u
#define REG_F3D_GXSTAT GX_REG32(0x04000600)
#define REG_F3D_RAM_COUNT GX_REG32(0x04000604)

#define REG_F3D_DMA3SAD GX_REG32(0x040000D4)
#define REG_F3D_DMA3DAD GX_REG32(0x040000D8)
#define REG_F3D_DMA3CNT GX_REG32(0x040000DC)

// Packed commands: up to four command bytes in a word, then their parameters.
#define GX_FIFO GX_REG32(REG_F3D_GXFIFO_ADDR)

// Each geometry command also has its own port at 0x04000400 + cmd * 4.
#define GX_CMD(cmd) GX_REG32(0x04000400u + (cmd) * 4u)

#define GXCMD_MTX_MODE 0x10
#define GXCMD_MTX_PUSH 0x11
#define GXCMD_MTX_POP 0x12
#define GXCMD_MTX_IDENTITY 0x15
#define GXCMD_MTX_LOAD_4x4 0x16
#define GXCMD_MTX_LOAD_4x3 0x17
#define GXCMD_MTX_MULT_4x3 0x19
#define GXCMD_MTX_SCALE 0x1B
#define GXCMD_COLOR 0x20
#define GXCMD_VTX_16 0x23
#define GXCMD_POLYGON_ATTR 0x29
#define GXCMD_TEXIMAGE_PARAM 0x2A
#define GXCMD_PLTT_BASE 0x2B
#define GXCMD_DIF_AMB 0x30
#define GXCMD_SPE_EMI 0x31
#define GXCMD_LIGHT_VECTOR 0x32
#define GXCMD_LIGHT_COLOR 0x33
#define GXCMD_BEGIN_VTXS 0x40
#define GXCMD_SWAP_BUFFERS 0x50
#define GXCMD_VIEWPORT 0x60

#define GX_MTX_PROJECTION 0
#define GX_MTX_POSITION 1
#define GX_MTX_POSITION_VECTOR 2
#define GX_MTX_TEXTURE 3

// POWCNT1
#define POW_LCD (1u << 0)
#define POW_2D_A (1u << 1)
#define POW_3D_RENDER (1u << 2)
#define POW_3D_GEOMETRY (1u << 3)
#define POW_2D_B (1u << 9)
#define POW_MAIN_ON_TOP (1u << 15)

// DISPCNT (main engine)
#define DISPCNT_BG0_IS_3D (1u << 3)
#define DISPCNT_BG0_ON (1u << 8)
#define DISPCNT_MODE_NORMAL (1u << 16)

// DISP3DCNT
#define D3D_TEXTURE (1u << 0)
#define D3D_BLEND (1u << 3)
#define D3D_ANTIALIAS (1u << 4)
#define D3D_FOG_ENABLE (1u << 7)
#define D3D_FOG_SHIFT(s) (((uint16_t)(s) & 0xFu) << 8)
#define D3D_FOG_SHIFT_MASK (0xFu << 8)
#define D3D_ACK_UNDERFLOW (1u << 12)
#define D3D_ACK_OVERFLOW (1u << 13)

// GXSTAT
#define GXSTAT_STACK_LEVEL(s) (((s) >> 8) & 0x1F)
#define GXSTAT_STACK_ERROR_ACK (1u << 15)
#define GXSTAT_BUSY (1u << 27)

// DMA control: enable, start when the GX FIFO is less than half full,
// 32-bit units, source increments, destination fixed.
#define F3D_DMA_ENABLE (1u << 31)
#define F3D_DMA_START_GXFIFO (7u << 27)
#define F3D_DMA_32BIT (1u << 26)
#define F3D_DMA_DST_FIXED (2u << 21)
#define F3D_DMA_WORD_MASK 0x1FFFFFu

#endif // F3D_NDS_GX_REGS_H
