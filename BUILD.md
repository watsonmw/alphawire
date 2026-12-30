
Building with either CMake or Meson is supported.

The library is not single header, but should be easy to add to your own build system as well, just see the meson build
file as an example.

UIs are in C++ with DearImGui frontend, SDL3 is used.  DearImGui is included, SDL3 is built or downloaded when building
the UI.


Packages:

    libalphawire - static or shared object library (for use in your program / or just include source files and build yourself)
    awireinspect - Single-threaded camera UI - Live view / camera controls / PTP inspection
    awiremulti   - Multithreaded multi-camera UI - Tiled live view and shared controls for multiple cameras
    awire        - Python bindings for alphawire (directly builds alphawire sources into the python bindings)


CMake and Meson build libalphawire and both [desktop apps](docs/apps.md).

awire is built using the Python build module, see [README.md](pyawire/README.md).


Ubuntu
===

Packages needed:

    sudo apt install build-essential pkg-config
    sudo apt install libusb-1.0-0-dev libudev-dev libdbus-1-dev 


Only if building with CMake:

    sudo apt install cmake


Meson
===

Meson is a build system written in Python and installs as a Python package, so you may want to setup a separate
environment for it e.g. using conda or virtualenv.

Install meson and ninja:

    pip install meson ninja


Debug build:

    meson setup builddir
    cd builddir
    ninja


Release build:

    meson setup builddir --buildtype=release
    cd builddir
    ninja


CMake
===

Install CMake.

Debug build:

    cmake -S . -B cmake-build-debug -DCMAKE_BUILD_TYPE=Debug
    cmake --build cmake-build

Release build:

    cmake -S . -B cmake-build-release -DCMAKE_BUILD_TYPE=Release
    cmake --build cmake-build

Windows MinGW builds link the GCC runtime statically, so MinGW runtime DLLs should not be required.

Alphawire Development
===

For building the main library and example UI using meson and for building the Python binding, setup a conda environment.

First download Miniconda and install it.

Then create a conda environment:

    conda create -n alphawire python=3.13
    conda activate alphawire
    pip install meson ninja

Whenever you work on alphawire you can then activate the alphawire environment.

For building the Python bindings see: [README.md](pyawire/README.md).
