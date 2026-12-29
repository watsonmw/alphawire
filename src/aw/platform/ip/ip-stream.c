#include "ip-stream.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <errno.h>
#include <poll.h>
#endif

#define PTPIP_PORT 15740

// Return after a short slice on shared sessions. A concurrent read on the
// other channel may drain the socket and buffer our data inside libssh2.
static b32 WaitForSocket(AwIpStream* stream, b32 read, b32 write, b32 shared) {
    u64 now = MTimerMilliseconds();
    if (now >= stream->deadline) {
        return FALSE;
    }
    int ms = stream->deadline - now > INT_MAX ? INT_MAX : (int)(stream->deadline - now);
    if (shared && ms > 20) {
        ms = 20;
    }
    short events = (read ? POLLIN : 0) | (write ? POLLOUT : 0);
#ifdef _WIN32
    WSAPOLLFD fd = {stream->socket, events, 0};
    int rc = WSAPoll(&fd, 1, ms);
    return rc > 0 || (rc == 0 && shared);
#else
    struct pollfd fd = {stream->socket, events, 0};
    int rc = poll(&fd, 1, ms);
    return rc > 0 || (rc == 0 && shared) || (rc < 0 && errno == EINTR);
#endif
}

#ifdef AW_ENABLE_SSH
#ifndef _WIN32
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif
#include <libssh2.h>
#include <mbedtls/base64.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

typedef struct AwSshSession {
    LIBSSH2_SESSION* session;
#ifdef _WIN32
    SRWLOCK lock;
#else
    pthread_mutex_t lock;
#endif
} AwSshSession;

static int initResult;
#ifdef _WIN32
static BOOL CALLBACK InitSsh(PINIT_ONCE once, PVOID param, PVOID* context) {
    initResult = libssh2_init(0);
    return TRUE;
}
#else
static void InitSsh(void) {
    initResult = libssh2_init(0);
}
#endif

static LIBSSH2_USERAUTH_KBDINT_RESPONSE_FUNC(AnswerPassword) {
    if (num_prompts == 1 && !prompts[0].echo && *abstract) {
        const char* password = *abstract;
        size_t size = strlen(password);
        responses[0].text = malloc(size + 1);
        if (responses[0].text) {
            memcpy(responses[0].text, password, size + 1);
            responses[0].length = (unsigned int)size;
        }
    }
}

static b32 ReadFingerprint(LIBSSH2_SESSION* session, AwSshFingerprint* out) {
    const unsigned char* digest = (const unsigned char*)libssh2_hostkey_hash(session, LIBSSH2_HOSTKEY_HASH_SHA256);
    unsigned char encoded[45];
    size_t length;
    if (!digest || mbedtls_base64_encode(encoded, sizeof(encoded), &length, digest, 32) != 0) {
        return FALSE;
    }
    // OpenSSH omits the trailing '='.
    memcpy(out->value, "SHA256:", 7);
    memcpy(out->value + 7, encoded, 43);
    out->value[50] = 0;
    return TRUE;
}

static b32 Retry(AwIpStream* stream, int rc) {
    if (rc != LIBSSH2_ERROR_EAGAIN) {
        return FALSE;
    }
    int flags = libssh2_session_block_directions(stream->ssh->session);
    return WaitForSocket(stream, !flags || (flags & LIBSSH2_SESSION_BLOCK_INBOUND),
                         flags & LIBSSH2_SESSION_BLOCK_OUTBOUND, FALSE);
}

static AwResultCode Handshake(AwIpStream* stream, AwSshFingerprint* out) {
#ifdef _WIN32
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, InitSsh, NULL, NULL);
#else
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, InitSsh);
#endif
    if (initResult) {
        return AW_RESULT_SSH_CONNECT_FAILED;
    }
    stream->ssh = calloc(1, sizeof(AwSshSession));
    if (!stream->ssh) {
        return AW_RESULT_SSH_CONNECT_FAILED;
    }
#ifdef _WIN32
    InitializeSRWLock(&stream->ssh->lock);
#else
    if (pthread_mutex_init(&stream->ssh->lock, NULL) != 0) {
        free(stream->ssh);
        stream->ssh = NULL;
        return AW_RESULT_SSH_CONNECT_FAILED;
    }
#endif
    LIBSSH2_SESSION* session = libssh2_session_init();
    stream->ssh->session = session;
    if (!session || libssh2_session_method_pref(session, LIBSSH2_METHOD_CRYPT_CS, "aes128-ctr") ||
        libssh2_session_method_pref(session, LIBSSH2_METHOD_CRYPT_SC, "aes128-ctr")) {
        return AW_RESULT_SSH_CONNECT_FAILED;
    }
    libssh2_session_set_blocking(session, 0);
    int rc;
    do {
        rc = libssh2_session_handshake(session, stream->socket);
    } while (Retry(stream, rc));
    if (rc) {
        return AW_RESULT_SSH_CONNECT_FAILED;
    }
    return ReadFingerprint(session, out) ? AW_RESULT_OK : AW_RESULT_SSH_HOST_KEY_FAILED;
}

// Use numeric errors and local stage names. Server messages can contain login details.
static void LogSshFailure(AwLog* logger, const char* stage, int rc) {
    if (rc == LIBSSH2_ERROR_EAGAIN) {
        AW_LOG_ERROR_F(logger, "SSH %s stopped while waiting for socket I/O", stage);
    } else {
        AW_LOG_ERROR_F(logger, "SSH %s failed (libssh2 error %d)", stage, rc);
    }
}

static AwResultCode Login(AwIpStream* stream, const AwIpParams* settings, AwLog* logger) {
    AwSshFingerprint fingerprint;
    AW_LOG_DEBUG(logger, "SSH starting handshake (aes128-ctr)");
    AwResultCode result = Handshake(stream, &fingerprint);
    if (result != AW_RESULT_OK) {
        if (result == AW_RESULT_SSH_HOST_KEY_FAILED) {
            AW_LOG_ERROR(logger, "SSH could not read the host key fingerprint");
        } else if (stream->ssh && stream->ssh->session) {
            LogSshFailure(logger, "handshake", libssh2_session_last_errno(stream->ssh->session));
        } else {
            AW_LOG_ERROR(logger, "SSH session initialization failed");
        }
        return result;
    }
    if (!settings->sshFingerprint) {
        AW_LOG_WARNING(logger, "SSH host key verification skipped because no fingerprint was supplied");
    } else if (strcmp(fingerprint.value, settings->sshFingerprint) != 0) {
        AW_LOG_ERROR(logger, "SSH host key mismatch. Stopped before authentication");
        return AW_RESULT_SSH_HOST_KEY_FAILED;
    } else {
        AW_LOG_DEBUG(logger, "SSH host key verified");
    }
    LIBSSH2_SESSION* session = stream->ssh->session;
    int rc;
    const char* user = settings->sshUsername;
    char* methods;
    do {
        methods = libssh2_userauth_list(session, user, (unsigned int)strlen(user));
    } while (!methods && Retry(stream, libssh2_session_last_errno(session)));
    if (!methods) {
        LogSshFailure(logger, "authentication method lookup", libssh2_session_last_errno(session));
        return AW_RESULT_SSH_LOGIN_FAILED;
    }
    if (strstr(methods, "keyboard-interactive")) {
        AW_LOG_DEBUG(logger, "SSH using keyboard-interactive authentication");
        *libssh2_session_abstract(session) = (void*)settings->sshPassword;
        do {
            rc = libssh2_userauth_keyboard_interactive(session, user, AnswerPassword);
        } while (Retry(stream, rc));
        *libssh2_session_abstract(session) = NULL;
    } else if (strstr(methods, "password")) {
        AW_LOG_DEBUG(logger, "SSH using password authentication");
        do {
            rc = libssh2_userauth_password(session, user, settings->sshPassword);
        } while (Retry(stream, rc));
    } else {
        AW_LOG_ERROR(logger, "SSH server offered no supported authentication method");
        return AW_RESULT_SSH_LOGIN_FAILED;
    }
    if (rc != 0) {
        LogSshFailure(logger, "authentication", rc);
        return AW_RESULT_SSH_LOGIN_FAILED;
    }
    AW_LOG_DEBUG(logger, "SSH authentication succeeded");
    return AW_RESULT_OK;
}

static AwResultCode Forward(AwIpStream* stream, AwLog* logger, const char* stage) {
    LIBSSH2_SESSION* session = stream->ssh->session;
    AW_LOG_DEBUG_F(logger, "SSH opening %s to localhost:%d", stage, PTPIP_PORT);
    do {
        stream->channel = libssh2_channel_direct_tcpip(session, "localhost", PTPIP_PORT);
    } while (!stream->channel && Retry(stream, libssh2_session_last_errno(session)));
    if (!stream->channel) {
        LogSshFailure(logger, stage, libssh2_session_last_errno(session));
        return AW_RESULT_SSH_FORWARD_FAILED;
    }
    return AW_RESULT_OK;
}

static int TransferSsh(AwIpStream* stream, char* buffer, int size, b32 write) {
    AwSshSession* ssh = stream->ssh;
    for (;;) {
#ifdef _WIN32
        AcquireSRWLockExclusive(&ssh->lock);
#else
        pthread_mutex_lock(&ssh->lock);
#endif
        int rc = write ? (int)libssh2_channel_write(stream->channel, buffer, size)
                       : (int)libssh2_channel_read(stream->channel, buffer, size);
        int flags = libssh2_session_block_directions(ssh->session);
        b32 eof = rc <= 0 && libssh2_channel_eof(stream->channel);
#ifdef _WIN32
        ReleaseSRWLockExclusive(&ssh->lock);
#else
        pthread_mutex_unlock(&ssh->lock);
#endif
        if (rc > 0) {
            return rc;
        }
        if (eof || (rc < 0 && rc != LIBSSH2_ERROR_EAGAIN)) {
            return 0;
        }
#if defined(__linux__) && defined(TCP_QUICKACK)
        // A delayed ACK can hold up the next small SSH packet from the camera.
        // Linux resets quick ACK mode, so request it again before waiting.
        if (!write && (!flags || (flags & LIBSSH2_SESSION_BLOCK_INBOUND)) && stream->deadline) {
            int enabled = 1;
            setsockopt(stream->socket, IPPROTO_TCP, TCP_QUICKACK, &enabled, sizeof(enabled));
        }
#endif
        if (!WaitForSocket(stream, !flags || (flags & LIBSSH2_SESSION_BLOCK_INBOUND),
                           flags & LIBSSH2_SESSION_BLOCK_OUTBOUND, TRUE)) {
            return -1;
        }
    }
}

static void CloseChannel(AwIpStream* stream, u64 deadline) {
    if (stream->channel) {
        stream->deadline = deadline;
        int rc;
        do {
            rc = libssh2_channel_free(stream->channel);
        } while (Retry(stream, rc));
        stream->channel = NULL;
    }
}
#endif

static b32 ConnectSocket(AwIpStreams* streams, MStrView host, u16 port) {
    AwIpStream* command = &streams->command;
    command->socket = MSockMakeTcpSocket();
    if (command->socket == MSOCK_INVALID) {
        return FALSE;
    }
    MSockSetSocketTimeout(command->socket, 10000);
    if (MSockConnectHost(command->socket, host, port, &streams->address) != MSOCK_OK) {
        return FALSE;
    }
    MSockSetNonBlocking(command->socket, TRUE);
    return TRUE;
}

AwResult AwIp_GetSshFingerprint(MStrView host, u16 port, AwSshFingerprint* out) {
    if (!out || MStrViewIsEmpty(host) || host.size > 255 || memchr(host.str, 0, host.size)) {
        return (AwResult){.code=AW_RESULT_PARAM_ERROR};
    }
    *out = (AwSshFingerprint){0};
#ifdef AW_ENABLE_SSH
    if (MSockInit() != 0) {
        return (AwResult){.code=AW_RESULT_SSH_CONNECT_FAILED};
    }
    AwIpStreams streams = {0};
    streams.event.socket = MSOCK_INVALID;
    AwResultCode result = AW_RESULT_SSH_CONNECT_FAILED;
    if (ConnectSocket(&streams, host, port ? port : 22)) {
        streams.command.deadline = MTimerMilliseconds() + 10000;
        result = Handshake(&streams.command, out);
    }
    AwIp_CloseStreams(&streams);
    MSockDeinit();
    return (AwResult){.code=result};
#else
    return (AwResult){.code=AW_RESULT_NOT_SUPPORTED};
#endif
}

AwResultCode AwIp_OpenCommand(AwIpStreams* streams, MStrView host, const AwIpParams* settings, AwLog* logger) {
    AwIpStream* command = &streams->command;
    command->socket = streams->event.socket = MSOCK_INVALID;
    u16 port = PTPIP_PORT;
    if (settings) {
#ifdef AW_ENABLE_SSH
        if (!settings->sshUsername || !*settings->sshUsername || !settings->sshPassword ||
            !*settings->sshPassword) {
            AW_LOG_ERROR(logger, "SSH requires a username and password");
            return AW_RESULT_PARAM_ERROR;
        }
        port = settings->sshPort ? settings->sshPort : 22;
        AW_LOG_INFO_F(logger, "SSH connecting to %.*s:%u", (int)host.size, host.str, (unsigned)port);
#else
        AW_LOG_ERROR(logger, "SSH support is unavailable in this build");
        return AW_RESULT_NOT_SUPPORTED;
#endif
    }
    if (!ConnectSocket(streams, host, port)) {
        if (settings) {
            AW_LOG_ERROR_F(logger, "SSH TCP connection to %.*s:%u failed", (int)host.size, host.str, (unsigned)port);
        }
        return settings ? AW_RESULT_SSH_CONNECT_FAILED : AW_RESULT_PTPIP_NO_CONNECT_UNENCRYPTED;
    }
    command->deadline = MTimerMilliseconds() + 60000;
#ifdef AW_ENABLE_SSH
    if (settings) {
        // Send small PTP requests immediately, even with SSH control traffic in flight.
        int enabled = 1;
        setsockopt(command->socket, IPPROTO_TCP, TCP_NODELAY, (const char*)&enabled, sizeof(enabled));
        AwResultCode rc = Login(command, settings, logger);
        return rc == AW_RESULT_OK ? Forward(command, logger, "command channel") : rc;
    }
#endif
    return AW_RESULT_OK;
}

AwResultCode AwIp_OpenEvent(AwIpStreams* streams, AwLog* logger) {
    AwIpStream* event = &streams->event;
    event->deadline = MTimerMilliseconds() + 5000;
#ifdef AW_ENABLE_SSH
    if (streams->command.ssh) {
        event->socket = streams->command.socket;
        event->ssh = streams->command.ssh;
        return Forward(event, logger, "event channel");
    }
#endif
    event->socket = MSockMakeTcpSocket();
    if (event->socket == MSOCK_INVALID) {
        return AW_RESULT_TRANSPORT_ERROR;
    }
    MSockSetSocketTimeout(event->socket, 5000);
    if (MSockConnectAddress(event->socket, &streams->address) != 0) {
        return AW_RESULT_TRANSPORT_ERROR;
    }
    MSockSetNonBlocking(event->socket, TRUE);
    return AW_RESULT_OK;
}

void AwIp_CloseStreams(AwIpStreams* streams) {
#ifdef AW_ENABLE_SSH
    AwIpStream* command = &streams->command;
    AwSshSession* ssh = command->ssh;
    if (ssh) {
        streams->event.socket = MSOCK_INVALID;
        if (ssh->session) {
            u64 deadline = MTimerMilliseconds() + 1000;
            CloseChannel(&streams->event, deadline);
            CloseChannel(command, deadline);
            command->deadline = deadline;
            int rc;
            do {
                rc = libssh2_session_disconnect(ssh->session, "Closing camera");
            } while (Retry(command, rc));
            shutdown(command->socket, 2);
            libssh2_session_free(ssh->session);
        }
#ifndef _WIN32
        pthread_mutex_destroy(&ssh->lock);
#endif
        free(ssh);
    }
#endif
    MSockClose(streams->event.socket);
    MSockClose(streams->command.socket);
}

static int Transfer(AwIpStream* stream, char* data, int size, b32 write) {
#ifdef AW_ENABLE_SSH
    if (stream->ssh) {
        return TransferSsh(stream, data, size, write);
    }
#endif
    for (;;) {
        int rc = write ? send(stream->socket, data, size, 0) : recv(stream->socket, data, size, 0);
        if (rc >= 0) {
            return rc;
        }
        if (!MSockGetLastOsError().timeout) {
            return 0;
        }
        if (!WaitForSocket(stream, !write, write, FALSE)) {
            return -1;
        }
    }
}

int AwIp_Read(AwIpStream* stream, char* buffer, int size) {
    return Transfer(stream, buffer, size, FALSE);
}

int AwIp_WriteAll(AwIpStream* stream, const void* data, size_t size) {
    const char* bytes = data;
    while (size) {
        if (MTimerMilliseconds() >= stream->deadline) {
            return -1;
        }
        int rc = Transfer(stream, (char*)bytes, size > INT_MAX ? INT_MAX : (int)size, TRUE);
        if (rc <= 0) {
            return rc;
        }
        size -= rc;
        bytes += rc;
    }
    return 1;
}
