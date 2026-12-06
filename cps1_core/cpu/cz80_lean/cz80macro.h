#ifndef CZ80MACRO_H
#define CZ80MACRO_H

#if CZ80_USE_JUMPTABLE
#define _SSOP(A,B)          A##B
#define OP(A)               _SSOP(OP,A)
#define OPCB(A)             _SSOP(OPCB,A)
#define OPED(A)             _SSOP(OPED,A)
#define OPXY(A)             _SSOP(OPXY,A)
#define OPXYCB(A)           _SSOP(OPXYCB,A)
#else
#define OP(A)               case A
#define OPCB(A)             case A
#define OPED(A)             case A
#define OPXY(A)             case A
#define OPXYCB(A)           case A
#endif

#define USE_CYCLES(A)       CPU->ICount -= (A);
#define ADD_CYCLES(A)       CPU->ICount += (A);

#define RET(A)              { USE_CYCLES(A) goto Cz80_Exec; }

#if CZ80_ENCRYPTED_ROM
#define SET_PC(A)                                                   \
    do { UINT16 _a = (UINT16)(A);                                   \
    CPU->BasePC = CPU->Fetch[_a >> CZ80_FETCH_SFT];                 \
    OPBase = CPU->OPFetch[_a >> CZ80_FETCH_SFT];                    \
    PC = (uintptr_t)_a + CPU->BasePC; } while (0)

#define GET_OP()            (*(const UINT8 *)(uintptr_t)((intptr_t)PC + OPBase))
#else
#define SET_PC(A)                                                   \
    do { UINT16 _a = (UINT16)(A);                                   \
    CPU->BasePC = CPU->Fetch[_a >> CZ80_FETCH_SFT];                 \
    PC = (uintptr_t)_a + CPU->BasePC; } while (0)

#define GET_OP()            (*(const UINT8 *)PC)
#endif

#define READ_OP()           GET_OP(); PC++
#define READ_ARG()          (*(const UINT8 *)PC++)
#define READ_ARG16()        ((UINT16)(*(const UINT8 *)PC) | ((UINT16)(*(const UINT8 *)(PC + 1)) << 8)); PC += 2

#define READ_MEM8(A)        CPU->Read_Byte((UINT32)(A) & 0xffffu)
#define READ_MEM16(A)       ((UINT16)READ_MEM8(A) | ((UINT16)READ_MEM8(((UINT32)(A) + 1u) & 0xffffu) << 8))

#define WRITE_MEM8(A, D)    CPU->Write_Byte((UINT32)(A) & 0xffffu, (UINT8)(D));
#define WRITE_MEM16(A, D)   { UINT32 _wa = (UINT32)(A) & 0xffffu; UINT16 _wd = (UINT16)(D); WRITE_MEM8(_wa, _wd); WRITE_MEM8((_wa + 1u) & 0xffffu, _wd >> 8); }

#define PUSH_16(A)          { UINT16 sp; zSP -= 2; sp = zSP; WRITE_MEM16(sp, A); }
#define POP_16(A)           { UINT16 sp; sp = zSP; A = READ_MEM16(sp); zSP = (UINT16)(sp + 2); }

#define IN(A)               CPU->IN_Port((UINT16)(A))
#define OUT(A, D)           CPU->OUT_Port((UINT16)(A), (UINT8)(D))

#define CHECK_INT                                                   \
    if (zIFF1)                                                      \
    {                                                               \
        UINT32 IntVect;                                             \
        UINT16 new_pc;                                              \
                                                                    \
        if (CPU->IRQState == HOLD_LINE)                             \
            CPU->IRQState = CLEAR_LINE;                             \
                                                                    \
        CPU->HaltState = 0;                                         \
        zIFF1 = zIFF2 = 0;                                          \
        IntVect = (UINT32)CPU->Interrupt_Callback(CPU->IRQLine);    \
                                                                    \
        PUSH_16(zRealPC)                                            \
                                                                    \
        if (zIM == 2)                                               \
        {                                                           \
            IntVect = (IntVect & 0xffu) | ((UINT32)zI << 8);        \
            new_pc = READ_MEM16(IntVect);                           \
            CPU->ExtraCycles += 17;                                 \
        }                                                           \
        else if (zIM == 1)                                          \
        {                                                           \
            new_pc = 0x0038u;                                       \
            CPU->ExtraCycles += 13;                                 \
        }                                                           \
        else                                                        \
        {                                                           \
            new_pc = (UINT16)(IntVect & 0x38u);                     \
            CPU->ExtraCycles += 13;                                 \
        }                                                           \
                                                                    \
        SET_PC(new_pc);                                             \
    }

#endif /* CZ80MACRO_H */
