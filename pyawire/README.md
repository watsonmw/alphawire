
# awire

Python bindings for [AlphaWire](https://github.com/watsonmw/alphawire) - a C library for Sony Alpha camera tethered control.

## Overview

`awire` provides a convenient Python interface to control Sony Alpha cameras via USB or IP connections. It is based on the AlphaWire C library, which focuses on minimal dependencies and broad camera support.

### Features
- **Fast and lightweight**: Minimal overhead for camera control.
- **Broad Compatibility**: Supports both pre-2020 and post-2020 Sony Alpha cameras.
- **Full Control**: Access to PTP device properties and camera settings.
- **Tethered Capture**: Trigger captures and download images directly.
- **Live View**: Real-time streaming support.

## Installation

   ```bash
   pip install awire
   ```

## Quick Start

### List Connected Cameras

```python
import awire
import time

def main():
    # Set logging level (optional)
    awire.log_set_level(awire.AwLogLevel.INFO)

    # Initialize device list
    device_list = awire.AwDeviceList()
    if not device_list.open():
        return

    # Start searching for cameras
    device_list.refresh()

    # Wait for discovery (or poll in a loop)
    while device_list.is_refreshing():
        device_list.poll_updates()
        time.sleep(0.1)

    # List found devices
    for device in device_list:
        print(f"Found: {device.manufacturer} {device.product} (S/N: {device.serial})")

    device_list.close()

if __name__ == "__main__":
    main()
```

## Development

To build and install the package in development mode:

1. **Install Build Dependencies**:
   ```bash
   pip install --upgrade build setuptools cffi
   ```

2. **Build the C extension**:
   ```bash
   python build_extension.py --debug
   ```
   On Windows, this enables native debug symbols and disables optimization while using the regular Python runtime; a debug build of Python is not required.

3. **Install in editable mode**:
   ```bash
   pip install -e .
   ```

### Building Wheels

   ```bash
   python -m build
   ```

On 64-bit Windows, wheels include a bundled `libusbK.dll` next to the extension.  This is so the extension can find any
Sony cameras using a `libusbk` driver.  Depending on the driver version and how devices are registered, the system 
`libusbK.dll` may not be able to find Sony cameras, but the bundled version can.  To override using the bundled
`libusbK.dll` and search for it on the path instead, set the following option when creating the device list:

```python
device_list = awire.AwDeviceList(use_system_libusbk=True)
```

## Compatibility

The package is built using the Python Stable ABI (Limited API), meaning a single wheel should work on all CPython versions from 3.9 onwards for a given platform.

## Windows WIA Backend

WIA backend uses Windows COM.

The simplest approach is to open, use and close the device list, devices and controls on one thread.
This works even if another library has already initialized that thread as a COM single-threaded  apartment (STA).

For a worker per camera, use the COM multithreaded apartment (MTA) on both the device-list thread
and each worker. AlphaWire initializes the MTA on threads where COM is uninitialized. If another
library has already selected STA, keep all WIA operations on that thread or use a fresh MTA thread
for the entire device-list lifecycle.

1. On the device-list thread, call `open()`, discover cameras and call `open_device()`.
2. On each worker, call `device.open_control()`, use that control only on that worker, and call
   `control.close()` in a `finally` block, even if `connect()` fails. Incompatible COM apartments
   cause `open_control()` to raise `RuntimeError`.
3. Join the workers before closing devices and the list on the original device-list thread.

Use explicit cleanup. Python finalizers can run on a different thread. Keep each control's entire  lifecycle in one
worker task if using a thread pool.

## License

MIT License. See the main [LICENSE](../LICENSE) file for details.

> **Note**: This project is not affiliated with or endorsed by Sony. 'Sony' and 'Alpha' are trademarks or registered trademarks of Sony Corporation.
