#pragma once

#include "aw-backend-ip.h"
#include "mlib/msock.h"

typedef struct {
    MSock socket;
    struct AwSshSession* ssh;
    struct _LIBSSH2_CHANNEL* channel;
    u64 deadline;
} AwIpStream;

typedef struct {
    AwIpStream command;
    AwIpStream event;
    MSockAddress address;
} AwIpStreams;

AwResultCode AwIp_OpenCommand(AwIpStreams* streams, MStrView host, const AwIpParams* settings, AwLog* logger);
AwResultCode AwIp_OpenEvent(AwIpStreams* streams, AwLog* logger);
void AwIp_CloseStreams(AwIpStreams* streams);

// Positive byte count, zero on disconnect, -1 on timeout.
int AwIp_Read(AwIpStream* stream, char* buffer, int size);
int AwIp_WriteAll(AwIpStream* stream, const void* data, size_t size);
