#include <windows.h>

#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#endif
#include <libusbk.h>
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#ifdef _MSC_VER
#include <malloc.h>
#endif

#include "mlib/mlib.h"
#include "aw/aw-control.h"

#include "aw/platform/usb-const.h"
#include "aw/platform/windows/aw-backend-libusbk.h"
#include "aw/platform/windows/win-utils.h"

AwResult AwUsbkDeviceList_Open(AwUsbkBackend* self) {
    AW_TRACE("AwUsbkDeviceList_Open");
    return (AwResult){.code=AW_RESULT_OK};
}

AwResult AwUsbkDeviceList_Close(AwUsbkBackend* self) {
    AW_TRACE("AwUsbkDeviceList_Close");
    while (MArraySize(self->openDevices) > 0) {
        AwDevice device = {0};
        device.device = MArrayLast(self->openDevices);
        AwUsbkDeviceList_CloseDevice(self, &device);
    }
    AwUsbkDeviceList_ReleaseList(self);
    MArrayFree(self->allocator, self->openDevices);
    if (self->hLib) {
        FreeLibrary(self->hLib);
        self->hLib = NULL;
    }
    return (AwResult){.code=AW_RESULT_OK};
}

// Check configuration descriptors for PTP support
static b32 CheckDeviceHasPtpEndPoints(AwUsbkBackend* self, KUSB_HANDLE usbHandle, u32 timeoutMilliseconds) {
    OVERLAPPED overlapped = {0};
    overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!overlapped.hEvent) {
        AW_ERROR("Failed to create event for overlapped I/O");
        return FALSE;
    }

    // Get the len of the configuration descriptor
    USB_CONFIGURATION_DESCRIPTOR configDesc;
    UINT transferred = 0;
    if (!self->libk.UsbK_GetDescriptor(usbHandle,
                            USB_DESCRIPTOR_TYPE_CONFIGURATION,
                            0, 0,
                            (PUCHAR) &configDesc,
                            sizeof(USB_CONFIGURATION_DESCRIPTOR),
                            &transferred)) {
        if (GetLastError() != ERROR_IO_PENDING) {
            CloseHandle(overlapped.hEvent);
            WinUtils_LogLastError(&self->logger, "Error getting configuration descriptor");
            return FALSE;
        }

        if (WaitForSingleObject(overlapped.hEvent, timeoutMilliseconds) != WAIT_OBJECT_0 ||
            !self->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &transferred, FALSE)) {
            CloseHandle(overlapped.hEvent);
            AW_ERROR("Overlapped I/O failed for configuration descriptor");
            return FALSE;
        }
    }

    // Allocate buffer for the entire configuration descriptor
    UCHAR *configBuffer = NULL;
    UINT descriptorLength = configDesc.wTotalLength;
    configBuffer = (UCHAR *) MMalloc(self->allocator, descriptorLength);
    if (!configBuffer) {
        CloseHandle(overlapped.hEvent);
        AW_ERROR("Memory allocation failed");
        return FALSE;
    }

    // Reset event for next operation
    ResetEvent(overlapped.hEvent);

    // Get the full configuration descriptor
    if (!self->libk.UsbK_GetDescriptor(usbHandle,
                            USB_DESCRIPTOR_TYPE_CONFIGURATION,
                            0, 0,
                            configBuffer,
                            descriptorLength,
                            &transferred)) {
        if (GetLastError() != ERROR_IO_PENDING) {
            MFree(self->allocator, configBuffer, descriptorLength);
            CloseHandle(overlapped.hEvent);
            WinUtils_LogLastError(&self->logger, "Error getting full configuration descriptor");
            return FALSE;
        }

        if (WaitForSingleObject(overlapped.hEvent, timeoutMilliseconds) != WAIT_OBJECT_0 ||
            !self->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &transferred, FALSE)) {
            MFree(self->allocator, configBuffer, descriptorLength);
            CloseHandle(overlapped.hEvent);
            WinUtils_LogLastError(&self->logger, "Overlapped I/O failed for full configuration");
            return FALSE;
        }
    }

    // Parse the configuration descriptor
    UCHAR *ptr = configBuffer;
    UCHAR *end = configBuffer + descriptorLength;

    b32 hasPTP = FALSE;
    while (ptr < end) {
        USB_COMMON_DESCRIPTOR *common = (USB_COMMON_DESCRIPTOR *) ptr;
        if (common->bDescriptorType == USB_DESCRIPTOR_TYPE_INTERFACE) {
            USB_INTERFACE_DESCRIPTOR *iface = (USB_INTERFACE_DESCRIPTOR *) ptr;

            // Check if this interface supports PTP
            if (iface->bInterfaceClass == USB_CLASS_STILL_IMAGE &&
                iface->bInterfaceSubClass == USB_SUBCLASS_STILL_IMAGE &&
                iface->bInterfaceProtocol == USB_PROTOCOL_PTP) {
                hasPTP = TRUE;
                break;
            }
        }

        ptr += common->bLength;
    }

    CloseHandle(overlapped.hEvent);
    MFree(self->allocator, configBuffer, descriptorLength);
    return hasPTP;
}

static AwResult IssueOverlappedEventRead(AwUsbkDevice* dev, MAllocator* alloc, UINT* transferred, BOOL* immediateResult) {
    // Create event for async operation
    if (dev->eventsEvent == 0) {
        dev->eventsEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
        if (!dev->eventsEvent) {
            WinUtils_LogLastError(&dev->logger, "Failed to create event");
            return (AwResult){.code=AW_RESULT_UNSUPPORTED};
        }
    } else {
        ResetEvent(dev->eventsEvent);
    }
    dev->eventOverlapped = (OVERLAPPED){0};
    dev->eventOverlapped.hEvent = dev->eventsEvent;

    if (!dev->eventMem.allocator) {
        MMemInitAlloc(&dev->eventMem, alloc, 1024);
    } else {
        dev->eventMem.size = 0;
    }

    *transferred = 0;
    if (dev->backend->libk.UsbK_ReadPipe(dev->usbHandle, dev->usbInterrupt, dev->eventMem.mem, dev->eventMem.capacity, transferred,
            &dev->eventOverlapped)) {
        *immediateResult = TRUE;
        return (AwResult){.code=AW_RESULT_OK};
    } else {
        if (GetLastError() != ERROR_IO_PENDING) {
            dev->eventOverlapped = (OVERLAPPED){0};
            WinUtils_LogLastError(&dev->logger, "Failed to start interrupt read");
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }
        *immediateResult = FALSE;
        return (AwResult){.code=AW_RESULT_OK};
    }
}

static b32 ReadEventFromBuffer(AwUsbkDevice* dev, UINT transferred, AwPtpEvent* outEvent) {
    MMemIO payloadRead;
    MMemInitRead(&payloadRead, dev->eventMem.mem, transferred);

    if (payloadRead.capacity >= sizeof(PTPContainerHeader)) {
        PTPContainerHeader* event = (PTPContainerHeader*)payloadRead.mem;
        if (event->type == PTP_CONTAINER_EVENT) {
            u32 headerSize = (u32)sizeof(PTPContainerHeader);
            outEvent->code = event->code;
            if (event->length > headerSize) {
                payloadRead.size += headerSize;
                MMemReadU32LE(&payloadRead, &outEvent->param1);
                MMemReadU32LE(&payloadRead, &outEvent->param2);
                MMemReadU32LE(&payloadRead, &outEvent->param3);
            }
            return TRUE;
        }
    }
    return FALSE;
}

// Background thread function for processing events
static DWORD WINAPI EventThreadProc(LPVOID lpParameter) {
    AwUsbkDevice* dev = (AwUsbkDevice*)lpParameter;

    while (TRUE) {
        // Check if we should stop (use standard WaitForSingleObject for stop event)
        if (WaitForSingleObject(dev->eventThreadStopEvent, 0) == WAIT_OBJECT_0) {
            break;
        }

        UINT transferred = 0;
        BOOL immediateResult = FALSE;

        // Issue overlapped read if not already pending
        if (dev->eventOverlapped.hEvent == 0) {
            AwResult r = IssueOverlappedEventRead(dev, dev->allocator, &transferred, &immediateResult);
            if (r.code != AW_RESULT_OK) {
                Sleep(100);
                continue;
            }
        }

        DWORD waitResult;
        if (!immediateResult) {
            // Wait for either event completion or stop signal
            HANDLE handles[2] = { dev->eventOverlapped.hEvent, dev->eventThreadStopEvent };
            waitResult = WaitForMultipleObjects(2, handles, FALSE, 1000);

            if (waitResult == WAIT_OBJECT_0 + 1) {
                // Stop signal received
                dev->backend->libk.UsbK_AbortPipe(dev->usbHandle, dev->usbInterrupt);
                break;
            } else if (waitResult == WAIT_OBJECT_0) {
                // Event data available
                dev->backend->libk.UsbK_GetOverlappedResult(dev->usbHandle, &dev->eventOverlapped, &transferred, FALSE);
            } else if (waitResult == WAIT_TIMEOUT) {
                // Timeout, continue loop
                continue;
            } else {
                // Error
                Sleep(100);
                continue;
            }
        }

        if (transferred > 0) {
            AwPtpEvent tempEvent = {};
            if (ReadEventFromBuffer(dev, transferred, &tempEvent)) {
                AcquireSRWLockExclusive(&dev->eventLock);
                AwPtpEvent* event = MArrayAddPtr(dev->allocator, dev->eventList);
                *event = tempEvent;
                ReleaseSRWLockExclusive(&dev->eventLock);
            }
        }

        // Reset for next read
        dev->eventOverlapped = (OVERLAPPED){0};
    }

    return 0;
}

static AwResult AwDeviceUsbk_ReadEvents(AwDevice* self, int timeoutMilliseconds, MAllocator* alloc, AwPtpEventArray* outEvents) {
    AwUsbkDevice* dev = self->device;

    if (outEvents == NULL) {
        return (AwResult){.code=AW_RESULT_UNSUPPORTED};
    }

    // If event thread is running, return stored events
    if (dev->eventThread) {
        AcquireSRWLockExclusive(&dev->eventLock);

        // Copy all events to output
        if (dev->eventList.data && MArraySize(dev->eventList) > 0) {
            MArrayEach(dev->eventList, i) {
                AwPtpEvent* event = MArrayAddPtr(alloc, *outEvents);
                *event = dev->eventList.data[i];
            }
            // Clear the stored events
            MArrayClear(dev->eventList);
        }

        ReleaseSRWLockExclusive(&dev->eventLock);
        return (AwResult){.code=AW_RESULT_OK,.ptp=PTP_OK};
    }

    // Non-threaded mode - this may miss some events if ReadEvents is not called frequently enough
    UINT transferred = 0;
    BOOL immediateResult = FALSE;

    if (dev->eventOverlapped.hEvent == 0) {
        AwResult r = IssueOverlappedEventRead(dev, self->transport.allocator, &transferred, &immediateResult);
        if (r.code != AW_RESULT_OK) {
            return r;
        }
    }

    if (immediateResult) {
        AwPtpEvent outEvent = {};
        if (ReadEventFromBuffer(dev, transferred, &outEvent)) {
            AwPtpEvent* event = MArrayAddPtr(alloc, *outEvents);
            *event = outEvent;
        }
    } else {
        // Check if event is ready (non-blocking check)
        DWORD result = WaitForSingleObject(dev->eventOverlapped.hEvent, 0);
        if (result == WAIT_OBJECT_0) {
            // Get results
            dev->backend->libk.UsbK_GetOverlappedResult(dev->usbHandle, &dev->eventOverlapped, &transferred, FALSE);
        } else if (result != WAIT_TIMEOUT) {
            WinUtils_LogLastError(&dev->logger, "Failed waiting for event");
            // No event available, cancel the transfer
            dev->backend->libk.UsbK_AbortPipe(dev->usbHandle, dev->usbInterrupt);
        }
    }

    // Reset and issue another event
    transferred = 0;
    AwResult r = IssueOverlappedEventRead(dev, self->transport.allocator, &transferred, &immediateResult);
    if (r.code != AW_RESULT_OK) {
        return r;
    }

    if (immediateResult) {
        AwPtpEvent outEvent = {};
        if (ReadEventFromBuffer(dev, transferred, &outEvent)) {
            AwPtpEvent* event = MArrayAddPtr(alloc, *outEvents);
            *event = outEvent;
        }
    }

    return (AwResult){.code=AW_RESULT_OK,.ptp=PTP_OK};
}

b32 AwUsbkDeviceList_NeedsRefresh(AwUsbkBackend* self) {
    AW_TRACE("AwUsbkDeviceList_NeedsRefresh");
    return FALSE;
}

static void AwUsbkDeviceList_LogLibKVersion(AwUsbkBackend* self) {
    self->libk.LibK_GetVersion(&self->libkVersion);
    AW_INFO_F("LibK version: %d.%d.%d.%d", self->libkVersion.Major, self->libkVersion.Minor,
        self->libkVersion.Micro, self->libkVersion.Nano);

    KLIB_VERSION* version = &self->libkVersion;
    b32 versionMayNotFindCameras = version->Major < 3 ||
        (version->Major == 3 && (version->Minor < 0 ||
        (version->Minor == 0 && (version->Micro < 7 ||
        (version->Micro == 7 && version->Nano <= 0)))));

    if (versionMayNotFindCameras) {
        AW_WARNING_F("LibusbK version %d.%d.%d.%d may not be able to find cameras.  Update to a version 3.1.0.0 or newer.",
            version->Major, version->Minor, version->Micro, version->Nano);
    }
}

AwResult AwUsbkDeviceList_RefreshList(AwUsbkBackend* self, AwDeviceInfoArray* devices) {
    AW_TRACE("AwUsbkDeviceList_RefreshList");

    KLST_HANDLE deviceList = NULL;
    KLST_DEVINFO_HANDLE deviceInfo = NULL;
    KUSB_HANDLE usbHandle = NULL;

    // Initialize the device list
    if (!self->libk.LstK_Init(&deviceList, 0)) {
        AW_ERROR("Failed to initialize device list.");
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }

    self->deviceListHandle = deviceList;

    // Iterate through the device list
    while (self->libk.LstK_MoveNext(deviceList, &deviceInfo)) {
        // Skip if not Sony
        if (deviceInfo->Common.Vid != USB_SONY_VID) {
            AW_ERROR("Skipping non Sony device");
            continue;
        }

        // Connect to the device and check its descriptors to see if it is a PTP device
        if (self->libk.UsbK_Init(&usbHandle, deviceInfo)) {
            if (CheckDeviceHasPtpEndPoints(self, usbHandle, self->timeoutMilliseconds)) {
                USB_DEVICE_DESCRIPTOR deviceDescriptor;

                // Get the device descriptor
                if (!self->libk.UsbK_GetDescriptor(usbHandle, USB_DESCRIPTOR_TYPE_DEVICE, 0, 0,
                        (PUCHAR)&deviceDescriptor,sizeof(USB_DEVICE_DESCRIPTOR), NULL)) {
                    AW_ERROR("Error getting device descriptor");
                    self->libk.UsbK_Free(usbHandle);
                    return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
                }

                if (deviceDescriptor.iProduct > 0) {  // Check if product string exists
                    UINT transferLength = 0;
                    UCHAR stringDescriptor[256] = {};
                    if (self->libk.UsbK_GetDescriptor(usbHandle,
                                           USB_DESCRIPTOR_TYPE_STRING,
                                           deviceDescriptor.iProduct,  // Index from device descriptor
                                           USB_EN_US,
                                           stringDescriptor,
                                           sizeof(stringDescriptor),
                                           &transferLength) && transferLength >= 2) {

                        // Convert the USB string descriptor to a printable string, USB string descriptors are UTF-16LE
                        // First byte is the length, second byte is the descriptor type, actual string starts at offset 2
                        i32 length = *((u8*)&stringDescriptor);
                        WCHAR* wideString = (WCHAR*)(&stringDescriptor[2]);

                        AwUsbkDeviceInfo* usbkDevice = MArrayAddPtrZ(self->allocator, self->deviceList);
                        AwDeviceInfo* device = MArrayAddPtrZ(self->allocator, *devices);
                        usbkDevice->deviceId = deviceInfo;
                        device->manufacturer = MStrMakeCopyCStr(self->allocator, deviceInfo->Mfg);
                        device->backendType = AW_BACKEND_LIBUSBK;
                        device->backendId = (u32)(self->deviceList.size - 1);
                        device->product = WinUtils_BSTRWithSizeToUTF8(self->allocator, wideString, length/2);
                        device->usbVID = deviceInfo->Common.Vid;
                        device->usbPID = deviceInfo->Common.Pid;
                        device->serial = MStrMakeCopyCStr(self->allocator, deviceInfo->SerialNumber);
                        device->usbVersion = deviceDescriptor.bcdUSB;
                        char locator[KLST_STRING_MAX_LEN + 10];
                        int locatorSize = snprintf(locator, sizeof(locator), "libusbk:%s",
                            deviceInfo->Common.InstanceID);
                        if (locatorSize > 0 && (size_t)locatorSize < sizeof(locator)) {
                            device->locator = MStrMakeCopyLen(self->allocator, locator, (u32)locatorSize);
                        }

                        AW_INFO_F("Found device: %.*s (%.*s)", device->product.size, device->product.str,
                            device->manufacturer.size, device->manufacturer.str);
                    } else {
                        AW_ERROR("Error getting product string descriptor");
                    }
                }
            }

            // Close the USB device
            self->libk.UsbK_Free(usbHandle);
        } else {
            AW_ERROR("Failed to open device.");
        }
    }

    DWORD winRrr = GetLastError();
    if (winRrr != ERROR_SUCCESS && winRrr != ERROR_EMPTY && winRrr != ERROR_NO_MORE_ITEMS) {
        WinUtils_LogLastError(&self->logger, "Failed to enumerate USB devices");
    }

    return (AwResult){.code=AW_RESULT_OK};
}

AwResult AwUsbkDeviceList_ReleaseList(AwUsbkBackend* self) {
    AW_TRACE("AwUsbkDeviceList_ReleaseList");

    // Free the device list
    if (self->deviceListHandle) {
        self->libk.LstK_Free((KLST_HANDLE)self->deviceListHandle);
        self->deviceListHandle = NULL;
    }

    MArrayFree(self->allocator, self->deviceList);

    return (AwResult){.code=AW_RESULT_OK};
}

static void* AwDeviceUsbk_ReallocBuffer(AwDevice* self, AwBufferType type, void* dataMem, size_t dataOldSize,
                                         size_t dataNewSize) {
    size_t headerSize = sizeof(PTPContainerHeader);
    size_t dataSize = dataNewSize + headerSize;
    if (dataMem) {
        u8* mem = ((u8*)dataMem)-headerSize;
        MFree(self->transport.allocator, mem, dataOldSize + headerSize); dataMem = NULL;
    }
    dataMem = MMallocZ(self->transport.allocator, dataSize);
    return ((u8*)dataMem) + headerSize;
}

static void AwDeviceUsbk_FreeBuffer(AwDevice* self, AwBufferType type, void* dataMem, size_t dataOldSize) {
    size_t headerSize = sizeof(PTPContainerHeader);
    size_t dataSize = dataOldSize + headerSize;
    if (dataMem) {
        u8* mem = ((u8*)dataMem)-headerSize;
        MFree(self->transport.allocator, mem, dataSize); dataMem = NULL;
    }
}

static AwResult AwDeviceUsbk_SendAndRecv(AwDevice* self, AwPtpRequestHeader* request, u8* dataIn, size_t dataInSize,
                                          AwPtpResponseHeader* response, u8* dataOut, size_t dataOutSize,
                                          size_t* actualDataOutSize) {
    if (request->NumParams > PTP_MAX_PARAMS ||
        dataInSize > (size_t)U32_MAX - sizeof(PTPContainerHeader) ||
        dataOutSize > (size_t)U32_MAX - sizeof(PTPContainerHeader)) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }

    AwUsbkDevice* deviceUsbk = self->device;
    if (deviceUsbk->transactionInvalid) {
        return (AwResult){.code=AW_RESULT_CONNECTION_CLOSED};
    }
    KUSB_HANDLE usbHandle = deviceUsbk->usbHandle;
    OVERLAPPED overlapped = {0};
    BOOL result;
    DWORD waitResult;

    // Create event for overlapped I/O
    overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!overlapped.hEvent) {
        WinUtils_LogLastError(&self->logger, "Failed to create event for overlapped I/O");
        return (AwResult){.code=AW_RESULT_UNSUPPORTED};
    }

    UINT requestSize = (UINT)(sizeof(PTPContainerHeader) + (request->NumParams * sizeof(u32)));
    void* requestHeader = alloca(requestSize);

    PTPContainerHeader* requestData = (PTPContainerHeader*)requestHeader;
    requestData->length = (u32)requestSize;
    requestData->type = PTP_CONTAINER_COMMAND;
    requestData->code = request->OpCode;
    requestData->transactionId = request->TransactionId;
    u32* params = (u32*)(requestData+1);
    for (u32 i = 0; i < request->NumParams; i++) {
        params[i] = request->Params[i];
    }

    // 1. Send request header packet (with params)
    u32 transferred = 0;
    result = deviceUsbk->backend->libk.UsbK_WritePipe(usbHandle, deviceUsbk->usbBulkOut, (PUCHAR)requestData, requestSize,
                            &transferred, &overlapped);
    if (!result && GetLastError() != ERROR_IO_PENDING) {
        CloseHandle(overlapped.hEvent);
        WinUtils_LogLastError(&deviceUsbk->logger, "Failed to send PTP request");
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }

    waitResult = WaitForSingleObject(overlapped.hEvent, deviceUsbk->timeoutMilliseconds);
    if (waitResult != WAIT_OBJECT_0) {
        deviceUsbk->backend->libk.UsbK_AbortPipe(usbHandle, deviceUsbk->usbBulkOut);
        CloseHandle(overlapped.hEvent);
        AW_ERROR("Timeout or error while sending PTP request");
        return (AwResult){.code=AW_RESULT_TIMEOUT};
    }

    // 2. Write additional data, if provided
    if (dataInSize) {
        ResetEvent(overlapped.hEvent);
        requestSize = (UINT)(sizeof(PTPContainerHeader) + dataInSize);
        requestData = (PTPContainerHeader*)(((u8*)dataIn) - sizeof(PTPContainerHeader));
        requestData->length = (u32)requestSize;
        requestData->type = PTP_CONTAINER_DATA;
        requestData->code = request->OpCode;
        requestData->transactionId = request->TransactionId;

        result = deviceUsbk->backend->libk.UsbK_WritePipe(usbHandle, deviceUsbk->usbBulkOut, (PUCHAR)requestData, requestSize,
                                &transferred, &overlapped);
        if (!result && GetLastError() != ERROR_IO_PENDING) {
            CloseHandle(overlapped.hEvent);
            WinUtils_LogLastError(&self->logger, "Failed to send PTP data");
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }

        waitResult = WaitForSingleObject(overlapped.hEvent, deviceUsbk->timeoutMilliseconds);
        if (waitResult != WAIT_OBJECT_0) {
            deviceUsbk->backend->libk.UsbK_AbortPipe(usbHandle, deviceUsbk->usbBulkOut);
            CloseHandle(overlapped.hEvent);
            AW_ERROR("Timeout or error while sending PTP data");
            return (AwResult){.code=AW_RESULT_TIMEOUT};
        }
    }

    // 3. Read data packets
    ResetEvent(overlapped.hEvent);
    u32 actual = 0;
    PTPContainerHeader* responseHeader = (PTPContainerHeader*)(((u8*)dataOut) - sizeof(PTPContainerHeader));
    UINT dataOutBufferSize = (UINT)(sizeof(PTPContainerHeader) + dataOutSize);
    result = deviceUsbk->backend->libk.UsbK_ReadPipe(usbHandle, deviceUsbk->usbBulkIn, (PUCHAR)responseHeader,
                          dataOutBufferSize, &actual, &overlapped);
    if (!result && GetLastError() != ERROR_IO_PENDING) {
        WinUtils_LogLastError(&self->logger, "Failed to read PTP response");
        CloseHandle(overlapped.hEvent);
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }

    waitResult = WaitForSingleObject(overlapped.hEvent, deviceUsbk->timeoutMilliseconds);
    if (waitResult != WAIT_OBJECT_0) {
        AW_ERROR("Timeout or error while reading PTP response");
        deviceUsbk->backend->libk.UsbK_AbortPipe(usbHandle, deviceUsbk->usbBulkIn);
        CloseHandle(overlapped.hEvent);
        return (AwResult){.code=AW_RESULT_TIMEOUT};
    }

    if (!deviceUsbk->backend->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &actual, FALSE)) {
        WinUtils_LogLastError(&self->logger, "Failed to get overlapped result");
        CloseHandle(overlapped.hEvent);
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }

    u32 dataBytesTransferred = 0;
    if (responseHeader->type == PTP_CONTAINER_DATA) {
        u32 payloadLength = responseHeader->length;
        if (payloadLength < sizeof(PTPContainerHeader) ||
            (size_t)payloadLength > dataOutSize + sizeof(PTPContainerHeader)) {
            deviceUsbk->transactionInvalid = TRUE;
            CloseHandle(overlapped.hEvent);
            return (AwResult){.code=AW_RESULT_MALFORMED_RESPONSE};
        }
        unsigned char* cp = ((u8*)responseHeader) + actual;

        while (actual < payloadLength) {
            ResetEvent(overlapped.hEvent);
            u32 dataTransfer = 0;
            result = deviceUsbk->backend->libk.UsbK_ReadPipe(usbHandle, deviceUsbk->usbBulkIn, (PUCHAR)cp, payloadLength - actual,
                &dataTransfer, &overlapped);
            if (!result && GetLastError() != ERROR_IO_PENDING) {
                WinUtils_LogLastError(&self->logger, "Failed to read PTP response data");
                CloseHandle(overlapped.hEvent);
                return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
            }

            waitResult = WaitForSingleObject(overlapped.hEvent, deviceUsbk->timeoutMilliseconds);
            if (waitResult != WAIT_OBJECT_0) {
                deviceUsbk->backend->libk.UsbK_AbortPipe(usbHandle, deviceUsbk->usbBulkIn);
                CloseHandle(overlapped.hEvent);
                AW_ERROR("Timeout or error while reading PTP response data");
                return (AwResult){.code=AW_RESULT_TIMEOUT};
            }

            if (!deviceUsbk->backend->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &dataTransfer, FALSE)) {
                WinUtils_LogLastError(&self->logger, "Failed to get overlapped result for data");
                CloseHandle(overlapped.hEvent);
                return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
            }

            actual += dataTransfer;
            cp += dataTransfer;
        }
        dataBytesTransferred = (actual > sizeof(PTPContainerHeader)) ? actual - sizeof(PTPContainerHeader) : 0;

        // Read response packet
        ResetEvent(overlapped.hEvent);
        UINT responseSize = (UINT)(sizeof(PTPContainerHeader) + (PTP_MAX_PARAMS * sizeof(u32)));
        responseHeader = alloca(responseSize);

        result = deviceUsbk->backend->libk.UsbK_ReadPipe(usbHandle, deviceUsbk->usbBulkIn, (PUCHAR)responseHeader,
                              responseSize, &actual, &overlapped);
        if (!result && GetLastError() != ERROR_IO_PENDING) {
            WinUtils_LogLastError(&self->logger, "Failed to read final PTP response");
            CloseHandle(overlapped.hEvent);
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }

        waitResult = WaitForSingleObject(overlapped.hEvent, deviceUsbk->timeoutMilliseconds);
        if (waitResult != WAIT_OBJECT_0) {
            WinUtils_LogLastError(&self->logger,"Timeout or error while reading final PTP response");
            deviceUsbk->backend->libk.UsbK_AbortPipe(usbHandle, deviceUsbk->usbBulkIn);
            CloseHandle(overlapped.hEvent);
            return (AwResult){.code=AW_RESULT_TIMEOUT};
        }

        if (!deviceUsbk->backend->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &actual, FALSE)) {
            WinUtils_LogLastError(&self->logger, "Failed to get overlapped result for final response");
            CloseHandle(overlapped.hEvent);
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }
    }

    CloseHandle(overlapped.hEvent);
    *actualDataOutSize = dataBytesTransferred;

    // 4. Read response packet params
    response->ResponseCode = responseHeader->code;
    response->TransactionId = responseHeader->transactionId;
    MMemIO memIo;
    if (responseHeader->length < sizeof(PTPContainerHeader)) {
        return (AwResult){.code=AW_RESULT_MALFORMED_RESPONSE};
    }
    u32 paramsSize = responseHeader->length - (u32)sizeof(PTPContainerHeader);
    if (paramsSize > PTP_MAX_PARAMS * sizeof(u32)) {
        return (AwResult){.code=AW_RESULT_MALFORMED_RESPONSE};
    }
    MMemInit(&memIo, self->transport.allocator, ((u8*)responseHeader) + sizeof(PTPContainerHeader), paramsSize);
    response->NumParams = (u32)(paramsSize / sizeof(u32));
    for (u32 i = 0; i < response->NumParams; i++) {
        MMemReadU32BE(&memIo, response->Params + i);
    }

    if (response->ResponseCode == PTP_OK) {
        return (AwResult){.code=AW_RESULT_OK,.ptp=response->ResponseCode};
    } else {
        return (AwResult){.code=AW_RESULT_PTP_FAILURE,.ptp=response->ResponseCode};
    }
}

static b32 AwDeviceUsbk_Reset(AwDevice* device) {
    AwUsbkDevice* deviceUsbk = device->device;
    if (!deviceUsbk || !deviceUsbk->usbHandle) {
        return FALSE;
    }
    b32 reset = deviceUsbk->backend->libk.UsbK_ResetDevice(deviceUsbk->usbHandle) ? TRUE : FALSE;
    if (reset) {
        deviceUsbk->transactionInvalid = FALSE;
    }
    return reset;
}

static b32 FindBulkInOutEndpoints(AwUsbkBackend* self, KUSB_HANDLE usbHandle, UCHAR* bulkIn, UCHAR* bulkOut,
                                  UCHAR* interruptOut, UCHAR* interruptIntervalOut, u32 timeoutMilliseconds) {
    USB_CONFIGURATION_DESCRIPTOR configDesc = {};
    OVERLAPPED overlapped = {0};
    UINT transferred = 0;

    *bulkIn = 0;
    *bulkOut = 0;
    *interruptOut = 0;
    *interruptIntervalOut = 0;

    // Create event for overlapped I/O
    overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!overlapped.hEvent) {
        WinUtils_LogLastError(&self->logger, "Failed to create event for overlapped I/O");
        return FALSE;
    }

    // Get configuration descriptor size
    if (!self->libk.UsbK_GetDescriptor(usbHandle,
                            USB_DESCRIPTOR_TYPE_CONFIGURATION,
                            0, 0,
                            (PUCHAR)&configDesc,
                            sizeof(USB_CONFIGURATION_DESCRIPTOR),
                            &transferred)) {
        if (GetLastError() != ERROR_IO_PENDING) {
            CloseHandle(overlapped.hEvent);
            return FALSE;
        }

        // Wait for completion or timeout
        if (WaitForSingleObject(overlapped.hEvent, timeoutMilliseconds) != WAIT_OBJECT_0 ||
              !self->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &transferred, FALSE)) {
            CloseHandle(overlapped.hEvent);
            return FALSE;
        }
    }

    // Allocate buffer for full descriptor
    UCHAR* buffer = (UCHAR*)MMalloc(self->allocator, configDesc.wTotalLength);
    if (!buffer) {
        CloseHandle(overlapped.hEvent);
        return FALSE;
    }

    // Reset event for next operation
    ResetEvent(overlapped.hEvent);

    // Get full configuration descriptor
    if (!self->libk.UsbK_GetDescriptor(usbHandle,
                            USB_DESCRIPTOR_TYPE_CONFIGURATION,
                            0, 0,
                            buffer,
                            configDesc.wTotalLength,
                            &transferred)) {
        if (GetLastError() != ERROR_IO_PENDING) {
            MFree(self->allocator, buffer, configDesc.wTotalLength);
            CloseHandle(overlapped.hEvent);
            return FALSE;
        }

        // Wait for completion or timeout
        if (WaitForSingleObject(overlapped.hEvent, timeoutMilliseconds) != WAIT_OBJECT_0 ||
              !self->libk.UsbK_GetOverlappedResult(usbHandle, &overlapped, &transferred, FALSE)) {
            MFree(self->allocator, buffer, configDesc.wTotalLength);
            CloseHandle(overlapped.hEvent);
            return FALSE;
        }
    }

    // Parse descriptor for endpoints
    UCHAR* ptr = buffer;
    UCHAR* end = buffer + configDesc.wTotalLength;

    b32 found = FALSE;
    while (ptr < end) {
        USB_COMMON_DESCRIPTOR* common = (USB_COMMON_DESCRIPTOR*)ptr;

        if (common->bDescriptorType == USB_DESCRIPTOR_TYPE_ENDPOINT) {
            USB_ENDPOINT_DESCRIPTOR* endPoint = (USB_ENDPOINT_DESCRIPTOR*)ptr;
            UCHAR endPointType = endPoint->bmAttributes & USB_ENDPOINT_TYPE_MASK;

            // Check if it's a bulk endpoint
            if ((endPoint->bmAttributes & USB_ENDPOINT_TYPE_MASK) == USB_ENDPOINT_TYPE_BULK) {
                if (endPoint->bEndpointAddress & USB_ENDPOINT_DIRECTION_MASK) {
                    *bulkIn = endPoint->bEndpointAddress;
                } else {
                    *bulkOut = endPoint->bEndpointAddress;
                }
            } else if (endPointType == USB_ENDPOINT_TYPE_INTERRUPT) {
                *interruptOut = endPoint->bEndpointAddress;
                *interruptIntervalOut = endPoint->bInterval;
            }

            if (*bulkIn && *bulkOut && *interruptOut) {
                found = TRUE;
                break;
            }
        }
        ptr += common->bLength;
    }

    MFree(self->allocator, buffer, configDesc.wTotalLength);
    CloseHandle(overlapped.hEvent);
    return found;
}

AwResult AwUsbkDeviceList_OpenDevice(AwUsbkBackend* self, AwDeviceInfo* deviceInfo, AwDevice** deviceOut) {
    AW_TRACE("AwUsbkDeviceList_OpenDevice");
    if (deviceInfo->backendId >= self->deviceList.size) {
        return (AwResult){.code = AW_RESULT_PARAM_ERROR};
    }
    AwUsbkDeviceInfo* device = &self->deviceList.data[deviceInfo->backendId];
    KLST_DEVINFO_HANDLE deviceInfoHandle = (KLST_DEVINFO_HANDLE)device->deviceId;
    KUSB_HANDLE usbHandle = NULL;

    if (self->libk.UsbK_Init(&usbHandle, deviceInfoHandle)) {
        // Find bulk endpoints
        UCHAR bulkIn = 0, bulkOut = 0, interruptOut = 0;
        UCHAR interruptInterval = 0;
        if (!FindBulkInOutEndpoints(self, usbHandle, &bulkIn, &bulkOut, &interruptOut, &interruptInterval, self->timeoutMilliseconds)) {
            AW_WARNING("Failed to connected to device: Unable to get endpoints");
            self->libk.UsbK_Free(usbHandle);
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }

        // Store the interface pointer
        AwUsbkDevice *usbkDevice = MMallocZ(self->allocator, sizeof(AwUsbkDevice));
        if (!usbkDevice) {
            self->libk.UsbK_Free(usbHandle);
            return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
        }
        MArrayAdd(self->allocator, self->openDevices, usbkDevice);
        usbkDevice->usbHandle = usbHandle;
        usbkDevice->usbBulkIn = bulkIn;
        usbkDevice->usbBulkOut = bulkOut;
        usbkDevice->usbInterrupt = interruptOut;
        usbkDevice->usbInterruptInterval = (u32)interruptInterval;
        usbkDevice->disconnected = FALSE;
        usbkDevice->timeoutMilliseconds = self->timeoutMilliseconds;
        usbkDevice->logger = self->logger;
        usbkDevice->allocator = self->allocator;
        usbkDevice->eventThread = NULL;
        usbkDevice->eventThreadStopEvent = NULL;
        usbkDevice->backend = self;

        (*deviceOut)->transport.reallocBuffer = AwDeviceUsbk_ReallocBuffer;
        (*deviceOut)->transport.freeBuffer = AwDeviceUsbk_FreeBuffer;
        (*deviceOut)->transport.sendAndRecv = AwDeviceUsbk_SendAndRecv;
        (*deviceOut)->transport.reset = AwDeviceUsbk_Reset;
        (*deviceOut)->transport.readEvents = AwDeviceUsbk_ReadEvents;
        (*deviceOut)->transport.requiresSessionOpenClose = TRUE;
        (*deviceOut)->logger = self->logger;
        (*deviceOut)->device = usbkDevice;
        (*deviceOut)->backendType = AW_BACKEND_LIBUSBK;
        (*deviceOut)->disconnected = FALSE;

        // Start event thread if allowed
        if (!self->backend->config.disallowSpawnEventThread) {
            InitializeSRWLock(&usbkDevice->eventLock);
            AcquireSRWLockExclusive(&usbkDevice->eventLock);

            MArrayInit(usbkDevice->allocator, usbkDevice->eventList, 16);

            usbkDevice->eventThreadStopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
            if (usbkDevice->eventThreadStopEvent) {
                usbkDevice->eventThread = CreateThread(NULL, 0, EventThreadProc, usbkDevice, 0, NULL);
                if (!usbkDevice->eventThread) {
                    WinUtils_LogLastError(&self->logger, "Failed to create event thread");
                    CloseHandle(usbkDevice->eventThreadStopEvent);
                    usbkDevice->eventThreadStopEvent = NULL;
                } else {
                    AW_DEBUG("Started event thread");
                }
            } else {
                WinUtils_LogLastError(&self->logger, "Failed to create event stop event");
            }

            ReleaseSRWLockExclusive(&usbkDevice->eventLock);
        }

        return (AwResult){.code=AW_RESULT_OK};
    } else {
        AW_WARNING("Failed to connected to device: UsbK_Init failed");
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
}

AwResult AwUsbkDeviceList_CloseDevice(AwUsbkBackend* self, AwDevice* device) {
    AW_TRACE("AwUsbkDeviceList_CloseDevice");
    AwUsbkDevice* deviceUsbk = device->device;
    if (deviceUsbk == NULL) {
        return (AwResult){.code=AW_RESULT_OK};
    }

    // Stop event thread if running
    if (deviceUsbk->eventThread) {
        // Signal thread to stop
        SetEvent(deviceUsbk->eventThreadStopEvent);
        AW_DEBUG("Closing event thread...");

        // Wait for thread to exit (with timeout)
        DWORD waitResult = WaitForSingleObject(deviceUsbk->eventThread, 10000);
        if (waitResult == WAIT_TIMEOUT) {
            AW_ERROR("Event thread did not exit in time, terminating");
            TerminateThread(deviceUsbk->eventThread, 1);
            WaitForSingleObject(deviceUsbk->eventThread, INFINITE);
        }

        CloseHandle(deviceUsbk->eventThread);
        CloseHandle(deviceUsbk->eventThreadStopEvent);
        deviceUsbk->eventThread = NULL;
        deviceUsbk->eventThreadStopEvent = NULL;

        AW_DEBUG("Closed event thread.");

        // Clean up event list
        MArrayFree(deviceUsbk->allocator, deviceUsbk->eventList);
        deviceUsbk->eventList.data = NULL;
    }

    if (deviceUsbk->eventsEvent) {
        CloseHandle(deviceUsbk->eventsEvent);
    }
    MMemFree(&deviceUsbk->eventMem);

    if (deviceUsbk->usbHandle) {
        self->libk.UsbK_Free(deviceUsbk->usbHandle);
        deviceUsbk->usbHandle = NULL;
    }

    MArrayEachPtr(self->openDevices, it) {
        if (*it.p == deviceUsbk) {
            MArrayRemoveIndex(self->openDevices, it.i);
            break;
        }
    }
    MFree(self->allocator, deviceUsbk, sizeof(AwUsbkDevice));
    device->device = NULL;

    return (AwResult){.code=AW_RESULT_OK};
}

static AwResult AwUsbkDeviceList_Close_(AwBackend* backend) {
    AwUsbkBackend* self = backend->self;
    AwResult r = AwUsbkDeviceList_Close(self);
    MFree(self->allocator, self, sizeof(AwUsbkBackend));
    return r;
}

static AwResult AwUsbkDeviceList_RefreshList_(AwBackend* backend, AwDeviceInfoArray* deviceList) {
    AwUsbkBackend* self = backend->self;
    return AwUsbkDeviceList_RefreshList(self, deviceList);
}

static b32 AwUsbkDeviceList_NeedsRefresh_(AwBackend* backend) {
    AwUsbkBackend* self = backend->self;
    return AwUsbkDeviceList_NeedsRefresh(self);
}

static AwResult AwUsbkDeviceList_ReleaseList_(AwBackend* backend) {
    AwUsbkBackend* self = backend->self;
    return AwUsbkDeviceList_ReleaseList(self);
}

static AwResult AwUsbkDeviceList_OpenDevice_(AwBackend* backend, AwDeviceInfo* deviceInfo, void* backendParams, AwDevice** deviceOut) {
    (void)backendParams;
    AwUsbkBackend* self = backend->self;
    return AwUsbkDeviceList_OpenDevice(self, deviceInfo, deviceOut);
}

static AwResult AwUsbkDeviceList_CloseDevice_(AwBackend* backend, AwDevice* device) {
    AwUsbkBackend* self = backend->self;
    return AwUsbkDeviceList_CloseDevice(self, device);
}

#ifdef AW_PYTHON_EXTENSION
static void AwUsbkModuleAnchor(void) {}

static b32 AwUsbkIsAbsolutePathW(const WCHAR* path) {
    return path && ((path[0] == L'\\' && path[1] == L'\\') ||
        (path[0] == L'/' && path[1] == L'/') ||
        (path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')));
}

static void AwUsbkLogModulePath(MAllocator* allocator, AwLog* logger, HMODULE hLib) {
    WCHAR path[32768];
    DWORD pathLength = GetModuleFileNameW(hLib, path, MStaticArraySize(path));
    if (pathLength == 0 || pathLength >= MStaticArraySize(path)) {
        AW_LOG_WARNING_F(logger, "Failed to get loaded libusbK module path (error %lu).", GetLastError());
        return;
    }

    int utf8Length = WideCharToMultiByte(CP_UTF8, 0, path, (int)pathLength, NULL, 0, NULL, NULL);
    if (utf8Length <= 0) {
        AW_LOG_WARNING_F(logger, "Failed to convert loaded libusbK module path (error %lu).", GetLastError());
        return;
    }

    size_t utf8PathSize = (size_t)utf8Length + 1;
    char* utf8Path = MMallocZ(allocator, utf8PathSize);
    if (!utf8Path) {
        AW_LOG_WARNING(logger, "Failed to allocate memory for loaded libusbK module path.");
        return;
    }

    int bytesWritten = WideCharToMultiByte(CP_UTF8, 0, path, (int)pathLength, utf8Path, utf8Length, NULL, NULL);
    if (bytesWritten > 0) {
        utf8Path[bytesWritten] = '\0';
        AW_LOG_INFO_F(logger, "Loaded libusbK module: %s", utf8Path);
    } else {
        AW_LOG_WARNING_F(logger, "Failed to convert loaded libusbK module path (error %lu).", GetLastError());
    }
    MFree(allocator, utf8Path, utf8PathSize);
}

static HMODULE AwUsbkLoadAbsolutePath(MAllocator* allocator, AwLog* logger, const WCHAR* path, const char* source) {
    if (!AwUsbkIsAbsolutePathW(path)) {
        AW_LOG_WARNING_F(logger, "%s libusbK path must be absolute; trying next location.", source);
        return NULL;
    }

    HMODULE hLib = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!hLib) {
        AW_LOG_WARNING_F(logger, "Failed to load %s libusbK DLL (error %lu); trying next location.",
            source, GetLastError());
        return NULL;
    }

    AwUsbkLogModulePath(allocator, logger, hLib);
    return hLib;
}

static HMODULE AwUsbkLoadBundledLibrary(MAllocator* allocator, AwLog* logger) {
    HMODULE extensionModule = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)&AwUsbkModuleAnchor, &extensionModule)) {
        AW_LOG_WARNING_F(logger, "Failed to locate Python extension module (error %lu).", GetLastError());
        return NULL;
    }

    WCHAR path[32768];
    DWORD pathLength = GetModuleFileNameW(extensionModule, path, MStaticArraySize(path));
    if (pathLength == 0 || pathLength >= MStaticArraySize(path)) {
        AW_LOG_WARNING_F(logger, "Failed to get Python extension path (error %lu).", GetLastError());
        return NULL;
    }

    DWORD directoryEnd = pathLength;
    while (directoryEnd > 0 && path[directoryEnd - 1] != L'\\' && path[directoryEnd - 1] != L'/') {
        --directoryEnd;
    }
    static const WCHAR dllName[] = L"libusbK.dll";
    if (directoryEnd == 0 || directoryEnd + MStaticArraySize(dllName) > MStaticArraySize(path)) {
        AW_LOG_WARNING(logger, "Python extension path is invalid or too long for bundled libusbK.");
        return NULL;
    }
    memcpy(path + directoryEnd, dllName, sizeof(dllName));
    return AwUsbkLoadAbsolutePath(allocator, logger, path, "bundled");
}

static HMODULE AwUsbkLoadPythonLibrary(AwBackend* backend) {
    AwLog* logger = &backend->logger;
    HMODULE hLib = NULL;
    if (!backend->config.useSystemLibusbK) {
        hLib = AwUsbkLoadBundledLibrary(backend->allocator, logger);
        if (hLib) {
            return hLib;
        }
    }

    hLib = LoadLibraryW(L"libusbK.dll");
    if (hLib) {
        AW_LOG_INFO(logger, "Loaded libusbK using the Windows DLL search path.");
        AwUsbkLogModulePath(backend->allocator, logger, hLib);
    }
    return hLib;
}
#endif

AwResult AwUsbkDeviceList_OpenBackend(AwBackend* backend, u32 timeoutMilliseconds) {
    AW_LOG_TRACE(&backend->logger, "AwUsbkDeviceList_OpenBackend");

    if (timeoutMilliseconds == 0) {
        timeoutMilliseconds = USB_TIMEOUT_DEFAULT_MILLISECONDS;
    }

#ifdef AW_PYTHON_EXTENSION
    HMODULE hLib = AwUsbkLoadPythonLibrary(backend);
#else
    HMODULE hLib = LoadLibraryA("libusbk.dll");
#endif
    if (!hLib) {
        AW_LOG_ERROR(&backend->logger, "Failed to load libusbk.dll - backend will be unavailable.");
        return (AwResult){.code=AW_RESULT_BACKEND_NOT_FOUND};
    }

    AwUsbkBackend* deviceList = MMallocZ(backend->allocator, sizeof(AwUsbkBackend));
    deviceList->hLib = hLib;

    #define LOAD_KFUNC(name) \
        deviceList->libk.name = (void*)GetProcAddress(hLib, #name); \
        if (!deviceList->libk.name) { \
            AW_LOG_ERROR(&backend->logger, "Failed to get proc address for " #name); \
            FreeLibrary(hLib); \
            MFree(backend->allocator, deviceList, sizeof(AwUsbkBackend)); \
            return (AwResult){.code=AW_RESULT_BACKEND_NOT_FOUND}; \
        }

    LOAD_KFUNC(LibK_GetVersion);
    LOAD_KFUNC(LstK_Init);
    LOAD_KFUNC(LstK_Free);
    LOAD_KFUNC(LstK_MoveNext);
    LOAD_KFUNC(UsbK_Init);
    LOAD_KFUNC(UsbK_Free);
    LOAD_KFUNC(UsbK_GetDescriptor);
    LOAD_KFUNC(UsbK_GetOverlappedResult);
    LOAD_KFUNC(UsbK_WritePipe);
    LOAD_KFUNC(UsbK_ReadPipe);
    LOAD_KFUNC(UsbK_AbortPipe);
    LOAD_KFUNC(UsbK_ResetDevice);
    #undef LOAD_KFUNC

    backend->self = deviceList;
    backend->close = AwUsbkDeviceList_Close_;
    backend->refreshList = AwUsbkDeviceList_RefreshList_;
    backend->needsRefresh = AwUsbkDeviceList_NeedsRefresh_;
    backend->releaseList = AwUsbkDeviceList_ReleaseList_;
    backend->openDevice = AwUsbkDeviceList_OpenDevice_;
    backend->closeDevice = AwUsbkDeviceList_CloseDevice_;
    deviceList->timeoutMilliseconds = timeoutMilliseconds;
    deviceList->allocator = backend->allocator;
    deviceList->logger = backend->logger;
    deviceList->backend = backend;
    AwUsbkDeviceList_LogLibKVersion(deviceList);
    return AwUsbkDeviceList_Open(deviceList);
}
