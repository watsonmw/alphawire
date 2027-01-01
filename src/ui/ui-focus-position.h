#pragma once

#include "aw/aw-control.h"
#include <string>

inline std::string FocusPositionText(AwControl& aw) {
    auto* absolute = AwControl_GetPropertyByCode(&aw, DPC_FOCUS_POSITION_ABS);
    if (absolute) {
        // The upper endpoint (65536) needs more than 16 bits.
        auto value = absolute->dataType == PTP_DT_UINT32 ? absolute->value.u32 : absolute->value.u16;
        return "Position: " + std::to_string(value) + "/65535";
    }

    auto* mode = AwControl_GetPropertyByCode(&aw, DPC_FOCUS_MODE);
    if (mode && mode->value.u16 == AW_FOCUS_MODE_MANUAL) {
        auto* position = AwControl_GetPropertyByCode(&aw, DPC_FOCUS_POSITION);
        if (position) {
            return "Position: " + std::to_string(position->value.u8) + "/100";
        }
    }
    return {};
}
