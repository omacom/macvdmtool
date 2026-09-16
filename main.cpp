/* SPDX-License-Identifier: Apache-2.0 */
/* Based on https://github.com/osy/ThunderboltPatcher */

#include "AppleHPMLib.h"
#include "ssops.h"
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

#include <CoreFoundation/CFNumber.h>
#include <CoreFoundation/CFString.h>

struct failure : public std::runtime_error {
    failure(const char *x) : std::runtime_error(x)
    {
    }
};

struct IOObjectDeleter {
    io_object_t arg;

    IOObjectDeleter(io_object_t arg) : arg(arg)
    {
    }

    ~IOObjectDeleter()
    {
        IOObjectRelease(arg);
    }
};

struct HPMPluginInstance {
    IOCFPlugInInterface **plugin = nullptr;
    AppleHPMLib **device;

    HPMPluginInstance(io_service_t service)
    {
        SInt32 score;
        IOReturn ret = IOCreatePlugInInterfaceForService(service, kAppleHPMLibType,
                                                         kIOCFPlugInInterfaceID, &plugin, &score);
        if (ret != kIOReturnSuccess)
            throw failure("IOCreatePlugInInterfaceForService failed");

        HRESULT res = (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kAppleHPMLibInterface),
                                                (LPVOID *)&device);
        if (res != S_OK)
            throw failure("QueryInterface failed");
    }

    ~HPMPluginInstance()
    {
        if (plugin) {
            printf("Exiting DBMa mode... ");
            if (this->command(0, 'DBMa', "\x00") == 0)
                printf("OK\n");
            else
                printf("Failed\n");
            IODestroyPlugInInterface(plugin);
        }
    }

    std::string readRegister(uint64_t chipAddr, uint8_t dataAddr, int flags = 0)
    {
        std::string ret;
        ret.resize(64);
        uint64_t rlen = 0;
        IOReturn x = (*device)->Read(device, chipAddr, dataAddr, &ret[0], 64, flags, &rlen);
        if (x != 0)
            throw failure("readRegister failed");
        return ret;
    }

    void writeRegister(uint64_t chipAddr, uint8_t dataAddr, std::string value)
    {
        IOReturn x = (*device)->Write(device, chipAddr, dataAddr, &value[0], value.length(), 0);
        if (x != 0)
            throw failure("writeRegister failed");
    }

    int command(uint64_t chipAddr, uint32_t cmd, std::string args = "")
    {
        if (args.length())
            (*device)->Write(device, chipAddr, 9, args.data(), args.length(), 0);
        auto ret = (*device)->Command(device, chipAddr, cmd, 0);
        if (ret)
            return -1;
        auto res = this->readRegister(chipAddr, 9);
        return res[0] & 0xfu;
    }
};

uint32_t GetUnlockKey()
{
    CFMutableDictionaryRef matching = IOServiceMatching("IOPlatformExpertDevice");
    if (!matching)
        throw failure("IOServiceMatching failed (IOPED)");

    io_iterator_t iter = 0;
    IOObjectDeleter iterDel(iter);
    io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, matching);
    if (!service)
        throw failure("IOServiceGetMatchingService failed (IOPED)");

    IOObjectDeleter deviceDel(service);

    io_name_t deviceName;
    if (IORegistryEntryGetName(service, deviceName) != kIOReturnSuccess) {
        throw failure("IORegistryEntryGetName failed (IOPED)");
    }

    printf("Mac type: %s\n", deviceName);

    return (deviceName[0] << 24) | (deviceName[1] << 16) | (deviceName[2] << 8) | deviceName[3];
}

std::unique_ptr<HPMPluginInstance> FindDevice(int32_t requestedRid)
{
    std::unique_ptr<HPMPluginInstance> ret;

    printf("Looking for HPM devices...\n");

    CFMutableDictionaryRef matching = IOServiceMatching("AppleHPM");
    if (!matching)
        throw failure("IOServiceMatching failed");

    io_iterator_t iter = 0;
    IOObjectDeleter iterDel(iter);
    if (IOServiceGetMatchingServices(kIOMasterPortDefault, matching, &iter) != kIOReturnSuccess)
        throw failure("IOServiceGetMatchingServices failed");

    io_service_t device;
    while ((device = IOIteratorNext(iter))) {
        IOObjectDeleter deviceDel(device);
        io_string_t pathName;

        if (IORegistryEntryGetPath(device, kIOServicePlane, pathName) != kIOReturnSuccess) {
            fprintf(stderr, "Failed to get device path for object %d.", device);
            continue;
        }

        CFNumberRef data;
        int32_t rid;
        data = (CFNumberRef)IORegistryEntryCreateCFProperty(device, CFSTR("RID"),
                                                            kCFAllocatorDefault, 0);
        if (!data)
            throw failure("No RID");

        CFNumberGetValue(data, kCFNumberSInt32Type, &rid);
        CFRelease(data);

        if (rid != requestedRid)
            continue;

        printf("Found RID %d: %s\n", rid, pathName);
        ret = std::make_unique<HPMPluginInstance>(device);
    }

    if (!ret)
        throw failure("No matching devices");

    return ret;
};

void UnlockAce(HPMPluginInstance &inst, int no, uint32_t key)
{
    printf("Unlocking... ");
    std::stringstream args;
    put(args, key);
    if (inst.command(no, 'LOCK', args.str())) {
        printf(" Failed.\n");
        printf("Trying to reset... ");
        if (inst.command(no, 'Gaid')) {
            printf("Failed.\n");
            throw failure("Failed to unlock device");
        }
        printf("OK.\nUnlocking... ");
        if (inst.command(no, 'LOCK', args.str())) {
            printf(" Failed.\n");
            throw failure("Failed to unlock device");
        }
    }

    printf("OK\n");
}

void DoVDM(HPMPluginInstance &inst, int no, std::vector<uint32_t> vdm)
{

    auto rs = inst.readRegister(no, 0x4d);
    uint8_t rxst = rs[0];

    std::stringstream args;
    put(args, (uint8_t)(((3 << 4) | vdm.size())));
    for (uint32_t i : vdm)
        put(args, i);

    auto v = args.str();

    if (inst.command(no, 'VDMs', args.str()))
        throw failure("Failed to send VDM\n");

    int i;
    for (i = 0; i < 16; i++) {
        rs = inst.readRegister(no, 0x4d);
        if ((uint8_t)rs[0] != rxst)
            break;
    }
    if (i >= 16)
        throw failure("Did not get a reply to VDM\n");

    uint32_t vdmhdr;
    std::stringstream reply;
    reply.str(rs);
    get(reply, rxst);
    get(reply, vdmhdr);

    if (vdmhdr != (vdm[0] | 0x40)) {
        printf("VDM failed (reply: 0x%08x)\n", vdmhdr);
        throw failure("VDM failed");
    }
}

int DoSerial(HPMPluginInstance &inst, int no)
{
    printf("Putting target into serial mode... ");

    std::vector<uint32_t> serial{0x5ac8012, 0x1840306};
    DoVDM(inst, no, serial);

    printf("OK\n");

    printf("Putting local end into serial mode... ");

    std::stringstream args;
    put(args, (uint32_t)0x1840306);

    if (inst.command(no, 'DVEn', args.str())) {
        printf("Failed.\n");
        return 1;
    }
    printf("OK\n");

    return 0;
}

int DoDebugUSB(HPMPluginInstance &inst, int no)
{
    printf("Switching target into debug USB mode... ");

    std::vector<uint32_t> dfu{0x5ac8012, 0x1824606};
    DoVDM(inst, no, dfu);

    printf("OK\n");
    return 0;
}

int DoReboot(HPMPluginInstance &inst, int no)
{
    printf("Rebooting target into normal mode... ");

    std::vector<uint32_t> reboot{0x5ac8012, 0x105, 0x80000000};
    DoVDM(inst, no, reboot);

    printf("OK\n");
    return 0;
}

int WaitConnected(HPMPluginInstance &inst, int no)
{
    printf("Waiting for connection...");
    fflush(stdout);

    sleep(1);
    int i;
    for (i = 0; i < 30; i++) {
        printf(".");
        fflush(stdout);
        auto t = inst.readRegister(no, 0x3f);
        if (t[0] & 1)
            break;
        usleep(100000);
    }
    if (i >= 30) {
        printf(" Timed out\n");
        return 1;
    }
    printf(" Connected\n");
    sleep(1);

    return 0;
}

int DoDFU(HPMPluginInstance &inst, int no)
{
    printf("Rebooting target into DFU mode... ");

    std::vector<uint32_t> dfu{0x5ac8012, 0x106, 0x80010000};
    DoVDM(inst, no, dfu);

    printf("OK\n");
    return 0;
}

void PrintUsage(const char *program)
{
    printf("Usage: %s --rid RID <command> [argument]\n", program);
    printf("Options:\n");
    printf("  --rid RID - select the AppleHPM device with this RID (required)\n");
    printf("Commands:\n");
    printf("  serial - enter serial mode on both ends\n");
    printf("  debugusb - enter debugusb mode on the target\n");
    printf("  reboot - reboot the target\n");
    printf("  reboot serial - reboot the target and enter serial mode\n");
    printf("  reboot debugusb - reboot the target and enter debugusb mode\n");
    printf("  dfu - put the target into DFU mode\n");
    printf("  nop - do nothing\n");
}

int32_t ParseRid(const char *value)
{
    if (!value || !*value)
        throw failure("--rid requires a non-negative integer");

    errno = 0;
    char *end;
    long rid = strtol(value, &end, 0);
    if (errno == ERANGE || *end != '\0' || rid < 0 || rid > INT32_MAX)
        throw failure("Invalid --rid value (expected a non-negative 32-bit integer)");

    return static_cast<int32_t>(rid);
}

int main2(int argc, char **argv)
{
    int32_t rid = 0;
    bool ridSpecified = false;
    std::vector<std::string> positional;

    for (int i = 1; i < argc; i++) {
        std::string argument = argv[i];
        std::string value;
        if (argument == "--rid") {
            if (i + 1 >= argc)
                throw failure("--rid requires a value");
            value = argv[++i];
        } else if (argument.compare(0, 6, "--rid=") == 0) {
            value = argument.substr(6);
        } else if (argument.compare(0, 2, "--") == 0) {
            throw failure(("Unknown option: " + argument).c_str());
        } else {
            positional.push_back(argument);
            continue;
        }

        if (ridSpecified)
            throw failure("--rid may only be specified once");
        rid = ParseRid(value.c_str());
        ridSpecified = true;
    }

    if (positional.empty() || positional.size() > 2) {
        PrintUsage(argv[0]);
        return 1;
    }

    if (!ridSpecified)
        throw failure("--rid is required");

    if (geteuid() != 0)
        throw failure("Root privileges are required; run macvdmtool with sudo");

    uint32_t key = GetUnlockKey();

    auto inst = FindDevice(rid);
    int no = 0;

    auto t = inst->readRegister(no, 0x3f);
    std::string type = (t[0] & 1) ? ((t[0] & 2) == 0 ? "Source" : "Sink") : "None";
    printf("Connection: %s\n", type.c_str());

    if (!(t[0] & 1))
        throw failure("No connection detected");

    auto res = inst->readRegister(no, 0x03);
    res.erase(res.find('\0'));
    printf("Status: %s\n", res.c_str());

    if (res != "DBMa") {
        UnlockAce(*inst, no, key);
        printf("Entering DBMa mode... ");

        if (inst->command(no, 'DBMa', "\x01"))
            throw failure("Failed to enter DBMa mode");

        res = inst->readRegister(no, 0x03);
        res.erase(res.find('\0'));

        printf("Status: %s\n", res.c_str());
        if (res != "DBMa")
            throw failure("Failed to enter DBMa mode");
    }

    std::string cmd = positional[0];
    std::string arg = positional.size() == 2 ? positional[1] : "";

    if (cmd == "serial")
        return DoSerial(*inst, no);
    else if (cmd == "debugusb")
        return DoDebugUSB(*inst, no);
    else if (cmd == "reboot") {
        bool do_serial = arg == "serial";
        bool do_debugusb = arg == "debugusb";
        int reboot = DoReboot(*inst, no);
        if (reboot)
            return 1;
        if (do_serial || do_debugusb) {
            if (WaitConnected(*inst, no))
                return 1;
            if (do_serial)
                return DoSerial(*inst, no);
            else if (do_debugusb)
                return DoDebugUSB(*inst, no);
        }
        return 0;
    } else if (cmd == "dfu")
        return DoDFU(*inst, no);
    else if (cmd == "nop")
        return 0;

    printf("Unknown command\n");
    return 1;
}

int main(int argc, char **argv)
{
    // This makes sure we call the HPMPluginInstance destructor.
    try {
        return main2(argc, argv);
    } catch (failure e) {
        printf("%s\n", e.what());
        return -1;
    }
}
