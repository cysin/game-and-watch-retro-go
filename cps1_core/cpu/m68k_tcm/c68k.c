/*
 * C68K-TCM — STM32H7B0 Cortex-M7 Optimized 68000 Core (derived from Stephane Dallongeville / NJ C68K)
 *
 * Key STM32H7B0 optimizations vs raw NJEMU C68K:
 *   - 256 KB RAM JumpTable[] replaced by Flash-resident c68k_op_index[65536] + compact label table (0 B RAM!)
 *   - 64 KB RAM c68k_bad_address[] eliminated (0 B RAM!)
 *   - c68k_struc placed in zero-wait DTCM (~1.2 KB)
 *   - Inlined CPS1 zero-call fast memory bus (WRAM / XIP ROM / GFXRAM)
 *   - Thumb-2 APSR hardware carry/borrow helpers on ARMv7E-M
 *   - 32-bit ARM & 64-bit x86_64 host clean (uintptr_t PC / BasePC / Fetch[])
 */

#include <stddef.h>
#include <string.h>
#include "c68k.h"
#include "c68kmacro.h"
#include "c68k_optbl.h"

c68k_struc C68K C68K_DTCM_VAR;

/* Tiny Flash sentinel for unmapped fetch banks (0 bytes RAM!) */
static const UINT16 c68k_illegal_word[2] = { 0x4AFCu, 0x4AFCu };

static INT32 C68k_InterruptCallback(INT32 line)
{
    return C68K_INTERRUPT_AUTOVECTOR_EX + line;
}

static void C68k_ResetCallback(void) {}

void C68k_Init(c68k_struc *CPU)
{
    memset(CPU, 0, sizeof(c68k_struc));
    CPU->Interrupt_CallBack = C68k_InterruptCallback;
    CPU->Reset_CallBack     = C68k_ResetCallback;

    for (int i = 0; i < C68K_FETCH_BANK; i++) {
#ifdef C68K_BUS_GENESIS
        CPU->Fetch[i] = 0u;
#else
        CPU->Fetch[i] = (uintptr_t)c68k_illegal_word - ((uintptr_t)i << C68K_FETCH_SFT);
#endif
    }
#ifdef C68K_BUS_GENESIS
    CPU->BasePC    = (uintptr_t)c68k_illegal_word;
    CPU->PC        = (uintptr_t)c68k_illegal_word;
    CPU->FetchLo   = (uintptr_t)c68k_illegal_word;
    CPU->FetchSpan = 4u;
#endif
}

void C68k_Reset(c68k_struc *CPU)
{
    memset(CPU, 0, offsetof(c68k_struc, fast_rom));
    CPU->flag_I = 7;
    CPU->flag_S = C68K_SR_S;

    CPU->A[7] = READ_PCREL_32(0);
    UINT32 pc = READ_PCREL_32(4);
    C68k_Set_Reg(CPU, C68K_PC, pc);
}

void C68k_Set_Fast_CPS1_Bus(c68k_struc *CPU, const UINT8 *rom, UINT32 rom_size,
                            UINT8 *wram, UINT8 *gfxram)
{
    CPU->fast_rom      = rom;
    CPU->fast_rom_size = rom_size;
    CPU->fast_wram     = wram;
    CPU->fast_gfxram   = gfxram;
}

void C68k_Set_Fast_MVS_Bus(c68k_struc *CPU, const UINT8 *prom, UINT32 prom_size,
                           const UINT8 *bank_ptr, UINT32 bank_size, UINT8 *wram,
                           const UINT8 *bios, const UINT8 *vec_rom)
{
    CPU->fast_rom       = prom;
    CPU->fast_rom_size  = prom_size;
    CPU->fast_bank      = bank_ptr;
    CPU->fast_bank_size = bank_size;
    CPU->fast_wram      = wram;
    CPU->fast_bios      = bios;
    CPU->fast_vec_rom   = vec_rom;
}

#ifdef C68K_BUS_GENESIS
void C68k_Set_Fast_GEN_Bus(c68k_struc *CPU, UINT8 *wram,
                           void (*fetch_miss)(c68k_struc *cpu, UINT32 pc))
{
    CPU->fast_wram      = wram;
    CPU->Gen_Fetch_Miss = fetch_miss;
}
#endif

#ifndef C68K_NO_ITCM
#define C68K_PLACE_IN_ITCM
#endif

#ifdef C68K_PLACE_IN_ITCM
C68K_ITCM_FN
#endif
INT32 C68k_Exec(c68k_struc *CPU, INT32 cycles)
{
    #include "c68k_handlers.inc"

    uintptr_t PC = CPU->PC;
    UINT32 Opcode;
    UINT32 adr;
    UINT32 res;
    UINT32 src;
    UINT32 dst;

    CPU->ICount = cycles;

C68k_Check_Interrupt:
    CHECK_INT
    if (!CPU->HaltState) {
C68k_Exec_Next:
        if (CPU->ICount > 0) {
#ifdef C68K_BUS_GENESIS
            if (__builtin_expect((uintptr_t)(PC - CPU->FetchLo) >= CPU->FetchSpan, 0)) {
                PC = c68k_gen_set_pc(CPU, (UINT32)(PC - CPU->BasePC));
            }
#endif
            Opcode = READ_IMM_16();
            PC += 2;
            goto *c68k_handlers[c68k_op_index[Opcode]];

            #include "c68k_op.c"
        }
    }

    CPU->PC = PC;
    return cycles - CPU->ICount;
}

void C68k_Set_IRQ(c68k_struc *CPU, INT32 line, INT32 state)
{
    CPU->IRQState = state;
    if (state == CLEAR_LINE) {
        CPU->IRQLine = 0;
    } else {
        CPU->IRQLine = line;
#ifdef C68K_BUS_GENESIS
        if (line == 7 || line > (INT32)CPU->flag_I) {
            CPU->HaltState = 0;
        }
#else
        CPU->HaltState = 0;
#endif
    }
}

UINT32 C68k_Get_Reg(c68k_struc *CPU, INT32 regnum)
{
    switch (regnum) {
    case C68K_PC:  return (UINT32)(CPU->PC - CPU->BasePC);
    case C68K_USP: return (CPU->flag_S ? CPU->USP : CPU->A[7]);
    case C68K_MSP: return (CPU->flag_S ? CPU->A[7] : CPU->USP);
    case C68K_SR:  return GET_SR();
    case C68K_D0:  return CPU->D[0];
    case C68K_D1:  return CPU->D[1];
    case C68K_D2:  return CPU->D[2];
    case C68K_D3:  return CPU->D[3];
    case C68K_D4:  return CPU->D[4];
    case C68K_D5:  return CPU->D[5];
    case C68K_D6:  return CPU->D[6];
    case C68K_D7:  return CPU->D[7];
    case C68K_A0:  return CPU->A[0];
    case C68K_A1:  return CPU->A[1];
    case C68K_A2:  return CPU->A[2];
    case C68K_A3:  return CPU->A[3];
    case C68K_A4:  return CPU->A[4];
    case C68K_A5:  return CPU->A[5];
    case C68K_A6:  return CPU->A[6];
    case C68K_A7:  return CPU->A[7];
    default: return 0;
    }
}

void C68k_Set_Reg(c68k_struc *CPU, INT32 regnum, UINT32 val)
{
    switch (regnum) {
    case C68K_PC: {
#ifdef C68K_BUS_GENESIS
        CPU->PC = c68k_gen_set_pc(CPU, val);
#else
        UINT32 v24 = val & 0x00ffffffu;
        CPU->BasePC = CPU->Fetch[(v24 >> C68K_FETCH_SFT) & C68K_FETCH_MASK];
        CPU->PC = (uintptr_t)v24 + CPU->BasePC;
#endif
        break;
    }
    case C68K_USP:
        if (CPU->flag_S) CPU->USP = val; else CPU->A[7] = val;
        break;
    case C68K_MSP:
        if (CPU->flag_S) CPU->A[7] = val; else CPU->USP = val;
        break;
    case C68K_SR: SET_SR(val); break;
    case C68K_D0: CPU->D[0] = val; break;
    case C68K_D1: CPU->D[1] = val; break;
    case C68K_D2: CPU->D[2] = val; break;
    case C68K_D3: CPU->D[3] = val; break;
    case C68K_D4: CPU->D[4] = val; break;
    case C68K_D5: CPU->D[5] = val; break;
    case C68K_D6: CPU->D[6] = val; break;
    case C68K_D7: CPU->D[7] = val; break;
    case C68K_A0: CPU->A[0] = val; break;
    case C68K_A1: CPU->A[1] = val; break;
    case C68K_A2: CPU->A[2] = val; break;
    case C68K_A3: CPU->A[3] = val; break;
    case C68K_A4: CPU->A[4] = val; break;
    case C68K_A5: CPU->A[5] = val; break;
    case C68K_A6: CPU->A[6] = val; break;
    case C68K_A7: CPU->A[7] = val; break;
    default: break;
    }
}

void C68k_Set_Fetch(c68k_struc *CPU, UINT32 low_adr, UINT32 high_adr, uintptr_t fetch_adr)
{
    UINT32 i = (low_adr >> C68K_FETCH_SFT) & C68K_FETCH_MASK;
    UINT32 j = (high_adr >> C68K_FETCH_SFT) & C68K_FETCH_MASK;
    uintptr_t base = fetch_adr - ((uintptr_t)i << C68K_FETCH_SFT);
    while (i <= j) CPU->Fetch[i++] = base;
}

void C68k_Set_ReadB(c68k_struc *CPU, UINT8 (*Func)(UINT32 address))
{
    CPU->Read_Byte = Func;
    CPU->Read_Byte_PC_Relative = Func;
}

void C68k_Set_ReadW(c68k_struc *CPU, UINT16 (*Func)(UINT32 address))
{
    CPU->Read_Word = Func;
    CPU->Read_Word_PC_Relative = Func;
}

void C68k_Set_ReadB_PC_Relative(c68k_struc *CPU, UINT8 (*Func)(UINT32 address))
{
    CPU->Read_Byte_PC_Relative = Func;
}

void C68k_Set_ReadW_PC_Relative(c68k_struc *CPU, UINT16 (*Func)(UINT32 address))
{
    CPU->Read_Word_PC_Relative = Func;
}

void C68k_Set_WriteB(c68k_struc *CPU, void (*Func)(UINT32 address, UINT8 data))
{
    CPU->Write_Byte = Func;
}

void C68k_Set_WriteW(c68k_struc *CPU, void (*Func)(UINT32 address, UINT16 data))
{
    CPU->Write_Word = Func;
}

void C68k_Set_IRQ_Callback(c68k_struc *CPU, INT32 (*Func)(INT32 irqline))
{
    CPU->Interrupt_CallBack = Func;
}

void C68k_Set_Reset_Callback(c68k_struc *CPU, void (*Func)(void))
{
    CPU->Reset_CallBack = Func;
}
