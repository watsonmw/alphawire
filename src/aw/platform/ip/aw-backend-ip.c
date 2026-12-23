#include "aw/platform/ip/aw-backend-ip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mlib/msock.h"
#include "mlib/mxml.h"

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

const i16 PTPIP_PORT = 15740;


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
    MSock dataSock;
    u32 sessionId; // Session id for device connection
    u32 transactionId; // Next requestion transaction id

    // Event socket
    MSock eventSock;
    MMemIO eventMem; // Event buffer for reading and parsing events (reused across calls)
    u32 eventSockTimeoutMilliseconds; // Cached timeout for event socket operations in milliseconds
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
    MSockClose(dev->dataSock);
    MSockClose(dev->eventSock);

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

static int TcpReadBytesIntoBuffer(MSock socket, MMemIO* in, MMemIO* inRead, u32 bytesToRead) {
    i32 bytesRead = in->size - inRead->size;
    while (bytesToRead > (u32)bytesRead) {
        i32 memSize = in->capacity - in->size;
        if (memSize < 1024) {
            MMemGrowBytes(in, 1024 - memSize);
            inRead->mem = in->mem;
            inRead->capacity = in->capacity;
            memSize = in->capacity - in->size;
        }
        char* mem = (char*)(in->mem + in->size);
        int r = recv(socket, mem, memSize, 0);
        if (r == -1 || r == 0) {
            return r;
        }
        bytesRead += r;
        in->size += r;
    }
    return bytesRead;
}

static int TcpSendAllBytes(MSock socket, const void* data, size_t dataSize) {
    int totalSent = 0;
    while ((size_t)totalSent < dataSize) {
        int s = send(socket, (char *) data + totalSent, (int) (dataSize - totalSent), 0);
        if (s == MSOCK_ERROR || s == 0) {
            return s;
        }
        totalSent += s;
    }
    return totalSent;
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
    if (dataInSize > (size_t)U32_MAX - 12) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }

    AwIpDevice* dev = (AwIpDevice*)self->device;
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
    int s = TcpSendAllBytes(dev->dataSock, out.mem, out.size);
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
        s = TcpSendAllBytes(dev->dataSock, out.mem, out.size);
        if (s == MSOCK_ERROR) {
            goto exitWithError;
        } else if (s == 0) {
            goto exitWithError;
        }
    }

    MMemFree(&out);

    // 3. Receive Response(s)
    MMemInitAlloc(&in, allocator, 1024);

    MMemIO inRead = {in.mem, 0, in.capacity};
    u64 transferLen = 0;
    u8* dataOutCurrent = dataOut;
    i64 dataRemaining = (i64)dataOutSize;

    while (TRUE) {
        int r = TcpReadBytesIntoBuffer(dev->dataSock, &in, &inRead, 8);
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
        r = TcpReadBytesIntoBuffer(dev->dataSock, &in, &inRead, payloadLen);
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
            if (payloadLen >= 6) {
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
            memcpy(in.mem, (u8*)in.mem + responseLen, bytesReadAfterPacket);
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
    if (!dev || dev->eventSock == MSOCK_INVALID) {
        return (AwResult){.code=AW_RESULT_TRANSPORT_ERROR};
    }

    // Initialize event buffer on first use
    if (dev->eventMem.allocator == NULL) {
        MMemInitAlloc(&dev->eventMem, self->transport.allocator, 4096);
    } else {
        // Ensure we have space in buffer
        if (dev->eventMem.size + 1024 > dev->eventMem.capacity) {
            MMemGrowBytes(&dev->eventMem, 4096);
        }
    }

    if (dev->eventSockTimeoutMilliseconds != (u32)timeoutMilliseconds) {
        if (timeoutMilliseconds > 0) {
            MSockSetNonBlocking(dev->eventSock, 0);
            MSockSetSocketTimeout(dev->eventSock, timeoutMilliseconds);
        } else {
            MSockSetNonBlocking(dev->eventSock, 1);
        }
        dev->eventSockTimeoutMilliseconds = timeoutMilliseconds;
    }

    // Parse events
    // TODO: Capacity should be the size of the data
    MMemIO inRead = {dev->eventMem.mem, 0, dev->eventMem.capacity};

    // TODO: Start non blocking, only move to blocking if no data is found (and timeout is > 0)
    int r = 0;
    do {
        r = TcpReadBytesIntoBuffer(dev->eventSock, &dev->eventMem, &inRead, 8);
        if (r < 0) {
            // we weren't able to read he required number of bytes (within the timeout, if any)
            break;
        }

        // Try parsing again with new data
        if (dev->eventMem.size >= 8) {
            u32 packetLen = 0;
            u32 packetType = 0;
            MMemReadU32LE(&inRead, &packetLen);
            MMemReadU32LE(&inRead, &packetType);
            if (packetLen > 8) {
                r = TcpReadBytesIntoBuffer(dev->eventSock, &dev->eventMem, &inRead, packetLen-8);
                if (r < 0) {
                    // we weren't able to read he required number of bytes (within the timeout, if any)
                    break;
                }
                if (packetType == PTPIP_TYPE_EVENT) {
                    AwPtpEvent* outEvent = MArrayAddPtrZ(alloc, *outEvents);

                    MMemIO payloadRead;
                    MMemInitRead(&payloadRead, inRead.mem + inRead.size, packetLen - 8);
                    u16 eventCode = 0;
                    MMemReadU16LE(&payloadRead, &eventCode);
                    outEvent->code = (u32)eventCode;
                    outEvent->size = packetLen - 8;

                    u32 transactionId = 0;
                    MMemReadU32LE(&payloadRead, &transactionId);
                    MMemReadU32LE(&payloadRead, &outEvent->param1);
                    MMemReadU32LE(&payloadRead, &outEvent->param2);
                    MMemReadU32LE(&payloadRead, &outEvent->param3);

                    gotEvent = TRUE;
                }
                // Skip the rest if the packet
                MMemReadSkipBytes(&inRead, packetLen - 8);
            }
        } else {
            break;
        }
    } while (TRUE);

    // Remember remaining data packet data for next time
    if (inRead.mem + inRead.size < dev->eventMem.mem + dev->eventMem.size) {
        dev->eventMem.size = dev->eventMem.size - inRead.size;
        memmove(dev->eventMem.mem, inRead.mem + inRead.size, dev->eventMem.size);
    } else {
        dev->eventMem.size = 0;
    }

    if (r == MSOCK_ERROR) {
        MSockOsError e = MSockGetLastOsError();
        if (e.timeout && !gotEvent) {
            return (AwResult){.code=AW_RESULT_TIMEOUT};
        }
    } else if (r == 0) {
        return (AwResult){.code=AW_RESULT_CONNECTION_CLOSED};
    }

    return (AwResult){.code=AW_RESULT_OK};
}

static AwResult AwIp_OpenDevice(AwPtpIpBackend* self, AwDeviceInfo* deviceInfo, AwDevice** deviceOut) {
    AW_TRACE("AwIp_OpenDevice");
    MMemIO out = {0};
    MMemIO in = {0};
    AwResult error = {AW_RESULT_OK };

    AwIpDevice dev = {};
    dev.eventSock = MSOCK_INVALID;
    dev.dataSock = MSockMakeTcpSocket();

    MSockSetSocketTimeout(dev.dataSock, 60000);
    MSockAddress socketAddr = {};
    if (MSockConnectHost(dev.dataSock, MStrViewFromStr(deviceInfo->ipAddress), PTPIP_PORT, &socketAddr)
            != MSOCK_OK) {
        AW_ERROR_F("Unable to connect to %.*s:%d - Please set \"Network > SSH > SSH Setting\" to \"Off\"",
            deviceInfo->ipAddress.size, deviceInfo->ipAddress.str, PTPIP_PORT);
        error.code = AW_RESULT_PTPIP_NO_CONNECT_UNENCRYPTED;
        goto exitWithError;
    }

    // Init Command Request (Type 1)
    // TODO: Allow this to set to something else (pass as backend param)
    u8 guid[16] = {'A', 'l', 'p', 'h', 'a', 'W', 'i', 'r', 'e', ' ', 'P', 'T', 'P', ' ', 'I', 'P'};
    const char* friendlyName = "AlphaWire";
    u32 nameLen = MCStrLen(friendlyName);
    u32 initCmdPacketLen = 8 + 16 + (nameLen + 1) * 2 + 4;
    
    MMemInitEmpty(&out, self->allocator);
    MMemWriteU32LE(&out, initCmdPacketLen);
    MMemWriteU32LE(&out, PTPIP_TYPE_INIT_COMMAND_REQUEST);
    MMemWriteU8CopyN(&out, guid, 16);
    
    // Friendly name as UTF-16LE
    for (u32 i = 0; i < nameLen; i++) {
        MMemWriteU16LE(&out, (u16)friendlyName[i]);
    }
    MMemWriteU16LE(&out, 0); // Null terminator
    MMemWriteU32LE(&out, 0x00010000); // Protocol version
    
    int s = TcpSendAllBytes(dev.dataSock, out.mem, out.size);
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
    int r = TcpReadBytesIntoBuffer(dev.dataSock, &in, &inRead, 8);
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
    r = TcpReadBytesIntoBuffer(dev.dataSock, &in, &inRead, payloadLen);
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

    // Setup Event Socket
    dev.eventSock = MSockMakeTcpSocket();
    if (dev.eventSock == MSOCK_INVALID) {
        error.code = AW_RESULT_TRANSPORT_ERROR;
        goto exitWithError;
    }

    MSockSetSocketTimeout(dev.eventSock, 5000);
    dev.eventSockTimeoutMilliseconds = 5000;
    if (MSockConnectAddress(dev.eventSock, &socketAddr) == MSOCK_INVALID) {
        error.code = AW_RESULT_TRANSPORT_ERROR;
        goto exitWithError;
    }

    // Init Event Request
    MMemInitEmpty(&out, self->allocator);
    MMemWriteU32LE(&out, 12); // Length: 8 (header) + 4 (sessionId)
    MMemWriteU32LE(&out, PTPIP_TYPE_INIT_EVENT_REQUEST);
    MMemWriteU32LE(&out, dev.sessionId);

    s = TcpSendAllBytes(dev.eventSock, out.mem, out.size);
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
    r = TcpReadBytesIntoBuffer(dev.eventSock, &in, &inRead, 8);
    if (r == MSOCK_ERROR) {
        error.code = AW_RESULT_TIMEOUT;
        goto exitWithError;
    } else if (r == 0) {
        error.code = AW_RESULT_CONNECTION_CLOSED;
        goto exitWithError;
    }

    MMemReadU32LE(&inRead, &responseLen);
    MMemReadU32LE(&inRead, &responseType);
    if (responseLen < 8) {
        error.code = AW_RESULT_MALFORMED_RESPONSE;
        goto exitWithError;
    }

    if (responseType != PTPIP_TYPE_INIT_EVENT_ACK) {
        error.code = AW_RESULT_MALFORMED_RESPONSE;
        goto exitWithError;
    }

    MMemFree(&in);

    AwIpDevice* newDev = MMallocZ(self->allocator, sizeof(AwIpDevice));
    if (!newDev) {
        error.code = AW_RESULT_TRANSPORT_ERROR;
        goto exitWithError;
    }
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
    return error;

exitWithError:
    MMemFree(&out);
    MMemFree(&in);

    MSockClose(dev.dataSock);
    MSockClose(dev.eventSock);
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
        "ST: ssdp:all\r\n"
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

static b32 AddDeviceFromDiscoveryUrl(AwPtpIpBackend *self, AwDeviceInfoArray *deviceList, MStrView url) {
    // TODO: may want to add additional call to see if ssl is required
    b32 foundDevice = FALSE;
    HttpResponse resp;
    if (Http_Get(self->allocator, url, &resp)) {
        if (resp.statusCode == 200) {
            MXml parser;
            MXml_Init(&parser, resp.body);

            MStrView currentTag = {0};
            MStr cameraModel = {0};
            MStr manufacturer = {0};

            MStrView cameraModelTag = MStrViewFromCStr("friendlyName");
            MStrView manufacturerTag = MStrViewFromCStr("manufacturer");

            MXmlToken token;
            while ((token = MXml_NextToken(&parser)).type != MXmlTokenType_EOF && token.type != MXmlTokenType_ERROR) {
                if (token.type == MXmlTokenType_TAG_START) {
                    currentTag = token.name;
                } else if (token.type == MXmlTokenType_TEXT) {
                    if (MStrViewEq(&cameraModelTag, &currentTag) && MStrIsEmpty(cameraModel)) {
                        cameraModel = MStrMakeCopyLen(self->allocator, token.value.str, token.value.size);
                    } else if (MStrViewEq(&manufacturerTag, &currentTag) && MStrIsEmpty(manufacturer)) {
                        manufacturer = MStrMakeCopyLen(self->allocator, token.value.str, token.value.size);
                    }
                } else if (token.type == MXmlTokenType_TAG_CLOSE) {
                    currentTag = (MStrView){0};
                }

                if (!MStrIsEmpty(cameraModel) && !MStrIsEmpty(manufacturer)) {
                    break;
                }
            }

            if (!MStrIsEmpty(cameraModel)) {
                AwDeviceInfo* info = MArrayAddPtrZ(self->allocator, *deviceList);
                info->backendType = AW_BACKEND_IP;
                info->product = cameraModel;
                info->manufacturer = manufacturer;

                HttpUrl hurl = {};
                Http_ParseUrl(self->allocator, url, &hurl);
                info->ipAddress = MStrMakeCopyLen(self->allocator, hurl.host.str, hurl.host.size);
                char locator[512];
                int stableIdSize = snprintf(locator, sizeof(locator), "ptpip:%.*s", hurl.host.size, hurl.host.str);
                if (stableIdSize > 0 && (size_t)stableIdSize < sizeof(locator)) {
                    info->locator = MStrMakeCopyLen(self->allocator, locator, (u32)stableIdSize);
                }
                Http_FreeUrl(self->allocator, &hurl);
                foundDevice = TRUE;
            } else {
                MStrFree(self->allocator, manufacturer);
            }
        }
        Http_FreeResponse(self->allocator, &resp);
    }
    return foundDevice;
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

static AwResult AwIp_OpenDevice_(AwBackend* backend, AwDeviceInfo* deviceInfo, AwDevice** deviceOut) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_OpenDevice(self, deviceInfo, deviceOut);
}

static AwResult AwIp_CloseDevice_(AwBackend* backend, AwDevice* device) {
    AwPtpIpBackend* self = backend->self;
    return AwIp_CloseDevice(self, device);
}

AwResult AwIpDeviceList_OpenBackend(AwBackend* backend, int timeoutMilliseconds) {
    AW_LOG_TRACE(&backend->logger, "AwIpDeviceList_OpenBackend");

    if (timeoutMilliseconds == 0) {
        timeoutMilliseconds = USB_TIMEOUT_DEFAULT_MILLISECONDS;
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
    self->timeoutMilliseconds = timeoutMilliseconds;
    self->logger = backend->logger;
    self->allocator = backend->allocator;
    MSockInit();
    return (AwResult){.code=AW_RESULT_OK};
}
