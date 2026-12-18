#ifndef VBAM_CORE_GB_GBMEMORY_H_
#define VBAM_CORE_GB_GBMEMORY_H_

#include <cstdint>
#include <ctime>

struct mapperMBC1 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperMemoryModel;
    int mapperROMHighAddress;
    int mapperRAMAddress;
    int mapperRomBank0Remapping;
};

struct mapperMBC2 {
    int mapperRAMEnable;
    int mapperROMBank;
};

struct mapperMBC3 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperRAMAddress;
    int mapperClockLatch;
    int mapperClockRegister;
    int mapperSeconds;
    int mapperMinutes;
    int mapperHours;
    int mapperDays;
    int mapperControl;
    int mapperLSeconds;
    int mapperLMinutes;
    int mapperLHours;
    int mapperLDays;
    int mapperLControl;
    union {
        time_t mapperLastTime;
        uint64_t _time_pad; /* so that 32bit and 64bit saves are compatible */
    };
};

struct mapperMBC5 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperROMHighAddress;
    int mapperRAMAddress;
    int isRumbleCartridge;
};

struct mapperMBC7 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperRAMAddress;
    int cs;
    int sk;
    int state;
    int buffer;
    int idle;
    int count;
    int code;
    int address;
    int writeEnable;
    int value;
};

struct mapperHuC1 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperMemoryModel;
    int mapperROMHighAddress;
    int mapperRAMAddress;
};

struct mapperHuC3 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperRAMAddress;
    int mapperAddress;
    int mapperRAMFlag;
    int mapperRAMValue;
    int mapperRegister1;
    int mapperRegister2;
    int mapperRegister3;
    int mapperRegister4;
    int mapperRegister5;
    int mapperRegister6;
    int mapperRegister7;
    int mapperRegister8;
};

struct mapperHuC3RTC {
    union {
        time_t mapperLastTime;
        uint64_t _time_pad; /* so that 32bit and 64bit saves are compatible */
    };
    unsigned mapperDateTime;
    unsigned mapperWritingTime;
    unsigned memoryTimerRead;
    unsigned mapperClockShift;
    unsigned reserved[4];
};

struct mapperTAMA5 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperRAMAddress;
    int mapperRamByteSelect;
    int mapperCommandNumber;
    int mapperLastCommandNumber;
    int mapperCommands[0x10];
    int mapperRegister;
    int mapperClockLatch;
    int mapperClockRegister;
    int mapperSeconds;
    int mapperMinutes;
    int mapperHours;
    int mapperDays;
    int mapperMonths;
    int mapperYears;
    int mapperControl;
    int mapperLSeconds;
    int mapperLMinutes;
    int mapperLHours;
    int mapperLDays;
    int mapperLMonths;
    int mapperLYears;
    int mapperLControl;
    union {
        time_t mapperLastTime;
        uint64_t _time_pad; /* so that 32bit and 64bit saves are compatible */
    };
};

struct mapperMMM01 {
    int mapperRAMEnable;
    int mapperROMBank;
    int mapperRAMBank;
    int mapperMemoryModel;
    int mapperROMHighAddress;
    int mapperRAMAddress;
    int mapperRomBank0Remapping;
};

struct mapperGS3 {
    int mapperROMBank;
};

#define MBC3_RTC_DATA_SIZE  sizeof(int) * 10 + sizeof(uint64_t)

#define TAMA5_RTC_DATA_SIZE sizeof(int) * 14 + sizeof(uint64_t)

#define HUC3_RTC_DATA_SIZE sizeof(int) * 4 + sizeof(uint64_t)

#endif // VBAM_CORE_GB_GBMEMORY_H_
