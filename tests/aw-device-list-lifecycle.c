#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aw/aw-device-list.h"
#include "aw/platform/ip/aw-backend-ip.h"
#include "aw/aw-util.h"

#define TEST_DEVICE_COUNT 64

static size_t sSuccessfulOpens;
static size_t sClosedDevices;
static b32 sReleaseCalledAfterClose;
static size_t sRefreshCalls;
static AwDeviceInfo* sDiscoveryInfos;
static size_t sDiscoveryInfoCount;
static MAllocator* sAllocator;

static AwResult TestOpenDevice(AwBackend* backend, AwDeviceInfo* deviceInfo, void* backendParams, AwDevice** deviceOut) {
    if (backendParams != backend->self) {
        fprintf(stderr, "unexpected backend settings\n");
        return (AwResult){.code = AW_RESULT_PARAM_ERROR};
    }
    if (deviceInfo->backendId == UINT32_MAX) {
        return (AwResult){.code = AW_RESULT_TRANSPORT_ERROR};
    }

    (*deviceOut)->device = (void*)(uintptr_t)deviceInfo->backendId;
    sSuccessfulOpens++;
    return (AwResult){.code = AW_RESULT_OK};
}

static AwResult TestCloseDevice(AwBackend* backend, AwDevice* device) {
    (void)backend;
    char expectedSerial[32];
    int expectedSerialSize = snprintf(expectedSerial, sizeof(expectedSerial), "%zu", (uintptr_t)device->device);
    if (device->deviceInfo.serial.size != (u32)expectedSerialSize ||
        memcmp(device->deviceInfo.serial.str, expectedSerial, (size_t)expectedSerialSize) != 0) {
        fprintf(stderr, "closed the wrong generic device or lost copied metadata\n");
        return (AwResult){.code = AW_RESULT_TRANSPORT_ERROR};
    }
    sClosedDevices++;
    return (AwResult){.code = AW_RESULT_OK};
}

static AwResult TestReleaseList(AwBackend* backend) {
    (void)backend;
    sReleaseCalledAfterClose = sClosedDevices == sSuccessfulOpens;
    for (size_t i = 0; i < sDiscoveryInfoCount; ++i) {
        MStrFree(sAllocator, sDiscoveryInfos[i].serial);
        MStrFree(sAllocator, sDiscoveryInfos[i].macAddress);
        sDiscoveryInfos[i].serial = (MStr){0};
    }
    return (AwResult){.code = AW_RESULT_OK};
}

static AwResult TestRefreshList(AwBackend* backend, AwDeviceInfoArray* deviceList) {
    (void)backend;
    (void)deviceList;
    sRefreshCalls++;
    return (AwResult){.code = AW_RESULT_OK};
}

static AwResult TestCloseBackend(AwBackend* backend) {
    (void)backend;
    return (AwResult){.code = AW_RESULT_OK};
}

int main(void) {
    MAllocator allocator = {0};
    Aw_InitDefaultAllocator(&allocator);
    sAllocator = &allocator;

    AwDeviceList list = {0};
    list.allocator = &allocator;
    AwBackend* backend = MArrayAddPtrZ(&allocator, list.backends);
    backend->type = AW_BACKEND_IP;
    backend->openDevice = TestOpenDevice;
    backend->closeDevice = TestCloseDevice;
    backend->refreshList = TestRefreshList;
    backend->releaseList = TestReleaseList;
    backend->close = TestCloseBackend;

    AwDeviceInfo infos[TEST_DEVICE_COUNT] = {0};
    AwDevice* opened[TEST_DEVICE_COUNT] = {0};
    void* blockers[TEST_DEVICE_COUNT] = {0};
    sDiscoveryInfos = infos;
    sDiscoveryInfoCount = TEST_DEVICE_COUNT;

    AwDeviceInfo failedInfo = {.backendType = AW_BACKEND_IP, .backendId = UINT32_MAX};
    AwDevice* failedDevice = NULL;
    AwIpParams settings = {.sshPort = 2222};
    backend->self = &settings;
    if (AwIp_OpenDevice(&list, &failedInfo, &settings, &failedDevice).code != AW_RESULT_TRANSPORT_ERROR ||
        MArraySize(list.openDevices) != 0) {
        fprintf(stderr, "IP open did not propagate the backend failure cleanly\n");
        return 1;
    }
    backend->self = NULL;

    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        infos[i].backendType = AW_BACKEND_IP;
        infos[i].backendId = (u32)(i + 1);
        char serial[32];
        snprintf(serial, sizeof(serial), "%zu", i + 1);
        infos[i].serial = MStrMakeCopyCStr(&allocator, serial);
        infos[i].macAddress = MStrMakeCopyCStr(&allocator, "012345abcdef");
        if (AwDeviceList_OpenDevice(&list, &infos[i], &opened[i]).code != AW_RESULT_OK) {
            fprintf(stderr, "device %zu failed to open\n", i);
            return 1;
        }
        blockers[i] = MMallocZ(&allocator, 4096);
    }

    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        if (list.openDevices.data[i] != opened[i]) {
            fprintf(stderr, "device %zu moved when the open-device array grew\n", i);
            return 1;
        }
    }

    if (!AwDeviceList_RefreshList(&list) || sRefreshCalls != 1 || sClosedDevices != 0) {
        fprintf(stderr, "refresh closed an open device or failed to refresh discovery\n");
        return 1;
    }
    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        if (opened[i]->deviceInfo.serial.str == NULL || opened[i]->deviceInfo.serial.size == 0 ||
            !MStrViewEqIgnoreCaseC(MStrViewFromStr(opened[i]->deviceInfo.macAddress), "012345abcdef")) {
            fprintf(stderr, "open device metadata did not survive refresh\n");
            return 1;
        }
    }

    if (AwDeviceList_CloseDevice(&list, opened[0]).code != AW_RESULT_OK ||
        AwDeviceList_CloseDevice(&list, opened[TEST_DEVICE_COUNT - 1]).code != AW_RESULT_OK) {
        fprintf(stderr, "explicit close failed\n");
        return 1;
    }

    if (!AwDeviceList_Close(&list)) {
        fprintf(stderr, "device-list close failed\n");
        return 1;
    }

    if (!sReleaseCalledAfterClose || sClosedDevices != sSuccessfulOpens) {
        fprintf(stderr, "device list released before all open devices were closed\n");
        return 1;
    }

    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        MFree(&allocator, blockers[i], 4096);
    }

    backend = MArrayAddPtrZ(&allocator, list.backends);
    backend->type = AW_BACKEND_IP;
    backend->openDevice = TestOpenDevice;
    backend->closeDevice = TestCloseDevice;
    backend->refreshList = TestRefreshList;
    backend->releaseList = TestReleaseList;
    backend->close = TestCloseBackend;

    AwDeviceInfo reopenedInfo = {
        .backendType = AW_BACKEND_IP,
        .backendId = (u32)(TEST_DEVICE_COUNT + 1),
        .serial = MStrMakeCopyCStr(&allocator, "65")
    };
    AwDevice* reopenedDevice = NULL;
    if (AwDeviceList_OpenDevice(&list, &reopenedInfo, &reopenedDevice).code != AW_RESULT_OK) {
        fprintf(stderr, "device list could not be reused after close\n");
        return 1;
    }
    MStrFree(&allocator, reopenedInfo.serial);
    if (AwDeviceList_CloseDevice(&list, reopenedDevice).code != AW_RESULT_OK || !AwDeviceList_Close(&list)) {
        fprintf(stderr, "device list could not be reused after close\n");
        return 1;
    }

    if (!sReleaseCalledAfterClose || sClosedDevices != sSuccessfulOpens) {
        fprintf(stderr, "reopened device was not closed before list release\n");
        return 1;
    }
    return 0;
}
