/*
 * CZ80-Lean — Ultra-lean Z80 Core for STM32H7B0 CPS1 (derived from S. Dallongeville / NJ CZ80)
 *
 * Optimizations:
 *   - CZ80_BIG_FLAGS_ARRAY = 0 (saves 256 KB RAM!)
 *   - CZ80_ENCRYPTED_ROM = 1 (Kabuki decrypted opcode fetch support)
 *   - 0-byte RAM unmapped page sentinel (Flash const)
 *   - 64-bit host + 32-bit ARM safe (uintptr_t PC/BasePC/Fetch, intptr_t OPBase/OPFetch)
 *   - cz80_struc placed in zero-wait DTCM (~320 B)
 */

#ifndef CZ80_H
#define CZ80_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef CZ80_PREFIX_MVS
#define CZ80                   CZ80_MVS
#define Cz80_Init              Cz80_MVS_Init
#define Cz80_Reset             Cz80_MVS_Reset
#define Cz80_Exec              Cz80_MVS_Exec
#define Cz80_Set_IRQ           Cz80_MVS_Set_IRQ
#define Cz80_Get_Reg           Cz80_MVS_Get_Reg
#define Cz80_Set_Reg           Cz80_MVS_Set_Reg
#define Cz80_Set_Fetch         Cz80_MVS_Set_Fetch
#define Cz80_Set_ReadB         Cz80_MVS_Set_ReadB
#define Cz80_Set_WriteB        Cz80_MVS_Set_WriteB
#define Cz80_Set_INPort        Cz80_MVS_Set_INPort
#define Cz80_Set_OUTPort       Cz80_MVS_Set_OUTPort
#define Cz80_Set_IRQ_Callback  Cz80_MVS_Set_IRQ_Callback
#elif defined(CZ80_PREFIX_GENESIS)
#define CZ80                   CZ80_GEN
#define Cz80_Init              Cz80_GEN_Init
#define Cz80_Reset             Cz80_GEN_Reset
#define Cz80_Exec              Cz80_GEN_Exec
#define Cz80_Set_IRQ           Cz80_GEN_Set_IRQ
#define Cz80_Get_Reg           Cz80_GEN_Get_Reg
#define Cz80_Set_Reg           Cz80_GEN_Set_Reg
#define Cz80_Set_Fetch         Cz80_GEN_Set_Fetch
#define Cz80_Set_ReadB         Cz80_GEN_Set_ReadB
#define Cz80_Set_WriteB        Cz80_GEN_Set_WriteB
#define Cz80_Set_INPort        Cz80_GEN_Set_INPort
#define Cz80_Set_OUTPort       Cz80_GEN_Set_OUTPort
#define Cz80_Set_IRQ_Callback  Cz80_GEN_Set_IRQ_Callback
#endif

#ifndef CZ80_ITCM_FN
#ifdef TARGET_GNW
#ifdef CZ80_PREFIX_MVS
#define CZ80_ITCM_FN     __attribute__((section(".itcm_mvs")))
#elif defined(CZ80_PREFIX_GENESIS)
#define CZ80_ITCM_FN     __attribute__((section(".itcm_gen")))
#else
#define CZ80_ITCM_FN     __attribute__((section(".itcm_emu")))
#endif
#else
#define CZ80_ITCM_FN
#endif
#endif

#ifndef CZ80_DTCM_VAR
#ifdef TARGET_GNW
#ifdef CZ80_PREFIX_MVS
#define CZ80_DTCM_VAR    __attribute__((section(".dtcm_mvs")))
#elif defined(CZ80_PREFIX_GENESIS)
#define CZ80_DTCM_VAR    __attribute__((section(".dtcm_gen")))
#else
#define CZ80_DTCM_VAR    __attribute__((section(".dtcm_emu")))
#endif
#else
#define CZ80_DTCM_VAR
#endif
#endif

#ifndef CZ80_FLASH_CONST
#ifdef TARGET_GNW
#define CZ80_FLASH_CONST __attribute__((section(".extflash_emu_data")))
#else
#define CZ80_FLASH_CONST
#endif
#endif

#ifndef CZ80_FETCH_BITS
#define CZ80_FETCH_BITS         4   /* 16 x 4 KB pages (CPS1); MVS uses -DCZ80_FETCH_BITS=5 (32 x 2 KB) */
#endif
#define CZ80_FETCH_SFT          (16 - CZ80_FETCH_BITS)
#define CZ80_FETCH_BANK         (1 << CZ80_FETCH_BITS)

#define CZ80_LITTLE_ENDIAN      1
#define CZ80_USE_JUMPTABLE      1
#define CZ80_BIG_FLAGS_ARRAY    0
#ifndef CZ80_ENCRYPTED_ROM
#define CZ80_ENCRYPTED_ROM      1
#endif
#define CZ80_EMULATE_R_EXACTLY  0

#define zR8(A)      (*CPU->pzR8[A])
#define zR16(A)     (CPU->pzR16[A]->W)

#define pzAF        &(CPU->AF)
#define zAF         CPU->AF.W
#define zlAF        CPU->AF.B.L
#define zhAF        CPU->AF.B.H
#define zA          zhAF
#define zF          zlAF

#define pzBC        &(CPU->BC)
#define zBC         CPU->BC.W
#define zlBC        CPU->BC.B.L
#define zhBC        CPU->BC.B.H
#define zB          zhBC
#define zC          zlBC

#define pzDE        &(CPU->DE)
#define zDE         CPU->DE.W
#define zlDE        CPU->DE.B.L
#define zhDE        CPU->DE.B.H
#define zD          zhDE
#define zE          zlDE

#define pzHL        &(CPU->HL)
#define zHL         CPU->HL.W
#define zlHL        CPU->HL.B.L
#define zhHL        CPU->HL.B.H
#define zH          zhHL
#define zL          zlHL

#define zAF2        CPU->AF2.W
#define zlAF2       CPU->AF2.B.L
#define zhAF2       CPU->AF2.B.H
#define zA2         zhAF2
#define zF2         zlAF2

#define zBC2        CPU->BC2.W
#define zDE2        CPU->DE2.W
#define zHL2        CPU->HL2.W

#define pzIX        &(CPU->IX)
#define zIX         CPU->IX.W
#define zlIX        CPU->IX.B.L
#define zhIX        CPU->IX.B.H

#define pzIY        &(CPU->IY)
#define zIY         CPU->IY.W
#define zlIY        CPU->IY.B.L
#define zhIY        CPU->IY.B.H

#define pzSP        &(CPU->SP)
#define zSP         CPU->SP.W
#define zlSP        CPU->SP.B.L
#define zhSP        CPU->SP.B.H

#define zRealPC     ((UINT16)(PC - CPU->BasePC))
#define zPC         PC

#define zI          CPU->I
#define zIM         CPU->IM

#define zwR         CPU->R.W
#define zR1         CPU->R.B.L
#define zR2         CPU->R.B.H
#define zR          zR1

#define zIFF        CPU->IFF.W
#define zIFF1       CPU->IFF.B.L
#define zIFF2       CPU->IFF.B.H

#define CZ80_SF_SFT  7
#define CZ80_ZF_SFT  6
#define CZ80_YF_SFT  5
#define CZ80_HF_SFT  4
#define CZ80_XF_SFT  3
#define CZ80_PF_SFT  2
#define CZ80_VF_SFT  2
#define CZ80_NF_SFT  1
#define CZ80_CF_SFT  0

#define CZ80_SF     (1 << CZ80_SF_SFT)
#define CZ80_ZF     (1 << CZ80_ZF_SFT)
#define CZ80_YF     (1 << CZ80_YF_SFT)
#define CZ80_HF     (1 << CZ80_HF_SFT)
#define CZ80_XF     (1 << CZ80_XF_SFT)
#define CZ80_PF     (1 << CZ80_PF_SFT)
#define CZ80_VF     (1 << CZ80_VF_SFT)
#define CZ80_NF     (1 << CZ80_NF_SFT)
#define CZ80_CF     (1 << CZ80_CF_SFT)

#define CZ80_IFF_SFT CZ80_PF_SFT
#define CZ80_IFF     CZ80_PF

#ifndef IRQ_LINE_STATE
#define IRQ_LINE_STATE
#define CLEAR_LINE      0
#define ASSERT_LINE     1
#define HOLD_LINE       2
#define PULSE_LINE      3
#define IRQ_LINE_NMI    127
#endif

enum {
    CZ80_PC = 1,
    CZ80_SP,
    CZ80_AF,
    CZ80_BC,
    CZ80_DE,
    CZ80_HL,
    CZ80_IX,
    CZ80_IY,
    CZ80_AF2,
    CZ80_BC2,
    CZ80_DE2,
    CZ80_HL2,
    CZ80_R,
    CZ80_I,
    CZ80_IM,
    CZ80_IFF1,
    CZ80_IFF2,
    CZ80_HALT,
    CZ80_IRQ
};

typedef union {
    struct {
        UINT8 L;
        UINT8 H;
    } B;
    UINT16 W;
} union16;

typedef struct cz80_t {
    union {
        UINT8   r8[8];
        union16 r16[4];
        struct {
            union16 BC;
            union16 DE;
            union16 HL;
            union16 AF;
        };
    };

    union16 IX;
    union16 IY;
    union16 SP;
    uintptr_t PC;

    union16 BC2;
    union16 DE2;
    union16 HL2;
    union16 AF2;

    union16 R;
    union16 IFF;

    UINT8 I;
    UINT8 IM;
    UINT8 HaltState;
    UINT8 dummy;

    INT32 IRQLine;
    INT32 IRQState;
    INT32 ICount;
    INT32 ExtraCycles;

    uintptr_t BasePC;
    uintptr_t Fetch[CZ80_FETCH_BANK];
#if CZ80_ENCRYPTED_ROM
    intptr_t  OPBase;
    intptr_t  OPFetch[CZ80_FETCH_BANK];
#endif

    UINT8   *pzR8[8];
    union16 *pzR16[4];

    UINT8  (*Read_Byte)(UINT32 address);
    void   (*Write_Byte)(UINT32 address, UINT8 data);

    UINT8  (*IN_Port)(UINT16 port);
    void   (*OUT_Port)(UINT16 port, UINT8 value);

    INT32  (*Interrupt_Callback)(INT32 irqline);
} cz80_struc;

extern cz80_struc CZ80;

void   Cz80_Init(cz80_struc *CPU);
void   Cz80_Reset(cz80_struc *CPU);
INT32  Cz80_Exec(cz80_struc *CPU, INT32 cycles);
void   Cz80_Set_IRQ(cz80_struc *CPU, INT32 line, INT32 state);
UINT32 Cz80_Get_Reg(cz80_struc *CPU, INT32 regnum);
void   Cz80_Set_Reg(cz80_struc *CPU, INT32 regnum, UINT32 value);
void   Cz80_Set_Fetch(cz80_struc *CPU, UINT32 low_adr, UINT32 high_adr, uintptr_t fetch_adr);
#if CZ80_ENCRYPTED_ROM
void   Cz80_Set_Encrypt_Range(cz80_struc *CPU, UINT32 low_adr, UINT32 high_adr, uintptr_t decrypted_rom);
#endif
void   Cz80_Set_ReadB(cz80_struc *CPU, UINT8 (*Func)(UINT32 address));
void   Cz80_Set_WriteB(cz80_struc *CPU, void (*Func)(UINT32 address, UINT8 data));
void   Cz80_Set_INPort(cz80_struc *CPU, UINT8 (*Func)(UINT16 port));
void   Cz80_Set_OUTPort(cz80_struc *CPU, void (*Func)(UINT16 port, UINT8 value));
void   Cz80_Set_IRQ_Callback(cz80_struc *CPU, INT32 (*Func)(INT32 irqline));

#ifdef __cplusplus
}
#endif

#endif /* CZ80_H */
