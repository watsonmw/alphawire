#pragma once

#include "mlib/mlib.h"
#include <string>

struct UiApplication {
    virtual ~UiApplication() = default;
    virtual void Init(MAllocator* allocator, MAllocator* frameAllocator) = 0;
    virtual void InitFonts() {}
    virtual void Frame(bool minimized) = 0;
    virtual void Shutdown() = 0;
};

int UiRun(const char* title, UiApplication& app);
void UiOpenCaptureDirectoryButton(const std::string& directory);
