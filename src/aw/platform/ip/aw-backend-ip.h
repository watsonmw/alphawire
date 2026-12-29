#pragma once

#include "aw/aw-device-list.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // SSH connection parameters
    const char* sshUsername;
    const char* sshPassword;
    const char* sshFingerprint; // Trusted OpenSSH SHA256 fingerprint or NULL to skip the check
    u16 sshPort; // Zero selects port 22 for SSH connections

    // Plaintext connection parameters
    const u8* pairingGuid; // 16 initiator bytes in wire order, or NULL for "AlphaWire PTP IP"
    const char* pairingName; // UTF-8 display name (1–255 UTF-16 units), or NULL for "AlphaWire"
} AwIpParams;

typedef struct {
    char value[51]; // SHA256: plus 43 unpadded base64 characters and NUL
} AwSshFingerprint;

// Fetch the untrusted host key fingerprint without authenticating or forwarding.
// Verify it against the camera display before passing it to AwIpParams.
AW_EXPORT AwResult AwIp_GetSshFingerprint(MStrView host, u16 port, AwSshFingerprint* out);

// Any SSH field (username, password, fingerprint or nonzero port) forces SSH.
// NULL or pairing-only params use direct PTP/IP unless discovery requires SSH.
AW_EXPORT AwResult AwIp_OpenDevice(AwDeviceList* self, AwDeviceInfo* deviceInfo,
                                   const AwIpParams* params, AwDevice** deviceOut);

AwResult AwIpDeviceList_OpenBackend(AwBackend* backend, int timeoutMilliseconds);

#ifdef __cplusplus
}
#endif
