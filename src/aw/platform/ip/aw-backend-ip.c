#include "aw/platform/ip/aw-backend-ip.h"

#include "ip-stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mlib/msock.h"
#include "mlib/mxml.h"
#include "mlib/utf8.h"

#include "aw/platform/ip/http-client.h"
#include "aw/platform/usb-const.h"
#include "aw/aw-device-list.h"

#ifndef _WIN32
    #include <arpa/inet.h>
    #include <netdb.h>
    #include <unistd.h>
#endif

typedef enum PTPIpPacketTypes {
    PTPIP_TYPE_INIT_COMMAND_REQUEST = 0x1,
    PTPIP_TYPE_INIT_COMMAND_ACK = 0x2,
    PTPIP_TYPE_INIT_EVENT_REQUEST = 0x3,
    PTPIP_TYPE_INIT_EVENT_ACK = 0x4,
    PTPIP_TYPE_INIT_FAIL = 0x5,
    PTPIP_TYPE_CMD_REQUEST = 0x6,
    PTPIP_TYPE_CMD_RESPONSE = 0x7,
    PTPIP_TYPE_EVENT = 0x8,
    PTPIP_TYPE_DATA_PACKET_START = 0x9,
    PTPIP_TYPE_DATA_PACKET = 0xa,
    PTPIP_TYPE_DATA_PACKET_CANCEL = 0xb,
    PTPIP_TYPE_DATA_PACKET_END = 0xc,
    PTPIP_TYPE_PROBE_PACKET_REQ = 0xd,
    PTPIP_TYPE_PROBE_PACKET_RES = 0xe
} PTPIpPacketTypes;

typedef enum PTPIpInitFailError {
    PTPIP_FAIL_REJECTED_INITIATOR = 0x00000001,
    PTPIP_FAIL_BUSY = 0x00000002,
    PTPIP_FAIL_UNSPECIFIED = 0x00000003,
    PTPIP_FAIL_INVALID_GUID = 0x00000004,
} PTPIpInitFailError;


// SSDP Multicast IP address is 239.255.255.250
#define SSDP_MULTICAST_ADDR 0xEFFFFFFA

static const char * AwIp_GetInitFailErrorString(u32 failureCode) {
    switch (failureCode) {
        case PTPIP_FAIL_REJECTED_INITIATOR:
            return "Connection rejected for client (is it paired?).";
        case PTPIP_FAIL_BUSY:
            return "Currently busy and cannot accept new connections (e.g. maximum sessions reached).";
        case PTPIP_FAIL_UNSPECIFIED:
            return "A general error occurred during init phase";
        case PTPIP_FAIL_INVALID_GUID:
            return "The GUID provided is invalid or not recognized";
        default:
            return "Unknown failure code";
    }
}

typedef struct {
    AwIpStreams streams;
    u32 sessionId;
    u32 timeoutMilliseconds;
    MMemIO eventMem;
} AwIpDevice;

typedef struct {
    struct sockaddr_in from;
    MMemIO data;
    int parsedBytes;
} AwSdpRecvBuf;

typedef struct {
    MArray(AwIpDevice*) openDevices;
    MSock discoverySock;
    MArray(AwSdpRecvBuf) sdpRecvBuf;
    u64 discoveryStartTime;
    b32 isDiscoveryInProgress;
    u32 timeoutMilliseconds;
    MAllocator* allocator;
    AwLog logger;
} AwPtpIpBackend;

static void AwIp_ClearSdpRecvBufs(AwPtpIpBackend* backend) {
    MArrayEachPtr(backend->sdpRecvBuf, it) {
        MMemFree(&it.p->data);
    }
    MArrayFree(backend->allocator, backend->sdpRecvBuf);
}

static AwResult AwIp_ReleaseList(AwPtpIpBackend* backend) {
    return (AwResult){.code=AW_RESULT_OK};
}

static b32 AwIp_NeedsRefresh(AwPtpIpBackend* backend) {
    return FALSE;
}

static AwResult AwIp_CloseDevice(AwPtpIpBackend* backend, AwDevice* device) {
    AW_TRACE("AwIp_CloseDevice");
    AwIpDevice* dev = (AwIpDevice*)device->device;
    if (dev == NULL) {
        return (AwResult){.code=AW_RESULT_OK};
    }
    AwIp_CloseStreams(&dev->streams);

    // Free event buffer if allocated
    MMemFree(&dev->eventMem);

    MArrayEachPtr(backend->openDevices, it) {
        if (*it.p == dev) {
            MArrayRemoveIndex(backend->openDevices, it.i);
            break;
        }
    }
    MFree(backend->allocator, dev, sizeof(AwIpDevice));
    device->device = NULL;
    return (AwResult){.code=AW_RESULT_OK};
}

static AwResult AwIp_Close(AwPtpIpBackend* backend) {
    AW_TRACE("AwIp_Close");
    while (MArraySize(backend->openDevices) > 0) {
        AwDevice device = {0};
        device.device = MArrayLast(backend->openDevices);
        AwIp_CloseDevice(backend, &device);
    }
    AwIp_ReleaseList(backend);
    AwIp_ClearSdpRecvBufs(backend);
    MArrayFree(backend->allocator, backend->openDevices);
    MSockClose(backend->discoverySock);
    MSockDeinit();
    return (AwResult){.code=AW_RESULT_OK};
}

static void* AwDeviceIp_ReallocBuffer(AwDevice* self, AwBufferType type, void* dataMem, size_t dataOldSize, size_t dataNewSize) {
    size_t headerSize = sizeof(PTPContainerHeader);
    size_t dataSize = dataNewSize + headerSize;
    if (dataMem) {
        u8* mem = ((u8*)dataMem)-headerSize;
        MFree(self->transport.allocator, mem, dataOldSize + headerSize); dataMem = NULL;
    }
    dataMem = MMallocZ(self->transport.allocator, dataSize);
    return ((u8*)dataMem) + headerSize;
}

static void AwDeviceIp_FreeBuffer(AwDevice* self, AwBufferType type, void* dataMem, size_t dataOldSize) {
    size_t headerSize = sizeof(PTPContainerHeader);
    size_t dataSize = dataOldSize + headerSize;
    if (dataMem) {
        u8* mem = ((u8*)dataMem)-headerSize;
        MFree(self->transport.allocator, mem, dataSize); dataMem = NULL;
    }
}

static int ReadBytesIntoBuffer(AwIpStream* stream, MMemIO* in, MMemIO* inRead, u32 bytesToRead) {
    i32 bytesRead = in->size - inRead->size;
    while (bytesToRead > (u32)bytesRead) {
        if (stream->deadline && MTimerMilliseconds() >= stream->deadline) {
            return -1;
        }
        i32 memSize = in->capacity - in->size;
        if (memSize < 1024) {
            MMemGrowBytes(in, 1024);
            inRead->mem = in->mem;
            inRead->capacity = in->capacity;
            memSize = in->capacity - in->size;
        }
        char* mem = (char*)(in->mem + in->size);
        int r = AwIp_Read(stream, mem, memSize);
        if (r == -1 || r == 0) {
            return r;
        }
        bytesRead += r;
        in->size += r;
    }
    return 1;
}

// PTP IP example packets:
//
// Send1: SDIO_Connect request
// 1e 00 00 00 06 00 00 00 01 00 00 00 01 92 04 00 | 00 00 02 00 00 00 00 00 00 00 00 00 00 00
// <len      > <cmd req  > <dataphase> <op > <tid  |     > <param1   > <param2   > <param3   >
//
// Recv1: SDIO_Connect response1
// 14 00 00 00 09 00 00 00 04 00 00 00 08 00 00 00 | 00 00 00 00
// <len      > <datastart> <tid      > <data len64 |           >
//
// Recv2: SDIO_Connect response2
// 14 00 00 00 0a 00 00 00 04 00 00 00 00 00 00 00 | 00 00 00 00 0c 00 00 00 0c 00 00 00 04 00 00 00 | 0e 00 00 00 07 00 00 00 01 20 04 00 00 00
// <len      > <data more> <tid      > <data       |           > <len      > <data end > <tid      > | <len      > <cmd   res> <res> <tid      >
//

static AwResult AwDeviceIp_SendAndRecv(AwDevice* self, AwPtpRequestHeader* request, u8* dataIn, size_t dataInSize,
                                        AwPtpResponseHeader* response, u8* dataOut, size_t dataOutSize,
                                        size_t* actualDataOutSize) {
    if (self->disconnected) {
        return (AwResult){.code=AW_RESULT_CONNECTION_CLOSED};
    }
    if (dataInSize > (size_t)U32_MAX - 12) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }

    AwIpDevice* dev = (AwIpDevice*)self->device;
    dev->streams.command.deadline = MTimerMilliseconds() + dev->timeoutMilliseconds;
    MAllocator* allocator = self->transport.allocator;
    AwResult error = {AW_RESULT_OK, PTP_OK};

    MMemIO in = {0};
    MMemIO out;
    MMemInitEmpty(&out, allocator);

    // 1. Send request packet
    u32 packetLen = 4 + 4 + 4 + 2 + 4 + (request->NumParams * 4);
    MMemWriteU32LE(&out, packetLen);
    MMemWriteU32LE(&out, PTPIP_TYPE_CMD_REQUEST);
    MMemWriteU32LE(&out, dataInSize == 0 ? 1 : 2);
    MMemWriteU16LE(&out, request->OpCode);
    MMemWriteU32LE(&out, request->TransactionId);
    for (u32 i = 0; i < request->NumParams; ++i) {
        MMemWriteU32LE(&out, request->Params[i]);
    }
    int s = AwIp_WriteAll(&dev->streams.command, out.mem, out.size);
    if (s == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (s == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }

    // 2. Send data packets if needed
    if (dataInSize > 0) {
        // Send data packet start, data / end
        MMemReset(&out);
        MMemWriteU32LE(&out, 4 + 4 + 4 + 8);
        MMemWriteU32LE(&out, PTPIP_TYPE_DATA_PACKET_START);
        MMemWriteU32LE(&out, request->TransactionId);
        MMemWriteU64LE(&out, dataInSize);
        MMemWriteU32LE(&out, 4 + 4 + 4 + (u32)dataInSize);
        MMemWriteU32LE(&out, PTPIP_TYPE_DATA_PACKET);
        MMemWriteU32LE(&out, request->TransactionId);
        MMemWriteU8CopyN(&out, dataIn, (u32)dataInSize);
        MMemWriteU32LE(&out, 4 + 4 + 4);
        MMemWriteU32LE(&out, PTPIP_TYPE_DATA_PACKET_END);
        MMemWriteU32LE(&out, request->TransactionId);
        s = AwIp_WriteAll(&dev->streams.command, out.mem, out.size);
        if (s <= 0) {
            error.code = s == 0 ? AW_RESULT_CONNECTION_CLOSED : AW_RESULT_TIMEOUT;
            goto exitWithError;
        }
    }

    MMemFree(&out);

    // 3. Receive Response(s)
    MMemInitAlloc(&in, allocator, 64 * 1024);

    MMemIO inRead = {in.mem, 0, in.capacity};
    u64 transferLen = 0;
    u8* dataOutCurrent = dataOut;
    i64 dataRemaining = (i64)dataOutSize;

    while (TRUE) {
        int r = ReadBytesIntoBuffer(&dev->streams.command, &in, &inRead, 8);
        if (r == MSOCK_ERROR) {
            error.code = AW_RESULT_TIMEOUT;
            goto exitWithError;
        } else if (r == 0) {
            error.code = AW_RESULT_CONNECTION_CLOSED;
            goto exitWithError;
        }

        u32 responseLen, responseType;
        MMemReadU32LE(&inRead, &responseLen);
        MMemReadU32LE(&inRead, &responseType);
        if (responseLen < 8) {
            error.code = AW_RESULT_MALFORMED_RESPONSE;
            goto exitWithError;
        }

        u32 payloadLen = responseLen - 8;
        r = ReadBytesIntoBuffer(&dev->streams.command, &in, &inRead, payloadLen);
        inRead.mem = in.mem;
        if (r == MSOCK_ERROR) {
            error.code = AW_RESULT_TIMEOUT;
            goto exitWithError;
        } else if (r == 0) {
            error.code = AW_RESULT_CONNECTION_CLOSED;
            goto exitWithError;
        }

        i32 bytesReadAfterPacket = in.size - responseLen;  // could be partial PTP packet
        if (responseType == PTPIP_TYPE_CMD_RESPONSE) {
            // Read u16 OpCode and u32 transaction id
            if (payloadLen >= 6 && payloadLen <= 6 + sizeof(response->Params)) {
                u16 responseCode;
                u32 transactionId;
                MMemReadU16LE(&inRead, &responseCode);
                MMemReadU32LE(&inRead, &transactionId);
                response->ResponseCode = responseCode;
                // Read any params as well
                if (payloadLen > 6) {
                    u32 numParams = (payloadLen - 6) / 4;
                    for (u32 i = 0; i < numParams; ++i) {
                        u32 param = 0;
                        MMemReadU32LE(&inRead, &param);
                        response->Params[i] = param;
                    }
                }
            } else {
                error.code = AW_RESULT_MALFORMED_RESPONSE;
                goto exitWithError;
            }
            break;
        } else if (responseType == PTPIP_TYPE_DATA_PACKET_START) {
            if (payloadLen >= 12) {
                u32 transactionId;
                MMemReadU32LE(&inRead, &transactionId);
                MMemReadU64LE(&inRead, &transferLen);

                if (transferLen > (u64)dataOutSize) {
                    AW_WARNING_F("Response data size: %llu but buffer out only: %llu", transferLen, (u64)dataOutSize);
                }
            } else {
                error.code = AW_RESULT_MALFORMED_RESPONSE;
                goto exitWithError;
            }
        } else if (responseType == PTPIP_TYPE_DATA_PACKET) {
            if (payloadLen >= 4) {
                u32 transactionId;
                MMemReadU32LE(&inRead, &transactionId);
                payloadLen -= 4;

                if (payloadLen > 0) {
                    if (dataRemaining >= payloadLen) {
                        MMemReadU8CopyN(&inRead, (u8*)dataOutCurrent, payloadLen);
                        dataRemaining -= payloadLen;
                        dataOutCurrent += payloadLen;
                    }
                }
            } else {
                error.code = AW_RESULT_MALFORMED_RESPONSE;
                goto exitWithError;
            }
        } else if (responseType == PTPIP_TYPE_DATA_PACKET_END) {
            if (payloadLen == 4) {
                u32 transactionId;
                MMemReadU32LE(&inRead, &transactionId);
            } else {
                error.code = AW_RESULT_MALFORMED_RESPONSE;
                goto exitWithError;
            }
        } else {
            error.code = AW_RESULT_MALFORMED_RESPONSE;
            goto exitWithError;
        }

        // Copy partial packet
        if (bytesReadAfterPacket > 0) {
            memmove(in.mem, (u8*)in.mem + responseLen, bytesReadAfterPacket);
            in.size = bytesReadAfterPacket;
            inRead.size = 0;
        } else if (in.size == inRead.size) {
            in.size = 0;
            inRead.size = 0;
        }
    }

    *actualDataOutSize = dataOutCurrent - dataOut;
    MMemFree(&in);

    if (response->ResponseCode == PTP_OK) {
        return (AwResult){.code=AW_RESULT_OK,.ptp=PTP_OK};
    } else {
        return (AwResult){.code=AW_RESULT_PTP_FAILURE,.ptp=response->ResponseCode};
    }

exitWithError:
    if (error.code == AW_RESULT_TIMEOUT) {
        // A late response could be mistaken for the next command's reply.
        // Wake any event reader, leaving socket and SSH cleanup to CloseDevice.
        self->disconnected = TRUE;
        shutdown(dev->streams.command.socket, 2);
        if (dev->streams.event.socket != dev->streams.command.socket) {
            shutdown(dev->streams.event.socket, 2);
        }
        AW_ERROR_F("PTP/IP command 0x%04x timed out over %s. Reopen the device to continue",
                   (unsigned)request->OpCode, dev->streams.command.ssh ? "SSH" : "TCP");
    }
    MMemFree(&out);
    MMemFree(&in);
    return error;
}

// TODO fix PtpResult it's really two things AW error + PTP error code
static AwResult AwDeviceIp_ReadEvents(AwDevice* self, int timeoutMilliseconds, MAllocator* alloc, AwPtpEventArray* outEvents) {
    if (!outEvents) {
        return (AwResult){.code=AW_RESULT_UNSUPPORTED};
    }
    b32 gotEvent = FALSE;

    AwIpDevice* dev = (AwIpDevice*)self->device;
    if (!dev) {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }
    AwIpStream* event = &dev->streams.event;
    event->deadline = timeoutMilliseconds > 0 ? MTimerMilliseconds() + timeoutMilliseconds : 0;
    MMemIO* in = &dev->eventMem;
    MMemIO cursor = {in->mem, 0, in->capacity};
    u32 consumed = 0;
    int r;
    for (;;) {
        // Prevent a continuous event stream from monopolizing a zero-timeout poll.
        if (consumed >= 65536) {
            r = -1;
            break;
        }
        r = ReadBytesIntoBuffer(event, in, &cursor, 8);
        if (r <= 0) {
            break;
        }
        u32 length, type;
        MMemReadU32LE(&cursor, &length);
        MMemReadU32LE(&cursor, &type);
        if (length < 8 || length > 65536 || (type == PTPIP_TYPE_EVENT && length < 14)) {
            MMemReset(in);
            return (AwResult){.code=AW_RESULT_MALFORMED_RESPONSE};
        }
        r = ReadBytesIntoBuffer(event, in, &cursor, length - 8);
        if (r <= 0) {
            break;
        }
        if (type == PTPIP_TYPE_EVENT) {
            AwPtpEvent* out = MArrayAddPtrZ(alloc, *outEvents);
            u16 code;
            u32 transaction;
            MMemReadU16LE(&cursor, &code);
            MMemReadU32LE(&cursor, &transaction);
            out->code = code;
            out->size = length - 8;
            if (length >= 18) {
                MMemReadU32LE(&cursor, &out->param1);
            }
            if (length >= 22) {
                MMemReadU32LE(&cursor, &out->param2);
            }
            if (length >= 26) {
                MMemReadU32LE(&cursor, &out->param3);
            }
            gotEvent = TRUE;
            event->deadline = 0;
        }
        consumed += length;
        cursor.size = consumed;
    }
    // Commit only complete packets, retaining any partial header or payload.
    in->size -= consumed;
    memmove(in->mem, in->mem + consumed, in->size);
    if (gotEvent) {
        return (AwResult){.code=AW_RESULT_OK};
    }
    return (AwResult){.code=r == 0 ? AW_RESULT_CONNECTION_CLOSED : AW_RESULT_TIMEOUT};
}

AwResult AwIp_OpenDevice(AwDeviceList* self, AwDeviceInfo* deviceInfo,
                         const AwIpParams* params, AwDevice** deviceOut) {
    if (deviceInfo->backendType != AW_BACKEND_IP) {
        return (AwResult){.code = AW_RESULT_PARAM_ERROR};
    }
    return AwDeviceList_OpenDeviceWithParams(self, deviceInfo, (void*)params, deviceOut);
}

static AwResult AwIp_OpenDevice_(AwBackend* backend, AwDeviceInfo* deviceInfo,
                                 void* backendParams, AwDevice** deviceOut) {
    const AwIpParams* params = backendParams;
    AwPtpIpBackend* self = backend->self;
    AW_TRACE("AwIp_OpenDevice");
    MMemIO out = {0};
    MMemIO in = {0};
    AwResult error = {AW_RESULT_OK };

    b32 useSsh = params && (params->sshUsername || params->sshPassword || params->sshFingerprint || params->sshPort);
    if (!useSsh && deviceInfo->sshRequired) {
        return (AwResult){.code=AW_RESULT_SSH_REQUIRED};
    }
    const char* pairingName = params && params->pairingName ? params->pairingName : "AlphaWire";
    u16 friendlyName[255];
    u32 nameLen = (u32)UTF8_ConvertToUTF16(pairingName, strlen(pairingName), friendlyName, MStaticArraySize(friendlyName));
    if (!nameLen) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }
    if (!useSsh && deviceInfo->pairingRequired) {
        AW_INFO_F("For first pairing, open the pairing menu on the camera before connecting and approve %s.", pairingName);
    }
    AwIpDevice dev = {0};
    dev.timeoutMilliseconds = self->timeoutMilliseconds;
    error.code = AwIp_OpenCommand(&dev.streams, MStrViewFromStr(deviceInfo->ipAddress), useSsh ? params : NULL,
                                  &self->logger);
    if (error.code != AW_RESULT_OK) {
        goto exitWithError;
    }

    // Init Command Request (Type 1)
    u8 guid[16] = "AlphaWire PTP IP";
    if (params && params->pairingGuid) {
        memcpy(guid, params->pairingGuid, sizeof(guid));
    }
    u32 initCmdPacketLen = 8 + 16 + (nameLen + 1) * 2 + 4;

    MMemInitEmpty(&out, self->allocator);
    MMemWriteU32LE(&out, initCmdPacketLen);
    MMemWriteU32LE(&out, PTPIP_TYPE_INIT_COMMAND_REQUEST);
    MMemWriteU8CopyN(&out, guid, sizeof(guid));
    
    // Friendly name as UTF-16LE
    for (u32 i = 0; i < nameLen; i++) {
        MMemWriteU16LE(&out, friendlyName[i]);
    }
    MMemWriteU16LE(&out, 0); // Null terminator
    MMemWriteU32LE(&out, 0x00010000); // Protocol version
    
    int s = AwIp_WriteAll(&dev.streams.command, out.mem, out.size);
    if (s == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (s == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }

    MMemFree(&out);

    MMemInitAlloc(&in, self->allocator, 1024);
    MMemIO inRead = {in.mem, 0, in.capacity};

    // Wait for Init Command Ack
    int r = ReadBytesIntoBuffer(&dev.streams.command, &in, &inRead, 8);
    if (r == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (r == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }

    u32 responseLen, responseType;
    MMemReadU32LE(&inRead, &responseLen);
    MMemReadU32LE(&inRead, &responseType);
    if (responseLen < 12 || responseLen > 65536) {
        error.code = AW_RESULT_MALFORMED_RESPONSE;
        goto exitWithError;
    }

    u32 payloadLen = responseLen - 8;
    r = ReadBytesIntoBuffer(&dev.streams.command, &in, &inRead, payloadLen);
    if (r == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (r == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }

    if (responseType != PTPIP_TYPE_INIT_COMMAND_ACK) {
        if (responseType == PTPIP_TYPE_INIT_FAIL) {
            u32 failureCode = 0;
            MMemReadU32LE(&inRead, &failureCode);
            AW_ERROR_F("AwIp_OpenDevice init fail: %s (0x%08x)", AwIp_GetInitFailErrorString(failureCode),
                failureCode);
            error.code = AW_RESULT_PTP_FAILURE;
            error.ptp = failureCode;
            goto exitWithError;
        } else {
            AW_ERROR_F("AwIp_OpenDevice unexpected init response packet type: 0x%08x", responseType);
            error.code = AW_RESULT_MALFORMED_RESPONSE;
            goto exitWithError;
        }
    }
    
    MMemReadU32LE(&inRead, &dev.sessionId);

    error.code = AwIp_OpenEvent(&dev.streams, &self->logger);
    if (error.code != AW_RESULT_OK) {
        goto exitWithError;
    }

    // Init Event Request
    MMemInitEmpty(&out, self->allocator);
    MMemWriteU32LE(&out, 12); // Length: 8 (header) + 4 (sessionId)
    MMemWriteU32LE(&out, PTPIP_TYPE_INIT_EVENT_REQUEST);
    MMemWriteU32LE(&out, dev.sessionId);

    s = AwIp_WriteAll(&dev.streams.event, out.mem, out.size);
    if (s == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (s == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }
    MMemFree(&out);

    MMemReset(&in);
    MMemReset(&inRead);

    // Wait for Init Event Ack
    r = ReadBytesIntoBuffer(&dev.streams.event, &in, &inRead, 8);
    if (r == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (r == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }

    MMemReadU32LE(&inRead, &responseLen);
    MMemReadU32LE(&inRead, &responseType);
    if (responseLen != 8) {
        error.code = AW_RESULT_MALFORMED_RESPONSE;
        goto exitWithError;
    }

    if (responseType != PTPIP_TYPE_INIT_EVENT_ACK) {
        error.code = AW_RESULT_MALFORMED_RESPONSE;
        goto exitWithError;
    }

    AwIpDevice* newDev = MMallocZ(self->allocator, sizeof(AwIpDevice));
    if (!newDev) {
        error.code = AW_RESULT_TRANSPORT_ERROR;
        goto exitWithError;
    }
    // InitEventAck can arrive in the same read as the first event.
    u32 remaining = in.size - 8;
    memmove(in.mem, in.mem + 8, remaining);
    in.size = remaining;
    dev.eventMem = in;
    *newDev = dev;
    MArrayAdd(self->allocator, self->openDevices, newDev);
    AwDevice* device = *deviceOut;
    device->backendType = AW_BACKEND_IP;
    device->device = newDev;
    device->transport.allocator = self->allocator;
    device->transport.sendAndRecv = AwDeviceIp_SendAndRecv;
    device->transport.reallocBuffer = AwDeviceIp_ReallocBuffer;
    device->transport.freeBuffer = AwDeviceIp_FreeBuffer;
    device->transport.readEvents = AwDeviceIp_ReadEvents;
    device->transport.reset = NULL;
    device->transport.requiresSessionOpenClose = TRUE;
    device->logger = self->logger;
    device->disconnected = FALSE;
    if (useSsh) {
        AW_INFO("SSH command and event channels ready for PTP/IP");
    }
    return error;

exitWithError:
    if (useSsh && (error.code == AW_RESULT_TIMEOUT || error.code == AW_RESULT_CONNECTION_CLOSED ||
                   error.code == AW_RESULT_MALFORMED_RESPONSE)) {
        AW_ERROR_F("PTP/IP %s initialization over SSH failed (result %d)",
                   dev.streams.event.channel ? "event" : "command", error.code);
    }
    MMemFree(&out);
    MMemFree(&in);

    AwIp_CloseStreams(&dev.streams);
    return error;
}

static AwResult AwIp_RefreshList(AwPtpIpBackend* self, AwDeviceInfoArray* deviceList) {
    AW_TRACE("AwIp_RefreshList");

    self->isDiscoveryInProgress = TRUE;
    self->discoveryStartTime = MTimerMilliseconds();
    MSockClose(self->discoverySock);
    AwIp_ClearSdpRecvBufs(self);

    // SSDP Discovery
    self->discoverySock = MSockMakeUdpSocket();
    int broadcast = 1;
    MSockSetBroadcast(self->discoverySock, broadcast);
    MSockSetNonBlocking(self->discoverySock, TRUE);

    const char* msg =
        "M-SEARCH * HTTP/1.1\r\n"
        "HOST: 239.255.255.250:1900\r\n"
        "MAN: \"ssdp:discover\"\r\n"
        "ST: urn:schemas-sony-com:service:DigitalImaging:1\r\n"
        "MX: 2\r\n"
        "\r\n";

    int msgSize = (int)MCStrLen(msg);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(1900);
    addr.sin_addr.s_addr = htonl(SSDP_MULTICAST_ADDR);

    // Get all local IPv4 addresses and send M-SEARCH on each interface
    MArraySockInterface interfaces = {0};
    if (MSockGetInterfaces(self->allocator, &interfaces, MSockIfAddrFlag_IPV4)) {
        MArrayEachPtr(interfaces, it) {
            MSockInterface* iface = it.p;
            struct sockaddr_in* ip = (struct sockaddr_in*)&iface->addr;

            char ipStr[INET6_ADDRSTRLEN];
            if (inet_ntop(AF_INET, &ip->sin_addr, ipStr, sizeof(ipStr)) == NULL) {
                ipStr[0] = '\0';
            }

            AW_INFO_F("SSDP device search on interface: %s", ipStr);

            if (setsockopt(self->discoverySock, IPPROTO_IP, IP_MULTICAST_IF, (char*)&ip->sin_addr,
                sizeof(ip->sin_addr)) == MSOCK_ERROR) {
                AW_ERROR_F("Failed to set IP_MULTICAST_IF for %s: %d", ipStr, MSockGetLastOsError());
            }

            int sent = sendto(self->discoverySock, msg, msgSize, 0, (struct sockaddr*)&addr, sizeof(addr));
            if (sent == MSOCK_ERROR) {
                AW_ERROR_F("AwIp_RefreshList: sendto failed for %s with error %d", ipStr, MSockGetLastOsError());
            }
        }
    } else {
        AW_ERROR_F("MSockGetInterfaces failed: %d", MSockGetLastOsError());
        goto exitWithError;
    }
    MArrayFree(self->allocator, interfaces);

    return (AwResult){.code=AW_RESULT_OK};

exitWithError:
    MSockClose(self->discoverySock);
    self->isDiscoveryInProgress = FALSE;
    return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
}

static b32 AwIp_TryReadHttpHeaderLine(MStrView* response, MStrView* lineOut) {
    if (response->size == 0) {
        return FALSE;
    }

    u32 lineSize = 0;
    while (lineSize < response->size && response->str[lineSize] != '\r' && response->str[lineSize] != '\n') {
        ++lineSize;
    }

    if (lineSize == response->size) {
        return FALSE;
    }

    *lineOut = MStrViewLeft(*response, lineSize);

    u32 advance = lineSize;
    if (response->str[advance] == '\r' && advance + 1 < response->size && response->str[advance + 1] == '\n') {
        advance += 2;
    } else {
        advance += 1;
    }

    MStrViewAdvance(response, (i32)advance);
    return TRUE;
}

static b32 AwIp_ParseSsdpDiscoveryResponsePartial(MStrView response, MStrView* locationOut, MStrView* usnOut,
                                                  u32* parsedSizeOut, b32* messageDoneOut) {
    *locationOut = (MStrView){0};
    *usnOut = (MStrView){0};
    *parsedSizeOut = 0;
    *messageDoneOut = FALSE;

    MStrView line;
    MStrView parse = response;
    while (AwIp_TryReadHttpHeaderLine(&parse, &line)) {
        *parsedSizeOut = response.size - parse.size;

        line = MStrViewTrimWhitespace(line);
        if (line.size == 0) {
            *messageDoneOut = TRUE;
            if (!MStrViewIsEmpty(*locationOut) && !MStrViewIsEmpty(*usnOut)) {
                return TRUE;
            } else {
                return FALSE;
            }
        }

        i32 colon = MStrViewFindChar(line, ':');
        if (colon <= 0) {
            continue;
        }

        MStrView name = MStrViewTrimWhitespace(MStrViewLeft(line, (u32)colon));
        MStrView value = MStrViewTrimWhitespace(MStrViewSub(line, colon + 1, -1));

        if (MStrViewEqIgnoreCaseC(name, "location")) {
            *locationOut = value;
        } else if (MStrViewEqIgnoreCaseC(name, "usn")) {
            *usnOut = value;
        }
    }

    if (!MStrViewIsEmpty(*locationOut) && !MStrViewIsEmpty(*usnOut)) {
        return TRUE;
    } else {
        return FALSE;
    }
}

static b32 AwIp_SockAddrInEq(const struct sockaddr_in* a, const struct sockaddr_in* b) {
    return a->sin_family == b->sin_family
        && a->sin_port == b->sin_port
        && a->sin_addr.s_addr == b->sin_addr.s_addr;
}

static AwSdpRecvBuf* AwIp_GetSdpRecvBuf(AwPtpIpBackend* self, const struct sockaddr_in* from) {
    MArrayEachPtr(self->sdpRecvBuf, it) {
        if (AwIp_SockAddrInEq(&it.p->from, from)) {
            return it.p;
        }
    }

    return NULL;
}

static AwSdpRecvBuf* AwIp_FindFreeRecvBuf(AwPtpIpBackend* self) {
    for (size_t i = MArraySize(self->sdpRecvBuf); i > 0; --i) {
        struct sockaddr_in* s = &self->sdpRecvBuf.data[i - 1].from;
        if (s->sin_addr.s_addr == 0 && s->sin_family == 0 && s->sin_port == 0) {
            return self->sdpRecvBuf.data + i - 1;
        }
    }

    AwSdpRecvBuf* recvBuf = MArrayAddPtrZ(self->allocator, self->sdpRecvBuf);
    MMemInitAlloc(&recvBuf->data, self->allocator, 1 << 16);
    return recvBuf;
}

static void AwIp_FreeSdpRecvBuf(AwPtpIpBackend* self, AwSdpRecvBuf* recvBuf) {
    MMemFree(&recvBuf->data);
    MArrayRemovePtr(self->sdpRecvBuf, recvBuf);
}

typedef struct {
    MStrView name;
    MStrView manufacturer;
    MStrView serial;
    MStrView macAddress;
    MStrView descriptor;
    b32 sshRequired;
    b32 pairing;
} SonyDiscovery;

static MStrView LocalName(MStrView name) {
    i32 colon = MStrViewFindChar(name, ':');
    return MStrViewSub(name, colon + 1, -1);
}

static void ParseDiscoveryXml(MStrView xml, SonyDiscovery* result, b32 serviceDocument) {
    MXml parser;
    MXml_Init(&parser, xml);
    MStrView tags[64];
    int depth = 0;
    b32 digitalImaging = FALSE;
    MStrView path = {0};
    for (;;) {
        const char* start = parser.cur;
        MXmlToken token = MXml_NextToken(&parser);
        if (parser.cur == start || token.type == MXmlTokenType_EOF || token.type == MXmlTokenType_ERROR) {
            return;
        }
        if (token.type == MXmlTokenType_TAG_START) {
            if (depth == 64) {
                return;
            }
            tags[depth++] = LocalName(token.name);
            if (MStrViewEqIgnoreCaseC(tags[depth - 1], "service")) {
                digitalImaging = FALSE;
                path = (MStrView){0};
            }
        } else if (token.type == MXmlTokenType_TAG_CLOSE || token.type == MXmlTokenType_TAG_SELF_CLOSE) {
            if (!depth) {
                return;
            }
            if (MStrViewEqIgnoreCaseC(tags[--depth], "service") && digitalImaging && path.size) {
                result->descriptor = path;
            }
        } else if (token.type == MXmlTokenType_TEXT && depth >= 2) {
            MStrView value = MStrViewTrimAnyWhitespace(token.value);
            MStrView tag = tags[depth - 1];
            MStrView parent = tags[depth - 2];
            if (serviceDocument) {
                if (MStrViewEqIgnoreCaseC(parent, "X_DeviceInfo") && MStrViewEqIgnoreCaseC(tag, "X_SerialVersion")) {
                    result->serial = value;
                } else if (depth >= 3 && MStrViewEqIgnoreCaseC(tags[depth - 3], "X_DigitalImagingDeviceInfo") &&
                           MStrViewEqIgnoreCaseC(parent, "X_DeviceInfo") && MStrViewEqIgnoreCaseC(tag, "X_MacAddress") &&
                           value.size) {
                    result->macAddress = value;
                } else if (MStrViewEqIgnoreCaseC(parent, "X_ConnectionInfo") && MStrViewEqIgnoreCaseC(tag, "X_SSH_Support")) {
                    result->sshRequired |= MStrViewEqIgnoreCaseC(value, "Enable");
                } else if (MStrViewEqIgnoreCaseC(parent, "X_PTP_Information") &&
                           MStrViewEqIgnoreCaseC(tag, "X_PTP_PairingNecessity")) {
                    result->pairing |= MStrViewEqIgnoreCaseC(value, "Enable") || MStrViewEqIgnoreCaseC(value, "Necessary");
                }
            } else if (MStrViewEqIgnoreCaseC(parent, "service")) {
                if (MStrViewEqIgnoreCaseC(tag, "serviceType")) {
                    digitalImaging = MStrViewFindIgnoreCaseC(value, "urn:schemas-sony-com:service:DigitalImaging:") == 0;
                } else if (MStrViewEqIgnoreCaseC(tag, "SCPDURL")) {
                    path = value;
                }
            } else if (MStrViewEqIgnoreCaseC(tag, "friendlyName") && !result->name.size) {
                result->name = value;
            } else if (MStrViewEqIgnoreCaseC(tag, "manufacturer") && !result->manufacturer.size) {
                result->manufacturer = value;
            } else if (MStrViewEqIgnoreCaseC(parent, "device") && MStrViewEqIgnoreCaseC(tag, "UDN") &&
                       value.size == 5 + 36 && MStrViewFindIgnoreCaseC(value, "uuid:") == 0) {
                result->macAddress = MStrViewSub(value, value.size - 12, 12);
            }
        }
    }
}

static void ReadService(MAllocator* allocator, HttpUrl base, MStrView path, AwDeviceInfo* info) {
    if (!path.size || MStrViewFindChar(path, '\r') >= 0 || MStrViewFindChar(path, '\n') >= 0) {
        return;
    }
    char url[2048];
    if (MStrViewFindC(path, "://") >= 0) {
        HttpUrl absolute;
        if (!Http_ParseUrl(allocator, path, &absolute) || !MStrViewEqIgnoreCaseC(absolute.scheme, "http") ||
            !MStrViewEq(&absolute.host, &base.host)) {
            return;
        }
    } else {
        u32 dir = 0;
        if (*path.str != '/') {
            while (dir < base.path.size && base.path.str[dir] != '?' && base.path.str[dir] != '#') {
                ++dir;
            }
            while (dir && base.path.str[dir - 1] != '/') {
                --dir;
            }
        }
        int n = snprintf(url, sizeof(url), "http://%.*s:%d%.*s%.*s", base.host.size, base.host.str,
                         base.port, dir, base.path.str, path.size, path.str);
        if (n <= 0 || (size_t)n >= sizeof(url)) {
            return;
        }
        path = MStrViewMakeP(url, (u32)n);
    }
    HttpResponse response;
    if (Http_Get(allocator, path, &response)) {
        if (response.statusCode == 200) {
            SonyDiscovery service = {0};
            ParseDiscoveryXml(response.body, &service, TRUE);
            info->serial = MStrMakeCopyLen(allocator, service.serial.str, service.serial.size);
            if (service.macAddress.size) {
                info->macAddress = MStrMakeCopyLen(allocator, service.macAddress.str, service.macAddress.size);
            }
            info->sshRequired = service.sshRequired;
            info->pairingRequired = !service.sshRequired && service.pairing;
        }
        Http_FreeResponse(allocator, &response);
    }
}

static b32 AddDeviceFromDiscoveryUrl(AwPtpIpBackend* self, AwDeviceInfoArray* deviceList, MStrView url) {
    MAllocator* allocator = self->allocator;
    HttpUrl base;
    if (!Http_ParseUrl(allocator, url, &base) || !MStrViewEqIgnoreCaseC(base.scheme, "http") ||
        !base.host.size || base.host.size > 255) {
        return FALSE;
    }
    MArrayEachPtr(*deviceList, it) {
        MStrView existing = MStrViewFromStr(it.p->ipAddress);
        if (it.p->backendType == AW_BACKEND_IP && MStrViewEq(&existing, &base.host)) {
            return FALSE;
        }
    }
    HttpResponse response;
    if (!Http_Get(allocator, url, &response)) {
        return FALSE;
    }
    SonyDiscovery result = {0};
    if (response.statusCode == 200) {
        ParseDiscoveryXml(response.body, &result, FALSE);
    }
    if (result.name.size) {
        AwDeviceInfo* info = MArrayAddPtrZ(allocator, *deviceList);
        info->backendType = AW_BACKEND_IP;
        info->product = MStrMakeCopyLen(allocator, result.name.str, result.name.size);
        info->manufacturer = MStrMakeCopyLen(allocator, result.manufacturer.str, result.manufacturer.size);
        info->ipAddress = MStrMakeCopyLen(allocator, base.host.str, base.host.size);
        ReadService(allocator, base, result.descriptor, info);
        if (MStrIsEmpty(info->macAddress)) {
            info->macAddress = MStrMakeCopyLen(allocator, result.macAddress.str, result.macAddress.size);
        }
        char locator[512];
        int n = snprintf(locator, sizeof(locator), "ptpip:%.*s", base.host.size, base.host.str);
        info->locator = MStrMakeCopyLen(allocator, locator, (u32)n);
    }
    Http_FreeResponse(allocator, &response);
    return result.name.size != 0;
}

static b32 AwIp_PollListUpdates(AwPtpIpBackend* self, AwDeviceInfoArray* deviceList) {
    struct sockaddr_in from = {};
    int n = 0;
    b32 foundDevice = FALSE;
    while (TRUE) {
        unsigned int fromLen = sizeof(from);

        AwSdpRecvBuf* buf = AwIp_FindFreeRecvBuf(self);
        n = recvfrom(self->discoverySock, buf->data.mem, buf->data.capacity, 0, (struct sockaddr*)&from, &fromLen);
        if (n <= 0) {
            break;
        }

        MStrView view = {0};

        AwSdpRecvBuf* recvBuf = AwIp_GetSdpRecvBuf(self, &from);
        if (recvBuf != NULL) {
            u8* dst = MMemAddBytes(&recvBuf->data, (u32)n);
            memcpy(dst, buf->data.mem, (u32)n);
            buf = recvBuf;
            view = (MStrView){(char*)buf->data.mem + recvBuf->parsedBytes,
                recvBuf->data.size - recvBuf->parsedBytes};
        } else {
            view = (MStrView) {(char*)buf->data.mem, (u32)n};
        }

        u32 parsedSize = 0;
        b32 messageDone = FALSE;
        MStrView location = {};
        MStrView usn = {};
        if (AwIp_ParseSsdpDiscoveryResponsePartial(view, &location, &usn, &parsedSize,
                &messageDone)) {
            b32 isSonyImaging = MStrViewFindIgnoreCaseC(usn,
                "urn:schemas-sony-com:service:DigitalImaging") != -1;
            if (isSonyImaging) {
                AW_INFO_F("Found Sony Imaging device at location: %.*s", location.size, location.str);
                if (AddDeviceFromDiscoveryUrl(self, deviceList, location)) {
                    foundDevice = TRUE;
                }
            }
        }

        if (messageDone) {
            if (recvBuf) {
                AwIp_FreeSdpRecvBuf(self, recvBuf);
            }
        } else {
            if (!recvBuf) {
                buf->from = from;
            }
        }
    }

    u64 currentTime = MTimerMilliseconds();
    if (currentTime - self->discoveryStartTime > 10000) {
        AW_TRACE("SSDP discovery stopped after waiting for responses for 10s.");
        MSockClose(self->discoverySock);
        self->isDiscoveryInProgress = FALSE;
        AwIp_ClearSdpRecvBufs(self);
    }
    return foundDevice;
}

static AwResult AwIp_Close_(AwBackend* backend) {
    AwPtpIpBackend* self = backend->self;
    AwResult r = AwIp_Close(self);
    MFree(self->allocator, self, sizeof(AwPtpIpBackend));
    return r;
}

static AwResult AwIp_RefreshList_(AwBackend* backend, AwDeviceInfoArray* deviceList) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_RefreshList(self, deviceList);
}

static b32 AwIp_NeedsRefresh_(AwBackend* backend) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_NeedsRefresh(self);
}

static b32 AwIp_IsRefreshingList_(AwBackend* backend) {
    AwPtpIpBackend* self = backend->self;
    return self->isDiscoveryInProgress;
}

static b32 AwIp_PollListUpdates_(AwBackend* backend, AwDeviceInfoArray* deviceList) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_PollListUpdates(self, deviceList);
}

static AwResult AwIp_ReleaseList_(AwBackend* backend) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_ReleaseList(self);
}

static AwResult AwIp_CloseDevice_(AwBackend* backend, AwDevice* device) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_CloseDevice(self, device);
}

AwResult AwIpDeviceList_OpenBackend(AwBackend* backend, int timeoutMilliseconds) {
    AW_LOG_TRACE(&backend->logger, "AwIpDeviceList_OpenBackend");

    if (timeoutMilliseconds <= 0) {
        timeoutMilliseconds = 60000;
    }

    AwPtpIpBackend* self = MMallocZ(backend->allocator, sizeof(AwPtpIpBackend));
    backend->self = self;
    backend->close = AwIp_Close_;
    backend->refreshList = AwIp_RefreshList_;
    backend->needsRefresh = AwIp_NeedsRefresh_;
    backend->isRefreshingList = AwIp_IsRefreshingList_;
    backend->pollListUpdates = AwIp_PollListUpdates_;
    backend->releaseList = AwIp_ReleaseList_;
    backend->openDevice = AwIp_OpenDevice_;
    backend->closeDevice = AwIp_CloseDevice_;
    backend->type = AW_BACKEND_IP;
    self->discoverySock = MSOCK_INVALID;
    self->timeoutMilliseconds = timeoutMilliseconds;
    self->logger = backend->logger;
    self->allocator = backend->allocator;
    MSockInit();
    return (AwResult){.code=AW_RESULT_OK};
}
