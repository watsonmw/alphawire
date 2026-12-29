#include <libusb.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "aw/aw-backend.h"
#include "aw/aw-util.h"
#include "aw/platform/libusb/aw-backend-libusb.h"

#define TEST_DEVICE_COUNT 12

struct libusb_device {
    size_t index;
};

struct libusb_device_handle {
    size_t index;
};

static struct libusb_device sDevices[TEST_DEVICE_COUNT];
static struct libusb_device_handle sHandles[TEST_DEVICE_COUNT];
static atomic_size_t sInterruptCalls[TEST_DEVICE_COUNT];
static size_t sCloseCalls[TEST_DEVICE_COUNT];
static size_t sReleaseCalls[TEST_DEVICE_COUNT];
static size_t sUnrefCalls[TEST_DEVICE_COUNT];

static struct libusb_endpoint_descriptor sEndpoints[] = {
    {.bEndpointAddress = 0x81, .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK, .wMaxPacketSize = 512},
    {.bEndpointAddress = 0x02, .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK, .wMaxPacketSize = 512},
    {.bEndpointAddress = 0x83, .bmAttributes = LIBUSB_TRANSFER_TYPE_INTERRUPT, .wMaxPacketSize = 64, .bInterval = 1},
};
static struct libusb_interface_descriptor sAlternateSetting = {
    .bInterfaceClass = USB_CLASS_STILL_IMAGE,
    .bInterfaceSubClass = USB_SUBCLASS_STILL_IMAGE,
    .bInterfaceProtocol = USB_PROTOCOL_PTP,
    .bNumEndpoints = 3,
    .endpoint = sEndpoints,
};
static struct libusb_interface sInterface = {
    .altsetting = &sAlternateSetting,
    .num_altsetting = 1,
};
static struct libusb_config_descriptor sConfiguration = {
    .bNumInterfaces = 1,
    .interface = &sInterface,
};

int LIBUSB_CALL libusb_open(libusb_device* device, libusb_device_handle** handle) {
    *handle = &sHandles[device->index];
    return 0;
}

int LIBUSB_CALL libusb_kernel_driver_active(libusb_device_handle* handle, int interfaceNumber) {
    (void)handle;
    (void)interfaceNumber;
    return 0;
}

int LIBUSB_CALL libusb_claim_interface(libusb_device_handle* handle, int interfaceNumber) {
    (void)handle;
    (void)interfaceNumber;
    return 0;
}

int LIBUSB_CALL libusb_get_active_config_descriptor(libusb_device* device,
                                                       struct libusb_config_descriptor** config) {
    (void)device;
    *config = &sConfiguration;
    return 0;
}

void LIBUSB_CALL libusb_free_config_descriptor(struct libusb_config_descriptor* config) {
    (void)config;
}

libusb_device* LIBUSB_CALL libusb_ref_device(libusb_device* device) {
    return device;
}

void LIBUSB_CALL libusb_unref_device(libusb_device* device) {
    sUnrefCalls[device->index]++;
}

int LIBUSB_CALL libusb_interrupt_transfer(libusb_device_handle* handle, unsigned char endpoint,
                                            unsigned char* data, int length, int* transferred,
                                            unsigned int timeout) {
    (void)endpoint;
    (void)data;
    (void)length;
    (void)timeout;
    atomic_fetch_add(&sInterruptCalls[handle->index], 1);
    *transferred = 0;
    struct timespec delay = {0, 1000000};
    nanosleep(&delay, NULL);
    return LIBUSB_ERROR_TIMEOUT;
}

int LIBUSB_CALL libusb_release_interface(libusb_device_handle* handle, int interfaceNumber) {
    (void)interfaceNumber;
    sReleaseCalls[handle->index]++;
    return 0;
}

void LIBUSB_CALL libusb_close(libusb_device_handle* handle) {
    sCloseCalls[handle->index]++;
}

static b32 WaitForInterrupt(size_t index) {
    struct timespec delay = {0, 1000000};
    for (int i = 0; i < 100; ++i) {
        if (atomic_load(&sInterruptCalls[index]) > 0) {
            return TRUE;
        }
        nanosleep(&delay, NULL);
    }
    return FALSE;
}

int main(void) {
    MAllocator allocator = {0};
    Aw_InitDefaultAllocator(&allocator);

    AwBackend backend = {0};
    AwLibusbDeviceList list = {0};
    list.allocator = &allocator;
    list.backend = &backend;
    list.timeoutMilliseconds = 100;

    AwDeviceInfo deviceInfos[TEST_DEVICE_COUNT] = {0};
    AwDevice devices[TEST_DEVICE_COUNT] = {0};

    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        sDevices[i].index = i;
        sHandles[i].index = i;
        AwLibusbDeviceInfo* info = MArrayAddPtr(&allocator, list.deviceList);
        info->device = libusb_ref_device(&sDevices[i]);
        deviceInfos[i].backendType = AW_BACKEND_LIBUSB;
        deviceInfos[i].backendId = (u32)i;
        AwDevice* device = &devices[i];
        if (AwLibusbDeviceList_OpenDevice(&list, &deviceInfos[i], &device).code != AW_RESULT_OK) {
            fprintf(stderr, "libusb device %zu failed to open\n", i);
            return 1;
        }
        if (!WaitForInterrupt(i)) {
            fprintf(stderr, "libusb event thread for device %zu did not start\n", i);
            return 1;
        }
    }

    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        if (list.openDevices.data[i] != devices[i].device) {
            fprintf(stderr, "libusb state for device %zu moved when the state array grew\n", i);
            return 1;
        }
    }

    AwLibusbDeviceList_ReleaseList(&list);
    AwDevice* stale = NULL;
    if (AwLibusbDeviceList_OpenDevice(&list, &deviceInfos[0], &stale).code != AW_RESULT_PARAM_ERROR) {
        fprintf(stderr, "libusb accepted an index after discovery was released\n");
        return 1;
    }
    if (AwLibusbDeviceList_CloseDevice(&list, &devices[1]).code != AW_RESULT_OK) {
        fprintf(stderr, "explicit libusb device close failed\n");
        return 1;
    }
    if (AwLibusbDeviceList_Close(&list).code != AW_RESULT_OK) {
        fprintf(stderr, "libusb device-list close failed\n");
        return 1;
    }

    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        if (sCloseCalls[i] != 1 || sReleaseCalls[i] != 1 || sUnrefCalls[i] != 2) {
            fprintf(stderr, "libusb device %zu was not closed exactly once\n", i);
            return 1;
        }
    }
    return 0;
}