#include "aw-device-list.h"

#ifdef AW_ENABLE_IOKIT
#include "platform/osx/aw-backend-iokit.h"
#endif
#ifdef AW_ENABLE_WIA
#include "platform/windows/aw-backend-wia.h"
#endif
#ifdef AW_ENABLE_LIBUSBK
#include "platform/windows/aw-backend-libusbk.h"
#endif
#ifdef AW_ENABLE_LIBUSB
#include "platform/libusb/aw-backend-libusb.h"
#endif
#ifdef AW_ENABLE_IP
#include "platform/ip/aw-backend-ip.h"
#endif

static const AwBackendType sBackends[] = {
#ifdef AW_ENABLE_IOKIT
    AW_BACKEND_IOKIT,
#endif
#ifdef AW_ENABLE_WIA
    AW_BACKEND_WIA,
#endif
#ifdef AW_ENABLE_LIBUSBK
    AW_BACKEND_LIBUSBK,
#endif
#ifdef AW_ENABLE_LIBUSB
    AW_BACKEND_LIBUSB,
#endif
#ifdef AW_ENABLE_IP
    AW_BACKEND_IP
#endif
};

b32 AwHasFeature(u32 flags) {
    u32 available = 0;
    for (size_t i = 0; i < MStaticArraySize(sBackends); ++i) {
        available |= 1u << sBackends[i];
    }
#if defined(AW_ENABLE_IP) && defined(AW_ENABLE_SSH)
    available |= AW_FEATURE_SSH;
#endif
    return flags != 0 && (available & flags) == flags;
}

static void CopyDeviceInfo(AwDeviceList* self, const AwDeviceInfo* src, AwDeviceInfo* dest) {
    *dest = *src;
    dest->manufacturer = MStrMakeCopyLen(self->allocator, src->manufacturer.str, src->manufacturer.size);
    dest->product = MStrMakeCopyLen(self->allocator, src->product.str, src->product.size);
    dest->serial = MStrMakeCopyLen(self->allocator, src->serial.str, src->serial.size);
    dest->usbSerial = MStrMakeCopyLen(self->allocator, src->usbSerial.str, src->usbSerial.size);
    dest->ipAddress = MStrMakeCopyLen(self->allocator, src->ipAddress.str, src->ipAddress.size);
    dest->macAddress = MStrMakeCopyLen(self->allocator, src->macAddress.str, src->macAddress.size);
    dest->locator = MStrMakeCopyLen(self->allocator, src->locator.str, src->locator.size);
}

static void FreeDeviceInfo(AwDeviceList* self, AwDeviceInfo* deviceInfo) {
    MStrFree(self->allocator, deviceInfo->manufacturer);
    MStrFree(self->allocator, deviceInfo->product);
    MStrFree(self->allocator, deviceInfo->serial);
    MStrFree(self->allocator, deviceInfo->usbSerial);
    MStrFree(self->allocator, deviceInfo->ipAddress);
    MStrFree(self->allocator, deviceInfo->macAddress);
    MStrFree(self->allocator, deviceInfo->locator);
}

static AwBackend* AddBackendSlot(AwDeviceList* self, AwBackendType backendType) {
    AwBackend* backend = MArrayAddPtrZ(self->allocator, self->backends);
    backend->type = backendType;
    backend->logger = self->logger;
    backend->allocator = self->allocator;
    backend->config = self->backendConfig;
    return backend;
}

b32 AwDeviceList_Open(AwDeviceList* self, MAllocator* allocator) {
    self->allocator = allocator;

    b32 backendsOpened = FALSE;
    if (self->logger.logFunc == NULL) {
        self->logger.logFunc = AwLog_LogDefault;
    }

    AW_TRACE("AwDeviceList_Open");

    for (int i = 0; i < MStaticArraySize(sBackends); ++i) {
        AwBackendType backendType = sBackends[i];
        switch (backendType) {
            case AW_BACKEND_LIBUSBK: {
#ifdef AW_ENABLE_LIBUSBK
                AwBackend *backend = AddBackendSlot(self, backendType);
                AwResult result = AwUsbkDeviceList_OpenBackend(backend, self->timeoutMilliseconds);
                if (result.code == AW_RESULT_OK) {
                    backendsOpened = TRUE;
                } else {
                    (void)MArrayPop(self->backends);
                }
                break;
#endif
            }
            case AW_BACKEND_LIBUSB: {
#ifdef AW_ENABLE_LIBUSB
                AwBackend *backend = AddBackendSlot(self, backendType);
                AwResult result = AwLibusbDeviceList_OpenBackend(backend, self->timeoutMilliseconds);
                if (result.code == AW_RESULT_OK) {
                    backendsOpened = TRUE;
                } else {
                    (void)MArrayPop(self->backends);
                }
#endif
                break;
            }
            case AW_BACKEND_WIA: {
#ifdef AW_ENABLE_WIA
                AwBackend *backend = AddBackendSlot(self, backendType);
                AwResult result = AwWiaDeviceList_OpenBackend(backend);
                if (result.code == AW_RESULT_OK) {
                    backendsOpened = TRUE;
                } else {
                    (void)MArrayPop(self->backends);
                }
#endif
                break;
            }
            case AW_BACKEND_IOKIT: {
#ifdef AW_ENABLE_IOKIT
                AwBackend *backend = AddBackendSlot(self, backendType);
                AwResult result = AwIokitDeviceList_OpenBackend(backend, self->timeoutMilliseconds);
                if (result.code == AW_RESULT_OK) {
                    backendsOpened = TRUE;
                } else {
                    (void)MArrayPop(self->backends);
                }
#endif
                break;
            }
            case AW_BACKEND_IP: {
#ifdef AW_ENABLE_IP
                AwBackend *backend = AddBackendSlot(self, backendType);
                AwResult result = AwIpDeviceList_OpenBackend(backend, self->timeoutMilliseconds);
                if (result.code == AW_RESULT_OK) {
                    backendsOpened = TRUE;
                } else {
                    (void)MArrayPop(self->backends);
                }
#endif
                break;
            }
        }
    }
    return backendsOpened;
}

AwBackend* AwDeviceList_GetBackend(AwDeviceList* self, AwBackendType backendType) {
    MArrayEachPtr(self->backends, backend) {
        if (backend.p->type == backendType) {
            return backend.p;
        }
    }
    return NULL;
}

void AwDeviceList_ReleaseList(AwDeviceList* self, b32 free) {
    AW_TRACE("AwDeviceList_ReleaseList");
    MArrayEachPtr(self->devices, it) {
        FreeDeviceInfo(self, it.p);
    }
    if (free) {
        MArrayFree(self->allocator, self->devices);
    } else {
        MArrayClear(self->devices);
    }

    MArrayEachPtr(self->backends, backend) {
        backend.p->releaseList(backend.p);
    }
}

b32 AwDeviceList_Close(AwDeviceList* self) {
    AW_TRACE("AwDeviceList_Close");
    while (MArraySize(self->openDevices) > 0) {
        AwDevice* device = MArrayLast(self->openDevices);
        AwDeviceList_CloseDevice(self, device);
    }
    AwDeviceList_ReleaseList(self, TRUE);
    MArrayEachPtr(self->backends, backend) {
        backend.p->close(backend.p);
    }
    MArrayFree(self->allocator, self->backends);
    MArrayFree(self->allocator, self->openDevices);
    return TRUE;
}

static void LogDevice(AwDeviceList* self, const AwDeviceInfo* info, b32 opening) {
    b32 hasSerial = !MStrIsEmpty(info->serial);
    b32 hasMac = !MStrIsEmpty(info->macAddress);
    AW_INFO_F("%s %.*s %s%.*s%s%.*s%s",
        opening ? "Opening device" : "Found device:",
        (int)info->manufacturer.size, info->manufacturer.str ? info->manufacturer.str : "",
        hasSerial ? " Serial: " : "", (int)info->serial.size, hasSerial ? info->serial.str : "",
        hasMac ? " MAC: " : "", (int)info->macAddress.size, hasMac ? info->macAddress.str : "",
        opening ? "..." : "");
}

static void LogFoundDevices(AwDeviceList* self, size_t first) {
    for (size_t i = first; i < MArraySize(self->devices); ++i) {
        LogDevice(self, &self->devices.data[i], FALSE);
    }
}

b32 AwDeviceList_RefreshList(AwDeviceList* self) {
    AW_TRACE("AwDeviceList_RefreshList");
    AwDeviceList_ReleaseList(self, FALSE);
    AW_INFO("Refreshing device list...");
    MArrayEachPtr(self->backends, backend) {
        AW_INFO_F("Checking backend '%s'...", AwBackend_GetTypeAsStr(backend.p->type));
        size_t first = MArraySize(self->devices);
        backend.p->refreshList(backend.p, &self->devices);
        LogFoundDevices(self, first);
    }
    return TRUE;
}

size_t AwDeviceList_NumDevices(AwDeviceList* self) {
    return MArraySize(self->devices);
}

b32 AwDeviceList_NeedsRefresh(AwDeviceList* self) {
    AW_TRACE("AwDeviceList_NeedsRefresh");
    MArrayEachPtr(self->backends, backend) {
        if (backend.p->needsRefresh && backend.p->needsRefresh(backend.p)) {
            return TRUE;
        }
    }
    return FALSE;
}

b32 AwDeviceList_PollUpdates(AwDeviceList* self) {
    AW_TRACE("AwDeviceList_PollUpdates");
    b32 ret = FALSE;
    MArrayEachPtr(self->backends, backend) {
        if (backend.p->isRefreshingList && backend.p->pollListUpdates) {
            if (backend.p->isRefreshingList(backend.p)) {
                AW_TRACE_F("PollListUpdates for backend '%s'...", AwBackend_GetTypeAsStr(backend.p->type));
                size_t first = MArraySize(self->devices);
                if (backend.p->pollListUpdates(backend.p, &self->devices)) {
                    ret = TRUE;
                }
                LogFoundDevices(self, first);
            }
        }
    }
    return ret;
}

b32 AwDeviceList_IsRefreshingList(AwDeviceList* self) {
    AW_TRACE("AwDeviceList_IsRefreshingList");
    MArrayEachPtr(self->backends, backend) {
        if (backend.p->isRefreshingList && backend.p->isRefreshingList(backend.p)) {
            return TRUE;
        }
    }
    return FALSE;
}

AwResult AwDeviceList_OpenDeviceWithParams(AwDeviceList* self, AwDeviceInfo* deviceInfo,
                                           void* backendParams, AwDevice** deviceOut) {
    AW_TRACE("AwDeviceList_OpenDevice");
    LogDevice(self, deviceInfo, TRUE);

    AwBackend* backend = AwDeviceList_GetBackend(self, deviceInfo->backendType);
    if (backend == NULL) {
        return (AwResult){ .code = AW_RESULT_BACKEND_NOT_FOUND };
    }

    AwDevice* device = MMallocZ(self->allocator, sizeof(AwDevice));
    MArrayAdd(self->allocator, self->openDevices, device);
    device->backendType = deviceInfo->backendType;
    AwResult r = backend->openDevice(backend, deviceInfo, backendParams, &device);
    if (r.code == AW_RESULT_OK) {
        CopyDeviceInfo(self, deviceInfo, &device->deviceInfo);
        *deviceOut = device;
    } else {
        (void)MArrayPop(self->openDevices);
        MFree(self->allocator, device, sizeof(AwDevice));
    }
    return r;
}

AwResult AwDeviceList_OpenDevice(AwDeviceList* self, AwDeviceInfo* deviceInfo, AwDevice** deviceOut) {
    return AwDeviceList_OpenDeviceWithParams(self, deviceInfo, NULL, deviceOut);
}

AwResult AwDeviceList_CloseDevice(AwDeviceList* self, AwDevice* device) {
    AW_TRACE_F("AwDeviceList_CloseDevice: %p", device->device);

    size_t deviceIndex = MArraySize(self->openDevices);
    MArrayEachPtr(self->openDevices, it) {
        if (*it.p == device) {
            deviceIndex = it.i;
            break;
        }
    }

    // Tell the backend to close the device
    AwBackend* backend = AwDeviceList_GetBackend(self, device->backendType);
    AwResult result;
    if (backend == NULL || backend->closeDevice == NULL) {
        result = (AwResult){ .code = AW_RESULT_BACKEND_NOT_FOUND };
    } else {
        result = backend->closeDevice(backend, device);
    }

    if (deviceIndex < MArraySize(self->openDevices)) {
        MArrayRemoveIndex(self->openDevices, deviceIndex);
        FreeDeviceInfo(self, &device->deviceInfo);
        MFree(self->allocator, device, sizeof(AwDevice));
    }
    return result;
}
