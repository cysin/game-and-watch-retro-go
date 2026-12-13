/*
 * CZ80-Lean — STM32H7B0 Z80 Core (5.5 KB total RAM, 0 B big flags array)
 */

#include <stddef.h>
#include <string.h>
#include "cz80.h"

#define CF  0x01
#define NF  0x02
#define PF  0x04
#define VF  PF
#define XF  0x08
#define HF  0x10
#define YF  0x20
#define ZF  0x40
#define SF  0x80

#include "cz80macro.h"

cz80_struc CZ80 CZ80_DTCM_VAR;

/* 0-byte RAM unmapped fetch page (4 KB of 0x00 NOPs in Flash!) */
static const UINT8 CZ80_FLASH_CONST cz80_bad_address[1 << CZ80_FETCH_SFT] = { 0 };

/* Small 1,280-byte flag LUTs in 0-wait DTCM (initialized once in Cz80_Init) */
static UINT8 SZ[256]       CZ80_DTCM_VAR;
static UINT8 SZP[256]      CZ80_DTCM_VAR;
static UINT8 SZ_BIT[256]   CZ80_DTCM_VAR;
static UINT8 SZHV_inc[256] CZ80_DTCM_VAR;
static UINT8 SZHV_dec[256] CZ80_DTCM_VAR;

static INT32 Cz80_Interrupt_Callback(INT32 line)
{
    (void)line;
    return 0xff;
}

static UINT8 Cz80_Dummy_ReadB(UINT32 a) { (void)a; return 0xff; }
static void  Cz80_Dummy_WriteB(UINT32 a, UINT8 d) { (void)a; (void)d; }
static UINT8 Cz80_Dummy_IN(UINT16 p) { (void)p; return 0xff; }
static void  Cz80_Dummy_OUT(UINT16 p, UINT8 d) { (void)p; (void)d; }

void Cz80_Init(cz80_struc *CPU)
{
    UINT32 i, j, p;

    memset(CPU, 0, sizeof(cz80_struc));

    for (i = 0; i < CZ80_FETCH_BANK; i++) {
        CPU->Fetch[i] = (uintptr_t)cz80_bad_address - ((uintptr_t)i << CZ80_FETCH_SFT);
#if CZ80_ENCRYPTED_ROM
        CPU->OPFetch[i] = 0;
#endif
    }

    for (i = 0; i < 256; i++) {
        SZ[i] = (UINT8)(i & (SF | YF | XF));
        if (!i) SZ[i] |= ZF;

        SZ_BIT[i] = (UINT8)(i & (SF | YF | XF));
        if (!i) SZ_BIT[i] |= ZF | PF;

        for (j = 0, p = 0; j < 8; j++) {
            if (i & (1u << j)) p++;
        }
        SZP[i] = SZ[i];
        if (!(p & 1u)) SZP[i] |= PF;

        SZHV_inc[i] = SZ[i];
        if (i == 0x80) SZHV_inc[i] |= VF;
        if ((i & 0x0f) == 0x00) SZHV_inc[i] |= HF;

        SZHV_dec[i] = (UINT8)(SZ[i] | NF);
        if (i == 0x7f) SZHV_dec[i] |= VF;
        if ((i & 0x0f) == 0x0f) SZHV_dec[i] |= HF;
    }

    CPU->pzR8[0] = &zB;
    CPU->pzR8[1] = &zC;
    CPU->pzR8[2] = &zD;
    CPU->pzR8[3] = &zE;
    CPU->pzR8[4] = &zH;
    CPU->pzR8[5] = &zL;
    CPU->pzR8[6] = &zF;
    CPU->pzR8[7] = &zA;

    CPU->pzR16[0] = pzBC;
    CPU->pzR16[1] = pzDE;
    CPU->pzR16[2] = pzHL;
    CPU->pzR16[3] = pzAF;

    zIX = zIY = 0xffff;
    zF = ZF;

    CPU->Read_Byte          = Cz80_Dummy_ReadB;
    CPU->Write_Byte         = Cz80_Dummy_WriteB;
    CPU->IN_Port            = Cz80_Dummy_IN;
    CPU->OUT_Port           = Cz80_Dummy_OUT;
    CPU->Interrupt_Callback = Cz80_Interrupt_Callback;
}

void Cz80_Reset(cz80_struc *CPU)
{
    memset(CPU, 0, offsetof(cz80_struc, BasePC));
    zIX = zIY = 0xffff;
    zSP = 0xffff;
    zF  = ZF;
    Cz80_Set_Reg(CPU, CZ80_PC, 0);
}

CZ80_ITCM_FN
INT32 Cz80_Exec(cz80_struc *CPU, INT32 cycles)
{
#if CZ80_USE_JUMPTABLE
#include "cz80jmp.c"
#endif

    uintptr_t PC;
#if CZ80_ENCRYPTED_ROM
    intptr_t  OPBase;
#endif
    UINT32 Opcode;
    UINT32 adr = 0;
    UINT32 res;
    UINT32 val;
    int afterEI = 0;

    PC = CPU->PC;
#if CZ80_ENCRYPTED_ROM
    OPBase = CPU->OPBase;
#endif
    CPU->ICount = cycles - CPU->ExtraCycles;
    CPU->ExtraCycles = 0;

    if (!CPU->HaltState) {
Cz80_Exec:
        if (CPU->ICount > 0) {
            union16 *data = pzHL;
            Opcode = READ_OP();
#if CZ80_EMULATE_R_EXACTLY
            zR++;
#endif
            #include "cz80_op.c"
        }

        if (afterEI) {
            afterEI = 0;
Cz80_Check_Interrupt:
            if (CPU->IRQState != CLEAR_LINE) {
                CHECK_INT
                goto Cz80_Exec;
            }
            if (!CPU->HaltState) {
                goto Cz80_Exec;
            }
        }
    } else {
        CPU->ICount = 0;
    }

Cz80_Exec_End:
    CPU->PC = PC;
#if CZ80_ENCRYPTED_ROM
    CPU->OPBase = OPBase;
#endif
    cycles -= CPU->ICount;
#if !CZ80_EMULATE_R_EXACTLY
    zR = (UINT8)((zR + (cycles >> 2)) & 0x7f);
#endif
    return cycles;
}

void Cz80_Set_IRQ(cz80_struc *CPU, INT32 line, INT32 state)
{
    if (line == IRQ_LINE_NMI) {
        zIFF1 = 0;
        CPU->ExtraCycles += 11;
        CPU->HaltState = 0;
        PUSH_16((UINT16)(CPU->PC - CPU->BasePC))
        Cz80_Set_Reg(CPU, CZ80_PC, 0x66);
    } else {
        CPU->IRQState = state;
        if (state != CLEAR_LINE) {
            uintptr_t PC = CPU->PC;
#if CZ80_ENCRYPTED_ROM
            intptr_t OPBase = CPU->OPBase;
#endif
            CPU->IRQLine = line;
            CHECK_INT
            CPU->PC = PC;
#if CZ80_ENCRYPTED_ROM
            CPU->OPBase = OPBase;
#endif
        }
    }
}

UINT32 Cz80_Get_Reg(cz80_struc *CPU, INT32 regnum)
{
    switch (regnum) {
    case CZ80_PC:   return (UINT16)(CPU->PC - CPU->BasePC);
    case CZ80_SP:   return zSP;
    case CZ80_AF:   return zAF;
    case CZ80_BC:   return zBC;
    case CZ80_DE:   return zDE;
    case CZ80_HL:   return zHL;
    case CZ80_IX:   return zIX;
    case CZ80_IY:   return zIY;
    case CZ80_AF2:  return zAF2;
    case CZ80_BC2:  return zBC2;
    case CZ80_DE2:  return zDE2;
    case CZ80_HL2:  return zHL2;
    case CZ80_R:    return zR;
    case CZ80_I:    return zI;
    case CZ80_IM:   return zIM;
    case CZ80_IFF1: return zIFF1;
    case CZ80_IFF2: return zIFF2;
    case CZ80_HALT: return CPU->HaltState;
    case CZ80_IRQ:  return (UINT32)CPU->IRQState;
    default: return 0;
    }
}

void Cz80_Set_Reg(cz80_struc *CPU, INT32 regnum, UINT32 val)
{
    switch (regnum) {
    case CZ80_PC: {
        UINT16 pc16 = (UINT16)val;
        CPU->BasePC = CPU->Fetch[pc16 >> CZ80_FETCH_SFT];
#if CZ80_ENCRYPTED_ROM
        CPU->OPBase = CPU->OPFetch[pc16 >> CZ80_FETCH_SFT];
#endif
        CPU->PC = (uintptr_t)pc16 + CPU->BasePC;
        break;
    }
    case CZ80_SP:   zSP = (UINT16)val; break;
    case CZ80_AF:   zAF = (UINT16)val; break;
    case CZ80_BC:   zBC = (UINT16)val; break;
    case CZ80_DE:   zDE = (UINT16)val; break;
    case CZ80_HL:   zHL = (UINT16)val; break;
    case CZ80_IX:   zIX = (UINT16)val; break;
    case CZ80_IY:   zIY = (UINT16)val; break;
    case CZ80_AF2:  zAF2 = (UINT16)val; break;
    case CZ80_BC2:  zBC2 = (UINT16)val; break;
    case CZ80_DE2:  zDE2 = (UINT16)val; break;
    case CZ80_HL2:  zHL2 = (UINT16)val; break;
    case CZ80_R:    zR = (UINT8)val; break;
    case CZ80_I:    zI = (UINT8)val; break;
    case CZ80_IM:   zIM = (UINT8)val; break;
    case CZ80_IFF1: zIFF1 = (UINT8)val; break;
    case CZ80_IFF2: zIFF2 = (UINT8)val; break;
    case CZ80_HALT: CPU->HaltState = (UINT8)val; break;
    case CZ80_IRQ:  CPU->IRQState = (INT32)val; break;
    default: break;
    }
}

void Cz80_Set_Fetch(cz80_struc *CPU, UINT32 low_adr, UINT32 high_adr, uintptr_t fetch_adr)
{
    UINT32 i = (low_adr >> CZ80_FETCH_SFT) & (CZ80_FETCH_BANK - 1u);
    UINT32 j = (high_adr >> CZ80_FETCH_SFT) & (CZ80_FETCH_BANK - 1u);
    uintptr_t base = fetch_adr - ((uintptr_t)i << CZ80_FETCH_SFT);

    while (i <= j) {
        CPU->Fetch[i] = base;
#if CZ80_ENCRYPTED_ROM
        CPU->OPFetch[i] = 0;
#endif
        i++;
    }
}

#if CZ80_ENCRYPTED_ROM
void Cz80_Set_Encrypt_Range(cz80_struc *CPU, UINT32 low_adr, UINT32 high_adr, uintptr_t decrypted_rom)
{
    UINT32 i = (low_adr >> CZ80_FETCH_SFT) & (CZ80_FETCH_BANK - 1u);
    UINT32 j = (high_adr >> CZ80_FETCH_SFT) & (CZ80_FETCH_BANK - 1u);
    uintptr_t dec_base = decrypted_rom - ((uintptr_t)i << CZ80_FETCH_SFT);

    while (i <= j) {
        CPU->OPFetch[i] = (intptr_t)(dec_base - CPU->Fetch[i]);
        i++;
    }
}
#endif

void Cz80_Set_ReadB(cz80_struc *CPU, UINT8 (*Func)(UINT32 address)) { CPU->Read_Byte = Func; }
void Cz80_Set_WriteB(cz80_struc *CPU, void (*Func)(UINT32 address, UINT8 data)) { CPU->Write_Byte = Func; }
void Cz80_Set_INPort(cz80_struc *CPU, UINT8 (*Func)(UINT16 port)) { CPU->IN_Port = Func; }
void Cz80_Set_OUTPort(cz80_struc *CPU, void (*Func)(UINT16 port, UINT8 value)) { CPU->OUT_Port = Func; }
void Cz80_Set_IRQ_Callback(cz80_struc *CPU, INT32 (*Func)(INT32 irqline)) { CPU->Interrupt_Callback = Func; }
