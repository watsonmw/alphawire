# AlphaWire desktop apps for 64-bit Windows

Extract the entire archive to a writable folder. Close one app before using
the same camera in the other.

Enable **PC Remote** on each Sony Alpha camera. Connect by USB or put the
camera and PC on the same network. Allow a few seconds for discovery.
For first-time PTP/IP pairing, open the camera's pairing menu, choose
**Connect** in the app and approve **AlphaWire** on the camera. This build
supports USB and PTP/IP.

## AlphaWire Debug (`alphawireui.exe`)

1. Select a camera in **Device List** and choose **Connect**. Try **Refresh**
   if the list is empty.
2. To see the camera view finder images under **Camera Controls** enable 
   **LiveView** .
3. To take a shot, under **Camera Controls** check **Half-Press** and then
   press **Shutter**. While **Half-Press** is checked many camera settings
   cannot be modified, so uncheck if you wish to change.
4. In **Capture Files**, choose **Download** or enable **Auto Download**.
   Files keep their original names in the app's working directory.

For troubleshooting, enable **Show Log** in **Device List** and select
**DEBUG**. Use **Inspect Controls** to examine the connected camera's
available properties and events.

## AlphaWire Multicam (`awiremulti.exe`)

1. Multicam opens available cameras automatically.
2. Choose a **Capture directory** and use **Camera names...** to give each
   camera a filename prefix such as `Left` or `Right`.
3. Check **Half-Press**, Hold **Shutter** to trigger all connected cameras
   and release to finish. While **Half-Press** is checked many camera
   settings cannot be modified, so uncheck if you wish to change.
   Shutter open timing will vary between camera models, and can even differ
   from shot to shot on the same camera.
   **Half-Press** and **AF-On** stay active until unchecked.

**Auto download** is on by default. Each shutter press groups files in a
timestamped folder under `captures\` in the working directory by default.
If you disable automatic downloads, use **Download pending**. If saving
fails, keep the app open and choose a writable directory so it can retry.
