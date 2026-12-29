# Sony PTP/IP over SSH

Sony PC Remote with Access Authentication enabled uses SSH forwarding, to
pipe encrypted PTP/IP traffic through the camera's SSH server.  Alphawire
uses libssh2 + mbedTLS to communicate with the camera's SSH server.

The camera must be connected to Wifi or Ethernet to enable PTP/IP over SSH.
Only cameras from ~2020 or later support PTP/IP over SSH.  Check your camera's
documentation to find the settings to enable PC Remote over IP and encryption
settings.


## Build with SSH

SSH is optional for source builds. Enabling it downloads and verifies the
libssh2 and mbedTLS releases pinned in `subprojects/*.wrap` and links them
statically. All three build paths need CMake for SSH. Direct TCP and
discovery work without SSH / libssh2 support builtin.

To build the C sources and example programs:

With CMake:

```shell
cmake -S . -B build-ssh -DAW_ENABLE_SSH=ON
cmake --build build-ssh
```

Or with Meson:

```shell
meson setup build-meson-ssh -Dssh=true --buildtype=release
meson compile -C build-meson-ssh
```

Building / updating Python bindings during development:

```shell
conda activate alphawire
cd pyawire
python build_extension.py --ssh --only-if-changed
```

For building Python wheels, SSH can be enabled with:

```shell
cd pyawire
AW_ENABLE_SSH=1 python -m pip wheel .
```

## Open a camera

In the debug UI, select a camera and choose **Connect**. In Multicam, use
**Connect** next to the camera address for devices that require SSH or pairing.
If the camera requires SSH and the linked library lacks it, the UI shows
an error before requesting credentials. C callers can check
`AwHasFeature(AW_FEATURE_SSH)` before displaying their own login dialog.
In Python, use `AwDeviceList.has_feature(AwFeature.SSH)`. Both checks work
before opening a device list.

When prompted, compare the entire `SHA256:...` fingerprint with the
camera’s Access Authentication screen. Choose **Confirm fingerprint** only
if they match. Otherwise, choose **Cancel**. The fingerprint can change when
the camera restarts.

The debug UI uses saved credentials when you choose **Connect**. Multicam
tries them on discovery and reconnect. A failed attempt opens the dialog.
If the fingerprint changes, verify the new one and enter the password again.

C callers can use `AwIp_GetSshFingerprint(host, port, &pin)` to obtain
the unverified value in `pin.value` (`AwSshFingerprint`). Compare it with
the camera display before trusting it. A null `sshFingerprint` in C skips
verification and emits a warning.

For the C API, include `aw/platform/ip/aw-backend-ip.h` and keep the strings
and GUID valid for the duration of the call. For direct PTP/IP, pass `NULL`
or set only the pairing fields. Direct opens return `AW_RESULT_SSH_REQUIRED`
if discovery indicates that the camera requires SSH.

```c
AwIpParams settings = {
    .sshUsername = username,
    .sshPassword = password,
    .sshFingerprint = trustedFingerprint
};
AwDevice* device = NULL;
AwResult result = AwIp_OpenDevice(&list, info, &settings, &device);
```

For Python, after discovery, pass the same values as keyword arguments.

```python
from getpass import getpass

device, result = devices.open_device(
    info,
    ssh_username=input("Camera username> "),
    ssh_password=getpass("Camera password> ")
)
```

- `sshRequired` and `pairingRequired` appear as `ssh_required` and
  `pairing_required` in Python. If the descriptor is unavailable, both default
  to false for compatibility. Discovery uses unauthenticated HTTP. For a known
  SSH camera always pass SSH settings, even if the discovery hint is absent.
- Plain open returns `SSH_REQUIRED` when SSH is advertised. An explicit SSH
  open forces SSH and returns `NOT_SUPPORTED` in a build without SSH.
  Failures distinguish `SSH_CONNECT_FAILED`, `SSH_HOST_KEY_FAILED`,
  `SSH_LOGIN_FAILED` and `SSH_FORWARD_FAILED`. C names have the `AW_RESULT_`
  prefix. No SSH failure triggers a direct TCP retry.


## Device identifiers

Discovery reads `AwDeviceInfo.serial` from `X_DeviceInfo/X_SerialVersion`
in `DigitalImagingDesc.xml`. If the camera omits the serial, it stays empty.
Discovery reads the MAC address from
`X_DigitalImagingDeviceInfo/X_DeviceInfo/X_MacAddress` in the same file.
If missing or blank, it uses the last 12 characters of the device UDN.