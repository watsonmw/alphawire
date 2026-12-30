#include <mutex>
#include <string>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_keyboard.h>
#include "ui/ui-image-save.h"
#include <utility>
#include <time.h>
#include <SDL3/SDL_time.h>

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include "ui/ui-ptp-inspect.h"
#include "ui/ui-main.h"
#include "ui/ui-live-view.h"

#include "aw/aw-control.h"
#include "aw/aw-log.h"
#include "aw/aw-util.h"
#include "aw/platform/usb-const.h"

#ifdef AW_ENABLE_WIA
#include "aw/platform/windows/aw-backend-wia.h"
#endif

const float AUTO_PROP_REFRESH_INTERVAL_SECS = 1.0f;
const float AUTO_EVENT_FETCH_INTERVAL_SECS = 0.05f;

static std::mutex folderMutex;
static std::string selectedFolder;

static void SDLCALL DownloadFolderSelected(void*, const char* const* paths, int) {
    if (paths && paths[0]) {
        std::lock_guard lock(folderMutex);
        selectedFolder = paths[0];
    }
}

static void ShowDownloadLocation(AppContext& c) {
    if (c.downloadDirectory.empty()) {
        char* cwd = SDL_GetCurrentDirectory();
        c.downloadDirectory = cwd ? cwd : ".";
        SDL_free(cwd);
    }
    {
        std::lock_guard lock(folderMutex);
        if (!selectedFolder.empty()) {
            c.downloadDirectory = selectedFolder;
            selectedFolder.clear();
            c.downloadSaveFailed = false;
        }
    }
    if (ImGui::Button("Browse...")) {
        SDL_ShowOpenFolderDialog(DownloadFolderSelected, nullptr, SDL_GetKeyboardFocus(),
                                 c.downloadDirectory.c_str(), false);
    }
    ImGui::SameLine();
    ImGui::TextWrapped("Save location: %s", c.downloadDirectory.c_str());
    if (c.downloadSaveFailed) {
        ImGui::TextWrapped("Could not save image. Check the save location.");
    }
}

template<typename T>
bool ImGuiIntInput1(const char* label, T* value, const char* format, bool isSigned, i64 min, i64 max, int base=10) {
    // Buffer for hex input (max length depends on integer type)
    char buffer[32];

    // Convert current value to uppercase hex string
    snprintf(buffer, sizeof(buffer), format, *value);

    // ImGui input with hex-specific flags
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_CharsNoBlank;
    if (base == 16) {
        flags = ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsNoBlank;
    }
    if (ImGui::InputText(label, buffer, sizeof(buffer), flags)) {
        try {
            std::string input(buffer);
            // Parse hex string
            if (isSigned) {
                long long parsed_value = std::stoll(input, nullptr, base);
                if (parsed_value >= min && parsed_value <= max) {
                    *value = static_cast<T>(parsed_value);
                    return true;
                }
            } else {
                unsigned long long parsed_value = std::stoull(input, nullptr, base);
                if (std::cmp_greater_equal(parsed_value, min) && std::cmp_less_equal(parsed_value, max)) {
                    *value = static_cast<T>(parsed_value);
                    return true;
                }
            }
        }
        catch (...) {
            // Parsing failed, do nothing
        }
    }

    return false;
}

bool ImGuiInputInt(const char* label, u16 dataType, AwPtpPropValue* value) {
    switch (dataType) {
        case PTP_DT_UINT8:
            return ImGuiIntInput1(label, &value->u8, "%hhu", false, 0, 0xff);
        case PTP_DT_INT8:
            return ImGuiIntInput1(label, &value->i8, "%hhd", true, -0x80, 0x7f);
        case PTP_DT_UINT16:
            return ImGuiIntInput1(label, &value->u16, "%hu", false, 0, 0xffff);
        case PTP_DT_INT16:
            return ImGuiIntInput1(label, &value->i16, "%hd", true, -0x8000, 0x7fff);
        case PTP_DT_UINT32:
            return ImGuiIntInput1(label, &value->u32, "%u", false, 0, 0xffffffff);
        case PTP_DT_INT32:
            return ImGuiIntInput1(label, &value->i32, "%d", true, 0x80000000, 0x7fffffff);
    }
    return false;
}

bool ImGuiInputHex(const char* label, u16 dataType, AwPtpPropValue* value) {
    switch (dataType) {
        case PTP_DT_UINT8:
            return ImGuiIntInput1(label, &value->u8, "%02hhx", false, 0, 0xff);
        case PTP_DT_INT8:
            return ImGuiIntInput1(label, &value->i8, "%02hhx", true, -0x80, 0x7f);
        case PTP_DT_UINT16:
            return ImGuiIntInput1(label, &value->u16, "%04hx", false, 0, 0xffff);
        case PTP_DT_INT16:
            return ImGuiIntInput1(label, &value->i16, "%04hx", true, -0x8000, 0x7fff);
        case PTP_DT_UINT32:
            return ImGuiIntInput1(label, &value->u32, "%08x", false, 0, 0xffffffff);
        case PTP_DT_INT32:
            return ImGuiIntInput1(label, &value->i32, "%08x", true, 0x80000000, 0x7fffffff);
    }
    return false;
}

bool ImGuiInputInt(const char* label, u16 dataType, AwPtpPropValue* value, AwPtpPropValue min, AwPtpPropValue max) {
    switch (dataType) {
        case PTP_DT_UINT8:
            return ImGuiIntInput1(label, &value->u8, "%hhu", false, min.u8, max.u8);
        case PTP_DT_INT8:
            return ImGuiIntInput1(label, &value->i8, "%hhd", true, min.i8, max.i8);
        case PTP_DT_UINT16:
            return ImGuiIntInput1(label, &value->u16, "%hu", false, min.u16, max.u16);
        case PTP_DT_INT16:
            return ImGuiIntInput1(label, &value->i16, "%hd", true, min.i16, max.i16);
        case PTP_DT_UINT32:
            return ImGuiIntInput1(label, &value->u32, "%u", false, min.u32, max.u32);
        case PTP_DT_INT32:
            return ImGuiIntInput1(label, &value->i32, "%d", true, min.i32, max.i32);
    }
    return false;
}

bool ImGuiInputHex(const char* label, u16 dataType, AwPtpPropValue* value, AwPtpPropValue min, AwPtpPropValue max) {
    switch (dataType) {
        case PTP_DT_UINT8:
            return ImGuiIntInput1(label, &value->u8, "%02hhx", false, min.u8, max.u8);
        case PTP_DT_INT8:
            return ImGuiIntInput1(label, &value->i8, "%02hhx", true, min.i8, max.i8);
        case PTP_DT_UINT16:
            return ImGuiIntInput1(label, &value->u16, "%04hx", false, min.u16, max.u16);
        case PTP_DT_INT16:
            return ImGuiIntInput1(label, &value->i16, "%04hx", true, min.i16, max.i16);
        case PTP_DT_UINT32:
            return ImGuiIntInput1(label, &value->u32, "%08x", false, min.u32, max.u32);
        case PTP_DT_INT32:
            return ImGuiIntInput1(label, &value->i32, "%08x", true, min.i32, max.i32);
    }
    return false;
}

static void ImGuiInputIntDuel(u16 dataType, AwPtpPropValue* value) {
    float windowWidth = ImGui::GetWindowWidth();
    float inputWidth = (windowWidth * 0.3f) - 10.0f;
    ImGui::SetNextItemWidth(inputWidth);
    ImGuiInputInt("dec", dataType, value);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(inputWidth);
    ImGuiInputHex("hex", dataType, value);
}

static void ImGuiInputIntDuel(u16 dataType, AwPtpPropValue* value, AwPtpPropValue min, AwPtpPropValue max) {
    float windowWidth = ImGui::GetWindowWidth();
    float inputWidth = (windowWidth * 0.3f) - 10.0f;
    ImGui::SetNextItemWidth(inputWidth);
    ImGuiInputInt("dec", dataType, value, min, max);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(inputWidth);
    ImGuiInputHex("hex", dataType, value, min, max);
}

static bool ImGuiSlider(const char* label, u16 dataType, AwPtpPropValue* value, AwPtpPropValue minV, AwPtpPropValue stepV, AwPtpPropValue maxV) {
    int v = 0;
    int min = 0;
    int max = 0;
    int step = 0;
    bool displaySlider = false;
    switch (dataType) {
        case PTP_DT_INT8:
            min = minV.i8;
            step = stepV.i8;
            max = maxV.i8;
            v = value->i8;
            displaySlider = true;
            break;
        case PTP_DT_UINT8:
            min = minV.u8;
            step = stepV.u8;
            max = maxV.u8;
            v = value->u8;
            displaySlider = true;
            break;
        case PTP_DT_INT16:
            min = minV.i16;
            step = stepV.i16;
            max = maxV.i16;
            v = value->i16;
            displaySlider = true;
            break;
        case PTP_DT_UINT16:
            min = minV.u16;
            step = stepV.u16;
            max = maxV.u16;
            v = value->u16;
            displaySlider = true;
            break;
        case PTP_DT_INT32:
            min = minV.i32;
            step = stepV.i32;
            max = maxV.i32;
            v =value->i32;
            displaySlider = true;
            break;
    }

    if (displaySlider) {
        int orig = v;

        if (label == NULL) {
            label = "##stepped_slider";
        }

        // Create the slider with the AlwaysSnap flag to force stepping
        if (ImGui::SliderInt(label, &v, min, max, "%d",
                             ImGuiSliderFlags_AlwaysClamp)) {
            // Round to nearest step
            v = min + ((v - min + step / 2) / step) * step;

            // Clamp to ensure we stay within bounds
            v = ImClamp(v, min, max);
            if (orig != v) {
                switch (dataType) {
                    case PTP_DT_INT8:
                        value->i8 = v;
                        return true;
                    case PTP_DT_UINT8:
                        value->u8 = v;
                        return true;
                    case PTP_DT_INT16:
                        value->i16 = v;
                        return true;
                    case PTP_DT_UINT16:
                        value->u16 = v;
                        return true;
                    case PTP_DT_INT32:
                        value->i32 = v;
                        return true;
                    case PTP_DT_UINT32:
                        value->u32 = v;
                        return true;
                    case PTP_DT_INT64:
                        value->i64 = v;
                        return true;
                    case PTP_DT_UINT64:
                        value->u64 = v;
                        return true;
                    default:
                        return false;
                }
            }
        }
    }
    return false;
}

static void ImGuiShowPropertyText(AppContext& c, u16 propCode) {
    MStr str = {};
    AwPtpProperty* propAfStatus = AwControl_GetPropertyByCode(&c.aw, propCode);
    if (propAfStatus) {
        AwControl_GetPropertyValueAsStr(&c.aw, c.autoReleasePool, propAfStatus, &str);
        const char* label = AwGetPropertyLabel(propCode);
        ImGui::Text("%s: %.*s", label, str.size, str.str);
    }
}

void ShowDebugExtendedPropWindow(AppContext& c, AwPtpProperty *property) {
    char* label = AwGetPropertyLabel(property->propCode);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", label);
    ImGui::SameLine();
    ImGui::TextDisabled("0x%04X", property->propCode);
    label = AwGetDataTypeStr((PtpDataType)property->dataType);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine();
    ImGui::Checkbox("Debug", &c.showWindowPropDebug);
    ImGui::Separator();

    MStr propAsString = {};
    if (AwControl_GetPropertyValueAsStr(&c.aw, c.autoReleasePool, property, &propAsString)) {
        ImGui::Text("Value: %.*s", propAsString.size, propAsString.str);
    } else {
        ImGui::Text("Value: n/a");
    }

    ImGui::Separator();

    if (property->isNotch) {
        if (ImGui::Button("Notch Next")) {
            AwControl_SetPropertyNotch(&c.aw, property, 1);
        }
        ImGui::SameLine();
        if (ImGui::Button("Notch Prev")) {
            AwControl_SetPropertyNotch(&c.aw, property, -1);
        }
    }

    if (property->formFlag == PTP_FORM_FLAG_ENUM) {
        ImGuiTableFlags flags =
                ImGuiTableFlags_Resizable |
                ImGuiTableFlags_Reorderable |
                ImGuiTableFlags_Hideable |
                ImGuiTableFlags_RowBg |
                ImGuiTableFlags_BordersOuter |
                ImGuiTableFlags_BordersV |
                ImGuiTableFlags_ScrollY;

        AwPtpPropValueEnums outEnums{};

        if (AwControl_GetEnumsForProperty(&c.aw, c.autoReleasePool, property, AwPropertyEnumFlags_ALWAYS_STRINGIFY, &outEnums) && MArraySize(outEnums.values)) {
            if (ImGui::BeginTable("Properties", 3, flags)) {
                ImGui::TableSetupColumn("Option", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed,130.0);
                ImGui::TableSetupColumn("RW",ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableHeadersRow();

                char text[32];
                MArrayEachPtr(outEnums.values, it) {
                    ImGui::TableNextRow();
                    ImGui::PushID(it.i);

                    AwPtpPropValueEnum *valueEnum = it.p;
                    AwGetPropValueCStrEx((PtpDataType)property->dataType, valueEnum->propValue, text, sizeof(text));

                    ImGuiSelectableFlags selectFlags =
                            ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap;

                    bool selected = AwPropValueEq((PtpDataType)property->dataType,
                                                    valueEnum->propValue, property->value);

                    ImGui::TableNextColumn();
                    if (ImGui::Selectable(valueEnum->str.str, selected, selectFlags)) {
                        AwControl_SetPropertyValue(&c.aw, property, valueEnum->propValue);
                    }

                    ImGui::TableNextColumn();
                    ImGui::Text("%s", text);

                    ImGui::TableNextColumn();
                    char rStatus = '-';
                    char wStatus = '-';
                    if (valueEnum->flags & AW_ENUM_VALUE_READ) {
                        rStatus = 'R';
                    }
                    if (valueEnum->flags & AW_ENUM_VALUE_WRITE) {
                        wStatus = 'W';
                    }
                    ImGui::Text("%c%c", rStatus, wStatus);

                    ImGui::PopID();
                }

                ImGui::EndTable();
            }
        }
    }
    else if (property->formFlag == PTP_FORM_FLAG_RANGE) {
        if (ImGuiSlider(NULL, property->dataType, &property->value, property->form.range.min, property->form.range.step, property->form.range.max)) {
            AwControl_SetPropertyValue(&c.aw, property, property->value);
        }
    }

    if (c.showWindowPropDebug) {
        char text[32];
        AwGetPropValueCStrEx((PtpDataType) property->dataType, property->defaultValue, text,
                            sizeof(text));
        ImGui::Text("Default: %s", text);

        switch (property->dataType) {
            case PTP_DT_INT8:
            case PTP_DT_UINT8:
            case PTP_DT_INT16:
            case PTP_DT_UINT16:
            case PTP_DT_INT32:
            case PTP_DT_UINT32:
            case PTP_DT_INT64:
            case PTP_DT_UINT64:
                ImGuiInputIntDuel(property->dataType, &property->value);
                ImGui::SameLine();
                if (ImGui::Button("Send")) {
                    AwControl_SetPropertyValue(&c.aw, property, property->value);
                }
                break;
            case PTP_DT_STR: {
                ImGui::InputText("Value", c.debugSetText, sizeof(c.debugSetText));
                ImGui::SameLine();
                if (ImGui::Button("Send")) {
                    AwControl_SetPropertyStrRaw(&c.aw, property, MStr{c.debugSetText, MCStrLen(c.debugSetText), MCStrLen(c.debugSetText)});
                }
                break;
            }
        }

        // Show range or enums
        switch (property->formFlag) {
            case PTP_FORM_FLAG_RANGE: {
                AwGetPropValueCStrEx((PtpDataType) property->dataType, property->form.range.min, text,
                                    sizeof(text));
                ImGui::Text("Min: %s", text);
                AwGetPropValueCStrEx((PtpDataType) property->dataType, property->form.range.max, text,
                                    sizeof(text));
                ImGui::Text("Max: %s", text);
                AwGetPropValueCStrEx((PtpDataType) property->dataType, property->form.range.step, text,
                                    sizeof(text));
                ImGui::Text("Step: %s", text);
                break;
            }
            case PTP_FORM_FLAG_ENUM: {
                ImGui::Text("Set Enum Values:");
                MArrayEach(property->form.enums.set, i) {
                    AwPtpPropValue v = property->form.enums.set.data[i];
                    AwGetPropValueCStrEx((PtpDataType) property->dataType, v, text, sizeof(text));
                    ImGui::Text("    %s", text);
                }
                ImGui::Text("Get/Set Enum Values:");
                MArrayEach(property->form.enums.getSet, i) {
                    AwPtpPropValue v = property->form.enums.getSet.data[i];
                    AwGetPropValueCStrEx((PtpDataType) property->dataType, v, text, sizeof(text));
                    ImGui::Text("    %s", text);
                }
                break;
            }
        }
    }
}

void ShowDebugExtendedControlWindow(AppContext& c, AwPtpControl *control) {
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", control->label);
    ImGui::SameLine();
    ImGui::TextDisabled("0x%04X", control->controlCode);
    char* label = AwGetDataTypeStr((PtpDataType)control->dataType);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine();
    ImGui::Checkbox("Debug", &c.showWindowPropDebug);
    ImGui::Separator();

    if (control->formFlag == PTP_FORM_FLAG_ENUM) {
        ImGuiTableFlags flags =
                ImGuiTableFlags_Resizable |
                ImGuiTableFlags_Reorderable |
                ImGuiTableFlags_Hideable |
                ImGuiTableFlags_RowBg |
                ImGuiTableFlags_BordersOuter |
                ImGuiTableFlags_BordersV;

        if (control->form.enums.size) {
            if (ImGui::BeginTable("Properties", 3, flags)) {
                ImGui::TableSetupColumn("Option", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed,130.0);
                ImGui::TableHeadersRow();

                char text[32];
                for (size_t i = 0; i < control->form.enums.size; ++i) {
                    ImGui::TableNextRow();
                    ImGui::PushID(i);

                    AwPtpPropValueEnum *valueEnum = control->form.enums.values.data + i;
                    AwGetPropValueCStrEx((PtpDataType)control->dataType, valueEnum->propValue, text, sizeof(text));

                    ImGuiSelectableFlags selectFlags =
                            ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap;

                    ImGui::TableNextColumn();
                    const char* str = valueEnum->str.str;
                    if (str == NULL) {
                        str = text;
                    }

                    if (ImGui::Selectable(str, false, selectFlags)) {
                        AwControl_SetControlValue(&c.aw, control->controlCode, valueEnum->propValue);
                    }

                    ImGui::TableNextColumn();
                    ImGui::Text("%s", text);

                    ImGui::PopID();
                }

                ImGui::EndTable();
            }
        }

        if (c.showWindowPropDebug) {
            ImGuiInputIntDuel(control->dataType, &c.selectedControlValue);
            ImGui::SameLine();
            if (ImGui::Button("Set")) {
                AwControl_SetControlValue(&c.aw, control->controlCode, c.selectedControlValue);
            }
        }
    } else if (control->formFlag == PTP_FORM_FLAG_RANGE) {
        char text[32];
        AwGetPropValueCStrEx((PtpDataType)control->dataType, control->form.range.min, text, sizeof(text));
        ImGui::Text("Min: %s", text);
        AwGetPropValueCStrEx((PtpDataType)control->dataType, control->form.range.max, text, sizeof(text));
        ImGui::Text("Max: %s", text);
        AwGetPropValueCStrEx((PtpDataType)control->dataType, control->form.range.step, text, sizeof(text));
        ImGui::Text("Step: %s", text);

        ImGuiSlider(NULL, control->dataType, &c.selectedControlValue, control->form.range.min, control->form.range.step, control->form.range.max);

        if (c.showWindowPropDebug) {
            ImGuiInputIntDuel(control->dataType, &c.selectedControlValue);
        } else {
            ImGuiInputIntDuel(control->dataType, &c.selectedControlValue, control->form.range.min, control->form.range.max);
        }

        ImGui::SameLine();

        if (ImGui::Button("Set")) {
            AwControl_SetControlValue(&c.aw, control->controlCode, c.selectedControlValue);
        }
        // Display current value
    }
}

static void ShowDebugPropertyOrControl(AppContext& c) {
    ImGui::SetNextWindowPos(ImVec2(910, 965), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(380, 330), ImGuiCond_FirstUseEver);

    ImGui::Begin("Debug Info", &c.showWindowDebugPropertyOrControl);
    AwPtpProperty *property = c.selectedProperty;
    AwPtpControl *control = c.selectedControl;
    if (property) {
        ShowDebugExtendedPropWindow(c, property);
    } else if (control) {
        ShowDebugExtendedControlWindow(c, control);
    }

    ImGui::End();
}

void ShowDebugPropertyListTab(AppContext& c) {
    if (ImGui::BeginTabItem("Properties")) {
        ImGui::Text("Properties: %zu", c.propTable.items.size());

        ImGui::SameLine();
        if (ImGui::InputText("Search", c.propTable.searchText, sizeof(c.propTable.searchText))) {
            c.propTable.needsRebuild = true;
        }

        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            c.propTable.searchText[0] = 0;
            c.propTable.needsRebuild = true;
        }

        ImGui::SameLine();

        if (c.liveViewLastTime == 0) {
            c.liveViewLastTime = ImGui::GetTime();
        }

        if (ImGui::Button("Refresh")) {
            c.propRefresh = true;
        }

        ImGui::Checkbox("Auto Refresh", &c.propAutoRefresh);
        ImGui::SameLine();
        ImGui::Checkbox("Incremental", &c.propAutoRefreshIncremental);

        ImGuiTableFlags flags =
                ImGuiTableFlags_Sortable |
                ImGuiTableFlags_Resizable |
                ImGuiTableFlags_Reorderable |
                ImGuiTableFlags_Hideable |
                ImGuiTableFlags_RowBg |
                ImGuiTableFlags_BordersOuter |
                ImGuiTableFlags_BordersV |
                ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SortMulti;

        if (ImGui::BeginTable("Properties", 9, flags)) {
            ImGui::TableSetupColumn("Code",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                    60.0);
            ImGui::TableSetupColumn("Label",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                    200.0);
            ImGui::TableSetupColumn("Id",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                    100.0);
            ImGui::TableSetupColumn("Type",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
            ImGui::TableSetupColumn("Form",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
            ImGui::TableSetupColumn("Get/Set",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
            ImGui::TableSetupColumn("Enabled",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
            ImGui::TableSetupColumn("Raw Value", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();

            // Handle sorting
            ImGuiTableSortSpecs *sortsSpecs = ImGui::TableGetSortSpecs();
            if (sortsSpecs) {
                if (sortsSpecs->SpecsDirty) {
                    c.propTable.sortSpecs = sortsSpecs;
                    sortsSpecs->SpecsDirty = false;
                    c.propTable.needsSort = true;
                }
            }

            if (c.propTable.needsSort) {
                c.propTable.sort();
            }

            int i = 0;
            char text[32];
            for (const auto& uiPtpProperty : c.propTable.items) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();

                AwPtpProperty *property = uiPtpProperty.prop;
                ImGuiSelectableFlags selectFlags =
                        ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap;
                ImGui::PushID(i);

                if (ImGui::Selectable(uiPtpProperty.propCode, c.selectedProperty == property,
                                      selectFlags)) {
                    c.selectedProperty = property;
                    c.selectedControl = nullptr;
                    c.selectedControlValue = {};
                    c.showWindowDebugPropertyOrControl = true;
                    c.debugSetText[0] = '\0';
                    AwGetPropValueCStrEx((PtpDataType)property->dataType, property->defaultValue, c.debugSetText,sizeof(c.debugSetText));
                }

                ImGui::TableNextColumn();
                ImGui::TextUnformatted(uiPtpProperty.propLabel);

                ImGui::TableNextColumn();
                MStr name = {};
                if (AwControl_GetPropertyId(&c.aw, property, &name) && name.str) {
                    ImGui::TextUnformatted(name.str, MStrEnd(name));
                } else {
                    ImGui::TextUnformatted(uiPtpProperty.propCode);
                }

                ImGui::TableNextColumn();
                char *dataTypeName = AwGetDataTypeStr((PtpDataType) property->dataType);
                if (dataTypeName) {
                    ImGui::TextUnformatted(dataTypeName);
                }

                ImGui::TableNextColumn();
                char *formTypeName = AwGetFormFlagStr((PtpFormFlag) property->formFlag);
                if (formTypeName) {
                    ImGui::TextUnformatted(formTypeName);
                }

                ImGui::TableNextColumn();
                ImGui::Text("%02x", property->getSet);

                ImGui::TableNextColumn();
                char *isEnabled = AwGetPropIsEnabledStr(property->isEnabled);
                if (isEnabled) {
                    ImGui::TextUnformatted(isEnabled);
                } else {
                    ImGui::Text("%02x", property->isEnabled);
                }

                ImGui::TableNextColumn();
                AwGetPropValueCStrEx((PtpDataType) property->dataType, property->value, text,
                                    sizeof(text));
                ImGui::Text("%s", text);

                ImGui::TableNextColumn();
                MStr propAsString = {};
                if (AwControl_GetPropertyValueAsKnownStr(&c.aw, c.autoReleasePool, property, &propAsString)) {
                    ImGui::Text("%.*s", propAsString.size, propAsString.str);
                }

                ImGui::PopID();
                i++;
            }

            ImGui::EndTable();
        }

        ImGui::EndTabItem();
    }
}

static void ImGuiControlButton(AppContext &c, const char* buttonName, u16 propertyCode) {
    if (ImGui::Button(buttonName)) {
        AwControl_SetControlToggle(&c.aw, propertyCode, true);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            AwControl_SetControlToggle(&c.aw, propertyCode, false);
        }
    }
}

static void ImGuiBuildPropertyCombo(AppContext& c, u16 propCode, const char* label) {
    if (AwPtpProperty* property = AwControl_GetPropertyByCode(&c.aw, propCode)) {
        MStr currentValAsStr = {};
        AwControl_GetPropertyValueAsStr(&c.aw, c.autoReleasePool, property, &currentValAsStr);
        if (AwControl_IsPropertyWritable(&c.aw, property)) {
            AwPtpPropValueEnums options = {};
            if (AwControl_GetEnumsForProperty(&c.aw, c.autoReleasePool, property, AwPropertyEnumFlags_ALWAYS_STRINGIFY, &options) &&
                MArraySize(options.values)) {
                if (ImGui::BeginCombo(label, currentValAsStr.str)) {
                    MArrayEachPtr(options.values, it) {
                        AwPtpPropValueEnum* valueEnum = it.p;
                        bool isSelected = AwPropEquals(property, valueEnum->propValue);
                        char* str = valueEnum->str.str;
                        // if (!str) {
                        //     AwPtpGetPropValueStr((PtpDataType)property->dataType, valueEnum->propValue, text, sizeof(text));
                        //     str = text;
                        // }
                        if (ImGui::Selectable(str, isSelected)) {
                            AwControl_SetPropertyValue(&c.aw, property, valueEnum->propValue);
                        }
                    }
                    ImGui::EndCombo();
                }
                return;
            }
        }

        if (currentValAsStr.size) {
            ImGui::Text("%s: %.*s", label, currentValAsStr.size, currentValAsStr.str);
        } else {
            ImGui::Text("%s: N/A", label);
        }
        if (AwControl_IsPropertyNotch(&c.aw, property)) {
            ImGui::PushID(propCode);
            ImGui::SameLine();
            if (ImGui::Button("Notch Down")) {
                AwControl_SetPropertyNotch(&c.aw, property, -1);
            }
            ImGui::SameLine();
            if (ImGui::Button("Notch Up")) {
                AwControl_SetPropertyNotch(&c.aw, property, 1);
            }
            ImGui::PopID();
        }
    }
}

static void ImGuiBuildPropertySlider(AppContext& c, u16 propCode, const char* label) {
    if (AwPtpProperty* property = AwControl_GetPropertyByCode(&c.aw, propCode)) {
        if (AwControl_IsPropertyWritable(&c.aw, property)) {
            if (ImGuiSlider(label, property->dataType, &property->value, property->form.range.min,
                    property->form.range.step, property->form.range.max)) {
                AwControl_SetPropertyValue(&c.aw, property, property->value);
            }
            return;
        }

        MStr currentValAsStr = {};
        AwControl_GetPropertyValueAsStr(&c.aw, c.autoReleasePool, property, &currentValAsStr);
        if (currentValAsStr.size) {
            ImGui::Text("%s: %.*s", label, currentValAsStr.size, currentValAsStr.str);
        } else {
            ImGui::Text("%s: N/A", label);
        }
    }
}

static void CustomLogCallback(AwLog* logger, AwLogLevel level, const char* message) {
    // Add to UI log window
    AppContext* appContext = (AppContext*)logger->userData;
    if (appContext) {
        appContext->logWindow.AddLog(level, message);
    }
    // Also call default logger
    AwLog_LogDefault(logger, level, message);
}

void UiInitLogging(AppContext& c) {
    c.deviceList.logger.userData = &c;
    c.deviceList.logger.logFunc = CustomLogCallback;
    // Log to the highest logging level enabled at compile time
    c.deviceList.logger.level = AW_LOG_LEVEL_TRACE;
}

static void ShowLogWindow(AppContext& c) {
    if (!c.logWindow.showWindow) {
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(910, 20), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(700, 600), ImGuiCond_FirstUseEver);
    ImGui::Begin("Log", &c.logWindow.showWindow);

    // Log level selector
    const char* logLevels[] = { "ERROR", "WARNING", "INFO", "DEBUG", "TRACE" };
    ImGui::Text("Min Log Level:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::Combo("##LogLevel", &c.logWindow.selectedLogLevel, logLevels, 5);

    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        c.logWindow.Clear();
    }

    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &c.logWindow.autoScroll);

    ImGui::Separator();

    // Log entries table
    ImGuiTableFlags flags = ImGuiTableFlags_ScrollY |
                           ImGuiTableFlags_RowBg |
                           ImGuiTableFlags_BordersOuter |
                           ImGuiTableFlags_BordersV |
                           ImGuiTableFlags_Resizable;

    if (ImGui::BeginTable("LogEntries", 2, flags)) {
        ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        // Display log entries filtered by level
        for (const auto& entry : c.logWindow.entries) {
            if (entry.level <= c.logWindow.selectedLogLevel) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();

                // Color code by log level
                ImVec4 color;
                switch (entry.level) {
                    case AW_LOG_LEVEL_ERROR:
                        color = ImVec4(1.0f, 0.3f, 0.3f, 1.0f);
                        break;
                    case AW_LOG_LEVEL_WARNING:
                        color = ImVec4(1.0f, 0.8f, 0.2f, 1.0f);
                        break;
                    case AW_LOG_LEVEL_INFO:
                        color = ImVec4(0.3f, 0.8f, 0.3f, 1.0f);
                        break;
                    case AW_LOG_LEVEL_DEBUG:
                        color = ImVec4(0.5f, 0.5f, 1.0f, 1.0f);
                        break;
                    case AW_LOG_LEVEL_TRACE:
                        color = ImVec4(0.7f, 0.7f, 0.7f, 1.0f);
                        break;
                    default:
                        color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
                }

                ImGui::TextColored(color, "%s", AwLog_LevelAsStr(entry.level));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(entry.message.c_str());
            }
        }

        if (c.logWindow.autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }

        ImGui::EndTable();
    }

    ImGui::End();
}

static void ShowCameraControlsWindow(AppContext& c) {
    ImGui::SetNextWindowPos(ImVec2(910, 660), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(990, 305), ImGuiCond_FirstUseEver);
    ImGui::Begin("Camera Controls");

    ImGui::Checkbox("LiveView", &c.liveViewOpen);
    ImGui::SameLine();
    ImGui::Checkbox("Inspect Controls", &c.showWindowDeviceDebug);

    if (ImGui::Button("Shutter")) {
        // Button is released
        c.shutterReleasePressed = false;
        AwControl_SetControlToggle(&c.aw, DPC_SHUTTER, false);
        u64 now = MTimerMilliseconds();
        if (now > c.shutterReleaseTimeMillisStart) {
            AW_LOG_INFO_F(&c.aw.logger, "Shutter button released - held for %llu ms",
                now - c.shutterReleaseTimeMillisStart);
        }
        c.shutterReleaseTimeMillisStart = 0;
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            // Button is pressed
            c.shutterReleasePressed = true;
            c.shutterReleaseTimeMillisStart = MTimerMilliseconds();
            AwControl_SetControlToggle(&c.aw, DPC_SHUTTER, true);
        }
    }

    ImGui::SameLine();
    if (ImGui::Checkbox("Half-Press", &c.shutterHalfPress)) {
        AwControl_SetControlToggle(&c.aw, DPC_SHUTTER_HALF_PRESS, c.shutterHalfPress);
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Live View", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();
        AwPtpProperty* osdImageModeProp = AwControl_GetPropertyByCode(&c.aw, DPC_OSD_IMAGE_MODE);
        if (osdImageModeProp) {
            ImGui::SameLine();
            ImGui::BeginDisabled(!c.liveViewOpen);
            if (ImGui::Checkbox("OSD", &c.osdEnabled)) {
                AwPtpPropValue value = {};
                value.u8 = c.osdEnabled ? 1 : 0;
                AwControl_SetPropertyValue(&c.aw, osdImageModeProp, value);
            }
            ImGui::EndDisabled();
        }

        ImGui::SameLine();
        ImGui::BeginDisabled(!c.liveViewOpen);
        ImGui::Checkbox("Show Focus", &c.liveFocusOverlay);
        ImGui::EndDisabled();

        if (!c.liveViewOpen) {
            ImGui::BeginDisabled();
        }
        AwPtpProperty* liveViewSettingEffect =
            AwControl_GetPropertyByCode(&c.aw, DPC_LIVE_VIEW_SETTING_EFFECT);
        if (liveViewSettingEffect) {
            ImGui::SameLine();
            bool settingsEffectEnabled = liveViewSettingEffect->value.u8 == 1 ? true : false;
            if (ImGui::Checkbox("Settings Effect", &settingsEffectEnabled)) {
                AwPtpPropValue value = {};
                value.u8 = settingsEffectEnabled ? 1 : 2;
                AwControl_SetPropertyValue(&c.aw, liveViewSettingEffect, value);
            }
        }

        ImGui::PushID("overlayAction");
        ImGui::Text("Overlay:");
        ImGui::SameLine();
        ImGui::RadioButton("None", &c.liveViewOverlayMode, LiveViewOverlayMode_NONE); ImGui::SameLine();
        ImGui::RadioButton("X", &c.liveViewOverlayMode, LiveViewOverlayMode_X); ImGui::SameLine();
        ImGui::RadioButton("Crosshair", &c.liveViewOverlayMode, LiveViewOverlayMode_CROSSHAIR); ImGui::SameLine();
        ImGui::ColorEdit3("##Color", c.liveViewOverlayColor, ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150.0f);
        ImGui::SliderFloat("##Size", &c.liveViewOverlayThickness, 0.1f, 20.0f, "%0.2f");
        ImGui::PopID();

        bool touchEnabled = AwControl_PropertyEnabledByCode(&c.aw, DPC_REMOTE_TOUCH_ENABLED);
        bool focusMagnifyEnabled = AwControl_SupportsProperty(&c.aw, DPC_FOCUS_MAGNIFY);
        if (focusMagnifyEnabled || touchEnabled) {
            ImGui::PushID("clickAction");
            ImGui::Text("Click:");
            ImGui::SameLine();
            ImGui::RadioButton("None", &c.liveViewClickAction, LiveViewClickAction_NONE); ImGui::SameLine();
            if (touchEnabled) {
                ImGui::RadioButton("Focus Area", &c.liveViewClickAction, LiveViewClickAction_MOVE_FOCUS); ImGui::SameLine();
            }
            if (focusMagnifyEnabled) {
                ImGui::RadioButton("Magnify", &c.liveViewClickAction, LiveViewClickAction_MAGNIFY);
            }
            ImGui::PopID();
        }

        if (!c.liveViewOpen) {
            ImGui::EndDisabled();
        }

        ImGuiBuildPropertyCombo(c, DPC_LIVE_VIEW_QUALITY, "Quality");
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Focus", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();

        // Focus Mode
        ImGuiBuildPropertyCombo(c, DPC_FOCUS_MODE, "Focus Mode");

        // Focus Area
        ImGuiBuildPropertyCombo(c, DPC_FOCUS_AREA, "Focus Area");

        // Current focus status
        ImGuiShowPropertyText(c, DPC_AUTO_FOCUS_STATUS);

        if (ImGui::Checkbox("AF-On", &c.autoFocusButton)) {
            AwControl_SetControlToggle(&c.aw, DPC_AUTO_FOCUS_HOLD, c.autoFocusButton);
        }

        // Manual Focus Adjust
        AwPtpControl* focusAdjust = AwControl_GetControlByCode(&c.aw, DPC_MANUAL_FOCUS_ADJUST);
        if (focusAdjust) {
            AwPtpPropValue focusAdjustVal{};
            bool enable = AwControl_PropertyEnabledByCode(&c.aw, DPC_MANUAL_FOCUS_ADJUST_ENABLED);
            if (!enable) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button("<<7")) {
                focusAdjustVal.i16 = -7;
            }
            ImGui::SameLine();
            if (ImGui::Button("<<6")) {
                focusAdjustVal.i16 = -6;
            }
            ImGui::SameLine();
            if (ImGui::Button("<<5")) {
                focusAdjustVal.i16 = -5;
            }
            ImGui::SameLine();
            if (ImGui::Button("<<4")) {
                focusAdjustVal.i16 = -4;
            }
            ImGui::SameLine();
            if (ImGui::Button("<<<")) {
                focusAdjustVal.i16 = -3;
            }
            ImGui::SameLine();
            if (ImGui::Button("<<")) {
                focusAdjustVal.i16 = -2;
            }
            ImGui::SameLine();
            if (ImGui::Button("<")) {
                focusAdjustVal.i16 = -1;
            }
            ImGui::SameLine();
            if (ImGui::Button(">")) {
                focusAdjustVal.i16 = 1;
            }
            ImGui::SameLine();
            if (ImGui::Button(">>")) {
                focusAdjustVal.i16 = 2;
            }
            ImGui::SameLine();
            if (ImGui::Button(">>>")) {
                focusAdjustVal.i16 = 3;
            }
            ImGui::SameLine();
            if (ImGui::Button("4>>")) {
                focusAdjustVal.i16 = 4;
            }
            ImGui::SameLine();
            if (ImGui::Button("5>>")) {
                focusAdjustVal.i16 = 5;
            }
            ImGui::SameLine();
            if (ImGui::Button("6>>")) {
                focusAdjustVal.i16 = 6;
            }
            ImGui::SameLine();
            if (ImGui::Button("7>>")) {
                focusAdjustVal.i16 = 7;
            }
            if (focusAdjustVal.i16 != 0) {
                AwPtpPropValue focusAdjustOff{};
                AwControl_SetControlValue(&c.aw, DPC_MANUAL_FOCUS_ADJUST, focusAdjustOff);
                AwControl_SetControlValue(&c.aw, DPC_MANUAL_FOCUS_ADJUST, focusAdjustVal);
                AwControl_SetControlValue(&c.aw, DPC_MANUAL_FOCUS_ADJUST, focusAdjustOff);
            }
            if (!enable) {
                ImGui::EndDisabled();
            }
        }

        ImGuiShowPropertyText(c, DPC_FOCAL_DISTANCE_METER);
        ImGuiShowPropertyText(c, DPC_FOCUS_POSITION);
        ImGuiShowPropertyText(c, DPC_FOCUS_POSITION_ABS);
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Capture Files", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();
        ImGui::Text("Files On Camera: %d", AwControl_GetPendingFiles(&c.aw));
        ImGui::Text("Last Download Time: %lldms (%lldms)", c.fileDownloadTotalMillis, c.fileDownloadTimeMillis);
        ImGui::TextWrapped("Last saved: %s", c.fileDownloadPath.c_str());
        ImGui::Text("Size: %zu", c.fileDownloadTotalBytes);
        ShowDownloadLocation(c);

        ImGui::Checkbox("Auto Download", &c.fileDownloadAuto);

        ImGui::SameLine();

        bool fileDownload = false;
        if (c.fileDownloadAuto && AwControl_GetPendingFiles(&c.aw)) {
            fileDownload = true;
        }

        if (c.fileDownloadAuto) {
            ImGui::BeginDisabled();
        }

        if (ImGui::Button("Download")) {
            fileDownload = true;
        }

        if (c.fileDownloadAuto) {
            ImGui::EndDisabled();
        }

        if (fileDownload) {
            MMemIO fileContents{};
            AwPtpCapturedImageInfo cii = {};
            SDL_Time startTime = 0;
            SDL_GetCurrentTime(&startTime);
            AwResult r = AwControl_GetCapturedImage(&c.aw, &fileContents, &cii);
            SDL_Time dlTime = 0;
            SDL_GetCurrentTime(&dlTime);
            if (r.code != AW_RESULT_OK) {
                MLogf("Error fetching image from camera: %04x", r);
            } else if (cii.filename.size) {
                std::string path = SaveDownloadedImage(c.downloadDirectory,
                    std::string(cii.filename.str, cii.filename.size), fileContents.mem, fileContents.size);
                SDL_Time writeTime = 0;
                SDL_GetCurrentTime(&writeTime);
                c.fileDownloadTotalMillis = (writeTime - startTime) / (1000*1000);
                c.fileDownloadTimeMillis = (dlTime - startTime) / (1000*1000);
                MLogf("Total image save time %lld (dl time %lld)",
                    c.fileDownloadTotalMillis, c.fileDownloadTimeMillis);
                c.fileDownloadTotalBytes = fileContents.size;
                c.downloadSaveFailed = path.empty();
                if (c.downloadSaveFailed) {
                    c.fileDownloadAuto = false;
                    MLogf("Failed to save image in %s", c.downloadDirectory.c_str());
                } else {
                    c.fileDownloadPath = path;
                    MLogf("Saved %s", path.c_str());
                }
                MMemFree(&fileContents);
                MStrFree(c.aw.allocator, cii.filename);
            }
        }
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Magnifier", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();

        AwMagnifier magnifier = {};
        if (AwControl_GetMagnifier(&c.aw, &magnifier).code == AW_RESULT_OK) {
            if (magnifier.ratio.ratioByTen == 0) {
                ImGui::Text("Magnifier: Off (%d, %d)", magnifier.x, magnifier.y);
            } else {
                ImGui::Text("Magnifier: x%0.1f (%d, %d)", magnifier.ratio.ratio, magnifier.x, magnifier.y);
            }

            if (magnifier.canSet) {
                if (magnifier.numRatios > 0) {
                    for (size_t i = 0; i < magnifier.numRatios; ++i) {
                        if (i > 0) {
                            ImGui::SameLine();
                        }
                        ImGui::PushID(i + 10);

                        AwMagnifierRatio* ratio = magnifier.ratios + i;

                        char text[32];
                        if (ratio->ratioByTen == 0) {
                            snprintf(text, sizeof(text), "Off");
                        } else {
                            snprintf(text, sizeof(text), "x%0.1f", ratio->ratio);
                        }
                        if (ImGui::Button(text)) {
                            AwMagnifierSet magnifierSet = {
                                .x = magnifier.x,
                                .y = magnifier.y,
                                .ratio = *ratio
                            };
                            AwControl_SetMagnifier(&c.aw, magnifierSet);
                        }
                        ImGui::PopID();
                    }
                }

                bool set = false;
                i32 x = magnifier.x;
                i32 y = magnifier.y;

                // Up button
                ImGui::Spacing();
                ImGui::Dummy(ImVec2(43.0f, 0)); // Horizontal padding
                ImGui::SameLine();
                int delta = (int) (20.0 / magnifier.ratio.ratio);
                if (delta < 1) {
                    delta = 1;
                }
                if (ImGui::Button("Up")) {
                    y -= delta;
                    set = true;
                }

                // Left + Right buttons
                if (ImGui::Button("Left")) {
                    x -= delta;
                    set = true;
                }
                ImGui::SameLine();
                ImGui::Dummy(ImVec2(35.0f, 0)); // Space between Left and Right
                ImGui::SameLine();
                if (ImGui::Button("Right")) {
                    x += delta;
                    set = true;
                }

                // Center "Down" button
                ImGui::Dummy(ImVec2(36.0f, 0)); // Horizontal padding
                ImGui::SameLine();
                if (ImGui::Button("Down")) {
                    y += delta;
                    set = true;
                }

                if (set) {
                    AwOSDClamp(&x, &y);
                    AwMagnifierSet magnifierSet = {
                        .x = x,
                        .y = y,
                        .ratio = magnifier.ratio,
                    };
                    AwControl_SetMagnifier(&c.aw, magnifierSet);
                }
            } else {
                ImGuiControlButton(c, "Magnify", DPC_FOCUS_MAGNIFIER);
                ImGui::SameLine();
                ImGuiControlButton(c, "Exit", DPC_FOCUS_MAGNIFIER_CANCEL);
                ImGui::SameLine();

                ImGui::Spacing();
                ImGui::Dummy(ImVec2(43.0f, 0)); // Horizontal padding
                ImGui::SameLine();
                ImGuiControlButton(c, "Up", DPC_REMOTE_KEY_UP);

                // Left + Right buttons
                ImGuiControlButton(c, "Left", DPC_REMOTE_KEY_LEFT);
                ImGui::SameLine();
                ImGui::Dummy(ImVec2(35.0f, 0)); // Space between Left and Right
                ImGui::SameLine();
                ImGuiControlButton(c, "Right", DPC_REMOTE_KEY_RIGHT);

                // Center "Down" button
                ImGui::Dummy(ImVec2(36.0f, 0)); // Horizontal padding
                ImGui::SameLine();
                ImGuiControlButton(c, "Down", DPC_REMOTE_KEY_DOWN);
            }
        }
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Capture Settings", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();

        ImGuiBuildPropertyCombo(c, DPC_DIAL_MODE, "Dial Mode");
        ImGuiBuildPropertyCombo(c, DPC_EXPOSURE_PROGRAM_MODE, "Exposure Mode");
        ImGuiBuildPropertyCombo(c, DPC_CAPTURE_MODE, "Capture Mode");
        ImGuiBuildPropertyCombo(c, DPC_ISO, "ISO");
        ImGuiBuildPropertyCombo(c, DPC_SHUTTER_SPEED, "Shutter Speed");
        ImGuiBuildPropertyCombo(c, DPC_F_NUMBER, "F-Number");
        ImGuiBuildPropertyCombo(c, DPC_SHUTTER_TYPE, "Shutter Type");
        ImGuiBuildPropertyCombo(c, DPC_IMAGE_STABILIZATION, "Image Stabilization");
        ImGuiBuildPropertyCombo(c, DPC_SILENT_MODE, "Silent Mode");
        ImGuiBuildPropertyCombo(c, DPC_ASPECT_RATIO, "Aspect Ratio");
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Image", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();
        ImGuiBuildPropertyCombo(c, DPC_IMAGE_FILE_FORMAT, "Image File Format");
        ImGuiBuildPropertyCombo(c, DPC_RAW_FILE_TYPE, "Raw File Type");
        ImGuiBuildPropertyCombo(c, DPC_IMAGE_COMPRESSED_FILE_TYPE, "Compressed File Type");
        ImGuiBuildPropertyCombo(c, DPC_COMPRESSION_SETTING, "Image Compression");
        ImGuiBuildPropertyCombo(c, DPC_IMAGE_QUALITY, "Image Compression Quality");
        ImGuiBuildPropertyCombo(c, DPC_DRO_HDR_MODE, "DRO");
        ImGuiBuildPropertyCombo(c, DPC_WHITE_BALANCE, "White Balance");
        ImGuiBuildPropertySlider(c, DPC_CUSTOM_COLOR_TEMP, "Custom Color Temp");
        ImGuiBuildPropertyCombo(c, DPC_CREATIVE_LOOK, "Creative Look");
        ImGuiBuildPropertyCombo(c, DPC_PICTURE_PROFILE, "Picture Profile");
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Metadata")) {
        ImGui::Spacing();
        AwPtpProperty* dateTimeProperty = AwControl_GetPropertyByCode(&c.aw, DPC_DATE_TIME_SET);

        if (dateTimeProperty) {
            if (ImGui::Button("Set Time Now")) {
                // Get current time in nanosecs
                SDL_Time nowNanos = 0;
                SDL_GetCurrentTime(&nowNanos);

                time_t nowSec = (time_t)(nowNanos / 1000000000LL);
                struct tm* localDateTime = localtime(&nowSec);

                // Calculate timezone offset in hours and minutes
#ifdef WIN32
                extern long _timezone;
                long offset = -_timezone / 60; // Convert to minutes
#else
                extern long timezone;
                long offset = -timezone / 60; // Convert to minutes
#endif
                if (localDateTime->tm_isdst > 0) {
                    offset += 60; // Adjust for Daylight Savings
                }
                int offsetHours = (int)(offset / 60);
                int offsetMinutes = (int)(offset % 60);

                // Calculate the decimal part of the current second
                long deciSec = (nowNanos / 100000000LL) % 10L;

                // Format: YYYYmmddTHHMMSS.m+HHMM
                char timeBuffer[64];
                snprintf(timeBuffer, sizeof(timeBuffer),
                         "%04d%02d%02dT%02d%02d%02d.%01ld%+03d%02d",
                         localDateTime->tm_year + 1900,
                         localDateTime->tm_mon + 1,
                         localDateTime->tm_mday,
                         localDateTime->tm_hour,
                         localDateTime->tm_min,
                         localDateTime->tm_sec,
                         deciSec,
                         offsetHours,
                         (offsetMinutes < 0 ? -offsetMinutes : offsetMinutes));

                MLogf("Setting time to '%s'", timeBuffer);

                MStr time = MStrMakeStaticCStr(timeBuffer);
                AwControl_SetPropertyStrRaw(&c.aw, dateTimeProperty, time);
            }
        }

        AwPtpProperty* copyrightProperty = AwControl_GetPropertyByCode(&c.aw, DPC_COPYRIGHT);
        if (copyrightProperty) {
            bool set = false;
            if (ImGui::InputText("Copyright", c.copyrightEdit, sizeof(c.copyrightEdit),
                ImGuiInputTextFlags_EnterReturnsTrue)) {
                set = true;
            }
            ImGui::SameLine();
            ImGui::PushID("copyright");
            if (ImGui::Button("Set")) {
                set = true;
            }
            if (set) {
                AwControl_SetPropertyStrRaw(&c.aw, copyrightProperty, MStrMakeStaticCStr(c.copyrightEdit));
            }
            ImGui::PopID();
        }

        AwPtpProperty* photographerProperty = AwControl_GetPropertyByCode(&c.aw, DPC_PHOTOGRAPHER);
        if (photographerProperty) {
            bool set = false;
            if (ImGui::InputText("Photographer", c.photographerEdit, sizeof(c.photographerEdit),
                ImGuiInputTextFlags_EnterReturnsTrue)) {
                set = true;
            }
            ImGui::SameLine();
            ImGui::PushID("photographer");
            if (ImGui::Button("Set")) {
                set = true;
            }
            if (set) {
                AwControl_SetPropertyStrRaw(&c.aw, photographerProperty, MStrMakeStaticCStr(c.photographerEdit));
            }
            ImGui::PopID();
        }
    }

    if (c.remoteButtonsEnabled) {
        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Buttons")) {
            ImGui::Spacing();
            AwPtpProperty* buttonList = AwControl_GetPropertyByCode(&c.aw, DPC_BUTTON_LIST);

            ImGui::PushID("remoteButtons");
            AwPtpPropValueEnums buttonListEnum = {};
            if (AwControl_GetEnumsForProperty(&c.aw, c.autoReleasePool, buttonList, AwPropertyEnumFlags_ALWAYS_STRINGIFY, &buttonListEnum)) {
                MArrayEachPtr(buttonListEnum.values, it) {
                    MStr* buttonName = &it.p->str;
                    char buffer[256];
                    if (snprintf(buffer, sizeof(buffer), "%.*s", buttonName->size, buttonName->str) >= 0) {
                        if (ImGui::Button(buffer)) {
                            AwControl_RemoteButtonPress(&c.aw, it.p->propValue.u16, TRUE);
                        }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                            AwControl_RemoteButtonPress(&c.aw, it.p->propValue.u16, FALSE);
                        }
                    }
                    if ((it.i + 1) % 5) {
                        ImGui::SameLine();
                    }
                }
            }
            ImGui::PopID();
            ImGui::Spacing();
        }
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Settings File")) {
        ImGui::Spacing();

        bool showSettingsFileInput = false;

        if (c.cameraSettingsReadEnabled) {
            if (ImGui::Button("Load")) {
                MReadFileResult file = MFileReadFully(c.aw.allocator, c.cameraSettingsPathBuffer);
                if (file.size > 0) {
                    MMemIO memIo{};
                    MMemInit(&memIo, c.aw.allocator, file.data, file.size);
                    AwResult r = AwControl_PutCameraSettingsFile(&c.aw, &memIo);
                    if (r.code != AW_RESULT_OK) {
                        MLogf("Error uploading file %s", c.cameraSettingsPathBuffer);
                    }
                    MMemFree(&memIo);
                }
                showSettingsFileInput = true;
            }
        }
        if (c.cameraSettingsSaveEnabled) {
            ImGui::SameLine();
            if (ImGui::Button("Save")) {
                MMemIO memIo{};
                AwResult r = AwControl_GetCameraSettingsFile(&c.aw, &memIo);
                if (r.code != AW_RESULT_OK) {
                    MLogf("Error fetching settings from camera: %d", r);
                } else {
                    MFileWriteDataFully(c.cameraSettingsPathBuffer, memIo.mem, memIo.size);
                    MMemFree(&memIo);
                }
            }
            showSettingsFileInput = true;
        }
        if (showSettingsFileInput) {
            ImGui::InputText("Settings File Path", c.cameraSettingsPathBuffer, sizeof(c.cameraSettingsPathBuffer));
        } else {
            ImGui::Text("Remote Read/Save settings not supported");
        }
    }

    ImGui::End();
}

static void FetchEvents(AppContext& c, float currentTime) {
    if (currentTime - c.eventRefreshTime >= AUTO_EVENT_FETCH_INTERVAL_SECS) {
        AwPtpEventArray events = {0};
        AwControl_ReadEvents(&c.aw, -1, c.autoReleasePool, &events);
        MArrayEachPtr(events, it) {
            AwPtpEvent* event = it.p;
            const char* eventName = AwGetEventLabel(event->code);
            if (!eventName) {
                eventName = "UnknownEvent";
            }
            AW_LOG_INFO_F(&c.aw.logger, "%s(%04x) 0x%08x 0x%08x 0x%08x", eventName, event->code, event->param1, event->param2, event->param3);
        }
        c.eventRefreshTime = currentTime;
    }
}

static void RefreshProperties(AppContext& c, float currentTime) {
    bool fullRefresh = TRUE;
    bool propRefresh =  c.propRefresh;

    if (c.propAutoRefresh) {
        if (currentTime - c.propertyLastRefreshTime >= AUTO_PROP_REFRESH_INTERVAL_SECS) {
            propRefresh = true;
            fullRefresh = !c.propAutoRefreshIncremental;
        }
    }

    if (propRefresh) {
        AwControl_RefreshProperties(&c.aw, fullRefresh);
        c.propRefresh = false;
        c.propertyLastRefreshTime = currentTime;
        c.propTable.needsRebuild = true;
    }

    if (c.propTable.needsRebuild) {
        c.propTable.rebuild(c.aw);
        c.propTable.needsSort = true;
    }
}

static void ShowMainDeviceDebugWindow(AppContext& c) {
    ImGui::SetNextWindowPos(ImVec2(0, 150), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(910, 1150), ImGuiCond_FirstUseEver);
    ImGui::Begin("Inspect Controls", &c.showWindowDeviceDebug);
    if (c.connected) {
        if (ImGui::BeginTabBar("Device Info Tabs")) {
            if (ImGui::BeginTabItem("Info")) {
                int majorVersion = c.aw.protocolVersion / 100;
                int minorVersion = c.aw.protocolVersion % 100;
                ImGui::Text("Protocol Version: %d.%02d", majorVersion, minorVersion);

                ImGui::Text("Manufacturer: %.*s", c.aw.manufacturer.size, c.aw.manufacturer.str);
                ImGui::Text("Model: %.*s", c.aw.model.size, c.aw.model.str);
                ImGui::Text("Device Version: %.*s", c.aw.deviceVersion.size, c.aw.deviceVersion.str);
                ImGui::Text("Serial Number: %.*s", c.aw.serialNumber.size, c.aw.serialNumber.str);

                ImGui::Text("Vendor Extension Id: %d", c.aw.vendorExtensionId);
                majorVersion = c.aw.vendorExtensionVersion / 100;
                minorVersion = c.aw.vendorExtensionVersion % 100;
                ImGui::Text("Vendor Extension Version: %d.%02d", majorVersion, minorVersion);
                ImGui::Text("Vendor Extension: %.*s", c.aw.vendorExtension.size, c.aw.vendorExtension.str);

                ImGuiTableFlags flags =
                        ImGuiTableFlags_Sortable |
                        ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_Reorderable |
                        ImGuiTableFlags_Hideable |
                        ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_BordersOuter |
                        ImGuiTableFlags_BordersV;

                ImGui::Text("Image Formats:");
                if (ImGui::BeginTable("Image Formats", 2, flags)) {
                    ImGui::TableSetupColumn("Code",
                                            ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                            120.0);
                    ImGui::TableSetupColumn("Format",
                                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
                    ImGui::TableHeadersRow();

                    MArrayEachPtr(c.aw.imageFormats, it) {
                        ImGui::TableNextRow();

                        u16 imageFormat = *it.p;

                        ImGui::TableNextColumn();

                        char label[32];
                        snprintf(label, sizeof(label), "0x%04x", imageFormat);

                        ImGui::SameLine();
                        ImGui::TextUnformatted(label);

                        ImGui::TableNextColumn();
                        char *objectFormatStr = AwGetObjectFormatStr(imageFormat);
                        if (objectFormatStr == NULL) {
                            objectFormatStr = label;
                        }
                        ImGui::TextUnformatted(objectFormatStr);
                    }

                    ImGui::EndTable();
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Operations")) {
                ImGui::Text("Operations: %zu", MArraySize(c.aw.supportedOperations));

                ImGuiTableFlags flags =
                        ImGuiTableFlags_Sortable |
                        ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_Reorderable |
                        ImGuiTableFlags_Hideable |
                        ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_BordersOuter |
                        ImGuiTableFlags_BordersV |
                        ImGuiTableFlags_ScrollY |
                        ImGuiTableFlags_SortMulti;

                if (ImGui::BeginTable("Operations", 2, flags)) {
                    ImGui::TableSetupColumn("Code",
                                            ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                            120.0);
                    ImGui::TableSetupColumn("Name",
                                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
                    ImGui::TableHeadersRow();

                    MArrayEachPtr(c.aw.supportedOperations, it) {
                        ImGui::TableNextRow();

                        u16 opCode = *it.p;

                        ImGui::TableNextColumn();

                        char label[32];
                        snprintf(label, sizeof(label), "0x%04x", opCode);

                        ImGui::SameLine();
                        ImGui::TextUnformatted(label);

                        ImGui::TableNextColumn();
                        char *opName = AwGetOperationLabel(opCode);
                        if (opName == NULL) {
                            opName = label;
                        }
                        ImGui::TextUnformatted(opName);
                    }

                    ImGui::EndTable();
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Controls")) {
                ImGui::Text("Controls: %zu", MArraySize(c.aw.supportedControls));

                ImGuiTableFlags flags =
                        ImGuiTableFlags_Sortable |
                        ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_Reorderable |
                        ImGuiTableFlags_Hideable |
                        ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_BordersOuter |
                        ImGuiTableFlags_BordersV |
                        ImGuiTableFlags_ScrollY |
                        ImGuiTableFlags_SortMulti;

                if (ImGui::BeginTable("Controls", 4, flags)) {
                    ImGui::TableSetupColumn("Code",
                                            ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                            120.0);
                    ImGui::TableSetupColumn("Label",
                                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
                    ImGui::TableSetupColumn("Type",
                                            ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
                    ImGui::TableSetupColumn("Form",
                                            ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort);
                    ImGui::TableHeadersRow();

                    MArrayEachPtr(c.aw.controls, it) {
                        ImGui::TableNextRow();

                        AwPtpControl* control = it.p;
                        u16 controlCode = control->controlCode;

                        ImGui::TableNextColumn();
                        ImGuiSelectableFlags selectFlags =
                                ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap;
                        ImGui::PushID(it.i);

                        char label[32];
                        snprintf(label, sizeof(label), "0x%04x", controlCode);

                        if (ImGui::Selectable(label, c.selectedControl == control, selectFlags)) {
                            c.selectedControlValue = {};
                            c.selectedControl = control;
                            c.selectedProperty = nullptr;
                            c.showWindowDebugPropertyOrControl = true;
                            c.debugSetText[0] = '\0';
                        }

                        ImGui::TableNextColumn();
                        const char* controlLabel = control->label;
                        if (!controlLabel) {
                            controlLabel = label;
                        }
                        ImGui::TextUnformatted(controlLabel);

                        ImGui::TableNextColumn();
                        const char *dataType = AwGetDataTypeStr((PtpDataType)control->dataType);
                        if (dataType == NULL) {
                            dataType = "";
                        }
                        ImGui::TextUnformatted(dataType);

                        ImGui::TableNextColumn();
                        const char *formFlagStr = AwGetFormFlagStr((PtpFormFlag)control->formFlag);
                        if (formFlagStr == NULL) {
                            formFlagStr = "";
                        }
                        ImGui::TextUnformatted(formFlagStr);

                        ImGui::PopID();
                    }

                    ImGui::EndTable();
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Events")) {
                ImGui::Text("Events: %zu", MArraySize(c.aw.supportedEvents));

                ImGuiTableFlags flags =
                        ImGuiTableFlags_Sortable |
                        ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_Reorderable |
                        ImGuiTableFlags_Hideable |
                        ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_BordersOuter |
                        ImGuiTableFlags_BordersV |
                        ImGuiTableFlags_ScrollY |
                        ImGuiTableFlags_SortMulti;

                if (ImGui::BeginTable("Events", 2, flags)) {
                    ImGui::TableSetupColumn("Code",
                                            ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort,
                                            120.0);
                    ImGui::TableSetupColumn("Name",
                                            ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
                    ImGui::TableHeadersRow();

                    MArrayEachPtr(c.aw.supportedEvents, it) {
                        ImGui::TableNextRow();

                        u16 eventCode = *it.p;

                        ImGui::TableNextColumn();

                        char label[32];
                        snprintf(label, sizeof(label), "0x%04x", eventCode);

                        ImGui::SameLine();
                        ImGui::TextUnformatted(label);

                        ImGui::TableNextColumn();
                        char *name = AwGetEventLabel(eventCode);
                        if (name == NULL) {
                            name = label;
                        }
                        ImGui::TextUnformatted(name);
                    }

                    ImGui::EndTable();
                }

                ImGui::EndTabItem();
            }

            ShowDebugPropertyListTab(c);

            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

static void ShowDeviceListWindow(AppContext& c) {
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(910, 150), ImGuiCond_FirstUseEver);
    ImGui::Begin("Device List");

    bool requestConnect = false;
    bool prompting = ImGui::IsPopupOpen("Camera access");
    if (!prompting && AwDeviceList_IsRefreshingList(&c.deviceList)) {
        if (AwDeviceList_PollUpdates(&c.deviceList)) {
            c.selectedDeviceIndex = SIZE_MAX;
        }
    }
    if (!prompting && AwDeviceList_NeedsRefresh(&c.deviceList)) {
        c.RefreshDevices();
    }
    if (c.device && c.device->disconnected) {
        c.Disconnect();
    }
    if (ImGui::Button("Refresh")) {
        c.RefreshDevices();
    }
    ImGui::SameLine();
    if (ImGui::Button("Connect")) {
        requestConnect = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Disconnect")) {
        c.Disconnect();
    }

    ImGui::SameLine();
    ImGui::Checkbox("Show Log", &c.logWindow.showWindow);

    // if (c.device) {
    //     ImGui::SameLine();
    //     if (ImGui::Button("Reset")) {
    //         AwDeviceList_Reset(&c.awDeviceList, c.device);
    //     }
    // }

#ifdef AW_ENABLE_WIA
    ImGui::SameLine();
    if (ImGui::Button("Restart WIA Service")) {
        PTPWiaServiceRestart();
    }
#endif

    const char *protoVersions[] = {"2.00", "3.00"};
    ImGui::Combo("Protocol Version", &c.selectedProtoVersion, protoVersions, 2);

    ImGuiTableFlags tableFlags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg |
                                 ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable |
                                 ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable;

    if (ImGui::BeginTable("Devices", 8, tableFlags)) {
        ImGui::TableSetupColumn("Product", ImGuiTableColumnFlags_WidthFixed, 200.0);
        ImGui::TableSetupColumn("Manufacturer", ImGuiTableColumnFlags_WidthFixed, 300);
        ImGui::TableSetupColumn("Serial", ImGuiTableColumnFlags_WidthFixed, 300);
        ImGui::TableSetupColumn("USB Id", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableSetupColumn("USB Version", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableSetupColumn("IP Address", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableSetupColumn("MAC Address", ImGuiTableColumnFlags_WidthFixed, 140);
        ImGui::TableSetupColumn("Backend", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        MArrayEachPtr(c.deviceList.devices, it) {
            ImGui::TableNextRow();

            ImGui::TableNextColumn();

            AwDeviceInfo *deviceInfo = it.p;
            ImGuiSelectableFlags selectFlags =
                    ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap;
            ImGui::PushID(it.i);
            char label[32];
            snprintf(label, sizeof(label), "##%04zu", it.i);
            if (ImGui::Selectable(label, c.selectedDeviceIndex == it.i, selectFlags)) {
                c.selectedDeviceIndex = it.i;
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                requestConnect = true;
            }

            ImGui::SameLine();
            ImGui::TextUnformatted(deviceInfo->product.str, MStrEnd(deviceInfo->product));

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(deviceInfo->manufacturer.str, MStrEnd(deviceInfo->manufacturer));

            ImGui::TableNextColumn();
            if (!MStrIsEmpty(deviceInfo->serial)) {
                ImGui::TextUnformatted(deviceInfo->serial.str, MStrEnd(deviceInfo->serial));
            }

            ImGui::TableNextColumn();
            if (deviceInfo->usbVID || deviceInfo->usbPID) {
                ImGui::Text("%04x:%04x", deviceInfo->usbVID, deviceInfo->usbPID);
            }

            ImGui::TableNextColumn();
            char versionStr[8];
            if (deviceInfo->usbVersion && USB_BcdVersionAsString(deviceInfo->usbVersion, versionStr, sizeof(versionStr)) > 0) {
                ImGui::TextUnformatted(versionStr);
            }

            ImGui::TableNextColumn();
            if (!MStrIsEmpty(deviceInfo->ipAddress)) {
                ImGui::TextUnformatted(deviceInfo->ipAddress.str, MStrEnd(deviceInfo->ipAddress));
            }

            ImGui::TableNextColumn();
            if (!MStrIsEmpty(deviceInfo->macAddress)) {
                ImGui::TextUnformatted(deviceInfo->macAddress.str, MStrEnd(deviceInfo->macAddress));
            }

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(AwBackend_GetTypeAsStr(deviceInfo->backendType));

            ImGui::PopID();
        }

        ImGui::EndTable();
    }

    if (c.selectedDeviceIndex < MArraySize(c.deviceList.devices)) {
        const auto& info = c.deviceList.devices.data[c.selectedDeviceIndex];
        if (requestConnect) {
            if (info.sshRequired || info.pairingRequired) {
                bool savedLogin = c.login.Begin(info);
                if (savedLogin) {
                    c.Connect(&c.login);
                }
                if (!savedLogin || !c.connected) {
                    ImGui::OpenPopup("Camera access");
                }
            } else {
                c.Connect();
            }
        }
        if (c.login.saveFailed) {
            ImGui::TextUnformatted("Could not write the camera login file.");
        }
        if (ImGui::BeginPopupModal("Camera access", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (c.login.Draw(info)) {
                c.Connect(&c.login);
                if (c.connected) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
    }
    ImGui::End();
}

void UiPtpShow(AppContext& c) {
    ShowDeviceListWindow(c);
    ShowLogWindow(c);

    if (c.connected) {
        double currentTime = ImGui::GetTime();
        FetchEvents(c, currentTime);
        RefreshProperties(c, currentTime);

        if (c.showWindowDeviceDebug) {
            ShowMainDeviceDebugWindow(c);
        }

        if (c.showWindowDebugPropertyOrControl) {
            ShowDebugPropertyOrControl(c);
        }

        if (c.liveViewOpen) {
            UiPtpLiveViewShow(c);
        }

        ShowCameraControlsWindow(c);
    }
}

struct InspectUi : UiApplication {
    AppContext context;

    void Init(MAllocator* allocator, MAllocator* frameAllocator) override {
        context.deviceListAllocator = allocator;
        context.autoReleasePool = frameAllocator;
        UiInitLogging(context);
        AwDeviceList_Open(&context.deviceList, allocator);
        AwDeviceList_RefreshList(&context.deviceList);
    }

    void Frame(bool minimized) override {
        if (!minimized) {
            UiPtpShow(context);
        }
    }

    void Shutdown() override {
        context.GraphicsCleanup();
        context.CleanupAll();
    }
};

int main() {
    InspectUi app;
    return UiRun("AlphaWire Inspect", app);
}
