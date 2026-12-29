#include "aw/platform/ip/aw-backend-ip.h"
#include "aw/aw-util.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static b32 sawSshError;
static b32 sawReady;

static void CheckLog(AwLog* logger, AwLogLevel level, const char* message) {
    (void)logger;
    if (!strstr(message, "SSH")) {
        return;
    }
    assert(!strstr(message, "dummy") && !strstr(message, "test") && !strstr(message, "SHA256:"));
    if (level == AW_LOG_LEVEL_ERROR) {
        sawSshError = TRUE;
    }
    if (strstr(message, "channels ready")) {
        sawReady = TRUE;
    }
}

int main(int argc, char** argv) {
    assert(argc == 4);
    const char* scenario = argv[3];
    MAllocator allocator = {0};
    Aw_InitDefaultAllocator(&allocator);
    AwDeviceList list = {.timeoutMilliseconds=500};
    list.logger.level = AW_LOG_LEVEL_DEBUG;
    list.logger.logFunc = CheckLog;
    assert(AwDeviceList_Open(&list, &allocator));
    AwDeviceInfo info = {.backendType=AW_BACKEND_IP, .ipAddress=MStrMakeStaticCStr("127.0.0.1"), .sshRequired=TRUE};
    AwDevice* device = NULL;
    assert(AwDeviceList_OpenDevice(&list, &info, &device).code == AW_RESULT_SSH_REQUIRED);
    assert(AwIp_OpenDevice(&list, &info, NULL, &device).code == AW_RESULT_SSH_REQUIRED);
    const u8 guid[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    AwIpParams direct = {.pairingGuid = guid};
    assert(AwIp_OpenDevice(&list, &info, &direct, &device).code == AW_RESULT_SSH_REQUIRED);
    info.sshRequired = FALSE; // Explicit settings override unauthenticated discovery.
    AwIpParams settings = {"test", "dummy", argv[2], (u16)atoi(argv[1]), NULL, NULL};
    if (strcmp(scenario, "success") == 0) {
        settings.pairingGuid = guid;
        settings.pairingName = "Studio α 📷";
    }
    if (strcmp(scenario, "probe") == 0) {
        AwSshFingerprint fingerprint;
        assert(AwIp_GetSshFingerprint(MStrViewFromStr(info.ipAddress), settings.sshPort, &fingerprint).code == AW_RESULT_OK);
        assert(strcmp(fingerprint.value, argv[2]) == 0);
        AwDeviceList_Close(&list);
        return 0;
    }
    AwResult result = AwIp_OpenDevice(&list, &info, &settings, &device);
    assert(sawSshError == (result.code != AW_RESULT_OK));
    assert(sawReady == (result.code == AW_RESULT_OK));
    if (strcmp(scenario, "pin") == 0) {
        assert(result.code == AW_RESULT_SSH_HOST_KEY_FAILED);
    } else if (strcmp(scenario, "login") == 0) {
        assert(result.code == AW_RESULT_SSH_LOGIN_FAILED);
    } else if (strcmp(scenario, "forward") == 0) {
        assert(result.code == AW_RESULT_SSH_FORWARD_FAILED);
    } else {
        assert(result.code == AW_RESULT_OK);
        AwPtpEventArray events = {0};
        u64 start = MTimerMilliseconds();
        assert(device->transport.readEvents(device, 0, &allocator, &events).code == AW_RESULT_TIMEOUT);
        assert(MTimerMilliseconds() - start < 100);

        AwPtpRequestHeader request = {.OpCode=0x1001, .TransactionId=1};
        AwPtpResponseHeader response = {0};
        u8 data[256];
        size_t size = 0;
        start = MTimerMilliseconds();
        result = device->transport.sendAndRecv(device, &request, NULL, 0, &response, data, sizeof(data), &size);
        if (strcmp(scenario, "loss") == 0) {
            assert(result.code == AW_RESULT_CONNECTION_CLOSED);
        } else if (strcmp(scenario, "timeout") == 0) {
            assert(result.code == AW_RESULT_TIMEOUT && MTimerMilliseconds() - start < 1000);
            assert(device->disconnected);
            request.TransactionId++;
            result = device->transport.sendAndRecv(device, &request, NULL, 0, &response, data, sizeof(data), &size);
            assert(result.code == AW_RESULT_CONNECTION_CLOSED);
            assert(device->transport.readEvents(device, 0, &allocator, &events).code == AW_RESULT_CONNECTION_CLOSED);
        } else {
            assert(result.code == AW_RESULT_OK && size == 4 && memcmp(data, "test", 4) == 0);
            assert(device->transport.readEvents(device, 0, &allocator, &events).code == AW_RESULT_OK);
            assert(events.size == 1 && events.data[0].code == 0x4002 && events.data[0].param1 == 42);
        }
        MArrayFree(&allocator, events);
        assert(AwDeviceList_CloseDevice(&list, device).code == AW_RESULT_OK);
    }
    assert(!list.openDevices.size);
    AwDeviceList_Close(&list);
    return 0;
}
