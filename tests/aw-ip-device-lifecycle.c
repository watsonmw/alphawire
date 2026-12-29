#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "aw/platform/ip/aw-backend-ip.h"
#include "aw/aw-util.h"

#define TEST_DEVICE_COUNT 12
#define PTPIP_PORT 15740

static const u8 customGuid[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 255};

typedef struct {
    int listener;
    int sockets[TEST_DEVICE_COUNT * 2];
    int result;
} TestServer;

static b32 ReadAll(int socket, void* buffer, size_t size) {
    u8* bytes = buffer;
    while (size > 0) {
        ssize_t readSize = recv(socket, bytes, size, 0);
        if (readSize <= 0) {
            return FALSE;
        }
        bytes += readSize;
        size -= (size_t)readSize;
    }
    return TRUE;
}

static b32 SendAll(int socket, const void* buffer, size_t size) {
    const u8* bytes = buffer;
    while (size > 0) {
        ssize_t sentSize = send(socket, bytes, size, 0);
        if (sentSize <= 0) {
            return FALSE;
        }
        bytes += sentSize;
        size -= (size_t)sentSize;
    }
    return TRUE;
}

static int AcceptConnection(TestServer* server) {
    int socket = accept(server->listener, NULL, NULL);
    if (socket < 0) {
        return -1;
    }

    struct timeval timeout = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    return socket;
}

static void* ServeDevices(void* argument) {
    TestServer* server = argument;
    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        int dataSocket = AcceptConnection(server);
        if (dataSocket < 0) {
            server->result = 1;
            return NULL;
        }
        server->sockets[i * 2] = dataSocket;

        u8 commandRequest[48];
        if (!ReadAll(dataSocket, commandRequest, sizeof(commandRequest))) {
            server->result = 1;
            return NULL;
        }

        const u8 defaultGuid[16] = "AlphaWire PTP IP";
        const char* name = i == 2 ? "Studio PC" : "AlphaWire";
        for (size_t j = 0; j <= strlen(name); ++j) {
            if (commandRequest[24 + 2 * j] != name[j] || commandRequest[25 + 2 * j] != 0) {
                server->result = 1;
                close(dataSocket);
                return NULL;
            }
        }
        if (memcmp(commandRequest + 8, i == 1 ? customGuid : defaultGuid, 16) != 0) {
            server->result = 1;
            close(dataSocket);
            return NULL;
        }

        u8 commandAck[12] = {
            12, 0, 0, 0, 2, 0, 0, 0,
            (u8)(i + 1), 0, 0, 0
        };
        if (!SendAll(dataSocket, commandAck, sizeof(commandAck))) {
            server->result = 1;
            return NULL;
        }

        int eventSocket = AcceptConnection(server);
        if (eventSocket < 0) {
            server->result = 1;
            return NULL;
        }
        server->sockets[i * 2 + 1] = eventSocket;

        u8 eventRequest[12];
        if (!ReadAll(eventSocket, eventRequest, sizeof(eventRequest))) {
            server->result = 1;
            return NULL;
        }
        const u8 eventAck[8] = {8, 0, 0, 0, 4, 0, 0, 0};
        if (!SendAll(eventSocket, eventAck, sizeof(eventAck))) {
            server->result = 1;
            return NULL;
        }
    }

    // Leave the first command unanswered. No retry should reach the peer.
    u8 request[18];
    if (!ReadAll(server->sockets[0], request, sizeof(request))) {
        server->result = 1;
    }
    for (size_t i = 0; i < TEST_DEVICE_COUNT * 2; ++i) {
        u8 byte = 0;
        ssize_t readSize = recv(server->sockets[i], &byte, sizeof(byte), 0);
        if (readSize != 0) {
            server->result = 1;
        }
        close(server->sockets[i]);
    }
    return NULL;
}

static int StartServer(TestServer* server) {
    memset(server, 0, sizeof(*server));
    for (size_t i = 0; i < TEST_DEVICE_COUNT * 2; ++i) {
        server->sockets[i] = -1;
    }

    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener < 0) {
        return 0;
    }

    int reuseAddress = 1;
    setsockopt(server->listener, SOL_SOCKET, SO_REUSEADDR, &reuseAddress, sizeof(reuseAddress));
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(PTPIP_PORT);
    if (bind(server->listener, (struct sockaddr*)&address, sizeof(address)) != 0 ||
        listen(server->listener, TEST_DEVICE_COUNT * 2) != 0) {
        close(server->listener);
        return 0;
    }
    return 1;
}

int main(void) {
    TestServer server = {0};
    if (!StartServer(&server)) {
        fprintf(stderr, "unable to start local PTP/IP test peer on port %d\n", PTPIP_PORT);
        return 1;
    }

    pthread_t serverThread;
    if (pthread_create(&serverThread, NULL, ServeDevices, &server) != 0) {
        close(server.listener);
        fprintf(stderr, "unable to start local PTP/IP test peer thread\n");
        return 1;
    }

    MAllocator allocator = {0};
    Aw_InitDefaultAllocator(&allocator);
    AwBackend backend = {.allocator = &allocator};
    if (AwIpDeviceList_OpenBackend(&backend, 1000).code != AW_RESULT_OK) {
        fprintf(stderr, "unable to open PTP/IP backend\n");
        return 1;
    }

    AwDeviceInfo deviceInfos[TEST_DEVICE_COUNT] = {0};
    AwDevice devices[TEST_DEVICE_COUNT] = {0};
    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        deviceInfos[i].backendType = AW_BACKEND_IP;
        deviceInfos[i].ipAddress = MStrMakeCopyLen(&allocator, "127.0.0.1", 9);
        AwDevice* device = &devices[i];
        AwIpParams params = {0};
        if (i == 1) {
            params.pairingGuid = customGuid;
        } else if (i == 2) {
            params.pairingName = "Studio PC";
        }
        if (backend.openDevice(&backend, &deviceInfos[i], i == 1 || i == 2 ? &params : NULL, &device).code != AW_RESULT_OK) {
            fprintf(stderr, "PTP/IP device %zu failed to open\n", i);
            return 1;
        }
    }

    AwDevice* first = &devices[0];
    AwPtpRequestHeader request = {.OpCode=0x1001, .TransactionId=1};
    AwPtpResponseHeader response = {0};
    AwPtpEventArray events = {0};
    u8 data[256];
    size_t size = 0;
    AwResult result = first->transport.sendAndRecv(first, &request, NULL, 0, &response, data, sizeof(data), &size);
    if (result.code != AW_RESULT_TIMEOUT || !first->disconnected) {
        fprintf(stderr, "command timeout did not invalidate the device\n");
        return 1;
    }
    request.TransactionId++;
    result = first->transport.sendAndRecv(first, &request, NULL, 0, &response, data, sizeof(data), &size);
    if (result.code != AW_RESULT_CONNECTION_CLOSED ||
        first->transport.readEvents(first, 0, &allocator, &events).code != AW_RESULT_CONNECTION_CLOSED) {
        fprintf(stderr, "command or event socket remained usable after a timeout\n");
        return 1;
    }

    if (backend.closeDevice(&backend, &devices[1]).code != AW_RESULT_OK ||
        backend.closeDevice(&backend, &devices[TEST_DEVICE_COUNT - 2]).code != AW_RESULT_OK) {
        fprintf(stderr, "out-of-order PTP/IP close failed\n");
        return 1;
    }

    if (backend.close(&backend).code != AW_RESULT_OK) {
        fprintf(stderr, "PTP/IP backend close failed\n");
        return 1;
    }
    for (size_t i = 0; i < TEST_DEVICE_COUNT; ++i) {
        MStrFree(&allocator, deviceInfos[i].ipAddress);
    }

    pthread_join(serverThread, NULL);
    close(server.listener);
    if (server.result != 0) {
        fprintf(stderr, "PTP/IP backend did not close every command and event socket\n");
        return 1;
    }
    return 0;
}
