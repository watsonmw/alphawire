UI
===

- Connect multiple cameras at the same time (maybe with separate UI)
- Detect transport errors and disconnect
- Make debugger secondary
- Maybe do a virtual camera for testing?
- Button list and control tab
  - Make tab list for camera settings
  - Add buttons UI

API
===

- Settings apply from JSON file
  - Save settings to JSON file
  - Load/Apply settings from JSON file
  - API updates
    - Str setter
      - Str: set directly
    - int setter
      - Enum: Set based on index or value?
      - Int Range: set directly if in range


Backends
===

- IP: Don't copy packet buffer so much
- IP: Connect via IP only?

Python Bindings
===

- Extend tester to test more of the API
  - Maybe with expected features per camera model

Documentation
===

- Settings needed to connect to camera.
- PTP/IP setup (pairing and Access Authentication)


SSH
===

- Check other cameras
- OpenSSL on Linux for speed? Native build for windows / osx 
 