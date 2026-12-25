#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef _MSC_VER
#include <strings.h>
#endif

#include "core/gba/gba.h"
#include "core/base/maybe_unused.h"
#include "core/gba/gbaCpu.h"
#include "core/gba/gbaInline.h"
#include "core/gba/gbaGlobals.h"

// blockXferSramLowBits() is defined in gbaCpuArm.cpp.

#if defined(VBAM_ENABLE_DEBUGGER)
#include "core/gba/gbaRemote.h"
#endif  // defined(VBAM_ENABLE_DEBUGGER)

#ifdef PROFILING
#include "prof/prof.h"

#endif

#ifdef _MSC_VER
#if __STDC_WANT_SECURE_LIB__
#define snprintf sprintf_s
#else
#define snprintf _snprintf
#endif
#endif


INSN_REGPARM void GBA::thumbUnknownInsn(VBAM_MAYBE_UNUSED uint32_t opcode)
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_UNDEFINED)
        log("Undefined THUMB instruction %04x at %08x\n", opcode, armNextPC - 2);
#endif
    CPUUndefinedException();
}

#ifdef VBAM_ENABLE_DEBUGGER
INSN_REGPARM void GBA::thumbBreakpoint(uint32_t opcode)
{
    reg[15].I -= 2;
    armNextPC -= 2;
    dbgSignal(5, opcode & 255);
    thumbClockTicks = -1;
}
#endif

// Common macros //////////////////////////////////////////////////////////

#ifdef VBAM_ENABLE_DEBUGGER
#define THUMB_CONSOLE_OUTPUT(a, b)                            \
    do {                                                      \
        if ((opcode == 0x4000) && (reg[0].I == 0xC0DED00D)) { \
            dbgOutput((a), (b));                              \
        }                                                     \
    } while (0)
#define UPDATE_OLDREG                                      \
    do {                                                   \
        if (debugger_last) {                               \
            snprintf(oldbuffer, sizeof(oldbuffer), "%08X", \
                armState ? reg[15].I - 4 : reg[15].I - 2); \
            int i;                                         \
            for (i = 0; i < 18; i++) {                     \
                oldreg[i] = reg[i].I;                      \
            }                                              \
        }                                                  \
    } while (0)
#else
#define THUMB_CONSOLE_OUTPUT(a, b)
#define UPDATE_OLDREG
#endif

#define NEG(i) ((i) >> 31)
#define POS(i) ((~(i)) >> 31)

#ifndef C_CORE
#ifdef __GNUC__
#ifdef __POWERPC__
#define ADD_RD_RS_RN(N)                    \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("addco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[source].I), \
                     "r"(reg[N].I));       \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define ADD_RD_RS_O3(N)                    \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("addco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[source].I), \
                     "r"(N));              \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define ADD_RD_RS_O3_0 ADD_RD_RS_O3
#define ADD_RN_O8(d)                       \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("addco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[(d)].I),    \
                     "r"(opcode & 255));   \
        reg[(d)].I = Result;               \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define CMN_RD_RS                          \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("addco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[dest].I),   \
                     "r"(value));          \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define ADC_RD_RS            \
    {                        \
        int Flags;  \
        int Result; \
                asm volatile("mtspr 1, %4\n"		\ /* reg 1 is xer */
                             "addeo. %0, %2, %3\n"	\
                             "mcrxr cr1\n"			\
                             "mfcr	%1\n"			\
                             : "=r" (Result),		\
                               "=r" (Flags)			\
                             : "r" (reg[dest].I),	\
                               "r" (value),			\
                               "r" (C_FLAG << 29)	\
                             );
                             reg[dest].I = Result;
                             Z_FLAG = (Flags >> 29) & 1;
                             N_FLAG = (Flags >> 31) & 1;
                             C_FLAG = (Flags >> 25) & 1;
                             V_FLAG = (Flags >> 26) & 1;
                             }
#define SUB_RD_RS_RN(N)                    \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[source].I), \
                     "r"(reg[N].I));       \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define SUB_RD_RS_O3(N)                    \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[source].I), \
                     "r"(N));              \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define SUB_RD_RS_O3_0 SUB_RD_RS_O3
#define SUB_RN_O8(d)                       \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[(d)].I),    \
                     "r"(opcode & 255));   \
        reg[(d)].I = Result;               \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define CMP_RN_O8(d)                       \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[(d)].I),    \
                     "r"(opcode & 255));   \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define SBC_RD_RS            \
    {                        \
        int Flags;  \
        int Result; \
                asm volatile("mtspr 1, %4\n"		\ /* reg 1 is xer */
                             "subfeo. %0, %3, %2\n"	\
                             "mcrxr cr1\n"			\
                             "mfcr	%1\n"			\
                             : "=r" (Result),		\
                               "=r" (Flags)			\
                             : "r" (reg[dest].I),	\
                               "r" (value),			\
                               "r" (C_FLAG << 29) 	\
                             );
                             reg[dest].I = Result;
                             Z_FLAG = (Flags >> 29) & 1;
                             N_FLAG = (Flags >> 31) & 1;
                             C_FLAG = (Flags >> 25) & 1;
                             V_FLAG = (Flags >> 26) & 1;
                             }
#define NEG_RD_RS                           \
    {                                       \
        int Flags;                 \
        int Result;                \
        asm volatile("subfco. %0, %2, %3\n" \
                     "mcrxr cr1\n"          \
                     "mfcr %1\n"            \
                     : "=r"(Result),        \
                     "=r"(Flags)            \
                     : "r"(reg[source].I),  \
                     "r"(0));               \
        reg[dest].I = Result;               \
        Z_FLAG = (Flags >> 29) & 1;         \
        N_FLAG = (Flags >> 31) & 1;         \
        C_FLAG = (Flags >> 25) & 1;         \
        V_FLAG = (Flags >> 26) & 1;         \
    }
#define CMP_RD_RS                          \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[dest].I),   \
                     "r"(value));          \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#else
#define EMIT1(op, arg) #op " " arg "; "
#define EMIT2(op, src, dest) #op " " src ", " dest "; "
#define KONST(val) "$" #val
#define ASMVAR(cvar) ASMVAR2(__USER_LABEL_PREFIX__, cvar)
#define ASMVAR2(prefix, cvar) STRING(prefix) \
    cvar
#define STRING(x) #x
#define VAR(var) ASMVAR(#var)
#define REGREF1(index) ASMVAR("reg(" index ")")
#define REGREF2(index, scale) ASMVAR("reg(," index "," #scale ")")
#define eax "%%eax"
#define ecx "%%ecx"
#define edx "%%edx"
#define ADD_RN_O8(d)                                \
    asm("andl $0xFF, %%eax;"                        \
        "addl %%eax, %0;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))               \
                EMIT1(setcb, VAR(C_FLAG))           \
                    EMIT1(setob, VAR(V_FLAG))       \
        : "=m"(reg[(d)].I));
#define CMN_RD_RS                               \
    asm("add %0, %1;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))           \
                EMIT1(setcb, VAR(C_FLAG))       \
                    EMIT1(setob, VAR(V_FLAG))   \
        :                                       \
        : "r"(value), "r"(reg[dest].I)          \
        : "1");
#define ADC_RD_RS                                                                   \
    asm(EMIT2(bt, KONST(0), VAR(C_FLAG)) "adc %1, %%ebx;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))                                               \
                EMIT1(setcb, VAR(C_FLAG))                                           \
                    EMIT1(setob, VAR(V_FLAG))                                       \
        : "=b"(reg[dest].I)                                                         \
        : "r"(value), "b"(reg[dest].I));
#define SUB_RN_O8(d)                                \
    asm("andl $0xFF, %%eax;"                        \
        "subl %%eax, %0;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))               \
                EMIT1(setncb, VAR(C_FLAG))          \
                    EMIT1(setob, VAR(V_FLAG))       \
        : "=m"(reg[(d)].I));
#define MOV_RN_O8(d)                                                                                        \
    asm("andl $0xFF, %%eax;" EMIT2(movb, KONST(0), VAR(N_FLAG)) "movl %%eax, %0;" EMIT1(setzb, VAR(Z_FLAG)) \
        : "=m"(reg[(d)].I));
#define CMP_RN_O8(d)                                \
    asm("andl $0xFF, %%eax;"                        \
        "cmpl %%eax, %0;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))               \
                EMIT1(setncb, VAR(C_FLAG))          \
                    EMIT1(setob, VAR(V_FLAG))       \
        :                                           \
        : "m"(reg[(d)].I));
#define SBC_RD_RS                                                                            \
    asm volatile(EMIT2(bt, KONST(0), VAR(C_FLAG)) "cmc;"                                     \
                                                  "sbb %1, %%ebx;" EMIT1(setsb, VAR(N_FLAG)) \
                                                      EMIT1(setzb, VAR(Z_FLAG))              \
                                                          EMIT1(setncb, VAR(C_FLAG))         \
                                                              EMIT1(setob, VAR(V_FLAG))      \
                 : "=b"(reg[dest].I)                                                         \
                 : "r"(value), "b"(reg[dest].I)                                              \
                 : "cc", "memory");
#define LSL_RD_RS                                    \
    asm("shl %%cl, %%eax;" EMIT1(setcb, VAR(C_FLAG)) \
        : "=a"(value)                                \
        : "a"(reg[dest].I), "c"(value));
#define LSR_RD_RS                                    \
    asm("shr %%cl, %%eax;" EMIT1(setcb, VAR(C_FLAG)) \
        : "=a"(value)                                \
        : "a"(reg[dest].I), "c"(value));
#define ASR_RD_RS                                    \
    asm("sar %%cl, %%eax;" EMIT1(setcb, VAR(C_FLAG)) \
        : "=a"(value)                                \
        : "a"(reg[dest].I), "c"(value));
#define ROR_RD_RS                                    \
    asm("ror %%cl, %%eax;" EMIT1(setcb, VAR(C_FLAG)) \
        : "=a"(value)                                \
        : "a"(reg[dest].I), "c"(value));
#define NEG_RD_RS                              \
    asm("neg %%ebx;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))          \
                EMIT1(setncb, VAR(C_FLAG))     \
                    EMIT1(setob, VAR(V_FLAG))  \
        : "=b"(reg[dest].I)                    \
        : "b"(reg[source].I));
#define CMP_RD_RS                               \
    asm("sub %0, %1;" EMIT1(setsb, VAR(N_FLAG)) \
            EMIT1(setzb, VAR(Z_FLAG))           \
                EMIT1(setncb, VAR(C_FLAG))      \
                    EMIT1(setob, VAR(V_FLAG))   \
        :                                       \
        : "r"(value), "r"(reg[dest].I)          \
        : "1");
#define IMM5_INSN(OP, N)                                   \
    asm("movl %%eax,%%ecx;"                                \
        "shrl $1,%%eax;"                                   \
        "andl $7,%%ecx;"                                   \
        "andl $0x1C,%%eax;" EMIT2(movl, REGREF1(eax), edx) \
            OP                                             \
                EMIT1(setsb, VAR(N_FLAG))                  \
                    EMIT1(setzb, VAR(Z_FLAG))              \
                        EMIT2(movl, edx, REGREF2(ecx, 4))  \
        :                                                  \
        : "i"(N))
#define IMM5_INSN_0(OP)                                    \
    asm("movl %%eax,%%ecx;"                                \
        "shrl $1,%%eax;"                                   \
        "andl $7,%%ecx;"                                   \
        "andl $0x1C,%%eax;" EMIT2(movl, REGREF1(eax), edx) \
            OP                                             \
                EMIT1(setsb, VAR(N_FLAG))                  \
                    EMIT1(setzb, VAR(Z_FLAG))              \
                        EMIT2(movl, edx, REGREF2(ecx, 4))  \
        :                                                  \
        :)
#define IMM5_LSL \
    "shll %0,%%edx;" EMIT1(setcb, VAR(C_FLAG))
#define IMM5_LSL_0 \
    "testl %%edx,%%edx;"
#define IMM5_LSR \
    "shrl %0,%%edx;" EMIT1(setcb, VAR(C_FLAG))
#define IMM5_LSR_0 \
    "testl %%edx,%%edx;" EMIT1(setsb, VAR(C_FLAG)) "xorl %%edx,%%edx;"
#define IMM5_ASR \
    "sarl %0,%%edx;" EMIT1(setcb, VAR(C_FLAG))
#define IMM5_ASR_0 \
    "sarl $31,%%edx;" EMIT1(setsb, VAR(C_FLAG))
#define THREEARG_INSN(OP, N)                              \
    asm("movl %%eax,%%edx;"                               \
        "shrl $1,%%edx;"                                  \
        "andl $0x1C,%%edx;"                               \
        "andl $7,%%eax;" EMIT2(movl, REGREF1(edx), ecx)   \
            OP(N)                                         \
                EMIT1(setsb, VAR(N_FLAG))                 \
                    EMIT1(setzb, VAR(Z_FLAG))             \
                        EMIT2(movl, ecx, REGREF2(eax, 4)) \
        :                                                 \
        :)
#define ADD_RD_RS_RN(N)                   \
    EMIT2(add, VAR(reg) "+" #N "*4", ecx) \
    EMIT1(setcb, VAR(C_FLAG))             \
    EMIT1(setob, VAR(V_FLAG))
#define ADD_RD_RS_O3(N)                            \
    "add $" #N ",%%ecx;" EMIT1(setcb, VAR(C_FLAG)) \
        EMIT1(setob, VAR(V_FLAG))
#define ADD_RD_RS_O3_0(N)              \
    EMIT2(movb, KONST(0), VAR(C_FLAG)) \
    "add $0,%%ecx;" EMIT2(movb, KONST(0), VAR(V_FLAG))
#define SUB_RD_RS_RN(N)                   \
    EMIT2(sub, VAR(reg) "+" #N "*4", ecx) \
    EMIT1(setncb, VAR(C_FLAG))            \
    EMIT1(setob, VAR(V_FLAG))
#define SUB_RD_RS_O3(N)                             \
    "sub $" #N ",%%ecx;" EMIT1(setncb, VAR(C_FLAG)) \
        EMIT1(setob, VAR(V_FLAG))
#define SUB_RD_RS_O3_0(N)              \
    EMIT2(movb, KONST(1), VAR(C_FLAG)) \
    "sub $0,%%ecx;" EMIT2(movb, KONST(0), VAR(V_FLAG))
#endif
#else // !__GNUC__
#define ADD_RD_RS_RN(N)                                                                                                                                                                                                                                                                                  \
    {                                                                                                                                                                                                                                                                                                    \
        __asm mov eax, source __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm add ebx, dword ptr[OFFSET reg + 4 * N] __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define ADD_RD_RS_O3(N)                                                                                                                                                                                                                                                      \
    {                                                                                                                                                                                                                                                                        \
        __asm mov eax, source __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm add ebx, N __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define ADD_RD_RS_O3_0                                                                                                                                                                                                                                                           \
    {                                                                                                                                                                                                                                                                            \
        __asm mov eax, source __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm add ebx, 0 __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm mov byte ptr C_FLAG, 0 __asm mov byte ptr V_FLAG, 0 \
    }
#define ADD_RN_O8(d)                                                                                                                                                                                        \
    {                                                                                                                                                                                                       \
        __asm mov ebx, opcode __asm and ebx, 255 __asm add dword ptr[OFFSET reg + 4 * (d)], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define CMN_RD_RS                                                                                                                                                                                           \
    {                                                                                                                                                                                                       \
        __asm mov eax, dest __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm add ebx, value __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define ADC_RD_RS                                                                                                                                                                                                                                                                                          \
    {                                                                                                                                                                                                                                                                                                      \
        __asm mov ebx, dest __asm mov ebx, dword ptr[OFFSET reg + 4 * ebx] __asm bt word ptr C_FLAG, 0 __asm adc ebx, value __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define SUB_RD_RS_RN(N)                                                                                                                                                                                                                                                                                   \
    {                                                                                                                                                                                                                                                                                                     \
        __asm mov eax, source __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm sub ebx, dword ptr[OFFSET reg + 4 * N] __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define SUB_RD_RS_O3(N)                                                                                                                                                                                                                                                       \
    {                                                                                                                                                                                                                                                                         \
        __asm mov eax, source __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm sub ebx, N __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define SUB_RD_RS_O3_0                                                                                                                                                                                                                                                           \
    {                                                                                                                                                                                                                                                                            \
        __asm mov eax, source __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm sub ebx, 0 __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm mov byte ptr C_FLAG, 1 __asm mov byte ptr V_FLAG, 0 \
    }
#define SUB_RN_O8(d)                                                                                                                                                                                         \
    {                                                                                                                                                                                                        \
        __asm mov ebx, opcode __asm and ebx, 255 __asm sub dword ptr[OFFSET reg + 4 * (d)], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define MOV_RN_O8(d)                                                                                                                                  \
    {                                                                                                                                                 \
        __asm mov eax, opcode __asm and eax, 255 __asm mov dword ptr[OFFSET reg + 4 * (d)], eax __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG \
    }
#define CMP_RN_O8(d)                                                                                                                                                                                                            \
    {                                                                                                                                                                                                                           \
        __asm mov eax, dword ptr[OFFSET reg + 4 * (d)] __asm mov ebx, opcode __asm and ebx, 255 __asm sub eax, ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define SBC_RD_RS                                                                                                                                                                                                                                                                                                                        \
    {                                                                                                                                                                                                                                                                                                                                    \
        __asm mov ebx, dest __asm mov ebx, dword ptr[OFFSET reg + 4 * ebx] __asm mov eax, value __asm bt word ptr C_FLAG, 0 __asm cmc __asm sbb ebx, eax __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define LSL_RD_RM_I5                                                                                                                                                        \
    {                                                                                                                                                                       \
        __asm mov eax, source __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr shift __asm shl eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define LSL_RD_RS                                                                                                                                                         \
    {                                                                                                                                                                     \
        __asm mov eax, dest __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr value __asm shl eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define LSR_RD_RM_I5                                                                                                                                                        \
    {                                                                                                                                                                       \
        __asm mov eax, source __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr shift __asm shr eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define LSR_RD_RS                                                                                                                                                         \
    {                                                                                                                                                                     \
        __asm mov eax, dest __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr value __asm shr eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define ASR_RD_RM_I5                                                                                                                                                        \
    {                                                                                                                                                                       \
        __asm mov eax, source __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr shift __asm sar eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define ASR_RD_RS                                                                                                                                                         \
    {                                                                                                                                                                     \
        __asm mov eax, dest __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr value __asm sar eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define ROR_RD_RS                                                                                                                                                         \
    {                                                                                                                                                                     \
        __asm mov eax, dest __asm mov eax, dword ptr[OFFSET reg + 4 * eax] __asm mov cl, byte ptr value __asm ror eax, cl __asm mov value, eax __asm setc byte ptr C_FLAG \
    }
#define NEG_RD_RS                                                                                                                                                                                                                                                          \
    {                                                                                                                                                                                                                                                                      \
        __asm mov ebx, source __asm mov ebx, dword ptr[OFFSET reg + 4 * ebx] __asm neg ebx __asm mov eax, dest __asm mov dword ptr[OFFSET reg + 4 * eax], ebx __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#define CMP_RD_RS                                                                                                                                                                                            \
    {                                                                                                                                                                                                        \
        __asm mov eax, dest __asm mov ebx, dword ptr[OFFSET reg + 4 * eax] __asm sub ebx, value __asm sets byte ptr N_FLAG __asm setz byte ptr Z_FLAG __asm setnc byte ptr C_FLAG __asm seto byte ptr V_FLAG \
    }
#endif
#endif

                             // C core
#ifndef ADDCARRY
#define ADDCARRY(a, b, c) \
    C_FLAG = ((NEG(a) & NEG(b)) | (NEG(a) & POS(c)) | (NEG(b) & POS(c))) ? true : false;
#endif
#ifndef ADDOVERFLOW
#define ADDOVERFLOW(a, b, c) \
    V_FLAG = ((NEG(a) & NEG(b) & POS(c)) | (POS(a) & POS(b) & NEG(c))) ? true : false;
#endif
#ifndef SUBCARRY
#define SUBCARRY(a, b, c) \
    C_FLAG = ((NEG(a) & POS(b)) | (NEG(a) & POS(c)) | (POS(b) & POS(c))) ? true : false;
#endif
#ifndef SUBOVERFLOW
#define SUBOVERFLOW(a, b, c) \
    V_FLAG = ((NEG(a) & POS(b) & POS(c)) | (POS(a) & NEG(b) & NEG(c))) ? true : false;
#endif
#ifndef ADD_RD_RS_RN
#define ADD_RD_RS_RN(N)                     \
    {                                       \
        uint32_t lhs = reg[source].I;       \
        uint32_t rhs = reg[N].I;            \
        uint32_t res = lhs + rhs;           \
        reg[dest].I = res;                  \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        ADDCARRY(lhs, rhs, res);            \
        ADDOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef ADD_RD_RS_O3
#define ADD_RD_RS_O3(N)                     \
    {                                       \
        uint32_t lhs = reg[source].I;       \
        uint32_t rhs = N;                   \
        uint32_t res = lhs + rhs;           \
        reg[dest].I = res;                  \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        ADDCARRY(lhs, rhs, res);            \
        ADDOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef ADD_RD_RS_O3_0
#define ADD_RD_RS_O3_0 ADD_RD_RS_O3
#endif
#ifndef ADD_RN_O8
#define ADD_RN_O8(d)                        \
    {                                       \
        uint32_t lhs = reg[(d)].I;          \
        uint32_t rhs = (opcode & 255);      \
        uint32_t res = lhs + rhs;           \
        reg[(d)].I = res;                   \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        ADDCARRY(lhs, rhs, res);            \
        ADDOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef CMN_RD_RS
#define CMN_RD_RS                           \
    {                                       \
        uint32_t lhs = reg[dest].I;         \
        uint32_t rhs = value;               \
        uint32_t res = lhs + rhs;           \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        ADDCARRY(lhs, rhs, res);            \
        ADDOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef ADC_RD_RS
#define ADC_RD_RS                                    \
    {                                                \
        uint32_t lhs = reg[dest].I;                  \
        uint32_t rhs = value;                        \
        uint32_t res = lhs + rhs + (uint32_t)C_FLAG; \
        reg[dest].I = res;                           \
        Z_FLAG = (res == 0) ? true : false;          \
        N_FLAG = NEG(res) ? true : false;            \
        ADDCARRY(lhs, rhs, res);                     \
        ADDOVERFLOW(lhs, rhs, res);                  \
    }
#endif
#ifndef SUB_RD_RS_RN
#define SUB_RD_RS_RN(N)                     \
    {                                       \
        uint32_t lhs = reg[source].I;       \
        uint32_t rhs = reg[N].I;            \
        uint32_t res = lhs - rhs;           \
        reg[dest].I = res;                  \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        SUBCARRY(lhs, rhs, res);            \
        SUBOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef SUB_RD_RS_O3
#define SUB_RD_RS_O3(N)                     \
    {                                       \
        uint32_t lhs = reg[source].I;       \
        uint32_t rhs = N;                   \
        uint32_t res = lhs - rhs;           \
        reg[dest].I = res;                  \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        SUBCARRY(lhs, rhs, res);            \
        SUBOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef SUB_RD_RS_O3_0
#define SUB_RD_RS_O3_0 SUB_RD_RS_O3
#endif
#ifndef SUB_RN_O8
#define SUB_RN_O8(d)                        \
    {                                       \
        uint32_t lhs = reg[(d)].I;          \
        uint32_t rhs = (opcode & 255);      \
        uint32_t res = lhs - rhs;           \
        reg[(d)].I = res;                   \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        SUBCARRY(lhs, rhs, res);            \
        SUBOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef MOV_RN_O8
#define MOV_RN_O8(d)                        \
    {                                       \
        reg[d].I = opcode & 255;            \
        N_FLAG = false;                     \
        Z_FLAG = (reg[d].I ? false : true); \
    }
#endif
#ifndef CMP_RN_O8
#define CMP_RN_O8(d)                        \
    {                                       \
        uint32_t lhs = reg[(d)].I;          \
        uint32_t rhs = (opcode & 255);      \
        uint32_t res = lhs - rhs;           \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        SUBCARRY(lhs, rhs, res);            \
        SUBOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef SBC_RD_RS
#define SBC_RD_RS                                       \
    {                                                   \
        uint32_t lhs = reg[dest].I;                     \
        uint32_t rhs = value;                           \
        uint32_t res = lhs - rhs - !((uint32_t)C_FLAG); \
        reg[dest].I = res;                              \
        Z_FLAG = (res == 0) ? true : false;             \
        N_FLAG = NEG(res) ? true : false;               \
        SUBCARRY(lhs, rhs, res);                        \
        SUBOVERFLOW(lhs, rhs, res);                     \
    }
#endif
#ifndef LSL_RD_RM_I5
#define LSL_RD_RM_I5                                                 \
    {                                                                \
        C_FLAG = (reg[source].I >> (32 - shift)) & 1 ? true : false; \
        value = reg[source].I << shift;                              \
    }
#endif
#ifndef LSL_RD_RS
#define LSL_RD_RS                                                  \
    {                                                              \
        C_FLAG = (reg[dest].I >> (32 - value)) & 1 ? true : false; \
        value = reg[dest].I << value;                              \
    }
#endif
#ifndef LSR_RD_RM_I5
#define LSR_RD_RM_I5                                                \
    {                                                               \
        C_FLAG = (reg[source].I >> (shift - 1)) & 1 ? true : false; \
        value = reg[source].I >> shift;                             \
    }
#endif
#ifndef LSR_RD_RS
#define LSR_RD_RS                                                 \
    {                                                             \
        C_FLAG = (reg[dest].I >> (value - 1)) & 1 ? true : false; \
        value = reg[dest].I >> value;                             \
    }
#endif
#ifndef ASR_RD_RM_I5
#define ASR_RD_RM_I5                                                              \
    {                                                                             \
        C_FLAG = ((int32_t)reg[source].I >> (int)(shift - 1)) & 1 ? true : false; \
        value = (int32_t)reg[source].I >> (int)shift;                             \
    }
#endif
#ifndef ASR_RD_RS
#define ASR_RD_RS                                                               \
    {                                                                           \
        C_FLAG = ((int32_t)reg[dest].I >> (int)(value - 1)) & 1 ? true : false; \
        value = (int32_t)reg[dest].I >> (int)value;                             \
    }
#endif
#ifndef ROR_RD_RS
#define ROR_RD_RS                                                         \
    {                                                                     \
        /* Real ARM ROR-by-Rs uses only the low 5 bits of Rs for the     \
           rotation amount. Mask before the (32 - rot) and rot-shift     \
           expressions so neither becomes UB on 32-bit types. The only   \
           Thumb caller (thumb41_3) pre-masks `value` to 0..31 and       \
           handles the value==0 case separately, so this is defensive    \
           parity with the ARM-side ROR_BY_REG fix in gbaCpuArm.cpp      \
           rather than a behavior change. */                             \
        unsigned int rot = value & 0x1F;                                  \
        C_FLAG = (reg[dest].I >> (rot - 1)) & 1 ? true : false;           \
        value = ((reg[dest].I << (32 - rot)) | (reg[dest].I >> rot));     \
    }
#endif
#ifndef NEG_RD_RS
#define NEG_RD_RS                           \
    {                                       \
        uint32_t lhs = reg[source].I;       \
        uint32_t rhs = 0;                   \
        uint32_t res = rhs - lhs;           \
        reg[dest].I = res;                  \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        SUBCARRY(rhs, lhs, res);            \
        SUBOVERFLOW(rhs, lhs, res);         \
    }
#endif
#ifndef CMP_RD_RS
#define CMP_RD_RS                           \
    {                                       \
        uint32_t lhs = reg[dest].I;         \
        uint32_t rhs = value;               \
        uint32_t res = lhs - rhs;           \
        Z_FLAG = (res == 0) ? true : false; \
        N_FLAG = NEG(res) ? true : false;   \
        SUBCARRY(lhs, rhs, res);            \
        SUBOVERFLOW(lhs, rhs, res);         \
    }
#endif
#ifndef IMM5_INSN
#define IMM5_INSN(OP, N)                          \
    int dest = opcode & 0x07;                     \
    int source = (opcode >> 3) & 0x07;            \
    uint32_t value;                               \
    OP(N);                                        \
    reg[dest].I = value;                          \
    N_FLAG = (value & 0x80000000 ? true : false); \
    Z_FLAG = (value ? false : true);
#define IMM5_INSN_0(OP)                           \
    int dest = opcode & 0x07;                     \
    int source = (opcode >> 3) & 0x07;            \
    uint32_t value;                               \
    OP;                                           \
    reg[dest].I = value;                          \
    N_FLAG = (value & 0x80000000 ? true : false); \
    Z_FLAG = (value ? false : true);
#define IMM5_LSL(N) \
    int shift = N;  \
    LSL_RD_RM_I5;
#define IMM5_LSL_0 \
    value = reg[source].I;
#define IMM5_LSR(N) \
    int shift = N;  \
    LSR_RD_RM_I5;
#define IMM5_LSR_0                                      \
    C_FLAG = reg[source].I & 0x80000000 ? true : false; \
    value = 0;
#define IMM5_ASR(N) \
    int shift = N;  \
    ASR_RD_RM_I5;
#define IMM5_ASR_0                    \
    if (reg[source].I & 0x80000000) { \
        value = 0xFFFFFFFF;           \
        C_FLAG = true;                \
    } else {                          \
        value = 0;                    \
        C_FLAG = false;               \
    }
#endif
#ifndef THREEARG_INSN
#define THREEARG_INSN(OP, N)           \
    int dest = opcode & 0x07;          \
    int source = (opcode >> 3) & 0x07; \
    OP(N);
#endif

// Shift instructions /////////////////////////////////////////////////////

#define DEFINE_IMM5_INSN(OP, BASE)                                                      \
    INSN_REGPARM void GBA::thumb##BASE##_00(uint32_t opcode) { IMM5_INSN_0(OP##_0); } \
    INSN_REGPARM void GBA::thumb##BASE##_01(uint32_t opcode) { IMM5_INSN(OP, 1); }    \
    INSN_REGPARM void GBA::thumb##BASE##_02(uint32_t opcode) { IMM5_INSN(OP, 2); }    \
    INSN_REGPARM void GBA::thumb##BASE##_03(uint32_t opcode) { IMM5_INSN(OP, 3); }    \
    INSN_REGPARM void GBA::thumb##BASE##_04(uint32_t opcode) { IMM5_INSN(OP, 4); }    \
    INSN_REGPARM void GBA::thumb##BASE##_05(uint32_t opcode) { IMM5_INSN(OP, 5); }    \
    INSN_REGPARM void GBA::thumb##BASE##_06(uint32_t opcode) { IMM5_INSN(OP, 6); }    \
    INSN_REGPARM void GBA::thumb##BASE##_07(uint32_t opcode) { IMM5_INSN(OP, 7); }    \
    INSN_REGPARM void GBA::thumb##BASE##_08(uint32_t opcode) { IMM5_INSN(OP, 8); }    \
    INSN_REGPARM void GBA::thumb##BASE##_09(uint32_t opcode) { IMM5_INSN(OP, 9); }    \
    INSN_REGPARM void GBA::thumb##BASE##_0A(uint32_t opcode) { IMM5_INSN(OP, 10); }   \
    INSN_REGPARM void GBA::thumb##BASE##_0B(uint32_t opcode) { IMM5_INSN(OP, 11); }   \
    INSN_REGPARM void GBA::thumb##BASE##_0C(uint32_t opcode) { IMM5_INSN(OP, 12); }   \
    INSN_REGPARM void GBA::thumb##BASE##_0D(uint32_t opcode) { IMM5_INSN(OP, 13); }   \
    INSN_REGPARM void GBA::thumb##BASE##_0E(uint32_t opcode) { IMM5_INSN(OP, 14); }   \
    INSN_REGPARM void GBA::thumb##BASE##_0F(uint32_t opcode) { IMM5_INSN(OP, 15); }   \
    INSN_REGPARM void GBA::thumb##BASE##_10(uint32_t opcode) { IMM5_INSN(OP, 16); }   \
    INSN_REGPARM void GBA::thumb##BASE##_11(uint32_t opcode) { IMM5_INSN(OP, 17); }   \
    INSN_REGPARM void GBA::thumb##BASE##_12(uint32_t opcode) { IMM5_INSN(OP, 18); }   \
    INSN_REGPARM void GBA::thumb##BASE##_13(uint32_t opcode) { IMM5_INSN(OP, 19); }   \
    INSN_REGPARM void GBA::thumb##BASE##_14(uint32_t opcode) { IMM5_INSN(OP, 20); }   \
    INSN_REGPARM void GBA::thumb##BASE##_15(uint32_t opcode) { IMM5_INSN(OP, 21); }   \
    INSN_REGPARM void GBA::thumb##BASE##_16(uint32_t opcode) { IMM5_INSN(OP, 22); }   \
    INSN_REGPARM void GBA::thumb##BASE##_17(uint32_t opcode) { IMM5_INSN(OP, 23); }   \
    INSN_REGPARM void GBA::thumb##BASE##_18(uint32_t opcode) { IMM5_INSN(OP, 24); }   \
    INSN_REGPARM void GBA::thumb##BASE##_19(uint32_t opcode) { IMM5_INSN(OP, 25); }   \
    INSN_REGPARM void GBA::thumb##BASE##_1A(uint32_t opcode) { IMM5_INSN(OP, 26); }   \
    INSN_REGPARM void GBA::thumb##BASE##_1B(uint32_t opcode) { IMM5_INSN(OP, 27); }   \
    INSN_REGPARM void GBA::thumb##BASE##_1C(uint32_t opcode) { IMM5_INSN(OP, 28); }   \
    INSN_REGPARM void GBA::thumb##BASE##_1D(uint32_t opcode) { IMM5_INSN(OP, 29); }   \
    INSN_REGPARM void GBA::thumb##BASE##_1E(uint32_t opcode) { IMM5_INSN(OP, 30); }   \
    INSN_REGPARM void GBA::thumb##BASE##_1F(uint32_t opcode) { IMM5_INSN(OP, 31); }

// LSL Rd, Rm, #Imm 5
DEFINE_IMM5_INSN(IMM5_LSL, 00)
// LSR Rd, Rm, #Imm 5
DEFINE_IMM5_INSN(IMM5_LSR, 08)
// ASR Rd, Rm, #Imm 5
DEFINE_IMM5_INSN(IMM5_ASR, 10)

// 3-argument ADD/SUB /////////////////////////////////////////////////////

#define DEFINE_REG3_INSN(OP, BASE)                                                      \
    INSN_REGPARM void GBA::thumb##BASE##_0(uint32_t opcode) { THREEARG_INSN(OP, 0); } \
    INSN_REGPARM void GBA::thumb##BASE##_1(uint32_t opcode) { THREEARG_INSN(OP, 1); } \
    INSN_REGPARM void GBA::thumb##BASE##_2(uint32_t opcode) { THREEARG_INSN(OP, 2); } \
    INSN_REGPARM void GBA::thumb##BASE##_3(uint32_t opcode) { THREEARG_INSN(OP, 3); } \
    INSN_REGPARM void GBA::thumb##BASE##_4(uint32_t opcode) { THREEARG_INSN(OP, 4); } \
    INSN_REGPARM void GBA::thumb##BASE##_5(uint32_t opcode) { THREEARG_INSN(OP, 5); } \
    INSN_REGPARM void GBA::thumb##BASE##_6(uint32_t opcode) { THREEARG_INSN(OP, 6); } \
    INSN_REGPARM void GBA::thumb##BASE##_7(uint32_t opcode) { THREEARG_INSN(OP, 7); }

#define DEFINE_IMM3_INSN(OP, BASE)                                                          \
    INSN_REGPARM void GBA::thumb##BASE##_0(uint32_t opcode) { THREEARG_INSN(OP##_0, 0); } \
    INSN_REGPARM void GBA::thumb##BASE##_1(uint32_t opcode) { THREEARG_INSN(OP, 1); }     \
    INSN_REGPARM void GBA::thumb##BASE##_2(uint32_t opcode) { THREEARG_INSN(OP, 2); }     \
    INSN_REGPARM void GBA::thumb##BASE##_3(uint32_t opcode) { THREEARG_INSN(OP, 3); }     \
    INSN_REGPARM void GBA::thumb##BASE##_4(uint32_t opcode) { THREEARG_INSN(OP, 4); }     \
    INSN_REGPARM void GBA::thumb##BASE##_5(uint32_t opcode) { THREEARG_INSN(OP, 5); }     \
    INSN_REGPARM void GBA::thumb##BASE##_6(uint32_t opcode) { THREEARG_INSN(OP, 6); }     \
    INSN_REGPARM void GBA::thumb##BASE##_7(uint32_t opcode) { THREEARG_INSN(OP, 7); }

// ADD Rd, Rs, Rn
DEFINE_REG3_INSN(ADD_RD_RS_RN, 18)
// SUB Rd, Rs, Rn
DEFINE_REG3_INSN(SUB_RD_RS_RN, 1A)
// ADD Rd, Rs, #Offset3
DEFINE_IMM3_INSN(ADD_RD_RS_O3, 1C)
// SUB Rd, Rs, #Offset3
DEFINE_IMM3_INSN(SUB_RD_RS_O3, 1E)

// MOV/CMP/ADD/SUB immediate //////////////////////////////////////////////

// MOV R0, #Offset8
INSN_REGPARM void GBA::thumb20(uint32_t opcode) { MOV_RN_O8(0); }
// MOV R1, #Offset8
INSN_REGPARM void GBA::thumb21(uint32_t opcode) { MOV_RN_O8(1); }
// MOV R2, #Offset8
INSN_REGPARM void GBA::thumb22(uint32_t opcode) { MOV_RN_O8(2); }
// MOV R3, #Offset8
INSN_REGPARM void GBA::thumb23(uint32_t opcode) { MOV_RN_O8(3); }
// MOV R4, #Offset8
INSN_REGPARM void GBA::thumb24(uint32_t opcode) { MOV_RN_O8(4); }
// MOV R5, #Offset8
INSN_REGPARM void GBA::thumb25(uint32_t opcode) { MOV_RN_O8(5); }
// MOV R6, #Offset8
INSN_REGPARM void GBA::thumb26(uint32_t opcode) { MOV_RN_O8(6); }
// MOV R7, #Offset8
INSN_REGPARM void GBA::thumb27(uint32_t opcode) { MOV_RN_O8(7); }

// CMP R0, #Offset8
INSN_REGPARM void GBA::thumb28(uint32_t opcode) { CMP_RN_O8(0); }
// CMP R1, #Offset8
INSN_REGPARM void GBA::thumb29(uint32_t opcode) { CMP_RN_O8(1); }
// CMP R2, #Offset8
INSN_REGPARM void GBA::thumb2A(uint32_t opcode) { CMP_RN_O8(2); }
// CMP R3, #Offset8
INSN_REGPARM void GBA::thumb2B(uint32_t opcode) { CMP_RN_O8(3); }
// CMP R4, #Offset8
INSN_REGPARM void GBA::thumb2C(uint32_t opcode) { CMP_RN_O8(4); }
// CMP R5, #Offset8
INSN_REGPARM void GBA::thumb2D(uint32_t opcode) { CMP_RN_O8(5); }
// CMP R6, #Offset8
INSN_REGPARM void GBA::thumb2E(uint32_t opcode) { CMP_RN_O8(6); }
// CMP R7, #Offset8
INSN_REGPARM void GBA::thumb2F(uint32_t opcode) { CMP_RN_O8(7); }

// ADD R0,#Offset8
INSN_REGPARM void GBA::thumb30(uint32_t opcode) { ADD_RN_O8(0); }
// ADD R1,#Offset8
INSN_REGPARM void GBA::thumb31(uint32_t opcode) { ADD_RN_O8(1); }
// ADD R2,#Offset8
INSN_REGPARM void GBA::thumb32(uint32_t opcode) { ADD_RN_O8(2); }
// ADD R3,#Offset8
INSN_REGPARM void GBA::thumb33(uint32_t opcode) { ADD_RN_O8(3); }
// ADD R4,#Offset8
INSN_REGPARM void GBA::thumb34(uint32_t opcode) { ADD_RN_O8(4); }
// ADD R5,#Offset8
INSN_REGPARM void GBA::thumb35(uint32_t opcode) { ADD_RN_O8(5); }
// ADD R6,#Offset8
INSN_REGPARM void GBA::thumb36(uint32_t opcode) { ADD_RN_O8(6); }
// ADD R7,#Offset8
INSN_REGPARM void GBA::thumb37(uint32_t opcode) { ADD_RN_O8(7); }

// SUB R0,#Offset8
INSN_REGPARM void GBA::thumb38(uint32_t opcode) { SUB_RN_O8(0); }
// SUB R1,#Offset8
INSN_REGPARM void GBA::thumb39(uint32_t opcode) { SUB_RN_O8(1); }
// SUB R2,#Offset8
INSN_REGPARM void GBA::thumb3A(uint32_t opcode) { SUB_RN_O8(2); }
// SUB R3,#Offset8
INSN_REGPARM void GBA::thumb3B(uint32_t opcode) { SUB_RN_O8(3); }
// SUB R4,#Offset8
INSN_REGPARM void GBA::thumb3C(uint32_t opcode) { SUB_RN_O8(4); }
// SUB R5,#Offset8
INSN_REGPARM void GBA::thumb3D(uint32_t opcode) { SUB_RN_O8(5); }
// SUB R6,#Offset8
INSN_REGPARM void GBA::thumb3E(uint32_t opcode) { SUB_RN_O8(6); }
// SUB R7,#Offset8
INSN_REGPARM void GBA::thumb3F(uint32_t opcode) { SUB_RN_O8(7); }

// ALU operations /////////////////////////////////////////////////////////

// AND Rd, Rs
INSN_REGPARM void GBA::thumb40_0(uint32_t opcode)
{
    int dest = opcode & 7;
    reg[dest].I &= reg[(opcode >> 3) & 7].I;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
    Z_FLAG = reg[dest].I ? false : true;
    THUMB_CONSOLE_OUTPUT(NULL, reg[2].I);
}

// EOR Rd, Rs
INSN_REGPARM void GBA::thumb40_1(uint32_t opcode)
{
    int dest = opcode & 7;
    reg[dest].I ^= reg[(opcode >> 3) & 7].I;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
    Z_FLAG = reg[dest].I ? false : true;
}

// LSL Rd, Rs
INSN_REGPARM void GBA::thumb40_2(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[(opcode >> 3) & 7].B.B0;
    if (value) {
        if (value == 32) {
            value = 0;
            C_FLAG = (reg[dest].I & 1 ? true : false);
        } else if (value < 32) {
            LSL_RD_RS;
        } else {
            value = 0;
            C_FLAG = false;
        }
        reg[dest].I = value;
    }
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
    Z_FLAG = reg[dest].I ? false : true;
    thumbClockTicks = codeTicksAccess16(armNextPC) + 2;
}

// LSR Rd, Rs
INSN_REGPARM void GBA::thumb40_3(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[(opcode >> 3) & 7].B.B0;
    if (value) {
        if (value == 32) {
            value = 0;
            C_FLAG = (reg[dest].I & 0x80000000 ? true : false);
        } else if (value < 32) {
            LSR_RD_RS;
        } else {
            value = 0;
            C_FLAG = false;
        }
        reg[dest].I = value;
    }
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
    Z_FLAG = reg[dest].I ? false : true;
    thumbClockTicks = codeTicksAccess16(armNextPC) + 2;
}

// ASR Rd, Rs
INSN_REGPARM void GBA::thumb41_0(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[(opcode >> 3) & 7].B.B0;
    if (value) {
        if (value < 32) {
            ASR_RD_RS;
            reg[dest].I = value;
        } else {
            if (reg[dest].I & 0x80000000) {
                reg[dest].I = 0xFFFFFFFF;
                C_FLAG = true;
            } else {
                reg[dest].I = 0x00000000;
                C_FLAG = false;
            }
        }
    }
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
    Z_FLAG = reg[dest].I ? false : true;
    thumbClockTicks = codeTicksAccess16(armNextPC) + 2;
}

// ADC Rd, Rs
INSN_REGPARM void GBA::thumb41_1(uint32_t opcode)
{
    int dest = opcode & 0x07;
    uint32_t value = reg[(opcode >> 3) & 7].I;
    ADC_RD_RS;
}

// SBC Rd, Rs
INSN_REGPARM void GBA::thumb41_2(uint32_t opcode)
{
    int dest = opcode & 0x07;
    uint32_t value = reg[(opcode >> 3) & 7].I;
    SBC_RD_RS;
}

// ROR Rd, Rs
INSN_REGPARM void GBA::thumb41_3(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[(opcode >> 3) & 7].B.B0;
    if (value) {
        value = value & 0x1f;
        if (value == 0) {
            C_FLAG = (reg[dest].I & 0x80000000 ? true : false);
        } else {
            ROR_RD_RS;
            reg[dest].I = value;
        }
    }
    thumbClockTicks = codeTicksAccess16(armNextPC) + 2;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
    Z_FLAG = reg[dest].I ? false : true;
}

// TST Rd, Rs
INSN_REGPARM void GBA::thumb42_0(uint32_t opcode)
{
    uint32_t value = reg[opcode & 7].I & reg[(opcode >> 3) & 7].I;
    N_FLAG = value & 0x80000000 ? true : false;
    Z_FLAG = value ? false : true;
}

// NEG Rd, Rs
INSN_REGPARM void GBA::thumb42_1(uint32_t opcode)
{
    int dest = opcode & 7;
    int source = (opcode >> 3) & 7;
    NEG_RD_RS;
}

// CMP Rd, Rs
INSN_REGPARM void GBA::thumb42_2(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[(opcode >> 3) & 7].I;
    CMP_RD_RS;
}

// CMN Rd, Rs
INSN_REGPARM void GBA::thumb42_3(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[(opcode >> 3) & 7].I;
    CMN_RD_RS;
}

// ORR Rd, Rs
INSN_REGPARM void GBA::thumb43_0(uint32_t opcode)
{
    int dest = opcode & 7;
    reg[dest].I |= reg[(opcode >> 3) & 7].I;
    Z_FLAG = reg[dest].I ? false : true;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
}

// MUL Rd, Rs
INSN_REGPARM void GBA::thumb43_1(uint32_t opcode)
{
    thumbClockTicks = 1;
    int dest = opcode & 7;
    uint32_t rm = reg[dest].I;
    reg[dest].I = reg[(opcode >> 3) & 7].I * rm;
    if (((int32_t)rm) < 0)
        rm = ~rm;
    if ((rm & 0xFFFFFF00) == 0) {
        // thumbClockTicks += 0;
    } else if ((rm & 0xFFFF0000) == 0)
        thumbClockTicks += 1;
    else if ((rm & 0xFF000000) == 0)
        thumbClockTicks += 2;
    else
        thumbClockTicks += 3;
    if (busPrefetchEnable)
        busPrefetchCount = (busPrefetchCount << thumbClockTicks) | (0xFF >> (8 - thumbClockTicks));
    thumbClockTicks += codeTicksAccess16(armNextPC) + 1;
    Z_FLAG = reg[dest].I ? false : true;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
}

// BIC Rd, Rs
INSN_REGPARM void GBA::thumb43_2(uint32_t opcode)
{
    int dest = opcode & 7;
    reg[dest].I &= (~reg[(opcode >> 3) & 7].I);
    Z_FLAG = reg[dest].I ? false : true;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
}

// MVN Rd, Rs
INSN_REGPARM void GBA::thumb43_3(uint32_t opcode)
{
    int dest = opcode & 7;
    reg[dest].I = ~reg[(opcode >> 3) & 7].I;
    Z_FLAG = reg[dest].I ? false : true;
    N_FLAG = reg[dest].I & 0x80000000 ? true : false;
}

// High-register instructions and BX //////////////////////////////////////

// ADD Rd, Hs
INSN_REGPARM void GBA::thumb44_1(uint32_t opcode)
{
    reg[opcode & 7].I += reg[((opcode >> 3) & 7) + 8].I;
}

// ADD Hd, Rs
INSN_REGPARM void GBA::thumb44_2(uint32_t opcode)
{
    reg[(opcode & 7) + 8].I += reg[(opcode >> 3) & 7].I;
    if ((opcode & 7) == 7) {
        reg[15].I &= 0xFFFFFFFE;
        armNextPC = reg[15].I;
        reg[15].I += 2;
        THUMB_PREFETCH;
        thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2
                     + codeTicksAccess16(armNextPC) + 3;
    }
}

// ADD Hd, Hs
INSN_REGPARM void GBA::thumb44_3(uint32_t opcode)
{
    reg[(opcode & 7) + 8].I += reg[((opcode >> 3) & 7) + 8].I;
    if ((opcode & 7) == 7) {
        reg[15].I &= 0xFFFFFFFE;
        armNextPC = reg[15].I;
        reg[15].I += 2;
        THUMB_PREFETCH;
        thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2
                     + codeTicksAccess16(armNextPC) + 3;
    }
}

// CMP Rd, Rs
INSN_REGPARM void GBA::thumb45_0(uint32_t opcode)
{
    int dest = ((opcode >> 3) & 7);
    uint32_t value = reg[(opcode & 7)].I;
    CMP_RD_RS;
}

// CMP Rd, Hs
INSN_REGPARM void GBA::thumb45_1(uint32_t opcode)
{
    int dest = opcode & 7;
    uint32_t value = reg[((opcode >> 3) & 7) + 8].I;
    CMP_RD_RS;
}

// CMP Hd, Rs
INSN_REGPARM void GBA::thumb45_2(uint32_t opcode)
{
    int dest = (opcode & 7) + 8;
    uint32_t value = reg[(opcode >> 3) & 7].I;
    CMP_RD_RS;
}

// CMP Hd, Hs
INSN_REGPARM void GBA::thumb45_3(uint32_t opcode)
{
    int dest = (opcode & 7) + 8;
    uint32_t value = reg[((opcode >> 3) & 7) + 8].I;
    CMP_RD_RS;
}

// MOV Rd, Rs
INSN_REGPARM void GBA::thumb46_0(uint32_t opcode)
{
    reg[opcode & 7].I = reg[((opcode >> 3) & 7)].I;
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) + 1;
}

// MOV Rd, Hs
INSN_REGPARM void GBA::thumb46_1(uint32_t opcode)
{
    reg[opcode & 7].I = reg[((opcode >> 3) & 7) + 8].I;
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) + 1;
}

// MOV Hd, Rs
INSN_REGPARM void GBA::thumb46_2(uint32_t opcode)
{
    reg[(opcode & 7) + 8].I = reg[(opcode >> 3) & 7].I;
    if ((opcode & 7) == 7) {
        UPDATE_OLDREG;
        reg[15].I &= 0xFFFFFFFE;
        armNextPC = reg[15].I;
        reg[15].I += 2;
        THUMB_PREFETCH;
        thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2
                     + codeTicksAccess16(armNextPC) + 3;
    }
}

// MOV Hd, Hs
INSN_REGPARM void GBA::thumb46_3(uint32_t opcode)
{
    reg[(opcode & 7) + 8].I = reg[((opcode >> 3) & 7) + 8].I;
    if ((opcode & 7) == 7) {
        UPDATE_OLDREG;
        reg[15].I &= 0xFFFFFFFE;
        armNextPC = reg[15].I;
        reg[15].I += 2;
        THUMB_PREFETCH;
        thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2
                     + codeTicksAccess16(armNextPC) + 3;
    }
}

// BX Rs
INSN_REGPARM void GBA::thumb47(uint32_t opcode)
{
    int base = (opcode >> 3) & 15;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
    UPDATE_OLDREG;
    reg[15].I = reg[base].I;
    if (reg[base].I & 1) {
        armState = false;
        reg[15].I &= 0xFFFFFFFE;
        armNextPC = reg[15].I;
        reg[15].I += 2;
        THUMB_PREFETCH;
        thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2 + codeTicksAccess16(armNextPC) + 3;
    } else {
        armState = true;
        reg[15].I &= 0xFFFFFFFE;
        armNextPC = reg[15].I;
        reg[15].I += 4;
        ARM_PREFETCH;
        thumbClockTicks = codeTicksAccessSeq32(armNextPC) * 2 + codeTicksAccess32(armNextPC) + 3;
    }
}

// Load/store instructions ////////////////////////////////////////////////

// LDR R0~R7,[PC, #Imm]
INSN_REGPARM void GBA::thumb48(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = (reg[15].I & 0xFFFFFFFC) + ((opcode & 0xFF) << 2);
    reg[regist].I = CPUReadMemoryQuick(address);
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
    { int _dt = dataTicksAccess32(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// STR Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb50(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    CPUWriteMemory(address, reg[opcode & 7].I);
    { int _dt = dataTicksAccess32(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// STRH Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb52(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    CPUWriteHalfWord(address, reg[opcode & 7].W.W0);
    { int _dt = dataTicksAccess16(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// STRB Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb54(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    CPUWriteByte(address, reg[opcode & 7].B.B0);
    { int _dt = dataTicksAccess16(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// LDSB Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb56(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    reg[opcode & 7].I = (int8_t)CPUReadByte(address);
    { int _dt = dataTicksAccess16(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// LDR Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb58(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    reg[opcode & 7].I = CPUReadMemory(address);
    { int _dt = dataTicksAccess32(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// LDRH Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb5A(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    reg[opcode & 7].I = CPUReadHalfWord(address);
    { int _dt = dataTicksAccess32(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// LDRB Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb5C(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    reg[opcode & 7].I = CPUReadByte(address);
    { int _dt = dataTicksAccess16(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// LDSH Rd, [Rs, Rn]
INSN_REGPARM void GBA::thumb5E(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + reg[(opcode >> 6) & 7].I;
    reg[opcode & 7].I = CPUReadHalfWordSigned(address);
    { int _dt = dataTicksAccess16(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// STR Rd, [Rs, #Imm]
INSN_REGPARM void GBA::thumb60(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + (((opcode >> 6) & 31) << 2);
    CPUWriteMemory(address, reg[opcode & 7].I);
    { int _dt = dataTicksAccess32(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// LDR Rd, [Rs, #Imm]
INSN_REGPARM void GBA::thumb68(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + (((opcode >> 6) & 31) << 2);
    reg[opcode & 7].I = CPUReadMemory(address);
    { int _dt = dataTicksAccess32(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// STRB Rd, [Rs, #Imm]
INSN_REGPARM void GBA::thumb70(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + (((opcode >> 6) & 31));
    CPUWriteByte(address, reg[opcode & 7].B.B0);
    { int _dt = dataTicksAccess16(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// LDRB Rd, [Rs, #Imm]
INSN_REGPARM void GBA::thumb78(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + (((opcode >> 6) & 31));
    reg[opcode & 7].I = CPUReadByte(address);
    { int _dt = dataTicksAccess16(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// STRH Rd, [Rs, #Imm]
INSN_REGPARM void GBA::thumb80(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + (((opcode >> 6) & 31) << 1);
    CPUWriteHalfWord(address, reg[opcode & 7].W.W0);
    { int _dt = dataTicksAccess16(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// LDRH Rd, [Rs, #Imm]
INSN_REGPARM void GBA::thumb88(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[(opcode >> 3) & 7].I + (((opcode >> 6) & 31) << 1);
    reg[opcode & 7].I = CPUReadHalfWord(address);
    { int _dt = dataTicksAccess16(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// STR R0~R7, [SP, #Imm]
INSN_REGPARM void GBA::thumb90(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[13].I + ((opcode & 255) << 2);
    CPUWriteMemory(address, reg[regist].I);
    { int _dt = dataTicksAccess32(address); thumbClockTicks = _dt + codeTicksAccess16(armNextPC) + 2; }
}

// LDR R0~R7, [SP, #Imm]
INSN_REGPARM void GBA::thumb98(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = reg[13].I + ((opcode & 255) << 2);
    reg[regist].I = CPUReadMemoryQuick(address);
    { int _dt = dataTicksAccess32(address); int _dr = (address >> 24) & 15;
      thumbClockTicks = busPrefetchRomFloor(3 + _dt + codeTicksAccess16(armNextPC),
                                       3 + _dt, 1, _dr < 0x02 || _dr >= 0x08);
      if (_dr >= 0x08) thumbClockTicks += busPrefetchRomStall(); }
}

// PC/stack-related ///////////////////////////////////////////////////////

// ADD R0~R7, PC, Imm
INSN_REGPARM void GBA::thumbA0(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    reg[regist].I = (reg[15].I & 0xFFFFFFFC) + ((opcode & 255) << 2);
    thumbClockTicks = 1 + codeTicksAccess16(armNextPC);
}

// ADD R0~R7, SP, Imm
INSN_REGPARM void GBA::thumbA8(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    reg[regist].I = reg[13].I + ((opcode & 255) << 2);
    thumbClockTicks = 1 + codeTicksAccess16(armNextPC);
}

// ADD SP, Imm
INSN_REGPARM void GBA::thumbB0(uint32_t opcode)
{
    int offset = (opcode & 127) << 2;
    if (opcode & 0x80)
        offset = -offset;
    reg[13].I += offset;
    // Plain ALU operation: the following code fetch stays sequential.
    thumbClockTicks = 1 + codeTicksAccessSeq16(armNextPC);
}

// Push and pop ///////////////////////////////////////////////////////////

#define PUSH_REG(val, r)                                                   \
    if (opcode & (val)) {                                                  \
        uint32_t _pushAddr = address;                                      \
        CPUWriteMemory(_pushAddr, reg[(r)].I);                             \
        if (!count) {                                                      \
            thumbClockTicks += 1 + dataTicksAccess32(_pushAddr);                \
        } else if ((_pushAddr >> 24) != ((_pushAddr - 4) >> 24)) {         \
            thumbClockTicks += 1 + dataTicksAccess32(_pushAddr);                \
        } else {                                                           \
            thumbClockTicks += 1 + dataTicksAccessSeq32(_pushAddr);             \
        }                                                                  \
        count++;                                                           \
        address += 4;                                                      \
    }

#define POP_REG(val, r)                                                    \
    if (opcode & (val)) {                                                  \
        uint32_t _popAddr = address;                                       \
        reg[(r)].I = CPUReadMemory(_popAddr);                              \
        if (!count) {                                                      \
            thumbClockTicks += 1 + dataTicksAccess32(_popAddr);                 \
        } else if ((_popAddr >> 24) != ((_popAddr - 4) >> 24)) {           \
            thumbClockTicks += 1 + dataTicksAccess32(_popAddr);                 \
        } else {                                                           \
            thumbClockTicks += 1 + dataTicksAccessSeq32(_popAddr);              \
        }                                                                  \
        count++;                                                           \
        address += 4;                                                      \
    }

// PUSH {Rlist}
INSN_REGPARM void GBA::thumbB4(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int count = 0;
    uint32_t temp = reg[13].I - 4 * cpuBitsSet[opcode & 0xff];
    uint32_t address = temp & 0xFFFFFFFC;
    PUSH_REG(1, 0);
    PUSH_REG(2, 1);
    PUSH_REG(4, 2);
    PUSH_REG(8, 3);
    PUSH_REG(16, 4);
    PUSH_REG(32, 5);
    PUSH_REG(64, 6);
    PUSH_REG(128, 7);
    thumbClockTicks += 1 + codeTicksAccess16(armNextPC);
    reg[13].I = temp;
}

// PUSH {Rlist, LR}
INSN_REGPARM void GBA::thumbB5(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int count = 0;
    uint32_t temp = reg[13].I - 4 - 4 * cpuBitsSet[opcode & 0xff];
    uint32_t address = temp & 0xFFFFFFFC;
    PUSH_REG(1, 0);
    PUSH_REG(2, 1);
    PUSH_REG(4, 2);
    PUSH_REG(8, 3);
    PUSH_REG(16, 4);
    PUSH_REG(32, 5);
    PUSH_REG(64, 6);
    PUSH_REG(128, 7);
    PUSH_REG(256, 14);
    thumbClockTicks += 1 + codeTicksAccess16(armNextPC);
    reg[13].I = temp;
}

// POP {Rlist}
INSN_REGPARM void GBA::thumbBC(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int count = 0;
    uint32_t address = reg[13].I & 0xFFFFFFFC;
    uint32_t temp = reg[13].I + 4 * cpuBitsSet[opcode & 0xFF];
    POP_REG(1, 0);
    POP_REG(2, 1);
    POP_REG(4, 2);
    POP_REG(8, 3);
    POP_REG(16, 4);
    POP_REG(32, 5);
    POP_REG(64, 6);
    POP_REG(128, 7);
    reg[13].I = temp;
    thumbClockTicks += 2 + codeTicksAccess16(armNextPC);
}

// POP {Rlist, PC}
INSN_REGPARM void GBA::thumbBD(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int count = 0;
    uint32_t address = reg[13].I & 0xFFFFFFFC;
    uint32_t temp = reg[13].I + 4 + 4 * cpuBitsSet[opcode & 0xFF];
    POP_REG(1, 0);
    POP_REG(2, 1);
    POP_REG(4, 2);
    POP_REG(8, 3);
    POP_REG(16, 4);
    POP_REG(32, 5);
    POP_REG(64, 6);
    POP_REG(128, 7);
    {
        uint32_t _popPCAddr = address;
        reg[15].I = (CPUReadMemory(_popPCAddr) & 0xFFFFFFFE);
        if (!count) {
            thumbClockTicks += 1 + dataTicksAccess32(_popPCAddr);
        } else if ((_popPCAddr >> 24) != ((_popPCAddr - 4) >> 24)) {
            thumbClockTicks += 1 + dataTicksAccess32(_popPCAddr);
        } else {
            thumbClockTicks += 1 + dataTicksAccessSeq32(_popPCAddr);
        }
        count++;
    }
    armNextPC = reg[15].I;
    reg[15].I += 2;
    reg[13].I = temp;
    THUMB_PREFETCH;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
    thumbClockTicks += 3 + (codeTicksAccess16(armNextPC) * 2);
}

// Load/store multiple ////////////////////////////////////////////////////

#define THUMB_STM_REG(val, r, b)                                           \
    if (opcode & (val)) {                                                  \
        uint32_t _stmAddr = address;                                       \
        CPUWriteMemory(_stmAddr, reg[(r)].I);                              \
        reg[(b)].I = temp;                                                 \
        if (!count) {                                                      \
            thumbClockTicks += 1 + dataTicksAccess32(_stmAddr);                 \
        } else if ((_stmAddr >> 24) != ((_stmAddr - 4) >> 24)) {           \
            thumbClockTicks += 1 + dataTicksAccess32(_stmAddr);                 \
        } else {                                                           \
            thumbClockTicks += 1 + dataTicksAccessSeq32(_stmAddr);              \
        }                                                                  \
        count++;                                                           \
        address += 4;                                                      \
    }

#define THUMB_LDM_REG(val, r)                                              \
    if (opcode & (val)) {                                                  \
        uint32_t _ldmAddr = address;                                       \
        reg[(r)].I = CPUReadMemory(_ldmAddr);                              \
        if (!count) {                                                      \
            thumbClockTicks += 1 + dataTicksAccess32(_ldmAddr);                 \
        } else if ((_ldmAddr >> 24) != ((_ldmAddr - 4) >> 24)) {           \
            /* crossing memory region: access becomes non-sequential */    \
            thumbClockTicks += busPrefetchAbortStall(_ldmAddr, thumbClockTicks);     \
            thumbClockTicks += 1 + dataTicksAccess32(_ldmAddr);                 \
        } else {                                                           \
            thumbClockTicks += 1 + dataTicksAccessSeq32(_ldmAddr);              \
        }                                                                  \
        count++;                                                           \
        address += 4;                                                      \
    }

// STM R0~7!, {Rlist}
INSN_REGPARM void GBA::thumbC0(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = blockXferSramLowBits(reg[regist].I & 0xFFFFFFFC, reg[regist].I);
    uint32_t temp = reg[regist].I + 4 * cpuBitsSet[opcode & 0xff];
    int count = 0;
    // store
    THUMB_STM_REG(1, 0, regist);
    THUMB_STM_REG(2, 1, regist);
    THUMB_STM_REG(4, 2, regist);
    THUMB_STM_REG(8, 3, regist);
    THUMB_STM_REG(16, 4, regist);
    THUMB_STM_REG(32, 5, regist);
    THUMB_STM_REG(64, 6, regist);
    THUMB_STM_REG(128, 7, regist);
    thumbClockTicks += 1 + codeTicksAccess16(armNextPC);
}

// LDM R0~R7!, {Rlist}
INSN_REGPARM void GBA::thumbC8(uint32_t opcode)
{
    uint8_t regist = (opcode >> 8) & 7;
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    uint32_t address = blockXferSramLowBits(reg[regist].I & 0xFFFFFFFC, reg[regist].I);
    uint32_t temp = reg[regist].I + 4 * cpuBitsSet[opcode & 0xFF];
    int count = 0;
    // load
    THUMB_LDM_REG(1, 0);
    THUMB_LDM_REG(2, 1);
    THUMB_LDM_REG(4, 2);
    THUMB_LDM_REG(8, 3);
    THUMB_LDM_REG(16, 4);
    THUMB_LDM_REG(32, 5);
    THUMB_LDM_REG(64, 6);
    THUMB_LDM_REG(128, 7);
    thumbClockTicks += 2 + codeTicksAccess16(armNextPC);
    if (!(opcode & (1 << regist)))
        reg[regist].I = temp;
}

// Conditional branches ///////////////////////////////////////////////////
#define THUMB_CONDITIONAL_BRANCH(COND)                                  \
    UPDATE_OLDREG;                                                      \
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) + 1;                   \
    if ((bool)COND) {                                                         \
        uint32_t offset = (uint32_t)((int8_t)(opcode & 0xFF)) << 1;     \
        reg[15].I += offset;                                            \
        armNextPC = reg[15].I;                                          \
        reg[15].I += 2;                                                 \
        THUMB_PREFETCH;                                                 \
        thumbClockTicks += codeTicksAccessSeq16(armNextPC)                   \
            + codeTicksAccess16(armNextPC) + 2;                         \
        busPrefetchCount = 0;                                           \
        busPrefetchFrac = 0;                                            \
    }

// BEQ offset
INSN_REGPARM void GBA::thumbD0(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(Z_FLAG);
}

// BNE offset
INSN_REGPARM void GBA::thumbD1(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(!Z_FLAG);
}

// BCS offset
INSN_REGPARM void GBA::thumbD2(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(C_FLAG);
}

// BCC offset
INSN_REGPARM void GBA::thumbD3(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(!C_FLAG);
}

// BMI offset
INSN_REGPARM void GBA::thumbD4(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(N_FLAG);
}

// BPL offset
INSN_REGPARM void GBA::thumbD5(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(!N_FLAG);
}

// BVS offset
INSN_REGPARM void GBA::thumbD6(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(V_FLAG);
}

// BVC offset
INSN_REGPARM void GBA::thumbD7(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(!V_FLAG);
}

// BHI offset
INSN_REGPARM void GBA::thumbD8(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(C_FLAG && !Z_FLAG);
}

// BLS offset
INSN_REGPARM void GBA::thumbD9(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(!C_FLAG || Z_FLAG);
}

// BGE offset
INSN_REGPARM void GBA::thumbDA(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(N_FLAG == V_FLAG);
}

// BLT offset
INSN_REGPARM void GBA::thumbDB(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(N_FLAG != V_FLAG);
}

// BGT offset
INSN_REGPARM void GBA::thumbDC(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(!Z_FLAG && (N_FLAG == V_FLAG));
}

// BLE offset
INSN_REGPARM void GBA::thumbDD(uint32_t opcode)
{
    THUMB_CONDITIONAL_BRANCH(Z_FLAG || (N_FLAG != V_FLAG));
}

// SWI, B, BL /////////////////////////////////////////////////////////////

// SWI #comment
INSN_REGPARM void GBA::thumbDF(uint32_t opcode)
{
    //uint32_t address = 0;
    //thumbClockTicks = codeTicksAccessSeq16(address)*2 + codeTicksAccess16(address)+3;
    thumbClockTicks = 3;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
    CPUSoftwareInterrupt(opcode & 0xFF);
}

// B offset
INSN_REGPARM void GBA::thumbE0(uint32_t opcode)
{
    int offset = (opcode & 0x3FF) << 1;
    if (opcode & 0x0400)
        offset |= 0xFFFFF800;
    reg[15].I += offset;
    armNextPC = reg[15].I;
    reg[15].I += 2;
    THUMB_PREFETCH;
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2 + codeTicksAccess16(armNextPC) + 3;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
}

INSN_REGPARM void GBA::thumbE8(VBAM_MAYBE_UNUSED uint32_t opcode)
{
#ifdef GBA_LOGGING
    // TODO: This is (erroneously) used by some Wii U VC ROMs. We should have a configuration
    // toggle to enable the correct hardware behavior, which would be to call CPUUndefinedException.
    if (systemVerbose & VERBOSE_UNDEFINED)
        log("Undefined Wii U THUMB instruction %04x at %08x (ignored)\n", opcode, armNextPC - 2);
#endif
}

// BLL #offset (forward)
INSN_REGPARM void GBA::thumbF0(uint32_t opcode)
{
    int offset = (opcode & 0x7FF);
    reg[14].I = reg[15].I + (offset << 12);
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) + 1;
}

// BLL #offset (backward)
INSN_REGPARM void GBA::thumbF4(uint32_t opcode)
{
    int offset = (opcode & 0x7FF);
    reg[14].I = reg[15].I + ((offset << 12) | 0xFF800000);
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) + 1;
}

// BLH #offset
INSN_REGPARM void GBA::thumbF8(uint32_t opcode)
{
    int offset = (opcode & 0x7FF);
    uint32_t temp = reg[15].I - 2;
    reg[15].I = (reg[14].I + (offset << 1)) & 0xFFFFFFFE;
    armNextPC = reg[15].I;
    reg[15].I += 2;
    reg[14].I = temp | 1;
    THUMB_PREFETCH;
    thumbClockTicks = codeTicksAccessSeq16(armNextPC) * 2 + codeTicksAccess16(armNextPC) + 3;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
}

// Instruction table //////////////////////////////////////////////////////

typedef void (GBA::*insnfunc_t)(uint32_t opcode);
#define thumbUI &GBA::thumbUnknownInsn
#ifdef VBAM_ENABLE_DEBUGGER
#define thumbBP &GBA::thumbBreakpoint
#else
#define thumbBP &GBA::thumbUnknownInsn
#endif

static const insnfunc_t thumbInsnTable[1024] = {
    &GBA::thumb00_00, &GBA::thumb00_01, &GBA::thumb00_02, &GBA::thumb00_03, &GBA::thumb00_04, &GBA::thumb00_05, &GBA::thumb00_06, &GBA::thumb00_07, // 00
    &GBA::thumb00_08, &GBA::thumb00_09, &GBA::thumb00_0A, &GBA::thumb00_0B, &GBA::thumb00_0C, &GBA::thumb00_0D, &GBA::thumb00_0E, &GBA::thumb00_0F,
    &GBA::thumb00_10, &GBA::thumb00_11, &GBA::thumb00_12, &GBA::thumb00_13, &GBA::thumb00_14, &GBA::thumb00_15, &GBA::thumb00_16, &GBA::thumb00_17,
    &GBA::thumb00_18, &GBA::thumb00_19, &GBA::thumb00_1A, &GBA::thumb00_1B, &GBA::thumb00_1C, &GBA::thumb00_1D, &GBA::thumb00_1E, &GBA::thumb00_1F,
    &GBA::thumb08_00, &GBA::thumb08_01, &GBA::thumb08_02, &GBA::thumb08_03, &GBA::thumb08_04, &GBA::thumb08_05, &GBA::thumb08_06, &GBA::thumb08_07, // 08
    &GBA::thumb08_08, &GBA::thumb08_09, &GBA::thumb08_0A, &GBA::thumb08_0B, &GBA::thumb08_0C, &GBA::thumb08_0D, &GBA::thumb08_0E, &GBA::thumb08_0F,
    &GBA::thumb08_10, &GBA::thumb08_11, &GBA::thumb08_12, &GBA::thumb08_13, &GBA::thumb08_14, &GBA::thumb08_15, &GBA::thumb08_16, &GBA::thumb08_17,
    &GBA::thumb08_18, &GBA::thumb08_19, &GBA::thumb08_1A, &GBA::thumb08_1B, &GBA::thumb08_1C, &GBA::thumb08_1D, &GBA::thumb08_1E, &GBA::thumb08_1F,
    &GBA::thumb10_00, &GBA::thumb10_01, &GBA::thumb10_02, &GBA::thumb10_03, &GBA::thumb10_04, &GBA::thumb10_05, &GBA::thumb10_06, &GBA::thumb10_07, // 10
    &GBA::thumb10_08, &GBA::thumb10_09, &GBA::thumb10_0A, &GBA::thumb10_0B, &GBA::thumb10_0C, &GBA::thumb10_0D, &GBA::thumb10_0E, &GBA::thumb10_0F,
    &GBA::thumb10_10, &GBA::thumb10_11, &GBA::thumb10_12, &GBA::thumb10_13, &GBA::thumb10_14, &GBA::thumb10_15, &GBA::thumb10_16, &GBA::thumb10_17,
    &GBA::thumb10_18, &GBA::thumb10_19, &GBA::thumb10_1A, &GBA::thumb10_1B, &GBA::thumb10_1C, &GBA::thumb10_1D, &GBA::thumb10_1E, &GBA::thumb10_1F,
    &GBA::thumb18_0, &GBA::thumb18_1, &GBA::thumb18_2, &GBA::thumb18_3, &GBA::thumb18_4, &GBA::thumb18_5, &GBA::thumb18_6, &GBA::thumb18_7, // 18
    &GBA::thumb1A_0, &GBA::thumb1A_1, &GBA::thumb1A_2, &GBA::thumb1A_3, &GBA::thumb1A_4, &GBA::thumb1A_5, &GBA::thumb1A_6, &GBA::thumb1A_7,
    &GBA::thumb1C_0, &GBA::thumb1C_1, &GBA::thumb1C_2, &GBA::thumb1C_3, &GBA::thumb1C_4, &GBA::thumb1C_5, &GBA::thumb1C_6, &GBA::thumb1C_7,
    &GBA::thumb1E_0, &GBA::thumb1E_1, &GBA::thumb1E_2, &GBA::thumb1E_3, &GBA::thumb1E_4, &GBA::thumb1E_5, &GBA::thumb1E_6, &GBA::thumb1E_7,
    &GBA::thumb20, &GBA::thumb20, &GBA::thumb20, &GBA::thumb20, &GBA::thumb21, &GBA::thumb21, &GBA::thumb21, &GBA::thumb21, // 20
    &GBA::thumb22, &GBA::thumb22, &GBA::thumb22, &GBA::thumb22, &GBA::thumb23, &GBA::thumb23, &GBA::thumb23, &GBA::thumb23,
    &GBA::thumb24, &GBA::thumb24, &GBA::thumb24, &GBA::thumb24, &GBA::thumb25, &GBA::thumb25, &GBA::thumb25, &GBA::thumb25,
    &GBA::thumb26, &GBA::thumb26, &GBA::thumb26, &GBA::thumb26, &GBA::thumb27, &GBA::thumb27, &GBA::thumb27, &GBA::thumb27,
    &GBA::thumb28, &GBA::thumb28, &GBA::thumb28, &GBA::thumb28, &GBA::thumb29, &GBA::thumb29, &GBA::thumb29, &GBA::thumb29, // 28
    &GBA::thumb2A, &GBA::thumb2A, &GBA::thumb2A, &GBA::thumb2A, &GBA::thumb2B, &GBA::thumb2B, &GBA::thumb2B, &GBA::thumb2B,
    &GBA::thumb2C, &GBA::thumb2C, &GBA::thumb2C, &GBA::thumb2C, &GBA::thumb2D, &GBA::thumb2D, &GBA::thumb2D, &GBA::thumb2D,
    &GBA::thumb2E, &GBA::thumb2E, &GBA::thumb2E, &GBA::thumb2E, &GBA::thumb2F, &GBA::thumb2F, &GBA::thumb2F, &GBA::thumb2F,
    &GBA::thumb30, &GBA::thumb30, &GBA::thumb30, &GBA::thumb30, &GBA::thumb31, &GBA::thumb31, &GBA::thumb31, &GBA::thumb31, // 30
    &GBA::thumb32, &GBA::thumb32, &GBA::thumb32, &GBA::thumb32, &GBA::thumb33, &GBA::thumb33, &GBA::thumb33, &GBA::thumb33,
    &GBA::thumb34, &GBA::thumb34, &GBA::thumb34, &GBA::thumb34, &GBA::thumb35, &GBA::thumb35, &GBA::thumb35, &GBA::thumb35,
    &GBA::thumb36, &GBA::thumb36, &GBA::thumb36, &GBA::thumb36, &GBA::thumb37, &GBA::thumb37, &GBA::thumb37, &GBA::thumb37,
    &GBA::thumb38, &GBA::thumb38, &GBA::thumb38, &GBA::thumb38, &GBA::thumb39, &GBA::thumb39, &GBA::thumb39, &GBA::thumb39, // 38
    &GBA::thumb3A, &GBA::thumb3A, &GBA::thumb3A, &GBA::thumb3A, &GBA::thumb3B, &GBA::thumb3B, &GBA::thumb3B, &GBA::thumb3B,
    &GBA::thumb3C, &GBA::thumb3C, &GBA::thumb3C, &GBA::thumb3C, &GBA::thumb3D, &GBA::thumb3D, &GBA::thumb3D, &GBA::thumb3D,
    &GBA::thumb3E, &GBA::thumb3E, &GBA::thumb3E, &GBA::thumb3E, &GBA::thumb3F, &GBA::thumb3F, &GBA::thumb3F, &GBA::thumb3F,
    &GBA::thumb40_0, &GBA::thumb40_1, &GBA::thumb40_2, &GBA::thumb40_3, &GBA::thumb41_0, &GBA::thumb41_1, &GBA::thumb41_2, &GBA::thumb41_3, // 40
    &GBA::thumb42_0, &GBA::thumb42_1, &GBA::thumb42_2, &GBA::thumb42_3, &GBA::thumb43_0, &GBA::thumb43_1, &GBA::thumb43_2, &GBA::thumb43_3,
    thumbUI, &GBA::thumb44_1, &GBA::thumb44_2, &GBA::thumb44_3, &GBA::thumb45_0, &GBA::thumb45_1, &GBA::thumb45_2, &GBA::thumb45_3,
    &GBA::thumb46_0, &GBA::thumb46_1, &GBA::thumb46_2, &GBA::thumb46_3, &GBA::thumb47, &GBA::thumb47, thumbUI, thumbUI,
    &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, // 48
    &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48,
    &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48,
    &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48, &GBA::thumb48,
    &GBA::thumb50, &GBA::thumb50, &GBA::thumb50, &GBA::thumb50, &GBA::thumb50, &GBA::thumb50, &GBA::thumb50, &GBA::thumb50, // 50
    &GBA::thumb52, &GBA::thumb52, &GBA::thumb52, &GBA::thumb52, &GBA::thumb52, &GBA::thumb52, &GBA::thumb52, &GBA::thumb52,
    &GBA::thumb54, &GBA::thumb54, &GBA::thumb54, &GBA::thumb54, &GBA::thumb54, &GBA::thumb54, &GBA::thumb54, &GBA::thumb54,
    &GBA::thumb56, &GBA::thumb56, &GBA::thumb56, &GBA::thumb56, &GBA::thumb56, &GBA::thumb56, &GBA::thumb56, &GBA::thumb56,
    &GBA::thumb58, &GBA::thumb58, &GBA::thumb58, &GBA::thumb58, &GBA::thumb58, &GBA::thumb58, &GBA::thumb58, &GBA::thumb58, // 58
    &GBA::thumb5A, &GBA::thumb5A, &GBA::thumb5A, &GBA::thumb5A, &GBA::thumb5A, &GBA::thumb5A, &GBA::thumb5A, &GBA::thumb5A,
    &GBA::thumb5C, &GBA::thumb5C, &GBA::thumb5C, &GBA::thumb5C, &GBA::thumb5C, &GBA::thumb5C, &GBA::thumb5C, &GBA::thumb5C,
    &GBA::thumb5E, &GBA::thumb5E, &GBA::thumb5E, &GBA::thumb5E, &GBA::thumb5E, &GBA::thumb5E, &GBA::thumb5E, &GBA::thumb5E,
    &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, // 60
    &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60,
    &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60,
    &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60, &GBA::thumb60,
    &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, // 68
    &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68,
    &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68,
    &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68, &GBA::thumb68,
    &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, // 70
    &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70,
    &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70,
    &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70, &GBA::thumb70,
    &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, // 78
    &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78,
    &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78,
    &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78, &GBA::thumb78,
    &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, // 80
    &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80,
    &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80,
    &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80, &GBA::thumb80,
    &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, // 88
    &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88,
    &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88,
    &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88, &GBA::thumb88,
    &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, // 90
    &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90,
    &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90,
    &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90, &GBA::thumb90,
    &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, // 98
    &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98,
    &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98,
    &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98, &GBA::thumb98,
    &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, // A0
    &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0,
    &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0,
    &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0, &GBA::thumbA0,
    &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, // A8
    &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8,
    &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8,
    &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8, &GBA::thumbA8,
    &GBA::thumbB0, &GBA::thumbB0, &GBA::thumbB0, &GBA::thumbB0, thumbUI, thumbUI, thumbUI, thumbUI, // B0
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI,
    &GBA::thumbB4, &GBA::thumbB4, &GBA::thumbB4, &GBA::thumbB4, &GBA::thumbB5, &GBA::thumbB5, &GBA::thumbB5, &GBA::thumbB5,
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI,
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, // B8
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI,
    &GBA::thumbBC, &GBA::thumbBC, &GBA::thumbBC, &GBA::thumbBC, &GBA::thumbBD, &GBA::thumbBD, &GBA::thumbBD, &GBA::thumbBD,
    thumbBP, thumbBP, thumbBP, thumbBP, thumbUI, thumbUI, thumbUI, thumbUI,
    &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, // C0
    &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0,
    &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0,
    &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0, &GBA::thumbC0,
    &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, // C8
    &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8,
    &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8,
    &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8, &GBA::thumbC8,
    &GBA::thumbD0, &GBA::thumbD0, &GBA::thumbD0, &GBA::thumbD0, &GBA::thumbD1, &GBA::thumbD1, &GBA::thumbD1, &GBA::thumbD1, // D0
    &GBA::thumbD2, &GBA::thumbD2, &GBA::thumbD2, &GBA::thumbD2, &GBA::thumbD3, &GBA::thumbD3, &GBA::thumbD3, &GBA::thumbD3,
    &GBA::thumbD4, &GBA::thumbD4, &GBA::thumbD4, &GBA::thumbD4, &GBA::thumbD5, &GBA::thumbD5, &GBA::thumbD5, &GBA::thumbD5,
    &GBA::thumbD6, &GBA::thumbD6, &GBA::thumbD6, &GBA::thumbD6, &GBA::thumbD7, &GBA::thumbD7, &GBA::thumbD7, &GBA::thumbD7,
    &GBA::thumbD8, &GBA::thumbD8, &GBA::thumbD8, &GBA::thumbD8, &GBA::thumbD9, &GBA::thumbD9, &GBA::thumbD9, &GBA::thumbD9, // D8
    &GBA::thumbDA, &GBA::thumbDA, &GBA::thumbDA, &GBA::thumbDA, &GBA::thumbDB, &GBA::thumbDB, &GBA::thumbDB, &GBA::thumbDB,
    &GBA::thumbDC, &GBA::thumbDC, &GBA::thumbDC, &GBA::thumbDC, &GBA::thumbDD, &GBA::thumbDD, &GBA::thumbDD, &GBA::thumbDD,
    thumbUI, thumbUI, thumbUI, thumbUI, &GBA::thumbDF, &GBA::thumbDF, &GBA::thumbDF, &GBA::thumbDF,
    &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, // E0
    &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0,
    &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0,
    &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0, &GBA::thumbE0,
    &GBA::thumbE8, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, // E8
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI,
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI,
    thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI, thumbUI,
    &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, // F0
    &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0, &GBA::thumbF0,
    &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4,
    &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4, &GBA::thumbF4,
    &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, // F8
    &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8,
    &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8,
    &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8, &GBA::thumbF8,
};

// Wrapper routine (execution loop) ///////////////////////////////////////

int GBA::thumbExecute()
{
    do {
        if (coreOptions.cheatsEnabled) {
            cpuMasterCodeCheck();
        }

        //if ((armNextPC & 0x0803FFFF) == 0x08020000)
        //    busPrefetchCount=0x100;

        uint32_t opcode = cpuPrefetch[0];
        cpuPrefetch[0] = cpuPrefetch[1];

        busPrefetch = false;
        busPrefetchHalfwords = busPrefetchAccum;
        busPrefetchAccum = 0;
        if (busPrefetchCount & 0xFFFFFF00)
            busPrefetchCount = 0x100 | (busPrefetchCount & 0xFF);
        thumbClockTicks = 0;
        uint32_t oldArmNextPC = armNextPC;

#ifndef FINAL_VERSION
        if (armNextPC == stop) {
            armNextPC++;
        }
#endif

        armNextPC = reg[15].I;
        reg[15].I += 2;
        THUMB_PREFETCH_NEXT;

#ifdef VBAM_ENABLE_DEBUGGER
        uint32_t memAddr = armNextPC;
        memoryMap* m = &map[memAddr >> 24];
        if (m->breakPoints && BreakThumbCheck(m->breakPoints, memAddr & m->mask)) {
            if (debuggerBreakOnExecution(*this, memAddr, armState)) {
                // Revert tickcount?
                debugger = true;
                return 0;
            }
        }
#endif

        (this->*thumbInsnTable[opcode >> 6])(opcode);

#ifdef VBAM_ENABLE_DEBUGGER
        if (enableRegBreak) {
            if (lowRegBreakCounter[0])
                breakReg_check(*this, 0);
            if (lowRegBreakCounter[1])
                breakReg_check(*this, 1);
            if (lowRegBreakCounter[2])
                breakReg_check(*this, 2);
            if (lowRegBreakCounter[3])
                breakReg_check(*this, 3);
            if (medRegBreakCounter[0])
                breakReg_check(*this, 4);
            if (medRegBreakCounter[1])
                breakReg_check(*this, 5);
            if (medRegBreakCounter[2])
                breakReg_check(*this, 6);
            if (medRegBreakCounter[3])
                breakReg_check(*this, 7);
            if (highRegBreakCounter[0])
                breakReg_check(*this, 8);
            if (highRegBreakCounter[1])
                breakReg_check(*this, 9);
            if (highRegBreakCounter[2])
                breakReg_check(*this, 10);
            if (highRegBreakCounter[3])
                breakReg_check(*this, 11);
            if (statusRegBreakCounter[0])
                breakReg_check(*this, 12);
            if (statusRegBreakCounter[1])
                breakReg_check(*this, 13);
            if (statusRegBreakCounter[2])
                breakReg_check(*this, 14);
            if (statusRegBreakCounter[3])
                breakReg_check(*this, 15);
        }
#endif

        if (thumbClockTicks < 0)
            return 0;
        if (thumbClockTicks == 0)
            thumbClockTicks = codeTicksAccessSeq16(oldArmNextPC) + 1;
        // Fold any PPU VRAM bus-contention stall accrued by this instruction's
        // VRAM accesses into its cycle count.
        {
          if (vramContentionCycles) { thumbClockTicks += vramContentionCycles; vramContentionCycles = 0; } }
        cpuTotalTicks += thumbClockTicks;
        cpuAbsCycle   += thumbClockTicks;

    } while (cpuTotalTicks < cpuNextEvent && !armState && !holdState && !SWITicks && !debugger);
    return 1;
}
