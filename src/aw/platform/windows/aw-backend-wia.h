#pragma once

#include "mlib/mlib.h"

#include "aw/aw-const.h"
#include "aw/aw-backend.h"

#include "Wia.h"
struct IWiaItemExtras;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void* deviceId;
} AwWiaDeviceInfo;

typedef struct {
    AwDeviceTransport transport;
    IWiaItemExtras* device;
    void* deviceId;
    b32 disconnected;
    AwLog logger;
    DWORD ownerThread;
    b32 ownerIsMta;
    DWORD controlThread;
} AwWiaDevice;

typedef struct {
    IWiaDevMgr* deviceMgr;
    MArray(AwWiaDeviceInfo) deviceList;
    MArray(IUnknown*) eventListeners;
    b32 deviceListUpToDate;
    MArray(AwWiaDevice*) openDevices;
    SRWLOCK openDevicesLock;
    b32 closing;
    MAllocator* allocator;
    DWORD ownerThread;
    b32 comInitialized;
    AwLog logger;
} AwWiaDeviceList;

// Internal control lifecycle. A worker may share the device only within the MTA.
AwResult AwWiaDevice_InitControl(AwWiaDevice* device);
b32 AwWiaDevice_IsControlThread(AwWiaDevice* device);
void AwWiaDevice_CleanupControl(AwWiaDevice* device);

AwResult AW_EXPORT AwWiaDeviceList_OpenBackend(AwBackend* backend);

AW_EXPORT AwResult AwWiaDeviceList_Open(AwWiaDeviceList* self);
AW_EXPORT AwResult AwWiaDeviceList_Close(AwWiaDeviceList* self);
AW_EXPORT AwResult AwWiaDeviceList_Reset(AwWiaDeviceList* self, AwWiaDevice* device);
AW_EXPORT AwResult AwWiaDeviceList_RefreshList(AwWiaDeviceList* self, AwDeviceInfoArray* devices);
AW_EXPORT AwResult AwWiaDeviceList_ReleaseList(AwWiaDeviceList* self);
AW_EXPORT AwResult AwWiaDeviceList_OpenDevice(AwWiaDeviceList* self, AwDeviceInfo* deviceId, AwDevice** deviceOut);
AW_EXPORT AwResult AwWiaDeviceList_CloseDevice(AwWiaDeviceList* self, AwDevice* device);

// Errors can occur in the WIA Service restart it
AW_EXPORT void PTPWiaServiceRestart();

#ifdef __cplusplus
} // extern "C"
#endif
