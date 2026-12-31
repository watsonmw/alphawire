#pragma once

//
// Public domain c library for the following:
//
// - heap debugging
// - arrays
// - memory block reader / writers
// - strings
// - logging
// - threading
// - stacktraces
//
// You might want to check out STB libs and GCC heap debug options before using this.
//
// Feature defines:
//
//  - M_ASSERT            Asserts & breakpoints
//  - M_LOG_ALLOCATIONS   Log allocations
//  - M_MEM_DEBUG         Heap checking
//  - M_STACKTRACE        Enable Stacktraces
//  -- M_LIBBACKTRACE     Use libbacktrace  (Required for full stacktraces on Linux)
//  - M_THREADING         Enable threading / thread local / mutexes
//  -- M_PTHREADS         Use pthreads
//
#include <string.h> // memcpy() / size_t
#include <stdint.h> // uintptr_t
#include <stddef.h> // ptrdiff_t

typedef char i8;
typedef unsigned char u8;
typedef short i16;
typedef unsigned short u16;
typedef int i32;
typedef int b32;
typedef unsigned u32;
typedef long long i64;
typedef unsigned long long u64;
typedef float f32;
typedef double f64;

#define I8_MIN 0x80
#define I8_MAX 0x7f
#define U8_MAX 0xff
#define I16_MIN 0x8000
#define I16_MAX 0x7fff
#define U16_MAX 0xffff
#define I32_MIN 0x80000000
#define I32_MAX 0x7fffffff
#define U32_MAX 0xffffffff
#define I64_MIN 0x8000000000000000
#define I64_MAX 0x7fffffffffffffff
#define U64_MAX 0xffffffffffffffff

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

// Mark a function as internal (used to distinguish between variables that are static)
#define MINTERNAL static

// Mark a function as internal and hint to compiler to make it inline (typically gcc will already once marked
// internal, if appropriate, without having to add 'inline')
#define MINLINE static inline

// MMAYBE_USED macro to avoid unused function warnings
#if defined(__GNUC__) || defined(__clang__)
// GCC and Clang use __attribute__((unused))
#define MMAYBE_USED __attribute__((unused))
#elif defined(_MSC_VER)
// MSVC uses a compiler pragma injection to suppress warning C4505
#define MMAYBE_USED __pragma(warning(suppress: 4505))
#else
// Fallback for other compilers
#define MMAYBE_USED
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Turn off some warnings that will get triggered if -Wall is on
#ifdef __GNUC__
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wunused-function"
    #define M_DISABLE_ANON_STRUCT_WARN_B
    #define M_DISABLE_ANON_STRUCT_WARN_E
#elif defined(_MSC_VER)
    // Macros to disable C4116 "unnamed type definition in parentheses" when using MArrayEachPtr
    #define M_DISABLE_ANON_STRUCT_WARN_B __pragma(warning(push)) __pragma(warning(disable: 4116))
    #define M_DISABLE_ANON_STRUCT_WARN_E __pragma(warning(pop))
#else
    #define M_DISABLE_ANON_STRUCT_WARN_B
    #define M_DISABLE_ANON_STRUCT_WARN_E
#endif

// Get type of variable. Useful in macros to get the type of a parameter
#ifdef _MSC_VER
#ifdef __cplusplus
    #define M_TYPEOF(a) decltype(a)
#else
    #define M_TYPEOF(a) __typeof__(a)
#endif
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
    #define M_TYPEOF(a) typeof(a)
#elif defined(__GNUC__) || defined(__clang__)
    #define M_TYPEOF(a) __typeof__(a)
#endif

#ifdef __cplusplus
    #define M_STRUCT(Type) Type
#else
    #define M_STRUCT(Type) (Type)
#endif

//////////////////////////////////////////////////////////
// Memory allocation

typedef void* (*M_malloc_t)(void* alloc, size_t size);
typedef void* (*M_realloc_t)(void* alloc, void* mem, size_t oldSize, size_t newSize);
typedef void (*M_free_t)(void* alloc, void* mem, size_t size);

#ifdef M_STACKTRACE
typedef struct {
    void* addresses[64];
    u32 frames;
    u32 hash;
} MStacktrace;
#endif

#ifdef M_THREADING
#if defined(M_PTHREADS)
    #include <pthread.h>
    typedef struct { pthread_rwlock_t m; } MRWLock;
#elif defined(_WIN32)
    typedef struct { void* m; } MRWLock;
#endif
#endif

/////////////////////////////////////////////////////////
// MArray - C Dynamic Array
//
// MArrays are stored as a struct with current size, capacity and a data pointer of type T, which points to the
// array data elements.
//
// The struct can be defined using MArray(T), or use one of existing types (MArrayU32, MArrayI64, MArrayF64, etc.).
// When using MArray(T) make sure to typedef it, so you can reference it from multiple places, e.g.
//
//   typedef MArray(i8) MArrayI8;
//
// Important:
// - Initialize with zeros for an empty array, or use MArrayInit() or MArrayInitZ() to reserve space.
// - An MAllocator is required for functions that allocate or free memory.
// - For any given array the same MAllocator must be used each time.
// - Data pointer may change on growth (MArrayAdd, etc.), invalidating existing pointers to elements.
//
// Example:
//   typedef MArray(i32) MyArray;
//   MyArray arr = {0};
//
//   MArrayAdd(alloc, arr, 123);           // Add items
//   MArrayAdd(alloc, arr, 456);
//   MArrayEach(arr, i) {                  // Iterate
//       printf("%d\n", arr.data[i]);      // -> 123\n456
//   }
//   MArrayEachPtr(arr, it) {              // Iterate with pointer each element and index
//       printf("%d: %d\n", it.i, *it.p);  // -> 0: 123\n1: 456\n
//   }
//   MArrayRemoveIndex(arr, 0);            // Remove item
//   MArrayFree(alloc, arr);               // Free memory & clear array to zero
//

#define MArray(T) struct { \
    size_t size;           \
    size_t capacity;       \
    T* data;               \
}

// Named typedefs for cross-translation-unit function signatures
// (anonymous structs from MArray(T) are incompatible across TUs)
typedef MArray(i8) MArrayI8;
typedef MArray(u8) MArrayU8;
typedef MArray(i16) MArrayI16;
typedef MArray(u16) MArrayU16;
typedef MArray(i32) MArrayI32;
typedef MArray(u32) MArrayU32;
typedef MArray(i64) MArrayI64;
typedef MArray(u64) MArrayU64;
typedef MArray(size_t) MArraySizeT;
typedef MArray(f32) MArrayF32;
typedef MArray(f64) MArrayF64;

#ifdef M_MEM_DEBUG
typedef struct {
    size_t size;
    u8* start;
    u8* mem;
    const char* file;
    int line;
#ifdef M_STACKTRACE
    u32 stacktraceHash;
#endif
} MMemAllocInfo;

// Named typedefs for MMemDebug array types
typedef MArray(MMemAllocInfo) MArrayMemAllocInfo;
#ifdef M_STACKTRACE
typedef MArray(MStacktrace) MArrayStacktrace;
#endif
#endif

#ifdef M_MEM_DEBUG
typedef struct {
    MArrayMemAllocInfo allocSlots;
    MArrayU32 freeSlots;
#ifdef M_STACKTRACE
    MArrayStacktrace stacktraces;
#endif
    u32 initialized : 1;
    u32 enableSentinelCheck : 1;
    u32 enableLeakTracking : 1;
#ifdef M_THREADING
    u32 enableLocking : 1;
    MRWLock lock;
#endif
    size_t totalAllocations;
    size_t totalAllocatedBytes;
    size_t curAllocatedBytes;
    size_t maxAllocatedBytes;
} MMemDebugContext;
#endif

typedef struct {
    M_malloc_t mallocFunc;
    M_realloc_t reallocFunc;
    M_free_t freeFunc;
    char* name;
#ifdef M_MEM_DEBUG
    MMemDebugContext debug;
#endif
} MAllocator;

// Set the default allocator, if not set stdlib will be used
void MMemAllocSet(MAllocator* alloc);

#ifndef M_CLIB_DISABLE
void MAllocatorMakeClibHeap(MAllocator* alloc);
#endif

//////////////////////////////////////////////////////////
// Memory allocation tracking & debugging

#ifdef M_MEM_DEBUG
// Memory debug mode is on
#define MDEBUG_SOURCE_DEFINE const char* file, int line,
#define MDEBUG_SOURCE_PASS file, line,
#define MDEBUG_SOURCE_MACRO __FILE__, __LINE__,

void MMemDebugInit(MAllocator* alloc);
void MMemDebugDeinit(MAllocator* alloc);
void MMemDebugDeinit2(MAllocator* alloc, b32 logSummary);

// Check if ptr is a valid memory allocation, returns false if there's a problem
b32 MMemDebugCheck(MAllocator* alloc, void* p);

// Check if all memory allocations are okay - checks for write overruns / underruns using sentinel values
// Prints any errors.  Returns false if there's a problem, true if okay.
b32 MMemDebugCheckAll(MAllocator* alloc);

// Print all current memory allocations
b32 MMemDebugListAll(MAllocator* alloc);

// Free all allocated pointers in the given address range
// Compacts the allocation slots and frees the slot list
// Used when tracking a bump allocator
void MMemDebugFreePtrsInRange(MAllocator* alloc, const u8* startAddress, const u8* endAddress);

#else
// Memory debug mode is off
#define MDEBUG_SOURCE_DEFINE
#define MDEBUG_SOURCE_PASS
#define MDEBUG_SOURCE_MACRO
#endif

void* M_Malloc(MDEBUG_SOURCE_DEFINE MAllocator* alloc, size_t size);
void* M_Realloc(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* p, size_t oldSize, size_t newSize);
void M_Free(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* p, size_t size);
MINLINE void* M_MallocZ(MDEBUG_SOURCE_DEFINE MAllocator* alloc, size_t size) {
    void* r = M_Malloc(MDEBUG_SOURCE_MACRO (alloc), size);
    if (r) {
        memset(r, 0, size);
    }
    return r;
}
MINLINE void* M_ReallocZ(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* p, size_t oldSize, size_t newSize) {
    void* r = M_Realloc(MDEBUG_SOURCE_MACRO (alloc), p, oldSize, newSize);
    if (r && newSize > oldSize) {
        memset(((u8*)r)+oldSize, 0, newSize - oldSize);
    }
    return r;
}

#define MMalloc(alloc, size) M_Malloc(MDEBUG_SOURCE_MACRO (alloc), size)
#define MMallocZ(alloc, size) M_MallocZ(MDEBUG_SOURCE_MACRO (alloc), size)
#define MRealloc(alloc, p, oldSize, newSize) (M_Realloc(MDEBUG_SOURCE_MACRO (alloc), (p), oldSize, newSize))
#define MReallocZ(alloc, p, oldSize, newSize) (M_ReallocZ(MDEBUG_SOURCE_MACRO (alloc), (p), oldSize, newSize))
#define MFree(alloc, p, size) (M_Free(MDEBUG_SOURCE_MACRO (alloc), (p), size), (p) = NULL)

/////////////////////////////////////////////////////////
// Threading & locking
#ifdef M_THREADING

// Define variable as thread local.
#if defined(__GNUC__)
    #define MTHREAD_LOCAL __thread
#elif defined(_MSC_VER)
    #define MTHREAD_LOCAL __declspec(thread)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
    #define thread_local _Thread_local
#else
    #define MTHREAD_LOCAL
#endif

#if defined(M_PTHREADS)
    #define M_ONCE_INIT 0
    typedef int MOnce;
#elif defined(_WIN32)
    #define M_ONCE_INIT {0}
    typedef struct {void* o;} MOnce;
#endif

void MRWLockInit(MRWLock* m);
void MRWLockDestroy(MRWLock* m);
void MRWLockAcquireExclusive(MRWLock* m);
void MRWLockReleaseExclusive(MRWLock* m);
void MRWLockAcquireShared(MRWLock* m);
void MRWLockReleaseShared(MRWLock* m);

#else
#define M_ONCE_INIT 0
typedef int MOnce;
void MExecuteOnce(MOnce* once, void (*fn)(void));
#endif

/////////////////////////////////////////////////////////
// Math
#define MSWAP(x, y, T) { T SWAP = x; x = y; y = SWAP; }

/////////////////////////////////////////////////////////
// Endian conversions
// 16 flip: ((t & 0xff) << 8) + ((t >> 8) & 0xff)
// 32 flip: ((t & 0xff) << 24) + ((t >> 24) & 0xff) + ((t >> 16 & 0xff) << 8) + (((t >> 8) & 0xff) << 16);
#ifdef __GNUC__
    #define MSTRUCTPACKED(...) __VA_ARGS__ __attribute__((packed))
    #ifdef AMIGA
        #define MBIGENDIAN 1
        #define MBIGENDIAN16(x) x
        #define MBIGENDIAN32(x) x
        #define MBIGENDIAN64(x) x
        #define MLITTLEENDIAN16(x) __builtin_bswap16(x)
        #define MLITTLEENDIAN32(x) __builtin_bswap32(x)
        #define MLITTLEENDIAN64(x) __builtin_bswap64(x)
        #define MENDIANSWAP16(x) __builtin_bswap16(x)
        #define MENDIANSWAP32(x) __builtin_bswap32(x)
        #define MENDIANSWAP64(x) __builtin_bswap64(x)
    #else
        #define MLITTLEENDIAN 1
        #define MBIGENDIAN16(x) __builtin_bswap16(x)
        #define MBIGENDIAN32(x) __builtin_bswap32(x)
        #define MBIGENDIAN64(x) __builtin_bswap64(x)
        #define MLITTLEENDIAN16(x) x
        #define MLITTLEENDIAN32(x) x
        #define MLITTLEENDIAN64(x) x
        #define MENDIANSWAP16(x) __builtin_bswap16(x)
        #define MENDIANSWAP32(x) __builtin_bswap32(x)
        #define MENDIANSWAP64(x) __builtin_bswap64(x)
    #endif
#elif defined(_MSC_VER)
    #define MLITTLEENDIAN 1
    #define MSTRUCTPACKED(...) \
        __pragma(pack(push, 1)) \
        __VA_ARGS__ \
        __pragma(pack(pop))
    #define MBIGENDIAN16(x) _byteswap_ushort(x)
    #define MBIGENDIAN32(x) _byteswap_ulong(x)
    #define MBIGENDIAN64(x) _byteswap_uint64(x)
    #define MLITTLEENDIAN16(x) x
    #define MLITTLEENDIAN32(x) x
    #define MLITTLEENDIAN64(x) x
    #define MENDIANSWAP16(x) _byteswap_ushort(x)
    #define MENDIANSWAP32(x) _byteswap_ulong(x)
    #define MENDIANSWAP64(x) _byteswap_uint64(x)
#else
    #define MBIGENDIAN 1
    #define MSTRUCTPACKED(...) __VA_ARGS__
    #define MBIGENDIAN16(x) x
    #define MBIGENDIAN32(x) x
    #define MBIGENDIAN64(x) x
    #define MENDIANSWAP16(t) (((t & 0xff) << 8) + ((t >> 8) & 0xff))
    #define MENDIANSWAP32(t) (((t & 0xff) << 24) + ((t >> 24) & 0xff) + ((t >> 16 & 0xff) << 8) + (((t >> 8) & 0xff) << 16))
    #define MENDIANSWAP64(t) (((t & 0xff) << 56) + ((t >> 8 & 0xff) << 48) + \
        (((t >> 16) & 0xff) << 40) + (((t >> 24) & 0xff) << 32) + \
        (((t >> 32) & 0xff) << 24) + (((t >> 40) & 0xff) << 16) + \
        ((t >> 56) & 0xff))
    #define MLITTLEENDIAN16(t) MENDIANSWAP16(t)
    #define MLITTLEENDIAN32(t) MENDIANSWAP32(t)
    #define MLITTLEENDIAN64(t) MENDIANSWAP64(t)
#endif

/////////////////////////////////////////////////////////
// Logging

void MLogf(const char *format, ...);
void MLogfNoNewLine(const char *format, ...);
void MLog(const char *str);
void MLogBytes(const u8* mem, u32 len);

// Log & trigger debugger
#ifdef M_ASSERT
    #if defined(__GNUC__)
        #if defined(__clang__)
            #define M_DEBUGGER_TRAP() __builtin_debugtrap()
        #else
            #if defined(__i386__) || defined(__x86_64)
                #define M_DEBUGGER_TRAP() __asm__ volatile("int $3")
            #elif defined(__arm__)
                #define M_DEBUGGER_TRAP() __asm__ volatile("bkpt #0")
            #elif defined(__aarch64__)
                #define M_DEBUGGER_TRAP() __asm__ volatile("brk #0")
            #endif
        #endif
    #elif defined(_MSC_VER)
        #define M_DEBUGGER_TRAP() __debugbreak()
    #endif
    #ifndef M_DEBUGGER_TRAP
        #define M_DEBUGGER_TRAP() ((void)0)
    #endif
    #define MBreakpoint(str) { MLog(str); M_DEBUGGER_TRAP(); }
    #define MBreakpointf(str, ...) { MLogf(str, __VA_ARGS__); M_DEBUGGER_TRAP(); }
    #define MAssert(cond, str) { if (!(cond)) { MLog(str); M_DEBUGGER_TRAP(); } }
    #define MAssertf(cond, str, ...) { if (!(cond)) { MLogf(str, __VA_ARGS__); M_DEBUGGER_TRAP(); } }
#else
    #define MBreakpoint(str)
    #define MBreakpointf(str, ...)
    #define MAssert(cond, str)
    #define MAssertf(cond, str, ...)
#endif

// Quote the given #define contents, this is useful to print out the contents of a macro / #define.
// E.g. if BUILD_INFO is passed in to compiler from command line with -DBUILD_INFO=<build info>, you
// can add the following to the C file to allow the version to be printed out / pulled from static
// data in final exe:
//   const char* BUILD_STRING = MMACRO_QUOTE(BUILD_INFO);
#define __MMACRO_QUOTE(name) #name
#define MMACRO_QUOTE(name) __MMACRO_QUOTE(name)

/////////////////////////////////////////////////////////
// Memory reading / writing
typedef struct {
    u8* mem;  // pointer to start of memory buffer
    u32 size; // current size in bytes written/read
    u32 capacity; // size of memory buffer allocated in bytes
    MAllocator* allocator;
} MMemIO;

// Initialise MMemIO to write to existing memory
void MMemInit(MMemIO* memIO, MAllocator* alloc, u8* mem, u32 capacity);

// Initialise MMemIO for write - no initial allocation
MINLINE void MMemInitEmpty(MMemIO* memIO, MAllocator* alloc) {
    memIO->size = 0;
    memIO->mem = NULL;
    memIO->capacity = 0;
    memIO->allocator = alloc;
}

// Initialise MMemIO for write - allocate 'size' bytes for writing
void MMemInitAlloc(MMemIO* memIO, MAllocator* alloc, u32 size);

// Initialise MMemIO to read from existing memory
void MMemInitRead(MMemIO* memIO, u8* mem, u32 size);

MINLINE void MMemReset(MMemIO* memIO) {
    memIO->size = 0;
}

MINLINE void MMemFree(MMemIO* memIO) {
    MFree(memIO->allocator, memIO->mem, memIO->capacity);
    memIO->size = 0;
    memIO->capacity = 0;
}

// Add capacity to write growByBytes after the current position (grow memory if the additional bytes don't fit in the
// remaining capacity)
void MMemGrowBytes(MMemIO* memIO, u32 growByBytes);

// Add bytes, allocating new memory if necessary
// Returns pointer to start of newly added space for the given number of bytes
u8* MMemAddBytes(MMemIO* memIO, u32 size);

// Add bytes, allocating new memory if necessary, zero out bytes added
// Returns point to start of newly added space for the given number of bytes
u8* MMemAddBytesZero(MMemIO* memIO, u32 size);

// --- Writing ---
// Write data at current pos and advance.
// These are often slower than writing directly as they do endian byte swaps and allow writing at byte offsets.
// For speed call MMemAddBytes() and write data directly to *pos, making sure the offsets are aligned.
void MMemWriteI8(MMemIO* memIO, i8 val);
void MMemWriteU8(MMemIO* memIO, u8 val);

void MMemWriteI16LE(MMemIO* memIO, i16 val);
void MMemWriteI16BE(MMemIO* memIO, i16 val);
void MMemWriteU16LE(MMemIO* memIO, u16 val);
void MMemWriteU16BE(MMemIO* memIO, u16 val);

void MMemWriteI32LE(MMemIO* memIO, i32 val);
void MMemWriteI32BE(MMemIO* memIO, i32 val);
void MMemWriteU32LE(MMemIO* memIO, u32 val);
void MMemWriteU32BE(MMemIO* memIO, u32 val);

void MMemWriteI64LE(MMemIO* memIO, i64 val);
void MMemWriteI64BE(MMemIO* memIO, i64 val);
void MMemWriteU64LE(MMemIO* memIO, u64 val);
void MMemWriteU64BE(MMemIO* memIO, u64 val);

void MMemWriteU8CopyN(MMemIO* writer, u8* src, u32 size);
void MMemWriteI8CopyN(MMemIO* writer, i8* src, u32 size);

// --- Reading ---
// Read data at current pos and advance.
i32 MMemReadI8(MMemIO* reader, i8* val);
i32 MMemReadU8(MMemIO* reader, u8* val);

i32 MMemReadI16(MMemIO* reader, i16* val);
i32 MMemReadI16BE(MMemIO* reader, i16* val);
i32 MMemReadI16LE(MMemIO* reader, i16* val);

i32 MMemReadU16(MMemIO* reader, u16* val);
i32 MMemReadU16BE(MMemIO* reader, u16* val);
i32 MMemReadU16LE(MMemIO* reader, u16* val);

i32 MMemReadI32(MMemIO* reader, i32* val);
i32 MMemReadI32BE(MMemIO* reader, i32* val);
i32 MMemReadI32LE(MMemIO* reader, i32* val);

i32 MMemReadU32(MMemIO* reader, u32* val);
i32 MMemReadU32BE(MMemIO* reader, u32* val);
i32 MMemReadU32LE(MMemIO* reader, u32* val);

i32 MMemReadI64(MMemIO* reader, i64* val);
i32 MMemReadI64BE(MMemIO* reader, i64* val);
i32 MMemReadI64LE(MMemIO* reader, i64* val);

i32 MMemReadU64(MMemIO* reader, u64* val);
i32 MMemReadU64BE(MMemIO* reader, u64* val);
i32 MMemReadU64LE(MMemIO* reader, u64* val);

i32 MMemReadU8CopyN(MMemIO* reader, u8* dst, u32 size);
i32 MMemReadCharCopyN(MMemIO* reader, char* dst, u32 size);

i32 MMemReadCopy(MMemIO* reader, MMemIO* out, u32 size);

// Read a null terminated string
char* MMemReadStr(MMemIO* reader);

MINLINE b32 MMemReadDone(MMemIO* reader) {
    if (reader->size >= reader->capacity) {
        return TRUE;
    } else {
        return FALSE;
    }
}

MINLINE i32 MMemReadSkipBytes(MMemIO* reader, u32 skipBytes) {
    reader->size += skipBytes;
    return MMemReadDone(reader);
}

MINLINE u8* MMemReadAdvance(MMemIO* reader, u32 skipBytes) {
    u8* pos = reader->mem + reader->size;
    reader->size += skipBytes;
    return pos;
}

// Make pointer align to given alignment (move pointer forward to make it align)
MINLINE void* MPtrAlign(void* ptr, size_t alignBytes) {
    return (void*)((uintptr_t)((u8*)ptr + alignBytes - 1) & ~(alignBytes - 1));
}

// Return byte size nearest multiple of alignBytes that size will fit in
MINLINE size_t MSizeAlign(size_t size, size_t alignBytes) {
    return (size + alignBytes - 1) & ~(alignBytes - 1);
}

// Get number of items in a static array
#define MStaticArraySize(arr) ((ptrdiff_t)(sizeof(arr) / sizeof(arr[0])))

/////////////////////////////////////////////////////////
// MArray interface

// Initialize an array with given capacity and size zero
#define MArrayInit(m, a, c) do { \
    (a).data = M_ArrayInit(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (c)); \
} while (0)

// Initialize an array with given capacity and size zero, initialize backing memory to zero
#define MArrayInitZ(m, a, c) do { \
    (a).data = M_ArrayInit(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (c)); \
    memset((a).data, 0, (a).capacity * sizeof((a).data[0])); \
} while (0)

// Free the memory allocated for the array
#define MArrayFree(m, a) do { \
    M_ArrayFree(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a)); \
    (a).data = NULL; \
} while (0)

#define MArrayClear(a) do { (a).size = 0; } while (0)

// Add value to the end of the array
#define MArrayAdd(m, a, v) ( \
    (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), 1), \
    (a).data[(a).size++] = (v))

// Add space for item to the end of the array and return ptr to it
#define MArrayAddPtr(m, a) ( \
    (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), 1), \
    ((a).data + (a).size++))

// Add space for item to the end of the array, zero its memory and return ptr to it
#define MArrayAddPtrZ(m, a) ( \
    (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), 1), \
    memset((a).data + (a).size, 0, sizeof(*(a).data)), \
    ((a).data + (a).size++))

// Add space for n items to the end of the array and return pointer to the first new item
#define MArrayAddN(m, a, n) ( \
    (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (size_t)(n)), \
    (a).size += (size_t)(n), \
    (a).data + ((a).size - (size_t)(n)))

// Add space for n items to the end of the array, zero them, and return pointer to the first new item
#define MArrayAddNZ(m, a, n) ( \
    (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (size_t)(n)), \
    memset((a).data + (a).size, 0, sizeof(*(a).data) * (size_t)(n)), \
    (a).size += (size_t)(n), \
    (a).data + ((a).size - (size_t)(n)))

// Resize array to given size. When shrinking, size is updated. When growing, capacity is ensured.
#define MArrayResize(m, a, s) do { \
    size_t s_ = (size_t)(s); \
    if ((a).size < s_) { \
        (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), s_ - (a).size); \
    } \
    (a).size = s_; \
} while (0)

// Ensure the array capacity can hold at least s additional elements beyond current size
#define MArrayGrow(m, a, s) do { \
    (a).data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (s)); \
} while (0)

// Ensure array capacity is at least s total elements
#define MArrayReserve(m, a, s) do { \
    size_t s_ = (size_t)(s); \
    if ((a).capacity < s_) { \
        (a).data = M_ArrayGrow(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), s_); \
    } \
} while (0)

// Insert a value at the given index to an array (may involve moving memory and/or reallocation)
#define MArrayInsert(m, a, i, v) do { \
    (a).data = M_ArrayInsertSpace(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (i)); \
    (a).data[(i)] = (v); \
} while (0)

// Set value in the array, resize if necessary, gaps are initialized to zero.
#define MArraySet(m, a, i, v) do { \
    (a).data = M_ArrayGrowIfNeededZ(MDEBUG_SOURCE_MACRO (m), M_ArrayUnpack(a), (i) + 1); \
    (a).data[(i)] = (v); \
} while (0)

// Size & Capacity
#define MArraySize(a) ((a).size)
#define MArrayLen(a) (MArraySize(a))
#define MArrayIsEmpty(a) ((a).size == 0)
#define MArraySizeBytes(a) ((a).size * sizeof(*(a).data))
#define MArrayCapacity(a) ((a).capacity)
#define MArrayCapacityBytes(a) ((a).capacity * sizeof(*(a).data))

// Pop an item from the end of the array and return a copy of it
#define MArrayPop(a) ((a).data[--(a).size])

#define MArrayLast(a) ((a).data[(a).size - 1])
#define MArrayLastPtr(a) ((a).size ? (a).data + (a).size - 1 : NULL)

// Array copy from a to b, resize b if necessary
#define MArrayCopy(m, a, b) do { \
    (b).data = M_ArrayCopy(MDEBUG_SOURCE_MACRO (m), (a).data, (a).size, sizeof(*((a).data)), M_ArrayUnpack(b)); \
} while (0)

#define MArrayRemoveIndex(a, i) do { \
    size_t i_ = (size_t)(i); \
    memmove((a).data + i_, (a).data + i_ + 1, ((a).size - i_ - 1) * sizeof(*(a).data)); \
    (a).size -= 1; \
} while (0)

#define MArrayRemovePtr(a, p) do { \
    size_t i_ = (size_t)((p) - (a).data); \
    memmove((a).data + i_, (a).data + i_ + 1, ((a).size - i_ - 1) * sizeof(*(a).data)); \
    (a).size -= 1; \
} while (0)

#define MArrayEach(a, i) for (size_t i = 0; (i) < MArraySize(a); ++(i))

#define MArrayEachPtr(a, it) for ( \
    M_DISABLE_ANON_STRUCT_WARN_B struct {M_TYPEOF((a).data) p; size_t i;} M_DISABLE_ANON_STRUCT_WARN_E \
    it = {(a).data, 0}; ((it).i) < MArraySize(a); ++((it).i), ++((it).p))

// Helper macro to unpack MArray struct into internal function arguments
#define M_ArrayUnpack(a) (a).data, &(a).size, &(a).capacity, sizeof(*((a).data))

void* M_ArrayInit(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* data, size_t* size, size_t* capacity, size_t elementSize, size_t minNeeded);
void* M_ArrayGrow(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* data, size_t* size, size_t* capacity, size_t elementSize, size_t minNeeded);
void M_ArrayFree(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* data, size_t* size, size_t* capacity, size_t elementSize);

MINLINE void* M_ArrayGrowIfNeeded(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* data, size_t* size, size_t* capacity,
                                  size_t elementSize, size_t numAdd) {
    size_t needed = *size + numAdd;
    if (*capacity >= needed) {
        return data;
    }
    return M_ArrayGrow(MDEBUG_SOURCE_PASS alloc, data, size, capacity, elementSize, needed);
}

MINLINE void* M_ArrayCopy(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* srcData, size_t srcSize, size_t srcElementSize,
                          void* destData, size_t* destSize, size_t* destCapacity, size_t destElementSize) {
    if (srcData && srcSize > 0) {
        destData = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_PASS alloc, destData, destSize, destCapacity, destElementSize,
            srcSize);
        *destSize = srcSize;
        memcpy(destData, srcData, srcElementSize * srcSize);
    } else {
        *destSize = 0;
    }
    return destData;
}

MINLINE void* M_ArrayGrowIfNeededZ(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* data, size_t* size,
                                   size_t* capacity, size_t elementSize, size_t newSize) {
    if (*size >= newSize) {
        return data;
    }
    size_t oldSize = *size;
    if (*capacity >= newSize) {
        memset((u8*)data + (oldSize * elementSize), 0, (newSize - oldSize) * elementSize);
        *size = newSize;
    } else {
        data = M_ArrayGrow(MDEBUG_SOURCE_PASS alloc, data, size, capacity, elementSize, newSize);
        memset((u8*)data + (oldSize * elementSize), 0, (newSize - oldSize) * elementSize);
        *size = newSize;
    }
    return data;
}

MINLINE void* M_ArrayInsertSpace(MDEBUG_SOURCE_DEFINE MAllocator* alloc, void* data, size_t* size, size_t* capacity,
                                 size_t elementSize, size_t i) {
    data = M_ArrayGrowIfNeeded(MDEBUG_SOURCE_PASS alloc, data, size, capacity, elementSize, 1);
    if (*size != i) {
        u8* src = (u8*)data + elementSize * i;
        memmove(src + elementSize, src, (*size - i) * elementSize);
    }
    (*size)++;
    return data;
}


/////////////////////////////////////////////////////////
// File Reading / Writing

typedef struct {
    void* handle;
    u32 open;
} MFile;

typedef struct {
    u8* data;
    size_t size;
} MReadFileResult;

typedef struct {
    i32 result;
    size_t written;
} MWriteFileResult;

#define MFileReadFully(alloc, filePath) (MFileReadWithOffset(alloc, filePath, 0, 0))
#define MFileReadWithSize(alloc, filePath, readSize) (MFileReadWithOffset(alloc, filePath, 0, readSize))

MReadFileResult MFileReadWithOffset(MAllocator* alloc, const char* filePath, size_t offset, size_t readSize);
MWriteFileResult MFileWriteDataFully(const char* filePath, u8* data, size_t size);

MFile MFileWriteOpen(const char* filePath);
MWriteFileResult MFileWriteData(MFile* file, u8* data, size_t size);
MINLINE MWriteFileResult MFileWriteMem(MFile* file, MMemIO* mem) {
    return MFileWriteData(file, mem->mem, mem->size);
}
void MFileClose(MFile* file);

/////////////////////////////////////////////////////////
// Strings

// View onto a string - you never have to free these
// Rarely 0 terminated and size doesn't include 0 if it is
typedef struct MStrView {
    char* str;
    u32 size;
} MStrView;

typedef MArray(MStrView) MArrayStrView;

// String storage - these need to be MFree()'d if capacity is non-zero
// Rarely 0 terminated and size doesn't include 0 if it is
typedef struct MStr {
    char* str;
    u32 size;
    u32 capacity; // size of memory buffer allocated in bytes, when 0 don't MFree()
} MStr;

enum MParse {
    MParse_SUCCESS = 0,
    MParse_NOT_A_NUMBER = -1,
    MParse_NOT_A_BOOL = -2,
    MParse_FLOAT_TWO_DOTS = -3,
    MParse_EMPTY = -4
};

typedef struct MParseResult {
    i32 result;
    const char* end;
} MParseResult;

MParseResult MParseI32(const char* start, const char* end, i32* out);
MParseResult MParseI32Hex(const char* start, const char* end, i32* out);
MParseResult MParseF32(const char* start, const char* end, f32* out);
MParseResult MParseBool(const char* pos, const char* end, b32* out);

MINLINE int MCharIsDigit(char c) { return (c >= '0' && c <= '9'); }
MINLINE int MCharIsSpaceTab(char c) { return (c == '\t' || c == ' '); }
MINLINE int MCharIsNewLine(char c) { return (c == '\n' || c == '\r'); }
MINLINE int MCharIsWhitespace(char c) { return (c == '\t' || c == ' '); }
MINLINE int MCharIsAnyWhitespace(char c) { return (c == '\t' || c == ' ' ||
    c == '\n' || c == '\r' || c == '\v'); }
MINLINE char MCharToLowerAscii(char c) { if (c >= 'A' && c <= 'Z') { return c + ('a' - 'A'); } return c; }

// Get pointer to end of str (scan for null terminator)
MINLINE const char* MCStrEnd(const char* str) {
    if (!str) {return NULL;}
    while (*str) {str++;}
    return str;
}

MINLINE char* MStrEnd(MStr str) {
    return str.str + str.size;
}

MINLINE u32 MCStrLen(const char* str) {
    if (str == NULL) {return 0;}
    u32 n = 0;
    while (*str++) {n++;}
    return n;
}

MINLINE MStrView MStrViewFromCStr(const char* str) {
    return M_STRUCT(MStrView){(char*)str, MCStrLen(str)};
}

MINLINE MStrView MStrViewFromStr(MStr str) {
    return M_STRUCT(MStrView){str.str, str.size};
}

MINLINE b32 MStrIsEmpty(MStr str) {
    return str.str == 0 || str.size == 0;
}

MINLINE b32 MStrViewIsEmpty(MStrView str) {
    return str.str == 0 || str.size == 0;
}

MINLINE b32 MStrViewEq(MStrView* a, MStrView* b) {
    return (a->size == b->size && memcmp(a->str, b->str, a->size) == 0);
}

MINLINE b32 MStrViewEqIgnoreCaseC(MStrView a, const char* b) {
    u32 bLen = MCStrLen(b);
    if (a.size != bLen) {
        return FALSE;
    }

    for (u32 i = 0; i < a.size; ++i) {
        if (MCharToLowerAscii(a.str[i]) != MCharToLowerAscii(b[i])) {
            return FALSE;
        }
    }
    return TRUE;
}

MINLINE u32 MStrViewLen(MStrView str) {
    if (str.str == NULL) {return 0;}
    return str.size;
}

MINLINE const char* MStrViewEnd(MStrView str) {
    return str.str + str.size;
}

i32 MCStrCmp(const char* str1, const char* str2);
i32 MStrViewCmpC(MStrView str1, const char* str2);
i32 MStrViewCmp(MStrView str1, MStrView str2);
MINLINE i32 MStrCmp(MStr str1, MStr str2) {
    return MStrViewCmp(M_STRUCT(MStrView){str1.str, str1.size}, M_STRUCT(MStrView){str2.str, str2.size});
}
MINLINE b32 MStrEq(MStr str1, MStr str2) {
    return MStrCmp(str1, str2) == 0;
}
void MCStrCopyN(char* dest, const char* src, size_t size);
void MCStrU32ToBinary(u32 val, i32 outSize, char* outStr);

// Alloc space for string of given size
MINLINE MStr M_StrMake(MDEBUG_SOURCE_DEFINE MAllocator* alloc, u32 len) {
    MStr r = {};
    r.str = (char*)M_Malloc(MDEBUG_SOURCE_PASS alloc, len);
    r.size = 0;
    r.capacity = len;
    return r;
}

// Alloc space for string of given size
#define MStrInit(alloc, len) M_StrMake(MDEBUG_SOURCE_MACRO alloc, len)

// Free allocated string
#define MStrFree(a, s) ((s).str ? (M_Free(MDEBUG_SOURCE_MACRO (a), (void*)(s).str, (s).capacity), \
    (s).str = 0, (s).size = 0, (s).capacity = 0) : 0)

MINLINE MStr MStrMakeEmpty() {
    return M_STRUCT(MStr){ NULL, 0, 0 };
}

// Make a MStr copy from a C string - expects nul-terminator on 'c'
// Strings made this way keep the nul-terminator
MINLINE MStr MStrMakeCopyLenNul(MAllocator* alloc, const char* c, u32 len) {
    if (len == 0) {return MStrMakeEmpty();}
    MStr r = MStrInit(alloc, len + 1);
    if (!r.str) {return r;}
    memcpy((void*)r.str, c, len + 1);
    r.size = len;
    r.capacity = len + 1;
    return r;
}

// Make a MStr copy from a string of given length - no nul-terminator
MINLINE MStr MStrMakeCopyLen(MAllocator* alloc, const char* c, u32 len) {
    if (len == 0) {return MStrMakeEmpty();}
    MStr r = MStrInit(alloc, len);
    if (!r.str) {return r;}
    memcpy((void*)r.str, c, len);
    r.size = len;
    r.capacity = len;
    return r;
}

// Make a MStr copy from a string of given length - no nul-terminator
MINLINE MStr MStrMakeCopyStr(MAllocator* alloc, MStr str) {
    MStr r = MStrInit(alloc, str.capacity);
    if (!r.str) {return r;}
    memcpy((void*)r.str, str.str, str.size);
    r.size = str.size;
    r.capacity = str.capacity;
    return r;
}

// Make a MStr copy from a string of given length - no nul terminator
MINLINE MStr MStrMakeCopyCStr(MAllocator* alloc, const char* c) {
    return MStrMakeCopyLen(alloc, c, MCStrLen(c));
}

// Make a MStr copy from a C string - includes nul-terminator
// Strings made this way keep the nul-terminator
MINLINE MStr MStrMakeCopyCStrNul(MAllocator* alloc, const char* c) {
    return MStrMakeCopyLenNul(alloc, c, MCStrLen(c));
}

// Make a MStr from a static C string
MINLINE MStr MStrMakeStaticCStr(const char* c) {
    return M_STRUCT(MStr){ (char*)c, MCStrLen(c), 0 };
}

MINLINE void MStrZero(MStr* str) {
    str->str = NULL; str->size = str->capacity = 0;
}

MINLINE i32 MStrViewCopyN(MStrView* strView, char* bufOut, size_t bufOutSize) {
    size_t copySize = strView->size < bufOutSize - 1 ? strView->size : bufOutSize - 1;
    memcpy(bufOut, strView->str, copySize);
    bufOut[copySize] = '\0';
    return (i32)copySize;
}

MINLINE MStrView MStrViewSub(MStrView str, i32 start, i32 len) {
    return M_STRUCT(MStrView){str.str + start, len >= 0 ? (u32) len : str.size - start };
}

MINLINE MStrView MStrViewLeft(MStrView str, u32 len) {
    return M_STRUCT(MStrView){str.str, len};
}

MINLINE MStrView MStrViewMakeC(const char* str) {
    return M_STRUCT(MStrView){(char*)str, MCStrLen(str)};
}

MINLINE MStrView MStrViewMakeP(const char* str, u32 size) {
    return M_STRUCT(MStrView){(char*)str, size};
}

MINLINE i32 MStrViewFindC(MStrView str, char* substring) {
    i32 substringLen = (i32)MCStrLen(substring);
    if (substringLen > (i32)str.size) {
        return -1;
    }
    i32 j = 0;
    for (i32 i = 0; i < (i32)str.size; i++) {
        char c1 = str.str[i];
        char c2 = substring[j];
        if (c1 == c2) {
            j++;
            if (j >= substringLen) {
                return i - substringLen + 1;
            }
            continue;
        }
        if (i + substringLen >= (i32)str.size) {
            return -1;
        }
        if (j > 0) {
            if (substring[0] == c1) {
                j = 1;
            } else {
                j = 0;
            }
        }
    }
    return -1;
}

MINLINE i32 MStrViewFind(MStrView str, MStrView substring) {
    i32 substringLen = (i32)substring.size;
    if (substring.size > str.size) {
        return -1;
    }
    i32 j = 0;
    for (i32 i = 0; i < (i32)str.size; i++) {
        char c1 = str.str[i];
        char c2 = substring.str[j];
        if (c1 == c2) {
            j++;
            if (j >= substringLen) {
                return i - substringLen + 1;
            }
            continue;
        }
        if (i + substringLen >= (i32)str.size) {
            return -1;
        }
        if (j > 0) {
            if (substring.str[0] == c1) {
                j = 1;
            } else {
                j = 0;
            }
        }
    }
    return -1;
}

static i32 MStrViewFindIgnoreCaseC(MStrView haystack, const char* needle) {
    size_t needleLen = MCStrLen(needle);
    if (needleLen == 0) {
        return 0;
    }
    if (needleLen > haystack.size) {
        return -1;
    }

    for (u32 i = 0; i <= haystack.size - needleLen; ++i) {
        b32 found = TRUE;
        for (u32 j = 0; j < needleLen; ++j) {
            if (MCharToLowerAscii(haystack.str[i + j]) != MCharToLowerAscii(needle[j])) {
                found = FALSE;
                break;
            }
        }
        if (found) {
            return i;
        }
    }
    return -1;
}

MINLINE i32 MStrViewFindChar(MStrView str, char c) {
    for (u32 i = 0; i < str.size; i++) {
        if (str.str[i] == c) {
            return i;
        }
    }
    return -1;
}

MINLINE void MStrViewAdvance(MStrView* str, i32 advanceChars) {
    str->str += advanceChars;
    str->size -= advanceChars;
}

MINLINE MStrView MStrViewTrimWhitespace(MStrView value) {
    while (value.size > 0 && MCharIsWhitespace(value.str[0])) {
        MStrViewAdvance(&value, 1);
    }

    while (value.size > 0 && MCharIsWhitespace(value.str[value.size - 1])) {
        --value.size;
    }

    return value;
}

MINLINE MStrView MStrViewTrimAnyWhitespace(MStrView value) {
    while (value.size > 0 && MCharIsAnyWhitespace(value.str[0])) {
        MStrViewAdvance(&value, 1);
    }

    while (value.size > 0 && MCharIsAnyWhitespace(value.str[value.size - 1])) {
        --value.size;
    }

    return value;
}

u32 MStrAppend(MMemIO* memIo, const char* str);
u32 MStrAppendf(MMemIO* memIo, const char* format, ...);

/////////////////////////////////////////////////////////
// Time functions
// MTimer* - time units since boot, can be used to count elapsed time
f64 MTimerSeconds();
u64 MTimerMilliseconds();
u64 MTimerMicroseconds();

// MTime*  - wall clock time, can be used for formatting times, measured from platform specific epoch
u64 MTimeNowMilliseconds();
u32 MTimeFormat(u64 epoch_ms, const char* format, MStrView* out);
u32 MTimeFormatWithMillis(u64 epoch_ms, const char* format, MStrView* out);

/////////////////////////////////////////////////////////
// Stacktraces
#ifdef M_STACKTRACE
b32 MGetStacktrace(MStacktrace* stacktrace, int skipFrames);
void MLogStacktrace(MStacktrace* stacktrace);
void MLogStacktraceCurrent(int skipFrames);
#endif

#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#ifdef __cplusplus
} // extern "C"
#endif
