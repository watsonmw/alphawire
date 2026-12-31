# AlphaWire desktop apps

The AlphaWire desktop apps are both example programs illustrating how to use
the AlphaWire library and useful UIs for doing common tethering tasks, such
as shooting with multiple cameras.

**AlphaWire Multicam** (`awiremulti`) auto connects to any tethered cameras.
Displays Live view for each camera in a tiled view.  Capture from all cameras
at once.  Worker threads communicate with each camera independently, so the
UI stays responsive.

**AlphaWire Inspect** (`awireinspect`) shows which Sony PTP features a camera
supports. Change camera settings and try library operations such as live view
and capture. Camera calls run on the UI thread, making it easy to step through
the library in a debugger. On slow connections or during long operations, the
UI waits for the call to finish.

Close the first app before opening the same camera in the other.

## Camera Tethering

Tether over USB or Ethernet / Wi-Fi (IP).

Enable **PC Remote** on each Sony camera, the exact settings vary by model / 
camera firmware, so check the camera's manual.

USB tethering is supported by most cameras even old ones, but around 2020 and
later most cameras also started supporting IP based tethering.

IP traffic is optionally encrypted / secured via SSH tunnels on most models.
For any camera model that supports it this is the default.

For first-time PTP/IP pairing, open the camera's pairing menu, choose
**Connect** in the app and approve **AlphaWire** on the camera. 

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

Each shutter press groups files in a timestamped folder under `captures\` in
the working directory by default.  **Auto download** automatically downloads
images and saves them locally.   For example, a two-camera shot can produce
the following files.

```text
captures/2026-12-28_14-30-05-123/Left_0001.ARW
captures/2026-12-28_14-30-05-123/Right_0001.ARW
```

Files already pending at startup use the app's startup timestamp. If a write
fails, keep Multicam open and select a writable directory. The app holds the
downloaded file in memory while it retries.

## AlphaWire Inspect (`awireinspect.exe`)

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

