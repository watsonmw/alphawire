#
# Alphawire Python extension build script.
# Compiles alphawire C source files directly into a Python CFFI extension.
#

import argparse
import subprocess

import cffi
import os
import sys
import glob
import shutil
import sysconfig


def get_latest_mod_time(files):
    latest = 0
    for f in files:
        if os.path.exists(f):
            latest = max(latest, os.path.getmtime(f))
    return latest

def get_script_dir():
    return os.path.dirname(os.path.abspath(__file__))


PROJECT_ROOT = None

def project_root():
    global PROJECT_ROOT
    if PROJECT_ROOT is None:
        script_dir = get_script_dir()
        # In a source checkout, pyawire/ and src/ are subdirectories of the root.
        # In an sdist, files of pyawire/ are at the root and src/ is also at the root.

        # Check if we are in a source checkout
        parent_dir = os.path.dirname(script_dir)
        if os.path.isfile(os.path.join(parent_dir, "src", "aw", "aw.h")):
            PROJECT_ROOT = parent_dir
        # Check if we are in an sdist
        elif os.path.isfile(os.path.join(script_dir, "src", "aw", "aw.h")):
            PROJECT_ROOT = script_dir
        elif os.path.isdir(os.path.join(script_dir, "src")):
            PROJECT_ROOT = script_dir
        else:
            PROJECT_ROOT = parent_dir

        PROJECT_ROOT = os.path.abspath(PROJECT_ROOT)
        print(f"Project root: {PROJECT_ROOT}")
    return PROJECT_ROOT


def root_path(path: str) -> str:
    return os.path.join(project_root(), path)


def validate_libusbk_arch(platform_tag=None):
    if platform_tag is None:
        platform_tag = sysconfig.get_platform()

    platform_tag = platform_tag.lower()
    if platform_tag == 'win-amd64':
        arch = "amd64"
    elif platform_tag == 'win32':
        arch = "x86"
    elif platform_tag == 'win-arm64':
        print("libusbK.dll not bundled for arm64 - currently untested on arm")
        return None
    else:
        print(f"libusbK.dll not bundled for {platform_tag}")
        return None

    dll_path = root_path(os.path.join("libs", "libusbk", arch, "libusbK.dll"))
    if not os.path.isfile(dll_path):
        raise FileNotFoundError(f"Bundled libusbK DLL is missing: {dll_path}")
    return dll_path


def copy_libusbk_runtime(output_dir):
    dll_path = validate_libusbk_arch()
    if dll_path is None:
        return None
    else:
        os.makedirs(output_dir, exist_ok=True)
        destination = os.path.join(output_dir, "libusbK.dll")
        if os.path.normcase(os.path.abspath(dll_path)) != os.path.normcase(os.path.abspath(destination)):
            shutil.copy2(dll_path, destination)
        return destination


def add_libusbk_wheel_files(build_data):
    dll_path = validate_libusbk_arch()
    if dll_path is None:
        return

    license_path = root_path(os.path.join("libs", "libusbk", "LICENSE-bsd.txt"))
    if not os.path.isfile(license_path):
        raise FileNotFoundError(f"libusbK license notice is missing: {license_path}")

    force_include = build_data.setdefault("force_include", {})
    force_include[dll_path] = "awire/libusbK.dll"
    force_include[license_path] = "awire/licenses/libusbK-LICENSE.txt"


# Compile with debug options while keeping the regular Python runtime.
# Setuptools' MSVC defaults include release optimization and link-time options,
# which override the requested debug settings. Filter them only for this compile;
# enabling setuptools' debug runtime would instead require a debug build of Python.
def _compile_with_msvc_debug_options(ffi_builder, msvc_compiler_class=None):
    if msvc_compiler_class is None:
        import importlib
        from distutils.ccompiler import compiler_class

        module_name, class_name, _ = compiler_class["msvc"]
        compiler_module = importlib.import_module(f"distutils.{module_name}")
        msvc_compiler_class = getattr(compiler_module, class_name)

    original_initialize = msvc_compiler_class.initialize

    def initialize_for_debug(compiler, *args, **kwargs):
        original_initialize(compiler, *args, **kwargs)
        release_compile_options = {"/o2", "/gl", "/dndebug"}
        compiler.compile_options = [
            option for option in compiler.compile_options
            if option.lower() not in release_compile_options
        ]

        release_link_options = {"/ltcg"}
        for name in (
            "ldflags_exe", "ldflags_exe_debug", "ldflags_shared",
            "ldflags_shared_debug", "ldflags_static", "ldflags_static_debug",
        ):
            options = getattr(compiler, name, None)
            if options is not None:
                options[:] = [option for option in options if option.lower() not in release_link_options]

    msvc_compiler_class.initialize = initialize_for_debug
    try:
        ffi_builder.compile(verbose=True)
    finally:
        msvc_compiler_class.initialize = original_initialize


def get_pkg_config_flags(package: str):
    try:
        cflags = subprocess.check_output(
            ["pkg-config", "--cflags-only-I", package],
            text=True
        ).strip().split()
        # Strip '-I' prefix
        inc_dirs = [flag[2:] for flag in cflags if flag.startswith("-I")]

        libs = subprocess.check_output(
            ["pkg-config", "--libs", package],
            text=True
        ).strip().split()

        return inc_dirs, libs
    except (subprocess.SubprocessError, FileNotFoundError):
        print(f"pkg-config not found, unable to locate {package} headers and libraries")
        return None, None


def setup(debug=False, ssh=False, wheel_data=None):
    ffi_builder = cffi.FFI()

    # src/ is in the parent directory when building from within pyawire/ and in the current directory when building from
    # within sdist

    ffi_builder.cdef("""
typedef char i8;
typedef unsigned char u8;
typedef short i16;
typedef unsigned short u16;
typedef int i32;
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;
typedef int b32;

typedef void* (*M_malloc_t)(void* alloc, size_t size);
typedef void* (*M_realloc_t)(void* alloc, void* mem, size_t oldSize, size_t newSize);
typedef void (*M_free_t)(void* alloc, void* mem, size_t size);

typedef struct {
    M_malloc_t mallocFunc;
    M_realloc_t reallocFunc;
    M_free_t freeFunc;
    char* name;
    ...;
} MAllocator;

typedef struct {
    char* str;
    u32 size;
    u32 capacity;
} MStr;

typedef struct {
    u8* mem;
    u32 size;
    u32 capacity;
    MAllocator* allocator;
} MMemIO;

typedef enum {
    AW_LOG_LEVEL_TRACE = 4,
    AW_LOG_LEVEL_DEBUG = 3,
    AW_LOG_LEVEL_INFO = 2,
    AW_LOG_LEVEL_WARNING = 1,
    AW_LOG_LEVEL_ERROR = 0
} AwLogLevel;

struct AwLog;
typedef void (*AwPLog_Log_Func)(struct AwLog* logger, AwLogLevel level, const char *message);

typedef struct AwLog {
    AwLogLevel level;
    AwPLog_Log_Func logFunc;
    void* userData;
    char msgBuffer[1024];
} AwLog;

typedef int AwBackendType;

typedef struct {
    AwBackendType backendType;
    MStr manufacturer;
    MStr product;
    MStr serial;
    MStr usbSerial;
    MStr ipAddress;
    MStr macAddress;
    u16 usbVID;
    u16 usbPID;
    u16 usbVersion;
    MStr locator;
    u32 backendId;
    b32 sshRequired;
    b32 pairingRequired;
} AwDeviceInfo;

typedef struct {
    const char* sshUsername;
    const char* sshPassword;
    const char* sshFingerprint;
    u16 sshPort;
    const u8* pairingGuid;
    const char* pairingName;
} AwIpParams;

typedef struct AwBackend AwBackend;

typedef struct AwDevice {
    ...;
    AwBackendType backendType;
    b32 disconnected;
    void* device;
    AwDeviceInfo deviceInfo;
} AwDevice;

typedef struct {
    b32 disallowSpawnEventThread;
    b32 useSystemLibusbK;
} AwBackendConfig;

typedef struct {
    struct { size_t size; size_t capacity; AwDeviceInfo* data; } devices;
    struct { size_t size; size_t capacity; AwBackend* data; } backends;
    struct { size_t size; size_t capacity; AwDevice** data; } openDevices;
    u32 timeoutMilliseconds;
    AwBackendConfig backendConfig;
    MAllocator* allocator;
    AwLog logger;
} AwDeviceList;

typedef enum {
    AW_RESULT_OK = 0,
    AW_RESULT_TIMEOUT = 1,
    AW_RESULT_UNSUPPORTED = 2,
    AW_RESULT_CONNECTION_CLOSED = 3,
    AW_RESULT_MALFORMED_RESPONSE = 4,
    AW_RESULT_TRANSPORT_ERROR = 5,
    AW_RESULT_PTPIP_NO_CONNECT_UNENCRYPTED = 6,
    AW_RESULT_PTP_FAILURE = 7,
    AW_RESULT_PARAM_ERROR = 8,
    AW_RESULT_NOT_SUPPORTED = 9,
    AW_RESULT_DEVICE_INFO_FAILURE = 10,
    AW_RESULT_BACKEND_NOT_FOUND = 11,
    AW_RESULT_SSH_REQUIRED = 12,
    AW_RESULT_SSH_CONNECT_FAILED = 13,
    AW_RESULT_SSH_HOST_KEY_FAILED = 14,
    AW_RESULT_SSH_LOGIN_FAILED = 15,
    AW_RESULT_SSH_FORWARD_FAILED = 16,
} AwResultCode;

typedef struct {
    AwResultCode code;
    int ptp;
} AwResult;

void Aw_InitDefaultAllocator(MAllocator* allocator);

typedef enum {
    AW_FEATURE_BACKEND_WIA = ...,
    AW_FEATURE_BACKEND_LIBUSBK = ...,
    AW_FEATURE_BACKEND_IOKIT = ...,
    AW_FEATURE_BACKEND_LIBUSB = ...,
    AW_FEATURE_BACKEND_IP = ...,
    AW_FEATURE_SSH = ...,
} AwFeature;

b32 AwHasFeature(u32 flags);
b32 AwDeviceList_Open(AwDeviceList* self, MAllocator* allocator);
b32 AwDeviceList_Close(AwDeviceList* self);
b32 AwDeviceList_RefreshList(AwDeviceList* self);
b32 AwDeviceList_NeedsRefresh(AwDeviceList* self);
b32 AwDeviceList_IsRefreshingList(AwDeviceList* self);
b32 AwDeviceList_PollUpdates(AwDeviceList* self);
size_t AwDeviceList_NumDevices(AwDeviceList* self);
AwResult AwDeviceList_OpenDevice(AwDeviceList* self, AwDeviceInfo* deviceInfo, AwDevice** deviceOut);
AwResult AwIp_OpenDevice(AwDeviceList* self, AwDeviceInfo* deviceInfo, const AwIpParams* settings, AwDevice** deviceOut);
AwResult AwDeviceList_CloseDevice(AwDeviceList* self, AwDevice* device);

typedef enum {
    SDI_EXTENSION_VERSION_200 = 200,
    SDI_EXTENSION_VERSION_300 = 300,
} AwSonyProtocolVersion;

typedef union {
    u8 u8;
    i8 i8;
    u16 u16;
    i16 i16;
    u32 u32;
    i32 i32;
    u64 u64;
    i64 i64;
    char u128[16];
    char i128[16];
    MStr str;
} AwPtpPropValue;

typedef struct {
    AwPtpPropValue min;
    AwPtpPropValue max;
    AwPtpPropValue step;
} AwPtpRange;

typedef struct {
    struct { size_t size; size_t capacity; AwPtpPropValue* data; } set;
    struct { size_t size; size_t capacity; AwPtpPropValue* data; } getSet;
} AwPtpPropertyEnum;

typedef struct {
    u16 propCode;
    u16 dataType;
    AwPtpPropValue defaultValue;
    AwPtpPropValue value;
    u8 getSet;
    u8 isEnabled;
    u8 formFlag;
    union {
        AwPtpRange range;
        AwPtpPropertyEnum enums;
    } form;
    u8 isNotch;
    ...;
} AwPtpProperty;

typedef struct {
    AwPtpPropValue propValue;
    MStr str;
    u16 flags;
} AwPtpPropValueEnum;

typedef struct {
    struct { size_t size; size_t capacity; AwPtpPropValueEnum* data; } values;
} AwPtpPropValueEnums;

typedef struct {
    struct { size_t size; size_t capacity; AwPtpPropValueEnum* data; } values;
    size_t size;
    b32 owned;
} AwPtpPropValueEnumArray;

typedef struct {
    u16 controlCode;
    u16 dataType;
    u8 controlType;
    u8 formFlag;
    char* label;
    union {
        AwPtpRange range;
        AwPtpPropValueEnumArray enums;
    } form;
} AwPtpControl;

typedef struct {
    AwDevice* device;
    MAllocator* allocator;
    AwLog logger;
    u16 protocolVersion;
    MStr manufacturer;
    MStr model;
    MStr deviceVersion;
    MStr serialNumber;
    ...;
} AwControl;

typedef struct {
    u16 frameType;
    u16 focusFrameState;
    u8 priority;
    u32 x;
    u32 y;
    u32 height;
    u32 width;
} AwFocusFrame;

typedef struct {
    u32 xDenominator;
    u32 yDenominator;
    struct { size_t size; size_t capacity; AwFocusFrame* data; } frames;
} AwFocusFrames;

typedef struct {
    u16 faceFrameType;
    u16 faceFocusFrameState;
    u16 selectionState;
    u8 priority;
    u32 xNumerator;
    u32 yNumerator;
    u32 height;
    u32 width;
} AwFocusFrameFace;

typedef struct {
    u32 xDenominator;
    u32 yDenominator;
    struct { size_t size; size_t capacity; AwFocusFrameFace* data; } frames;
} AwFaceFrames;

typedef struct {
    u16 trackingFrameType;
    u16 trackingFrameState;
    u8 priority;
    u32 xNumerator;
    u32 yNumerator;
    u32 height;
    u32 width;
} AwFocusFrameTracking;

typedef struct {
    u32 xDenominator;
    u32 yDenominator;
    struct { size_t size; size_t capacity; AwFocusFrameTracking* data; } frames;
} AwTrackingFrames;

typedef struct {
    u16 version;
    AwFocusFrames focus;
    AwFaceFrames face;
    AwTrackingFrames tracking;
} AwLiveViewFrames;

typedef struct {
    MStr filename;
    int objectFormat;
    size_t size;
} AwPtpCapturedImageInfo;

typedef enum {
    PTP_StoreAdded = 0x4004,
    PTP_StoreRemoved = 0x4005,
    PTP_ObjectAdded = 0xC201,
    PTP_ObjectRemoved = 0xC202,
    PTP_DevicePropChanged = 0xC203,
    PTP_DateTimeSettingResult = 0xC205,
    PTP_CapturedEvent = 0xC206,
    PTP_CWBCapturedResult = 0xC208,
    PTP_CameraSettingReadResult = 0xC209,
    PTP_FTPSettingReadResult = 0xC20A,
    PTP_MediaFormatResult = 0xC20B,
    PTP_FTPDisplayNameListChanged = 0xC20C,
    PTP_ContentsTransferEvent = 0xC20D,
    PTP_ZoomAndFocusPositionEvent = 0xC20E,
    PTP_DisplayListChangedEvent = 0xC20F,
    PTP_MediaProfileChanged = 0xC210,
    PTP_ControlJobListEvent = 0xC211,
    PTP_ControlUploadDataResult = 0xC214,
    PTP_FocusPositionResult = 0xC218,
    PTP_LensInformationChanged = 0xC21B,
    PTP_OperationResults = 0xC222,
    PTP_AFStatus = 0xC223,
    PTP_MovieRecOperationResults = 0xC224,
} AwPtpEventCode;

typedef struct {
    AwPtpEventCode code;
    u32 size;
    union {
        struct {
            u32 param1;
            u32 param2;
            u32 param3;
        };
        struct {
            u32 objectHandle;
        };
    };
} AwPtpEvent;

typedef struct {
    size_t size;
    size_t capacity;
    AwPtpEvent* data;
} AwPtpEventArray;

enum AwPropertyEnumFlags {
    AwPropertyEnumFlags_KNOWN_ONLY = 1 << 0,
    AwPropertyEnumFlags_ALWAYS_STRINGIFY = 1 << 1,
};

AwResult AwControl_Init(AwControl* self, AwDevice* device, MAllocator* allocator);
AwResult AwControl_Connect(AwControl* self, AwSonyProtocolVersion version);
AwResult AwControl_Cleanup(AwControl* self);
AwResult AwControl_RefreshProperties(AwControl* self, b32 fullRefresh);

size_t AwControl_NumProperties(AwControl* self);
AwPtpProperty* AwControl_GetPropertyByIndex(AwControl* self, u16 index);
AwPtpProperty* AwControl_GetPropertyByCode(AwControl* self, u16 propertyCode);
AwPtpProperty* AwControl_GetPropertyById(AwControl* self, const char* id);
b32 AwControl_GetEnumsForProperty(AwControl* self, MAllocator* allocator, AwPtpProperty* property, i32 flags,
                                  AwPtpPropValueEnums* outEnums);
void AwControl_FreePropValueEnums(AwControl* self, AwPtpPropValueEnums* outEnums);
b32 AwControl_GetPropertyValueAsStr(AwControl* self, MAllocator* alloc, AwPtpProperty* property, MStr* strOut);
b32 AwControl_GetPropertyValueAsKnownStr(AwControl* self, MAllocator* alloc, AwPtpProperty* property, MStr* strOut);
b32 AwControl_GetPropertyGivenValueAsStr(AwControl* self, MAllocator* allocator, AwPtpProperty* property,
                                         AwPtpPropValue* value, MStr* outStr);
b32 AwControl_GetPropertyGivenValueFromStr(AwControl* self, MAllocator* allocator, AwPtpProperty* property, MStr* str,
                                           AwPtpPropValue* outValue);

AwResult AwControl_SetPropertyValue(AwControl* self, AwPtpProperty* property, AwPtpPropValue value);
AwResult AwControl_SetPropertyStr(AwControl* self, AwPtpProperty* property, MStr value);
AwResult AwControl_SetPropertyNotch(AwControl* self, AwPtpProperty* property, i8 notch);
b32 AwControl_IsPropertyWritable(AwControl* self, AwPtpProperty* property);
b32 AwControl_GetPropertyId(AwControl* self, AwPtpProperty* property, MStr* idOut);

size_t AwControl_NumControls(AwControl* self);
AwPtpControl* AwControl_GetControlByIndex(AwControl* self, u16 index);
AwPtpControl* AwControl_GetControlByCode(AwControl* self, u16 controlCode);
AwResult AwControl_SetControlValue(AwControl* self, u16 controlCode, AwPtpPropValue value);
AwResult AwControl_SetControlToggle(AwControl* self, u16 controlCode, b32 pressed);

AwResult AwControl_GetLiveViewImage(AwControl* self, MMemIO* outFile, AwLiveViewFrames* outLiveViewFrames);
void AwControl_FreeLiveViewFrames(AwControl* self, AwLiveViewFrames* liveViewFrames);

int AwControl_GetPendingFiles(AwControl* self);
AwResult AwControl_GetCapturedImage(AwControl* self, MMemIO* outFile, AwPtpCapturedImageInfo* outCii);

AwResult AwControl_ReadEvents(AwControl* self, int timeoutMilliseconds, MAllocator* alloc, AwPtpEventArray* outEvents);

void AwLog_Log(AwLog* logger, AwLogLevel level, const char *fmt, ...);
void AwLog_LogDefault(AwLog* logger, AwLogLevel level, const char *message);

char* AwGetPropertyLabel(u16 propCode);
char* AwGetControlLabel(u16 controlCode);
char* AwGetEventLabel(u16 eventCode);
char* AwGetOperationLabel(u16 operationCode);

void Aw_StrFree(MAllocator* allocator, MStr* str);
void Aw_MemIOFree(MMemIO* memIO);
void Aw_PtpEventArrayFree(MAllocator* allocator, AwPtpEventArray* array);
""")

    common_sources = [
        "src/mlib/mlib.c",
        "src/mlib/mlib-file-stdlib.c",
        "src/mlib/mlib-log-stdlib.c",
        "src/mlib/utf8.c",
        "src/aw/aw-backend.c",
        "src/aw/aw-control.c",
        "src/aw/aw-device-list.c",
        "src/aw/aw-log.c",
        "src/aw/aw-util.c",
        "src/aw/platform/usb-const.c",
    ]

    ip_sources = [
        "src/mlib/msock.c",
        "src/mlib/mxml.c",
        "src/aw/platform/ip/ip-stream.c",
        "src/aw/platform/ip/http-client.c",
        "src/aw/platform/ip/aw-backend-ip.c",
    ]

    platform_sources = []
    platform_defines = []
    extra_link_args = []
    extra_compile_args = []
    include_dirs = [os.path.normpath(root_path("src"))]

    if sys.platform == "darwin":
        platform_sources = ["src/aw/platform/osx/aw-backend-iokit.c"] + ip_sources
        platform_defines = [
            ("AW_ENABLE_IOKIT", None),
            ("AW_ENABLE_IP", None),
            ("M_PTHREADS", None),
        ]
        extra_link_args = ["-framework", "IOKit", "-framework", "CoreFoundation"]
        extra_compile_args = ["-fvisibility=hidden"]
    elif sys.platform.startswith("linux"):
        platform_sources = ["src/aw/platform/libusb/aw-backend-libusb.c"] + ip_sources
        platform_defines = [
            ("AW_ENABLE_LIBUSB", None),
            ("AW_ENABLE_IP", None),
            ("M_PTHREADS", None),
        ]
        libusb_includes, libusb_libs = get_pkg_config_flags("libusb-1.0")
        if libusb_includes is not None:
            include_dirs.extend([os.path.normpath(d) for d in libusb_includes])
            extra_link_args.extend(libusb_libs)
        else:
            fallback = "/usr/include/libusb-1.0"
            print(f"libusb-1.0 not found, using hardcoded fallback location for headers: {fallback}")
            include_dirs.append(os.path.normpath(fallback))
            extra_link_args.append("-lusb-1.0")
        extra_compile_args = ["-fvisibility=hidden"]
    elif sys.platform.startswith("win32"):
        validate_libusbk_arch()
        platform_sources = [
            "src/aw/platform/windows/aw-backend-libusbk.c",
            "src/aw/platform/windows/aw-backend-wia.c",
            "src/aw/platform/windows/win-utils.c"
        ] + ip_sources
        platform_defines = [
            ("WINVER", "0x0A00"),
            ("_WIN32_WINNT", "0x0600"),
            ("AW_ENABLE_LIBUSBK", None),
            ("AW_ENABLE_WIA", None),
            ("AW_ENABLE_IP", None)
        ]
        include_dirs.append(os.path.normpath(root_path("libs/libusbk")))
        extra_link_args = ['ws2_32.lib', 'Iphlpapi.lib', 'dbghelp.lib',
                           'ole32.lib', 'wiaguid.lib', 'shell32.lib', 'Oleaut32.lib']

    archives = []
    if ssh:
        from build_ssh import build_ssh
        headers, archives = build_ssh(project_root(), wheel_data)
        platform_defines.append(("AW_ENABLE_SSH", None))
        include_dirs.extend(headers)
        extra_link_args.extend(archives)
        if sys.platform == "win32":
            extra_link_args.append("bcrypt.lib")

    # Add project root to include dirs as well to handle different include styles
    include_dirs.append(os.path.normpath(project_root()))

    all_sources = [os.path.normpath(root_path(src))
                   for src in common_sources + platform_sources]
    
    print(f"Build configuration:")
    print(f"  Project root: {project_root()}")
    print(f"  Include dirs: {include_dirs}")
    for d in include_dirs:
        if not os.path.isdir(d):
            print(f"  WARNING: Include directory does not exist: {d}")
        else:
            # Check for aw/aw.h if it's the src dir
            if os.path.isfile(os.path.join(d, "aw", "aw.h")):
                print(f"  Found aw/aw.h in: {d}")

    define_macros = [
                        ("M_THREADING", None),
                        ("AW_LOG_LEVEL", "3"),
                        ("AW_PYTHON_EXTENSION", None),
                    ] + platform_defines

    if debug:
        define_macros.extend([
            ("DEBUG", None),
            ("M_MEM_DEBUG", None),
            ("M_ASSERT", None),
            ("M_STACKTRACE", None),
        ])
        if not sys.platform.startswith("win32"):
            define_macros.append(("_DEBUG", None))
        if sys.platform.startswith("linux"):
            define_macros.append(("M_LIBBACKTRACE", None))
            extra_link_args.append("-lbacktrace")
        if sys.platform.startswith("win32"):
            # pdb_path = os.path.join(_script_dir, "awire", "_binding.pdb")
            # print(f"{pdb_path}")
            # extra_compile_args += ["/Zi", "/Od", "/FS"]
            extra_compile_args += ["/Zi", "/Od"]
            extra_link_args += ["/DEBUG:FULL"]
        else:
            extra_compile_args += ["-g", "-O0"]

    ffi_builder.set_source(
        "awire._binding",
        """
#include "aw/aw.h"
#include "aw/platform/ip/aw-backend-ip.h"
""",
        sources=all_sources,
        include_dirs=include_dirs,
        define_macros=define_macros,
        extra_link_args=extra_link_args,
        extra_compile_args=extra_compile_args,
        py_limited_api=True,
    )

    return ffi_builder, all_sources + archives

def main(build_args):
    ffi_builder, watch_files = setup(debug=build_args.debug, ssh=build_args.ssh)

    output_dir = os.path.join(get_script_dir(), "awire")
    build_flags_file = os.path.join(output_dir, "_build_flags.txt")

    flags = f"debug={build_args.debug}\nssh={build_args.ssh}"
    if build_args.ssh:
        flags += "\n" + "\n".join(path for path in watch_files if path.endswith((".a", ".lib")))
    if build_args.only_if_changed:
        watch_files.append(__file__)
        # Add headers from src/ directory
        for r, d, f in os.walk(root_path("src")):
            for file in f:
                if file.endswith(".h"):
                    watch_files.append(os.path.join(r, file))
        
        # We'll check for _binding.* in the awire directory.
        output_files = glob.glob(os.path.join(output_dir, "_binding.*"))
        # Filter out .c, .o, .obj, .pdb files if any
        output_files = [f for f in output_files if not f.endswith((".c", ".o", ".obj", ".pdb", ".txt"))]
        
        build_flags_changed = True # default to assuming it changed, False only when we can be sure it didnt
        if os.path.exists(build_flags_file):
            try:
                with open(build_flags_file, "r") as f:
                    content = f.read().strip()
                    build_flags_changed = content != flags.strip()
            except OSError:
                pass

        if output_files and not build_flags_changed:
            latest_src_time = get_latest_mod_time(watch_files)
            latest_out_time = get_latest_mod_time(output_files)
            
            if latest_out_time > latest_src_time:
                print("No changes detected, skipping build.")
                if sys.platform.startswith("win32"):
                    copy_libusbk_runtime(output_dir)
                return

    if build_args.debug and sys.platform.startswith("win32"):
        _compile_with_msvc_debug_options(ffi_builder)
    else:
        ffi_builder.compile(verbose=True)

    if sys.platform.startswith("win32"):
        copy_libusbk_runtime(output_dir)

    # Write build flags
    try:
        with open(build_flags_file, "w") as f:
            f.write(flags)
    except OSError:
        pass
    print(f"Built alphawire extension")


if __name__ == "__main__":
    from build_ssh import ssh_enabled

    parser = argparse.ArgumentParser(add_help=True)
    parser.add_argument("--ssh", action="store_true", default=ssh_enabled(),
                        help="Download and build static libssh2 and mbedTLS for SSH forwarding.")
    parser.add_argument("--debug", "-d", action="store_true",
                        help="Build the C extension with debug symbols and no optimization.")
    parser.add_argument("--only-if-changed", "-i", action="store_true",
                        help="Build the C extension only if the source files have changed.")
    build_args, _ = parser.parse_known_args()
    main(build_args)
