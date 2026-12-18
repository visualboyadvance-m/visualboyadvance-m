#ifndef VBAM_CORE_GBA_GBAELF_H_
#define VBAM_CORE_GBA_GBAELF_H_

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace ELFIO {
class elfio;
}

// Deletes the ELF reader where its type is complete (gbaElf.cpp), so the
// GBA can hold one without including ELFIO.
struct ElfReaderDeleter {
    void operator()(ELFIO::elfio* reader) const;
};

enum LocationType { LOCATION_register,
    LOCATION_memory,
    LOCATION_value };

#define DW_ATE_boolean 0x02
#define DW_ATE_signed 0x05
#define DW_ATE_unsigned 0x07
#define DW_ATE_unsigned_char 0x08

// ELF container parsing is delegated to the elfio library; the legacy
// ELFHeader / ELFProgramHeader / ELFSectionHeader / ELFSymbol structs that
// used to mirror the on-disk layout have been removed. DWARF-specific types
// below are still produced by the hand-rolled parser and consumed by the
// debugger UI.

struct ELFBlock {
    int length;
    uint8_t* data;
};

struct ELFAttr {
    uint32_t name;
    uint32_t form;
    union {
        uint32_t value;
        char* string;
        uint8_t* data;
        bool flag;
        ELFBlock* block;
    };
};

struct ELFAbbrev {
    uint32_t number;
    uint32_t tag;
    bool hasChildren;
    int numAttrs;
    ELFAttr* attrs;
    ELFAbbrev* next;
};

enum TypeEnum {
    TYPE_base,
    TYPE_pointer,
    TYPE_function,
    TYPE_void,
    TYPE_array,
    TYPE_struct,
    TYPE_reference,
    TYPE_enum,
    TYPE_union
};

struct Type;
struct Object;

struct FunctionType {
    Type* returnType;
    Object* args;
};

struct Member {
    char* name;
    Type* type;
    int bitSize;
    int bitOffset;
    int byteSize;
    ELFBlock* location;
};

struct Struct {
    int memberCount;
    Member* members;
};

struct ElfArray {
    Type* type;
    int maxBounds;
    int* bounds;
};

struct EnumMember {
    char* name;
    uint32_t value;
};

struct Enum {
    int count;
    EnumMember* members;
};

struct Type {
    uint32_t offset;
    TypeEnum type;
    const char* name;
    int encoding;
    int size;
    int bitSize;
    union {
        Type* pointer;
        FunctionType* function;
        ElfArray* array;
        Struct* structure;
        Enum* enumeration;
    };
    Type* next;
};

struct Object {
    char* name;
    int file;
    int line;
    bool external;
    Type* type;
    ELFBlock* location;
    uint32_t startScope;
    uint32_t endScope;
    Object* next;
};

struct Function {
    char* name;
    uint32_t lowPC;
    uint32_t highPC;
    int file;
    int line;
    bool external;
    Type* returnType;
    Object* parameters;
    Object* variables;
    ELFBlock* frameBase;
    Function* next;
};

struct LineInfoItem {
    uint32_t address;
    char* file;
    int line;
};

struct LineInfo {
    int fileCount;
    char** files;
    int number;
    LineInfoItem* lines;
};

struct ARange {
    uint32_t lowPC;
    uint32_t highPC;
};

struct ARanges {
    uint32_t offset;
    int count;
    ARange* ranges;
};

struct CompileUnit {
    uint32_t length;
    uint8_t* top;
    uint32_t offset;
    ELFAbbrev** abbrevs;
    ARanges* ranges;
    char* name;
    char* compdir;
    uint32_t lowPC;
    uint32_t highPC;
    bool hasLineInfo;
    uint32_t lineInfo;
    LineInfo* lineInfoTable;
    Function* functions;
    Function* lastFunction;
    Object* variables;
    Type* types;
    CompileUnit* next;
};

struct DebugInfo {
    uint8_t* debugfile;
    uint8_t* abbrevdata;
    uint8_t* debugdata;
    uint8_t* infodata;
    int numRanges;
    ARanges* ranges;
};

struct Symbol {
    const char* name;
    int type;
    int binding;
    uint32_t address;
    uint32_t value;
    uint32_t size;
};

struct ELFcie {
    ELFcie* next;
    uint32_t offset;
    uint8_t* augmentation;
    uint32_t codeAlign;
    int32_t dataAlign;
    int returnAddress;
    uint8_t* data;
    uint32_t dataLen;
};

struct ELFfde {
    ELFcie* cie;
    uint32_t address;
    uint32_t end;
    uint8_t* data;
    uint32_t dataLen;
};

enum ELFRegMode {
    REG_NOT_SET,
    REG_OFFSET,
    REG_REGISTER
};

struct ELFFrameStateRegister {
    ELFRegMode mode;
    int reg;
    int32_t offset;
};

struct ELFFrameStateRegisters {
    ELFFrameStateRegister regs[16];
    ELFFrameStateRegisters* previous;
};

enum ELFCfaMode {
    CFA_NOT_SET,
    CFA_REG_OFFSET
};

struct ELFFrameState {
    ELFFrameStateRegisters registers;

    ELFCfaMode cfaMode;
    int cfaRegister;
    int32_t cfaOffset;

    uint32_t pc;

    int dataAlign;
    int codeAlign;
    int returnAddress;
};

// Replacement for the old raw-pointer section table. Entries are populated
// from an ELFIO::elfio reader at load time.
struct ElfSection {
    std::string    name;
    uint32_t       type;
    uint32_t       flags;
    uint32_t       addr;
    uint32_t       size;
    uint32_t       link;
    uint32_t       info;
    const uint8_t* bytes;  // points into elfio-owned section data, or nullptr
};


#endif  // VBAM_CORE_GBA_GBAELF_H_
