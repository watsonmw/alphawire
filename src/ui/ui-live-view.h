#pragma once

#include "imgui.h"
#include "aw/aw-const.h"
#include "mlib/mlib.h"

struct AppContext;

bool UiPtpLoadTextureFromMemory(const MMemIO* image, ImTextureID* texture, i32* width, i32* height);
void UiPtpTextureRelease(ImTextureID* texture);

void UiPtpLiveViewShow(AppContext& context);

enum LiveViewOverlayMode {
    LiveViewOverlayMode_NONE = 0,
    LiveViewOverlayMode_X = 1,
    LiveViewOverlayMode_CROSSHAIR = 2,
    LiveViewOverlayMode_THIRDS,
    LiveViewOverlayMode_GOLDEN_RATIO,
    LiveViewOverlayMode_CIRCLE,
    LiveViewOverlayMode_SAFE_FRAME,
};

struct LiveViewOverlay {
    bool liveFocusOverlay = true;
    i32 liveViewOverlayMode = LiveViewOverlayMode_NONE;
    float liveViewOverlayColor[3] = {0, 1, 0};
    float liveViewOverlayThickness = 0.8f;
    float crosshairSize = 10;
    float circleSize = 50;
    float safeFrameSize = 90;

    float* SizePercent() {
        switch (liveViewOverlayMode) {
            case LiveViewOverlayMode_CROSSHAIR:
                return &crosshairSize;
            case LiveViewOverlayMode_CIRCLE:
                return &circleSize;
            case LiveViewOverlayMode_SAFE_FRAME:
                return &safeFrameSize;
            default:
                return nullptr;
        }
    }
};

void LiveViewOverlayControls(LiveViewOverlay& overlay);
void DrawLiveViewOverlay(const LiveViewOverlay& options, const AwLiveViewFrames& frames,
                         ImVec2 origin, float width, float height);
