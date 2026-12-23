#pragma once

#include "imgui.h"
#include "mlib/mlib.h"

struct AppContext;

bool UiPtpLoadTextureFromMemory(const MMemIO* image, ImTextureID* texture, i32* width, i32* height);
void UiPtpTextureRelease(ImTextureID* texture);

void UiPtpLiveViewShow(AppContext& context);
