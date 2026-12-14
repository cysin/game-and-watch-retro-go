#ifndef C68K_H
#define C68K_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 8 fetch bits => 256 x 64KB pages (exact CPS1 memory map alignment; Fetch[] = 1KB in DTCM!) */
#define C68K_FETCH_BITS 8

#ifndef UINT8
#define UINT8  uint8_t
#endif
#ifndef INT8
#define INT8   int8_t
#endif
#ifndef UINT16
#define UINT16 uint16_t
#endif
#ifndef INT16
#define INT16  int16_t
#endif
#ifndef UINT32
#define UINT32 uint32_t
#endif
#ifndef INT32
#define INT32  int32_t
#endif

#ifdef C68K_BUS_MVS
#define C68K                   C68K_MVS
#define C68k_Init              C68k_MVS_Init
#define C68k_Reset             C68k_MVS_Reset
#define C68k_Exec              C68k_MVS_Exec
#define C68k_Set_IRQ           C68k_MVS_Set_IRQ
#define C68k_Get_Reg           C68k_MVS_Get_Reg
#define C68k_Set_Reg           C68k_MVS_Set_Reg
#define C68k_Set_Fetch         C68k_MVS_Set_Fetch
#define C68k_Set_Fast_CPS1_Bus C68k_MVS_Set_Fast_CPS1_Bus
#define C68k_Set_Fast_MVS_Bus  C68k_MVS_Set_Fast_MVS_Bus
#define C68k_Set_ReadB         C68k_MVS_Set_ReadB
#define C68k_Set_ReadW         C68k_MVS_Set_ReadW
#define C68k_Set_ReadB_PC_Relative C68k_MVS_Set_ReadB_PC_Relative
#define C68k_Set_ReadW_PC_Relative C68k_MVS_Set_ReadW_PC_Relative
#define C68k_Set_WriteB        C68k_MVS_Set_WriteB
#define C68k_Set_WriteW        C68k_MVS_Set_WriteW
#define C68k_Set_IRQ_Callback  C68k_MVS_Set_IRQ_Callback
#define C68k_Set_Reset_Callback C68k_MVS_Set_Reset_Callback
#elif defined(C68K_BUS_GENESIS)
#define C68K                   C68K_GEN
#define C68k_Init              C68k_GEN_Init
#define C68k_Reset             C68k_GEN_Reset
#define C68k_Exec              C68k_GEN_Exec
#define C68k_Set_IRQ           C68k_GEN_Set_IRQ
#define C68k_Get_Reg           C68k_GEN_Get_Reg
#define C68k_Set_Reg           C68k_GEN_Set_Reg
#define C68k_Set_Fetch         C68k_GEN_Set_Fetch
#define C68k_Set_Fast_CPS1_Bus C68k_GEN_Set_Fast_CPS1_Bus
#define C68k_Set_Fast_MVS_Bus  C68k_GEN_Set_Fast_MVS_Bus
#define C68k_Set_Fast_GEN_Bus  C68k_GEN_Set_Fast_GEN_Bus
#define C68k_Set_ReadB         C68k_GEN_Set_ReadB
#define C68k_Set_ReadW         C68k_GEN_Set_ReadW
#define C68k_Set_ReadB_PC_Relative C68k_GEN_Set_ReadB_PC_Relative
#define C68k_Set_ReadW_PC_Relative C68k_GEN_Set_ReadW_PC_Relative
#define C68k_Set_WriteB        C68k_GEN_Set_WriteB
#define C68k_Set_WriteW        C68k_GEN_Set_WriteW
#define C68k_Set_IRQ_Callback  C68k_GEN_Set_IRQ_Callback
#define C68k_Set_Reset_Callback C68k_GEN_Set_Reset_Callback
#endif

#ifndef C68K_ITCM_FN
#ifdef TARGET_GNW
#ifdef C68K_BUS_MVS
#define C68K_ITCM_FN  __attribute__((section(".itcm_mvs")))
#elif defined(C68K_BUS_GENESIS)
#define C68K_ITCM_FN  __attribute__((section(".itcm_gen")))
#else
#define C68K_ITCM_FN  __attribute__((section(".itcm_emu")))
#endif
#else
#define C68K_ITCM_FN
#endif
#endif

#ifndef C68K_DTCM_VAR
#ifdef TARGET_GNW
#ifdef C68K_BUS_MVS
#define C68K_DTCM_VAR __attribute__((section(".dtcm_mvs")))
#elif defined(C68K_BUS_GENESIS)
#define C68K_DTCM_VAR __attribute__((section(".dtcm_gen")))
#else
#define C68K_DTCM_VAR __attribute__((section(".dtcm_emu")))
#endif
#else
#define C68K_DTCM_VAR
#endif
#endif

#define C68K_ADR_BITS   24
#define C68K_FETCH_SFT  (C68K_ADR_BITS - C68K_FETCH_BITS)
#define C68K_FETCH_BANK (1 << C68K_FETCH_BITS)
#define C68K_FETCH_MASK (C68K_FETCH_BANK - 1)

#define C68K_SR_C_SFT   8
#define C68K_SR_V_SFT   7
#define C68K_SR_Z_SFT   0
#define C68K_SR_N_SFT   7
#define C68K_SR_X_SFT   8
#define C68K_SR_S_SFT   13

#define C68K_SR_C       (1 << C68K_SR_C_SFT)
#define C68K_SR_V       (1 << C68K_SR_V_SFT)
#define C68K_SR_Z       0
#define C68K_SR_N       (1 << C68K_SR_N_SFT)
#define C68K_SR_X       (1 << C68K_SR_X_SFT)
#define C68K_SR_S       (1 << C68K_SR_S_SFT)

#define C68K_CCR_MASK   0x1F
#define C68K_SR_MASK    (0x2700 | C68K_CCR_MASK)

#define C68K_RESET_EX                   1
#define C68K_BUS_ERROR_EX               2
#define C68K_ADDRESS_ERROR_EX           3
#define C68K_ILLEGAL_INSTRUCTION_EX     4
#define C68K_ZERO_DIVIDE_EX             5
#define C68K_CHK_EX                     6
#define C68K_TRAPV_EX                   7
#define C68K_PRIVILEGE_VIOLATION_EX     8
#define C68K_TRACE_EX                   9
#define C68K_1010_EX                    10
#define C68K_1111_EX                    11
#define C68K_FORMAT_ERROR_EX            14
#define C68K_UNINITIALIZED_INTERRUPT_EX 15
#define C68K_SPURIOUS_INTERRUPT_EX      24
#define C68K_INTERRUPT_AUTOVECTOR_EX    24
#define C68K_TRAP_BASE_EX               32

#define C68K_INT_ACK_AUTOVECTOR         -1

#ifndef IRQ_LINE_STATE
#define IRQ_LINE_STATE
#define CLEAR_LINE      0
#define ASSERT_LINE     1
#define HOLD_LINE       2
#define PULSE_LINE      3
#define IRQ_LINE_NMI    127
#endif

enum {
    C68K_PC = 1,
    C68K_USP,
    C68K_MSP,
    C68K_SR,
    C68K_D0, C68K_D1, C68K_D2, C68K_D3, C68K_D4, C68K_D5, C68K_D6, C68K_D7,
    C68K_A0, C68K_A1, C68K_A2, C68K_A3, C68K_A4, C68K_A5, C68K_A6, C68K_A7
};

typedef struct c68k_t {
    UINT32 D[8];
    UINT32 A[8];

    UINT32 flag_C;
    UINT32 flag_V;
    UINT32 flag_Z;
    UINT32 flag_N;

    UINT32 flag_X;
    UINT32 flag_I;
    UINT32 flag_S;

    UINT32 USP;
    uintptr_t PC;

    UINT32 HaltState;
    INT32  IRQLine;
    INT32  IRQState;
    INT32  ICount;

    /* Fast direct pointers for zero-call inlined memory bus (CPS1 or MVS) */
    const UINT8 *fast_rom;     /* CPS1 ROM, or MVS fixed 1 MB P-ROM */
    UINT32       fast_rom_size;
    UINT8       *fast_wram;    /* CPS1 64KB @ 0xFF0000, or MVS 64KB @ 0x100000 */
    UINT8       *fast_gfxram;  /* CPS1 192KB @ 0x900000 */
    const UINT8 *fast_bank;    /* MVS active banked 1 MB P-ROM @ 0x200000 */
    UINT32       fast_bank_size;
    const UINT8 *fast_bios;    /* MVS 128 KB BIOS @ 0xC00000 */
    const UINT8 *fast_vec_rom; /* MVS 128 B vector table @ 0x000000 (BIOS or Cart P-ROM) */

    uintptr_t BasePC;
    uintptr_t Fetch[C68K_FETCH_BANK];
#ifdef C68K_BUS_GENESIS
    uintptr_t FetchLo;
    UINT32    FetchSpan;
    void    (*Gen_Fetch_Miss)(struct c68k_t *cpu, UINT32 pc);
#endif

    UINT8  (*Read_Byte)(UINT32 address);
    UINT16 (*Read_Word)(UINT32 address);
    UINT8  (*Read_Byte_PC_Relative)(UINT32 address);
    UINT16 (*Read_Word_PC_Relative)(UINT32 address);
    void   (*Write_Byte)(UINT32 address, UINT8 data);
    void   (*Write_Word)(UINT32 address, UINT16 data);

    INT32  (*Interrupt_CallBack)(INT32 irqline);
    void   (*Reset_CallBack)(void);
} c68k_struc;

extern c68k_struc C68K;

void   C68k_Init(c68k_struc *cpu);
void   C68k_Reset(c68k_struc *cpu);
INT32  C68k_Exec(c68k_struc *cpu, INT32 cycle);
void   C68k_Set_IRQ(c68k_struc *cpu, INT32 line, INT32 state);
UINT32 C68k_Get_Reg(c68k_struc *cpu, INT32 regnum);
void   C68k_Set_Reg(c68k_struc *cpu, INT32 regnum, UINT32 val);
void   C68k_Set_Fetch(c68k_struc *cpu, UINT32 low_adr, UINT32 high_adr, uintptr_t fetch_adr);
void   C68k_Set_Fast_CPS1_Bus(c68k_struc *cpu, const UINT8 *rom, UINT32 rom_size,
                              UINT8 *wram, UINT8 *gfxram);
void   C68k_Set_Fast_MVS_Bus(c68k_struc *cpu, const UINT8 *prom, UINT32 prom_size,
                             const UINT8 *bank_ptr, UINT32 bank_size, UINT8 *wram,
                             const UINT8 *bios, const UINT8 *vec_rom);
#ifdef C68K_BUS_GENESIS
void   C68k_Set_Fast_GEN_Bus(c68k_struc *cpu, UINT8 *wram,
                             void (*fetch_miss)(c68k_struc *cpu, UINT32 pc));
#endif
void   C68k_Set_ReadB(c68k_struc *cpu, UINT8 (*Func)(UINT32 address));
void   C68k_Set_ReadW(c68k_struc *cpu, UINT16 (*Func)(UINT32 address));
void   C68k_Set_ReadB_PC_Relative(c68k_struc *cpu, UINT8 (*Func)(UINT32 address));
void   C68k_Set_ReadW_PC_Relative(c68k_struc *cpu, UINT16 (*Func)(UINT32 address));
void   C68k_Set_WriteB(c68k_struc *cpu, void (*Func)(UINT32 address, UINT8 data));
void   C68k_Set_WriteW(c68k_struc *cpu, void (*Func)(UINT32 address, UINT16 data));
void   C68k_Set_IRQ_Callback(c68k_struc *cpu, INT32 (*Func)(INT32 irqline));
void   C68k_Set_Reset_Callback(c68k_struc *cpu, void (*Func)(void));

#ifdef __cplusplus
}
#endif

#endif /* C68K_H */
