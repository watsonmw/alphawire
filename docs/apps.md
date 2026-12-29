# AlphaWire desktop apps

Use **AlphaWire Debug** (`alphawireui`) to set up and test one camera.
Use **AlphaWire Multicam** (`awiremulti`) for a tiled preview and shared
capture controls. Close the first app before opening the same camera in the other.

## Build and launch

Install the [build prerequisites](../BUILD.md). From the repository root,
choose one of the following builds. Both commands enable SSH for cameras
with Access Authentication. Omit the SSH option for USB and direct PTP/IP only.

**CMake**

```sh
cmake -S . -B build-apps -DCMAKE_BUILD_TYPE=Release -DAW_ENABLE_SSH=ON
cmake --build build-apps --config Release --target alphawireui awiremulti
```

**Meson**

```sh
meson setup build-apps --buildtype=release -Dssh=true
meson compile -C build-apps alphawireui awiremulti
```

Run `./build-apps/alphawireui` or `./build-apps/awiremulti`. With Visual
Studio, launch `build-apps\Release\alphawireui.exe` or
`build-apps\Release\awiremulti.exe`. Relative download paths start in
the directory from which you launch the app.

## Connect a camera

Enable PC Remote on the camera. Connect it by USB or join the same network
as the computer. Allow a few seconds for network discovery.

- For first-time PTP/IP pairing, open the camera's pairing menu before
  choosing **Connect** in the dialog. Approve **AlphaWire** on the camera.
- For SSH, compare the entire fingerprint with the camera's Access
  Authentication screen before entering credentials. Both apps share saved
  logins. Saving is optional and stores the password in plain text.
  See [SSH login and storage](ptpip-ssh.md#open-a-camera) for details.

## AlphaWire Debug

1. In **Device List**, select a camera and choose **Connect**, or double-click
   its row. Use **Refresh** to scan again. **Protocol Version** defaults to
   3.00. Select 2.00 before connecting if the camera requires it.
2. In **Camera Controls**, enable **LiveView** to frame the shot. Use
   **Half-Press**, **AF-On** or **Shutter** as supported by the camera.
3. Under **Capture Files**, choose **Download** for a pending file or enable
   **Auto Download**. The app writes the camera's original filename in the
   working directory. Use a separate folder to avoid overwriting earlier shots.
4. Enable **Inspect Controls** to examine properties, controls, operations
   and events. For connection problems, enable **Show Log** in **Device List**
   and select **DEBUG**. Choose **Disconnect** when finished.

## AlphaWire Multicam

Multicam uses protocol 3.00 and automatically opens available USB and direct
IP cameras. For pairing or a first SSH login, choose **Connect** beside the
camera address. Multicam tries saved logins on discovery and reconnect.
If a login fails and you cancel, choose **Connect** to try again manually.

1. Check the connected count and each camera's preview. Toggle **Live view**
   to pause previews while keeping the cameras connected.
2. Set **Capture directory** with **Browse...** or type a path and choose
   **Apply**. Use **Camera names...** to assign filename prefixes such as
   `Left` and `Right`.
3. **Half-Press** and **AF-On** stay active until unchecked. Hold **Shutter**
   to press the shutter on all connected cameras and release it to finish.
   Each camera processes the command independently, so exposure times can differ.
4. **Auto download** is on by default. Turn it off to use **Download pending**
   instead. Check each tile for the last saved filename or a transfer error.

Each shutter press starts a timestamped folder under `captures/` by default.
For example, a two-camera shot can produce the following files.

```text
captures/2026-12-28_14-30-05-123/Left_0001.ARW
captures/2026-12-28_14-30-05-123/Right_0001.ARW
```

Files already pending at startup use the app's startup timestamp. If a write
fails, keep Multicam open and select a writable directory. The app holds the
downloaded file in memory while it retries.
