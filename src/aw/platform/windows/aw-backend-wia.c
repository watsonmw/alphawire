#include "aw-backend-wia.h"

#include <windows.h>
#include <Wia.h>
#include <stdio.h>

#include "win-utils.h"

#include "aw/platform/usb-const.h"

// MinGW headers are missing this id - we need it to lookup usb vendor and product id
#ifndef WIA_DIP_PNP_ID
#define WIA_DIP_PNP_ID 0x00000011
#endif

typedef MSTRUCTPACKED(struct sWiaPtpRequest {
    u16 OpCode;
    u32 SessionId;
    u32 TransactionId;
    u32 Params[PTP_MAX_PARAMS];
    u32 NumParams;
    u32 NextPhase;
    u8 VendorWriteData[];
}) WiaPtpRequest;

typedef MSTRUCTPACKED(struct sWiaPtpResponse {
    u16 ResponseCode;
    u32 SessionId;
    u32 TransactionId;
    u32 Params[PTP_MAX_PARAMS];
    u8 VendorReadData[];
}) WiaPtpResponse;

#define ESCAPE_PTP_ADD_REM_PARM1  0x0000
#define ESCAPE_PTP_ADD_REM_PARM2  0x0001
#define ESCAPE_PTP_ADD_REM_PARM3  0x0002
#define ESCAPE_PTP_ADD_REM_PARM4  0x0003
#define ESCAPE_PTP_ADD_REM_PARM5  0x0004
#define ESCAPE_PTP_ADD_OBJ_CMD    0x0010
#define ESCAPE_PTP_REM_OBJ_CMD    0x0020
#define ESCAPE_PTP_ADD_OBJ_RESP   0x0040
#define ESCAPE_PTP_REM_OBJ_RESP   0x0080
#define ESCAPE_PTP_VENDOR_COMMAND 0x0100
#define ESCAPE_PTP_CLEAR_STALLS   0x0200

static void PrintComPropertyValue(MAllocator* allocator, PROPVARIANT* pValue) {
    MStr utf8Str;
    switch (pValue->vt) {
        case VT_BSTR:
            utf8Str = WinUtils_BSTRToUTF8(allocator, pValue->bstrVal);
            if (utf8Str.str) {
                MLogf("String: %.*s\n", utf8Str.size, utf8Str.str);
                MStrFree(allocator, utf8Str);
            }
            break;
        case VT_I4:
            MLogf("Integer: %ld", pValue->lVal);
            break;
        case VT_UI4:
            MLogf("Unsigned: %lu", pValue->ulVal);
            break;
    }
}

typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IWiaEventCallback* This, REFIID riid, void** ppvObject);
    ULONG (STDMETHODCALLTYPE *AddRef)(IWiaEventCallback* This);
    ULONG (STDMETHODCALLTYPE *Release)(IWiaEventCallback* This);
    HRESULT (STDMETHODCALLTYPE *ImageEventCallback)(IWiaEventCallback* This, const GUID* pEventGuid,
                                                    BSTR bstrEventDescription, BSTR bstrDeviceID,
                                                    BSTR bstrDeviceDescription, DWORD dwDeviceType,
                                                    BSTR bstrFullItemName, ULONG* pulEventType, ULONG ulReserved);
} WiaEventCallbackVtbl;

typedef struct {
    const WiaEventCallbackVtbl* lpVtbl;
    LONG refCount;
    AwWiaDeviceList* deviceList;
} WiaEventCallback;

static ULONG STDMETHODCALLTYPE WiaEventCallback_AddRef(IWiaEventCallback* This) {
    WiaEventCallback* self = (WiaEventCallback*)This;
    return InterlockedIncrement(&self->refCount);
}

static HRESULT STDMETHODCALLTYPE WiaEventCallback_QueryInterface(IWiaEventCallback* This, REFIID riid,
                                                                 void** ppvObject) {
    WiaEventCallback* self = (WiaEventCallback*)This;

    if (!ppvObject) {
        return E_INVALIDARG;
    }

    *ppvObject = NULL;

    if (IsEqualIID(riid, &IID_IUnknown) ||
        IsEqualIID(riid, &IID_IWiaEventCallback)) {
        *ppvObject = self;
        WiaEventCallback_AddRef(This);
        return S_OK;
    }

    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE WiaEventCallback_Release(IWiaEventCallback* This) {
    WiaEventCallback* self = (WiaEventCallback*)This;
    LONG count = InterlockedDecrement(&self->refCount);

    if (count == 0) {
        MFree(self->deviceList->allocator, self, sizeof(WiaEventCallback));
    }

    return count;
}

// WIA Event callback function - called from a WIA thread - not the main thread
static HRESULT STDMETHODCALLTYPE WiaEventCallback_ImageEventCallback(IWiaEventCallback* This,
                                                                     const GUID* pEventGuid,
                                                                     BSTR bstrEventDescription,
                                                                     BSTR bstrDeviceID,
                                                                     BSTR bstrDeviceDescription,
                                                                     DWORD dwDeviceType,
                                                                     BSTR bstrFullItemName,
                                                                     ULONG* pulEventType,
                                                                     ULONG ulReserved) {

    if (IsEqualGUID(pEventGuid, &WIA_EVENT_DEVICE_CONNECTED)) {
        WiaEventCallback* self = (WiaEventCallback*)This;
        AcquireSRWLockExclusive(&self->deviceList->openDevicesLock);
        if (!self->deviceList->closing) {
            self->deviceList->deviceListUpToDate = FALSE;
            AW_LOG_INFO(&self->deviceList->logger, "Device connected (WIA)");
        }
        ReleaseSRWLockExclusive(&self->deviceList->openDevicesLock);
    } else if (IsEqualGUID(pEventGuid, &WIA_EVENT_DEVICE_DISCONNECTED)) {
        WiaEventCallback* self = (WiaEventCallback*)This;
        AcquireSRWLockExclusive(&self->deviceList->openDevicesLock);
        if (!self->deviceList->closing) {
            MArrayEachPtr(self->deviceList->openDevices, it) {
                AwWiaDevice* device = *it.p;
                HRESULT hr = VarBstrCmp(bstrDeviceID, device->deviceId, LOCALE_USER_DEFAULT, 0);
                if (hr == VARCMP_EQ) {
                    device->disconnected = TRUE;
                }
            }
            self->deviceList->deviceListUpToDate = FALSE;
            AW_LOG_INFO(&self->deviceList->logger, "Device disconnected (WIA)");
        }
        ReleaseSRWLockExclusive(&self->deviceList->openDevicesLock);
    }

    return S_OK;
}

static const WiaEventCallbackVtbl WiaEventCallback_Vtbl = {
    WiaEventCallback_QueryInterface,
    WiaEventCallback_AddRef,
    WiaEventCallback_Release,
    WiaEventCallback_ImageEventCallback
};

// Helper function to create the event callback object
static HRESULT CreateEventCallback(AwWiaDeviceList* self, IWiaEventCallback** ppCallback) {
    WiaEventCallback* callback;

    if (!ppCallback) {
        return E_INVALIDARG;
    }

    *ppCallback = NULL;

    callback = (WiaEventCallback*)MMalloc(self->allocator, sizeof(WiaEventCallback));
    if (!callback) {
        return E_OUTOFMEMORY;
    }

    // Initialize the callback object
    callback->lpVtbl = &WiaEventCallback_Vtbl;
    callback->refCount = 1;
    callback->deviceList = self;

    *ppCallback = (IWiaEventCallback*)callback;
    return S_OK;
}

static HRESULT RegisterForDeviceConnectDisconnectEvents(AwWiaDeviceList* self) {
    HRESULT hr = S_OK;
    IWiaEventCallback* pCallback = NULL;

    // Create event callback object
    // Note: You'll need to implement IWiaEventCallback interface
    hr = CreateEventCallback(self, &pCallback);
    if (FAILED(hr)) {
        goto cleanup;
    }

    IUnknown *pEventObject1;
    hr = self->deviceMgr->lpVtbl->RegisterEventCallbackInterface(self->deviceMgr, 0, NULL,
                                                                 &WIA_EVENT_DEVICE_CONNECTED, pCallback,
                                                                 &pEventObject1);
    if (FAILED(hr)) {
        goto cleanup;
    }

    IUnknown *pEventObject2;
    hr = self->deviceMgr->lpVtbl->RegisterEventCallbackInterface(self->deviceMgr, 0, NULL,
                                                                 &WIA_EVENT_DEVICE_DISCONNECTED, pCallback,
                                                                 &pEventObject2);
    if (FAILED(hr)) {
        pEventObject1->lpVtbl->Release(pEventObject1);
    } else {
        MArrayAdd(self->allocator, self->eventListeners, pEventObject1);
        MArrayAdd(self->allocator, self->eventListeners, pEventObject2);
    }

cleanup:
    if (pCallback) {
        pCallback->lpVtbl->Release(pCallback);
    }
    return hr;
}

AwResult AwWiaDeviceList_Open(AwWiaDeviceList* self) {
    HRESULT hr = 0;
    InitializeSRWLock(&self->openDevicesLock);

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        if (hr == RPC_E_CHANGED_MODE) {
            // The caller owns this thread's existing apartment.
            self->comInitialized = FALSE;
        } else {
            AW_ERROR_F("Failed to initialize COM: %08x", hr);
            return (AwResult){.code = AW_RESULT_TRANSPORT_ERROR};
        }
    } else {
        // hr is S_OK or S_FALSE, meaning we successfully incremented the COM ref count.
        self->comInitialized = TRUE;
    }

    self->ownerThread = GetCurrentThreadId();

    // Create WIA Device Manager instance
    hr = CoCreateInstance(&CLSID_WiaDevMgr, NULL, CLSCTX_LOCAL_SERVER,&IID_IWiaDevMgr,
        (void**)&self->deviceMgr);

    if (SUCCEEDED(hr) && self->deviceMgr) {
        RegisterForDeviceConnectDisconnectEvents(self);
        return (AwResult){.code = AW_RESULT_OK};
    } else {
        AW_ERROR_F("Failed to create WIA Device Manager: %08x", hr);
        if (self->comInitialized) {
            CoUninitialize();
            self->comInitialized = FALSE;
        }
        return (AwResult){.code = AW_RESULT_TRANSPORT_ERROR};
    }
}

AwResult AwWiaDeviceList_ReleaseList(AwWiaDeviceList* self) {
    MArrayEachPtr(self->deviceList, it) {
        SysFreeString(it.p->deviceId);
    }
    MArrayFree(self->allocator, self->deviceList);
    return (AwResult){.code=AW_RESULT_OK};
}

static AwResult AwWiaDeviceList_CloseDeviceLocked(AwWiaDeviceList* self, AwDevice* device) {
    AwWiaDevice* deviceWia = device->device;
    if (deviceWia == NULL) {
        return (AwResult){.code=AW_RESULT_OK};
    }

    if (deviceWia->device) {
        deviceWia->device->lpVtbl->Release(deviceWia->device);
        deviceWia->device = NULL;
    }
    if (deviceWia->deviceId) {
        SysFreeString((BSTR)deviceWia->deviceId);
        deviceWia->deviceId = NULL;
    }

    MArrayEachPtr(self->openDevices, it) {
        if (*it.p == deviceWia) {
            MArrayRemoveIndex(self->openDevices, it.i);
            break;
        }
    }

    MFree(self->allocator, deviceWia, sizeof(AwWiaDevice));
    device->device = NULL;
    return (AwResult){.code=AW_RESULT_OK};
}

AwResult AwWiaDeviceList_Close(AwWiaDeviceList* self) {
    MArrayEachPtr(self->eventListeners, it) {
        IUnknown* eventObject = *it.p;
        eventObject->lpVtbl->Release(eventObject);
    }
    MArrayFree(self->allocator, self->eventListeners);
    self->eventListeners.data = NULL;

    AcquireSRWLockExclusive(&self->openDevicesLock);
    self->closing = TRUE;
    while (MArraySize(self->openDevices) > 0) {
        AwDevice device = {0};
        device.device = MArrayLast(self->openDevices);
        AwWiaDeviceList_CloseDeviceLocked(self, &device);
    }
    ReleaseSRWLockExclusive(&self->openDevicesLock);

    AwResult r = AwWiaDeviceList_ReleaseList(self);
    if (self->deviceMgr) {
        self->deviceMgr->lpVtbl->Release(self->deviceMgr);
        self->deviceMgr = NULL;
    }

    MArrayFree(self->allocator, self->openDevices);

    if (self->comInitialized) {
        CoUninitialize();
        self->comInitialized = FALSE;
    }

    return r;
}

b32 AwWiaDeviceList_NeedsRefresh(AwWiaDeviceList* self) {
    AcquireSRWLockShared(&self->openDevicesLock);
    b32 needsRefresh = self->deviceListUpToDate == FALSE;
    ReleaseSRWLockShared(&self->openDevicesLock);
    return needsRefresh;
}

AwResult AwWiaDeviceList_RefreshList(AwWiaDeviceList* self, AwDeviceInfoArray* deviceList) {
    AwWiaDeviceList_ReleaseList(self);

    IEnumWIA_DEV_INFO* pEnum = NULL;
    HRESULT hr = self->deviceMgr->lpVtbl->EnumDeviceInfo(self->deviceMgr, WIA_DEVINFO_ENUM_LOCAL, &pEnum);
    if (FAILED(hr)) {
        goto cleanup;
    }

    ULONG countElements = 0;
    hr = pEnum->lpVtbl->GetCount(pEnum, &countElements);

#define PROP_NUM 4
    PROPSPEC propSpec[PROP_NUM];
    propSpec[0].ulKind = PRSPEC_PROPID;
    propSpec[0].propid = WIA_DIP_DEV_ID;
    propSpec[1].ulKind = PRSPEC_PROPID;
    propSpec[1].propid = WIA_DIP_VEND_DESC;
    propSpec[2].ulKind = PRSPEC_PROPID;
    propSpec[2].propid = WIA_DIP_DEV_NAME;
    propSpec[3].ulKind = PRSPEC_PROPID;
    propSpec[3].propid = WIA_DIP_PNP_ID;

    MArrayInit(self->allocator, self->deviceList, countElements);
    for (ULONG i = 0; i < countElements; i++) {
        ULONG countFetched = 0;
        IWiaPropertyStorage* pWiaPropertyStorage = NULL;
        hr = pEnum->lpVtbl->Next(pEnum, 1, &pWiaPropertyStorage, &countFetched);
        if (FAILED(hr) || countFetched == 0) {
            break;
        }

        PROPVARIANT propVar[PROP_NUM] = {0};
        hr = pWiaPropertyStorage->lpVtbl->ReadMultiple(pWiaPropertyStorage, PROP_NUM, propSpec, propVar);
        if (FAILED(hr) || propVar[0].vt != VT_BSTR || !propVar[0].bstrVal) {
            goto next;
        }

        u16 vid = 0, pid = 0;
        if (propVar[3].vt == VT_BSTR) {
            MStr pnpId = WinUtils_BSTRToUTF8(self->allocator, propVar[3].bstrVal);
            if (pnpId.str) {
                for (u32 j = 0; j < pnpId.size; ++j) {
                    pnpId.str[j] = MCharToLowerAscii(pnpId.str[j]);
                }
                // Parse \\?\usb#vid_054c&pid_0e0c#d085e0154e26#{6bdd1fc6-810f-11d0-bec7-08002be2092f}
                sscanf_s(pnpId.str, "\\\\?\\usb#vid_%04hx&pid_%04hx", &vid, &pid);
                MStrFree(self->allocator, pnpId);
            }
        }

        // WIA also enumerates unrelated imaging devices such as scanners.
        MStr manufacturer = {0};
        if (propVar[1].vt == VT_BSTR) {
            manufacturer = WinUtils_BSTRToUTF8(self->allocator, propVar[1].bstrVal);
        }
        if (vid != USB_SONY_VID && MStrViewFindIgnoreCaseC(MStrViewFromStr(manufacturer), "sony") < 0) {
            MStrFree(self->allocator, manufacturer);
            goto next;
        }

        AwWiaDeviceInfo* wiaDeviceInfo = MArrayAddPtrZ(self->allocator, self->deviceList);
        AwDeviceInfo* deviceInfo = MArrayAddPtrZ(self->allocator, *deviceList);
        wiaDeviceInfo->deviceId = SysAllocString(propVar[0].bstrVal);
        deviceInfo->manufacturer = manufacturer;
        if (propVar[2].vt == VT_BSTR) {
            deviceInfo->product = WinUtils_BSTRToUTF8(self->allocator, propVar[2].bstrVal);
        }
        deviceInfo->locator = WinUtils_BSTRToUTF8(self->allocator, propVar[0].bstrVal);
        deviceInfo->usbVID = vid;
        deviceInfo->usbPID = pid;
        deviceInfo->backendType = AW_BACKEND_WIA;
        deviceInfo->backendId = (u32)(self->deviceList.size - 1);
        AW_INFO_F("Found device: %.*s (%.*s)", deviceInfo->product.size, deviceInfo->product.str,
            deviceInfo->manufacturer.size, deviceInfo->manufacturer.str);

next:
        for (int j = 0; j < PROP_NUM; j++) {
            PropVariantClear(propVar + j);
        }
#undef PROP_NUM
        if (pWiaPropertyStorage) {
            pWiaPropertyStorage->lpVtbl->Release(pWiaPropertyStorage);
            pWiaPropertyStorage = NULL;
        }
    }
    AcquireSRWLockExclusive(&self->openDevicesLock);
    self->deviceListUpToDate = TRUE;
    ReleaseSRWLockExclusive(&self->openDevicesLock);

cleanup:
    if (pEnum) {
        pEnum->lpVtbl->Release(pEnum);
    }

    if (SUCCEEDED(hr)) {
        return (AwResult){.code=AW_RESULT_OK};
    } else {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
}

static void* AwWiaDevice_ReallocBuffers(AwDevice* self, AwBufferType type, void* dataMem, size_t dataOldSize, size_t dataNewSize) {
    size_t headerSize = 0;
    if (type == AW_BUFFER_IN) {
        headerSize = sizeof(WiaPtpRequest);
    } else if (type == AW_BUFFER_OUT) {
        headerSize = sizeof(WiaPtpResponse);
    }

    size_t dataSize = dataNewSize + headerSize;
    if (dataMem) {
        u8* mem = ((u8*)dataMem)-headerSize;
        CoTaskMemFree(mem); dataMem = NULL;
    }
    dataMem = CoTaskMemAlloc(dataSize);
    memset(dataMem, 0, dataSize);
    return ((u8*)dataMem) + headerSize;
}

static void AwWiaDevice_FreeBuffers(AwDevice* self, AwBufferType type, void* dataMem, size_t dataSize) {
    size_t headerSize = 0;
    if (type == AW_BUFFER_IN) {
        headerSize = sizeof(WiaPtpRequest);
    } else if (type == AW_BUFFER_OUT) {
        headerSize = sizeof(WiaPtpResponse);
    }

    if (dataMem) {
        u8* mem = ((u8*)dataMem)-headerSize;
        CoTaskMemFree(mem); dataMem = NULL;
    }
}

AwResult AwWiaDevice_InitControl(AwWiaDevice* device) {
    if (device->controlThread) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }

    // The device list already owns COM on its thread, including when the
    // caller supplied an STA. Only an MTA device can be shared with a worker.
    DWORD thread = GetCurrentThreadId();
    if (thread != device->ownerThread) {
        if (!device->ownerIsMta) {
            AW_LOG_ERROR(&device->logger, "WIA device opened in an STA must stay on its opening thread");
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }
        HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (FAILED(hr)) {
            AW_LOG_ERROR_F(&device->logger, "Cannot initialize WIA control thread as MTA: %08x", hr);
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }
    }
    device->controlThread = thread;
    return (AwResult){.code=AW_RESULT_OK};
}

b32 AwWiaDevice_IsControlThread(AwWiaDevice* device) {
    return GetCurrentThreadId() == device->controlThread;
}

void AwWiaDevice_CleanupControl(AwWiaDevice* device) {
    // Both S_OK and S_FALSE from the worker's CoInitializeEx need balancing.
    if (device->controlThread != device->ownerThread) {
        CoUninitialize();
    }
    device->controlThread = 0;
}

static AwResult AwWiaDevice_SendAndRecv(AwDevice* self, AwPtpRequestHeader* request, u8* dataIn, size_t dataInSize,
                                         AwPtpResponseHeader* response, u8* dataOut, size_t dataOutSize,
                                         size_t* actualDataOutSize) {
    *actualDataOutSize = 0;
    if (request->NumParams > PTP_MAX_PARAMS ||
        dataInSize > (size_t)U32_MAX - sizeof(WiaPtpRequest) ||
        dataOutSize > (size_t)U32_MAX - sizeof(WiaPtpResponse)) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }

    WiaPtpRequest* requestData = (WiaPtpRequest*)(dataIn-sizeof(WiaPtpRequest));

    requestData->OpCode = request->OpCode;
    requestData->SessionId = request->SessionId;
    requestData->TransactionId = request->TransactionId;
    requestData->NumParams = request->NumParams;
    for (u32 i = 0; i < request->NumParams; i++) {
        requestData->Params[i] = request->Params[i];
    }
    requestData->NextPhase = request->NextPhase;

    AwWiaDevice* wia = self->device;
    if (!AwWiaDevice_IsControlThread(wia)) {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
    DWORD dwActualDataOutSize = 0;
    WiaPtpResponse* responseData = (WiaPtpResponse*)(dataOut - sizeof(WiaPtpResponse));
    DWORD requestSize = (DWORD)(dataInSize + sizeof(WiaPtpRequest));
    DWORD responseSize = (DWORD)(dataOutSize + sizeof(WiaPtpResponse));

    HRESULT hr = wia->device->lpVtbl->Escape(wia->device, ESCAPE_PTP_VENDOR_COMMAND,
                                             (BYTE*)requestData, requestSize,
                                             (BYTE*)responseData, responseSize, &dwActualDataOutSize);

    if (SUCCEEDED(hr)) {
        if (dwActualDataOutSize < sizeof(WiaPtpResponse) || dwActualDataOutSize > responseSize) {
            return (AwResult){.code=AW_RESULT_MALFORMED_RESPONSE};
        }
        *actualDataOutSize = dwActualDataOutSize - sizeof(WiaPtpResponse);

        response->ResponseCode = responseData->ResponseCode;
        response->SessionId = responseData->SessionId;
        response->TransactionId = responseData->TransactionId;
        for (int i = 0; i < PTP_MAX_PARAMS; i++) {
            response->Params[i] = responseData->Params[i];
        }
        if (response->ResponseCode == PTP_OK) {
            return (AwResult){.code=AW_RESULT_OK,.ptp=responseData->ResponseCode};
        } else {
            return (AwResult){.code=AW_RESULT_PTP_FAILURE,.ptp=responseData->ResponseCode};
        }
    } else {
        AW_LOG_ERROR_F(&wia->logger, "Error sending WIA request: %08x", hr);
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
}

AwResult AwWiaDeviceList_OpenDevice(AwWiaDeviceList* self, AwDeviceInfo* deviceInfo, AwDevice** deviceOut) {
    HRESULT hr = 0;
    IWiaItem* pWiaItemRoot = NULL;
    IWiaItemExtras* pWiaItemExtras = NULL;

    if (GetCurrentThreadId() != self->ownerThread || deviceInfo->backendId >= self->deviceList.size) {
        return (AwResult){.code = AW_RESULT_PARAM_ERROR};
    }
    AwWiaDeviceInfo* wiaDeviceInfo = &self->deviceList.data[deviceInfo->backendId];

    // Create device
    hr = self->deviceMgr->lpVtbl->CreateDevice(self->deviceMgr, (BSTR)wiaDeviceInfo->deviceId, &pWiaItemRoot);
    if (FAILED(hr)) {
        goto cleanup;
    }

    // Query for IWiaItemExtras interface
    hr = pWiaItemRoot->lpVtbl->QueryInterface(pWiaItemRoot, &IID_IWiaItemExtras, (void**)&pWiaItemExtras);
    if (FAILED(hr)) {
        goto cleanup;
    }

    // Store the interface pointer
    AwWiaDevice* wiaDevice = MMallocZ(self->allocator, sizeof(AwWiaDevice));
    if (!wiaDevice) {
        hr = E_OUTOFMEMORY;
        goto cleanup;
    }
    wiaDevice->deviceId = SysAllocString((BSTR)wiaDeviceInfo->deviceId);
    if (!wiaDevice->deviceId) {
        MFree(self->allocator, wiaDevice, sizeof(AwWiaDevice));
        hr = E_OUTOFMEMORY;
        goto cleanup;
    }
    wiaDevice->device = pWiaItemExtras;
    wiaDevice->ownerThread = self->ownerThread;
    wiaDevice->ownerIsMta = self->comInitialized;
    wiaDevice->disconnected = FALSE;
    wiaDevice->logger = self->logger;
    AcquireSRWLockExclusive(&self->openDevicesLock);
    if (self->closing) {
        ReleaseSRWLockExclusive(&self->openDevicesLock);
        SysFreeString((BSTR)wiaDevice->deviceId);
        MFree(self->allocator, wiaDevice, sizeof(AwWiaDevice));
        hr = E_ABORT;
        goto cleanup;
    }
    MArrayAdd(self->allocator, self->openDevices, wiaDevice);
    ReleaseSRWLockExclusive(&self->openDevicesLock);

    (*deviceOut)->transport.reallocBuffer = AwWiaDevice_ReallocBuffers;
    (*deviceOut)->transport.freeBuffer = AwWiaDevice_FreeBuffers;
    (*deviceOut)->transport.sendAndRecv = AwWiaDevice_SendAndRecv;
    (*deviceOut)->transport.requiresSessionOpenClose = FALSE;
    (*deviceOut)->device = wiaDevice;
    (*deviceOut)->backendType = AW_BACKEND_WIA;
    (*deviceOut)->disconnected = FALSE;
    (*deviceOut)->logger = self->logger;

    // Ownership has passed to AwWiaDevice.
    pWiaItemExtras = NULL;

cleanup:
    if (pWiaItemRoot) {
         pWiaItemRoot->lpVtbl->Release(pWiaItemRoot);
    }

    if (pWiaItemExtras) {
        pWiaItemExtras->lpVtbl->Release(pWiaItemExtras);
    }

    if (SUCCEEDED(hr)) {
        return (AwResult){.code=AW_RESULT_OK};
    } else {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
}

AwResult AwWiaDeviceList_CloseDevice(AwWiaDeviceList* self, AwDevice* device) {
    AcquireSRWLockExclusive(&self->openDevicesLock);
    AwResult result = AwWiaDeviceList_CloseDeviceLocked(self, device);
    ReleaseSRWLockExclusive(&self->openDevicesLock);
    return result;
}

AwResult AwWiaDeviceList_Reset(AwWiaDeviceList* self, AwWiaDevice* device) {
    if (device->controlThread ? !AwWiaDevice_IsControlThread(device) : GetCurrentThreadId() != device->ownerThread) {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
    DWORD dwActualDataOutSize = 0;

    u8* memIn = CoTaskMemAlloc(1000);
    memset(memIn, 0, 1000);

    u8* memOut = CoTaskMemAlloc(1000);
    memset(memOut, 0, 1000);

    HRESULT hr = device->device->lpVtbl->Escape(device->device, ESCAPE_PTP_CLEAR_STALLS,
                                                memIn, 1000, memOut, 1000, &dwActualDataOutSize);

    if (memIn) {
        CoTaskMemFree(memIn);
    }

    if (memOut) {
        CoTaskMemFree(memOut);
    }

    if (SUCCEEDED(hr)) {
        return (AwResult){.code=AW_RESULT_OK};
    } else {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
}

static AwResult AwWiaDeviceList_Close_(AwBackend* backend) {
    AwWiaDeviceList* self = backend->self;
    AwResult r = AwWiaDeviceList_Close(self);
    MFree(self->allocator, self, sizeof(AwWiaDeviceList));
    return r;
}

static AwResult AwWiaDeviceList_RefreshList_(AwBackend* backend, AwDeviceInfoArray* deviceList) {
    AwWiaDeviceList* self = backend->self;
    return AwWiaDeviceList_RefreshList(self, deviceList);
}

static b32 AwWiaDeviceList_NeedsRefresh_(AwBackend* backend) {
    AwWiaDeviceList* self = backend->self;
    return AwWiaDeviceList_NeedsRefresh(self);
}

static AwResult AwWiaDeviceList_ReleaseList_(AwBackend* backend) {
    AwWiaDeviceList* self = backend->self;
    return AwWiaDeviceList_ReleaseList(self);
}

static AwResult AwWiaDeviceList_OpenDevice_(AwBackend* backend, AwDeviceInfo* deviceInfo, void* backendParams, AwDevice** deviceOut) {
    (void)backendParams;
    AwWiaDeviceList* self = backend->self;
    return AwWiaDeviceList_OpenDevice(self, deviceInfo, deviceOut);
}

static AwResult AwWiaDeviceList_CloseDevice_(AwBackend* backend, AwDevice* device) {
    AwWiaDeviceList* self = backend->self;
    return AwWiaDeviceList_CloseDevice(self, device);
}

AwResult AwWiaDeviceList_OpenBackend(AwBackend* backend) {
    AwWiaDeviceList* deviceList = MMallocZ(backend->allocator, sizeof(AwWiaDeviceList));
    backend->self = deviceList;
    backend->close = AwWiaDeviceList_Close_;
    backend->refreshList = AwWiaDeviceList_RefreshList_;
    backend->needsRefresh = AwWiaDeviceList_NeedsRefresh_;
    backend->releaseList = AwWiaDeviceList_ReleaseList_;
    backend->openDevice = AwWiaDeviceList_OpenDevice_;
    backend->closeDevice = AwWiaDeviceList_CloseDevice_;
    deviceList->logger = backend->logger;
    deviceList->allocator = backend->allocator;
    AwResult result = AwWiaDeviceList_Open(deviceList);
    if (result.code != AW_RESULT_OK) {
        MFree(backend->allocator, deviceList, sizeof(AwWiaDeviceList));
        backend->self = NULL;
    }
    return result;
}

// Function to check if process has admin rights
static BOOL IsElevated() {
    BOOL fIsElevated = FALSE;
    HANDLE hToken = NULL;

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        TOKEN_ELEVATION elevation;
        DWORD cbSize = sizeof(TOKEN_ELEVATION);

        if (GetTokenInformation(hToken, TokenElevation, &elevation,
                                sizeof(elevation), &cbSize)) {
            fIsElevated = elevation.TokenIsElevated;
        }
    }

    if (hToken) {
        CloseHandle(hToken);
    }

    return fIsElevated;
}

b32 RunElevatedCommand(char* command) {
    // Initialize the shell execute info structure
    SHELLEXECUTEINFO sei = {0};
    sei.cbSize = sizeof(SHELLEXECUTEINFO);
    sei.lpVerb = "runas";  // This triggers the UAC prompt
    sei.lpFile = "cmd.exe";
    sei.lpParameters = command;
    sei.nShow = SW_HIDE;  // Hide the window
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;  // Prevent console window

    // Execute the command with elevation
    if (!ShellExecuteEx(&sei)) {
        DWORD error = GetLastError();
        MLogf("Failed to execute command. Error code: %lu", error);
        return FALSE;
    }

    // Wait for the process to complete
    if (sei.hProcess != NULL) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        DWORD exitCode;
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
        return FALSE;
    }
    return TRUE;
}

void PTPWiaServiceRestart() {
    // Prepare the command to restart the service
    char command[512];
    char* serviceName = "StiSvc";
    snprintf(command, sizeof(command), "/c sc stop %s && sc start %s ", serviceName, serviceName);
    RunElevatedCommand(command);
}
