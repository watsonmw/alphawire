#include "aw/aw-backend.h"
#include <stdio.h>

void AwDeviceInfo_InitUsbSerial(AwDeviceInfo* info, MAllocator* allocator, MStr usbSerial) {
    info->usbSerial = usbSerial;
    if (usbSerial.size >= 6) {
        const char* end = MStrEnd(usbSerial);
        const char* start = end - 6;
        i32 number;
        MParseResult parsed = MParseI32Hex(start, end, &number);
        if (!MCharIsWhitespace(*start) && parsed.result == MParse_SUCCESS && parsed.end == end) {
            char decimal[9]; // 0xFFFFFF = 16777215
            snprintf(decimal, sizeof(decimal), "%d", (int)number);
            info->serial = MStrMakeCopyCStr(allocator, decimal);
            return;
        }
    }
    info->serial = MStrMakeCopyLen(allocator, usbSerial.str, usbSerial.size);
}

const char* AwBackend_GetTypeAsStr(AwBackendType type) {
    switch (type) {
        case AW_BACKEND_WIA:
            return "WIA";
        case AW_BACKEND_LIBUSBK:
            return "libusbk";
        case AW_BACKEND_IOKIT:
            return "IOKit";
        case AW_BACKEND_LIBUSB:
            return "libusb";
        case AW_BACKEND_IP:
            return "ip";
    }
    MBreakpointf("AwBackend_GetTypeAsStr: Unknown AwBackendType %d", type);
    return "Unknown";
}
