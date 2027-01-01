#ifndef NOMINMAX
#define NOMINMAX
#endif


// Multicam:
// - Auto connect / disconnect as cameras are added/removed
// - Live view grid of cameras
// - Events / configuration done on all camera simultaneously
// - Image auto download - on by default (this can crash some cameras, so be careful)
//
// Threading:
// - Device Enumeration on main thread
// - Each camera gets its own thread where work is done for that camera
// - Commands are sent to each camera for processing in the background

#include "ui-main.h"
#include "ui-focus-position.h"
#include "ui-ip-login.h"
#include "ui-live-view.h"
#include "ui-multicam-capture.h"
#include "ui-intervalometer.h"

#include "aw/aw-control.h"
#include "aw/aw-device-list.h"
#include "mlib/marena.h"

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_messagebox.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <list>
#include <set>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Button {
    const char* label;
    u16 code;
};

enum ButtonIndex {
    Focus,
    Capture,
    AfOn,
    ButtonCount,
};

constexpr Button buttons[] = {
    {"Focus", DPC_SHUTTER_HALF_PRESS},
    {"Capture", DPC_SHUTTER},
    {"AF-On", DPC_AUTO_FOCUS_HOLD},
};

static_assert(std::size(buttons) == ButtonCount);

struct Command {
    size_t button;
    bool down;
    CaptureTarget target{};
    Button setting{};
    AwPtpPropValue value{};
    i8 notch{};
};

std::string String(MStr value) {
    return value.size ? std::string(value.str, value.size) : "";
}

constexpr Button settings[] = {
    {"Dial Mode", DPC_DIAL_MODE},
    {"Exposure Mode", DPC_EXPOSURE_PROGRAM_MODE},
    {"Capture Mode", DPC_CAPTURE_MODE},
    {"ISO", DPC_ISO},
    {"Shutter Speed", DPC_SHUTTER_SPEED},
    {"F-Number", DPC_F_NUMBER},
    {"Shutter Type", DPC_SHUTTER_TYPE},
    {"Image Stabilization", DPC_IMAGE_STABILIZATION},
    {"Silent Mode", DPC_SILENT_MODE},
    {"Aspect Ratio", DPC_ASPECT_RATIO},
};

constexpr Button imageSettings[] = {
    {"Image File Format", DPC_IMAGE_FILE_FORMAT},
    {"Raw File Type", DPC_RAW_FILE_TYPE},
    {"Compressed File Type", DPC_IMAGE_COMPRESSED_FILE_TYPE},
    {"Image Compression", DPC_COMPRESSION_SETTING},
    {"Image Compression Quality", DPC_IMAGE_QUALITY},
    {"DRO", DPC_DRO_HDR_MODE},
    {"White Balance", DPC_WHITE_BALANCE},
    {"Custom Color Temp", DPC_CUSTOM_COLOR_TEMP},
    {"Creative Look", DPC_CREATIVE_LOOK},
    {"Picture Profile", DPC_PICTURE_PROFILE},
};

struct Setting {
    std::string current;
    std::vector<std::pair<std::string, AwPtpPropValue>> choices;
    bool notch = false;
};

struct CameraSettings {
    std::map<u16, Setting> properties;
    std::string focusPosition;
    int pendingFiles = 0;
    bool manual = false;
    bool osd = false;

    void Read(AwControl& aw, MAllocator* scratch, u16 code, bool editable = true) {
        auto* prop = AwControl_GetPropertyByCode(&aw, code);
        if (!prop) {
            return;
        }
        auto& setting = properties[code];
        MStr current{};
        AwControl_GetPropertyValueAsStr(&aw, scratch, prop, &current);
        setting.current = String(current);
        if (!editable) {
            return;
        }
        if (AwControl_IsPropertyWritable(&aw, prop)) {
            // Expose the camera's temperature steps as choices so the same
            // filtering and per-value routing works across different ranges.
            if (code == DPC_CUSTOM_COLOR_TEMP && prop->formFlag == PTP_FORM_FLAG_RANGE) {
                const auto& range = prop->form.range;
                int step = std::max(1, static_cast<int>(range.step.u16));
                for (int k = range.min.u16; k <= range.max.u16; k += step) {
                    AwPtpPropValue value{};
                    value.u16 = static_cast<u16>(k);
                    setting.choices.emplace_back(std::to_string(k) + "K", value);
                }
                return;
            }
            AwPtpPropValueEnums options{};
            AwControl_GetEnumsForProperty(&aw, scratch, prop, AwPropertyEnumFlags_ALWAYS_STRINGIFY, &options);
            MArrayEachPtr(options.values, it) {
                setting.choices.emplace_back(String(it.p->str), it.p->propValue);
            }
        }
        setting.notch = setting.choices.empty() && AwControl_IsPropertyNotch(&aw, prop);
    }

    void Refresh(AwControl& aw, MAllocator* scratch) {
        pendingFiles = AwControl_GetPendingFiles(&aw);
        for (auto item : settings) {
            Read(aw, scratch, item.code);
        }
        for (auto item : imageSettings) {
            Read(aw, scratch, item.code);
        }
        Read(aw, scratch, DPC_FOCUS_MODE);
        Read(aw, scratch, DPC_FOCUS_AREA);
        Read(aw, scratch, DPC_AUTO_FOCUS_STATUS, false);
        Read(aw, scratch, DPC_FOCAL_DISTANCE_METER, false);
        focusPosition = FocusPositionText(aw);
        manual = AwControl_GetControlByCode(&aw, DPC_MANUAL_FOCUS_ADJUST) &&
                 AwControl_PropertyEnabledByCode(&aw, DPC_MANUAL_FOCUS_ADJUST_ENABLED);
        auto* mode = AwControl_GetPropertyByCode(&aw, DPC_OSD_IMAGE_MODE);
        if (mode) {
            osd = mode->value.u8 == 1;
            if (AwControl_IsPropertyWritable(&aw, mode)) {
                auto& setting = properties[DPC_OSD_IMAGE_MODE];
                setting.current = osd ? "On" : "Off";
                AwPtpPropValue on{};
                on.u8 = 1;
                setting.choices.emplace_back("On", on);
                setting.choices.emplace_back("Off", AwPtpPropValue{});
            }
        }
    }
};

bool ApplySetting(AwControl& aw, const Command& cmd) {
    auto code = cmd.setting.code;
    if (code == DPC_MANUAL_FOCUS_ADJUST) {
        if (!AwControl_PropertyEnabledByCode(&aw, DPC_MANUAL_FOCUS_ADJUST_ENABLED)) {
            return false;
        }
        AwControl_SetControlValue(&aw, code, {});
        auto result = AwControl_SetControlValue(&aw, code, cmd.value);
        auto stop = AwControl_SetControlValue(&aw, code, {});
        return result.code == AW_RESULT_OK && stop.code == AW_RESULT_OK;
    }
    auto* prop = AwControl_GetPropertyByCode(&aw, code);
    if (cmd.notch) {
        return AwControl_IsPropertyNotch(&aw, prop) &&
               AwControl_SetPropertyNotch(&aw, prop, cmd.notch).code == AW_RESULT_OK;
    }
    return AwControl_IsPropertyWritable(&aw, prop) &&
           AwControl_SetPropertyValue(&aw, prop, cmd.value).code == AW_RESULT_OK;
}

std::string DeviceLocator(const AwDeviceInfo& info) {
    return std::to_string(info.backendType) + "/" + String(info.locator);
}

bool LostConnection(AwResult result) {
    return result.code == AW_RESULT_CONNECTION_CLOSED || result.code == AW_RESULT_TRANSPORT_ERROR ||
           result.code == AW_RESULT_TIMEOUT;
}

bool FocusComplete(AwControl& aw) {
    auto* mode = AwControl_GetPropertyByCode(&aw, DPC_FOCUS_MODE);
    auto* status = AwControl_GetPropertyByCode(&aw, DPC_AUTO_FOCUS_STATUS);
    if (!mode || mode->value.u16 == AW_FOCUS_MODE_MANUAL || !status) {
        return true;
    }
    switch (status->value.u8) {
        case AW_AUTO_FOCUS_STATUS_AFS_LOCKED:
        case AW_AUTO_FOCUS_STATUS_AFS_FAILED:
        case AW_AUTO_FOCUS_STATUS_AFC_FOCUSED:
        case AW_AUTO_FOCUS_STATUS_AFC_FAILED:
            return true;
        default:
            return false;
    }
}

// Keep Capture presses and releases in order, even for clicks shorter than autofocus.
struct CaptureSequence {
    AwControl& aw;
    CameraCaptures& captures;
    std::atomic<int>& outstanding;
    std::atomic<const char*>& error;
    std::deque<Command> shutter;
    bool afRequested = false;
    bool halfRequested = false;
    bool held[std::size(buttons)]{};
    Clock::time_point deadline{};
    Clock::time_point next = Clock::time_point::max();

    bool Toggle(size_t index, bool down) {
        if (held[index] == down) {
            return true;
        }
        if (AwControl_SetControlToggle(&aw, buttons[index].code, down).code != AW_RESULT_OK) {
            error = buttons[index].label;
            return false;
        }
        held[index] = down;
        if (error == buttons[index].label) {
            error = nullptr;
        }
        return true;
    }

    void Request(const Command& cmd) {
        if (cmd.button == Capture) {
            shutter.push_back(cmd);
        } else if (cmd.button == Focus) {
            halfRequested = cmd.down;
        } else {
            afRequested = cmd.down;
        }
        next = Clock::now();
    }

    bool Update(Clock::time_point& refresh) {
        next = Clock::time_point::max();
        if (!Toggle(AfOn, afRequested) && !afRequested) {
            next = Clock::now() + 1s;
        }
        while (!shutter.empty()) {
            const auto& cmd = shutter.front();
            if (!cmd.down) {
                if (!Toggle(Capture, false)) {
                    next = Clock::now() + 100ms;
                    return true;
                }
                --outstanding;
                refresh = Clock::now();
            } else {
                if (deadline == Clock::time_point{}) {
                    if (!Toggle(Focus, true)) {
                        shutter.pop_front();
                        continue;
                    }
                    deadline = Clock::now() + 3s;
                }
                auto result = AwControl_RefreshProperties(&aw, TRUE);
                if (LostConnection(result)) {
                    return false;
                }
                auto now = Clock::now();
                if (now < deadline && (result.code != AW_RESULT_OK || !FocusComplete(aw))) {
                    next = std::min(deadline, now + 100ms);
                    return true;
                }
                deadline = {};
                int pending = AwControl_GetPendingFiles(&aw);
                if (Toggle(Capture, true)) {
                    captures.StartBatch(cmd.target, pending);
                }
            }
            shutter.pop_front();
            if (!shutter.empty() && !held[Capture] && !halfRequested) {
                Toggle(Focus, false);
            }
        }
        // The checkbox and Capture share one physical half-press.
        bool needHalf = halfRequested || held[Capture];
        if (!Toggle(Focus, needHalf) && !needHalf) {
            next = Clock::now() + 1s;
        }
        return true;
    }

    void Release() {
        Toggle(Capture, false);
        Toggle(Focus, false);
        Toggle(AfOn, false);
    }
};

// Discovery can recreate a disconnected camera on every scan.
struct ConnectionState {
    bool triedSavedLogin = false;
    bool promptAfterFailure = false;
    Clock::time_point retry{};
};

// Enumeration, device handles and GL textures belong to the UI thread. Each worker
// serializes its camera's PTP traffic and publishes only the most recent JPEG.
struct Camera {
    AwDeviceList& list;
    CameraCaptures& captures;
    ConnectionState& connection;
    std::string locator, label;
    char nameEdit[sizeof(CameraCaptures::name)]{};
    AwDevice* device = nullptr;
    MAllocator allocator{};
    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<Command> commands;
    bool stopping = false;
    std::atomic<bool> live{true};
    std::atomic<bool> connected{false};
    std::atomic<int> outstanding{0};
    std::atomic<bool> finished{false};
    std::atomic<const char*> status{"Connecting..."};
    std::atomic<const char*> controlError{nullptr};
    MMemIO pending{}, display{}, pendingOsd{}, displayOsd{};
    AwLiveViewFrames pendingFrames{}, displayFrames{};
    ImTextureID osdTexture{};
    std::shared_ptr<const CameraSettings> latest, snapshot;

    const Setting* Find(u16 code) const {
        if (!snapshot) {
            return nullptr;
        }
        auto it = snapshot->properties.find(code);
        return it == snapshot->properties.end() ? nullptr : &it->second;
    }

    void ShowReading(const char* name, u16 code) const {
        if (auto* setting = Find(code)) {
            ImGui::Text("%s: %s", name, setting->current.c_str());
        }
    }

    void Change(Button setting, AwPtpPropValue value, i8 notch = 0) {
        std::lock_guard lock(mutex);
        commands.push_back({0, false, {}, setting, value, notch});
        wake.notify_one();
    }

    ImTextureID texture = 0;
    i32 width = 0, height = 0;
    bool seen = false;
    bool controlConnectFailed = false;
    bool sent[std::size(buttons)]{};

    Camera(AwDeviceList& list, AwDeviceInfo& info, CameraCaptures& captures, ConnectionState& connection)
        : list(list), captures(captures), connection(connection), locator(DeviceLocator(info)) {
        std::snprintf(nameEdit, sizeof(nameEdit), "%s", captures.name);
        label = String(info.product);
        if (label.empty()) {
            label = "Camera";
        }
        if (info.serial.size) {
            label += "  " + String(info.serial);
        }
        if (info.ipAddress.size) {
            label += "  " + String(info.ipAddress);
        }
        MAllocatorMakeClibHeap(&allocator);
#ifdef M_MEM_DEBUG
        MMemDebugInit(&allocator);
#endif
    }

    ~Camera() {
        Close();
#ifdef M_MEM_DEBUG
        MMemDebugDeinit(&allocator);
#endif
    }

    void Open(AwDeviceInfo& info, bool preview, IpLogin* prompt = nullptr) {
        if (device || Clock::now() < connection.retry) {
            return;
        }
        if (!prompt && info.sshRequired) {
            status = AwHasFeature(AW_FEATURE_SSH) ? "SSH login required" : "SSH required but unavailable in this build";
            return;
        }
        AwResult result = prompt ? prompt->Open(list, info, &device) : AwDeviceList_OpenDevice(&list, &info, &device);
        if (result.code != AW_RESULT_OK) {
            if (prompt) {
                status = "Camera access required";
                return;
            }
            status = "Open failed - retrying";
            connection.retry = Clock::now() + 5s;
            return;
        }
        connection.triedSavedLogin = false;
        controlConnectFailed = info.sshRequired;
        std::fill_n(sent, std::size(sent), false);
        outstanding = 0;
        stopping = false;
        finished = false;
        live = preview;
        controlError = nullptr;
        status = "Connecting...";
        worker = std::thread(&Camera::Run, this);
    }

    void Stop() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
            commands.clear();
        }
        wake.notify_one();
    }

    void Close() {
        if (!device) {
            return;
        }
        Stop();
        worker.join();
        connection.promptAfterFailure = controlConnectFailed;
        MMemFree(&pending);
        MMemFree(&display);
        MMemFree(&pendingOsd);
        MMemFree(&displayOsd);
        MArrayFree(&allocator, pendingFrames.focus.frames);
        MArrayFree(&allocator, displayFrames.focus.frames);
        pendingFrames = displayFrames = {};
        UiPtpTextureRelease(&osdTexture);
        latest.reset();
        snapshot.reset();
        UiPtpTextureRelease(&texture);
        AwDeviceList_CloseDevice(&list, device);
        device = nullptr;
        connection.retry = Clock::now() + 5s;
    }

    void Send(const Command& command) {
        if (!connected || sent[command.button] == command.down) {
            return;
        }
        sent[command.button] = command.down;
        if (command.button == Capture && command.down) {
            ++outstanding;
        }
        std::lock_guard lock(mutex);
        commands.push_back(command);
        wake.notify_one();
    }

    void Run() {
        AwControl aw{};
        if (AwControl_Init(&aw, device, &allocator).code == AW_RESULT_OK) {
            if (AwControl_Connect(&aw, SDI_EXTENSION_VERSION_300).code == AW_RESULT_OK) {
                controlConnectFailed = false;
                connected = true;
                Stream(aw);
                connected = false;
            }
            AwControl_Cleanup(&aw);
        }
        finished = true;
    }

    void Stream(AwControl& aw) {
        CaptureSequence controls{aw, captures, outstanding, controlError};
        MMemIO image{}, osd{};
        AwLiveViewFrames frames{};
        MArena scratch{};
        MArenaInitGrowable(&scratch, &allocator, 65536, 16);
        auto refresh = Clock::now();
        auto frame = Clock::now();
        std::vector<Command> work;
        while (true) {
            {
                std::unique_lock lock(mutex);
                wake.wait_until(lock, std::min({frame, refresh, controls.next}), [&]{ return stopping || !commands.empty(); });
                if (stopping) {
                    break;
                }
                work.swap(commands);
            }
            for (const auto& cmd : work) {
                if (cmd.setting.code) {
                    controlError = ApplySetting(aw, cmd) ? nullptr : cmd.setting.label;
                    refresh = Clock::now();
                    continue;
                }
                controls.Request(cmd);
            }
            work.clear();

            if (Clock::now() >= controls.next && !controls.Update(refresh)) {
                break;
            }
            auto now = Clock::now();
            if (now >= refresh) {
                AwPtpEventArray events{};
                AwControl_ReadEvents(&aw, -1, &allocator, &events);
                MArrayFree(&allocator, events);
                auto result = AwControl_RefreshProperties(&aw, TRUE);
                if (LostConnection(result)) {
                    break;
                }
                refresh = now + 1s;
                if (result.code == AW_RESULT_OK) {
                    auto updated = std::make_shared<CameraSettings>();
                    updated->Refresh(aw, &scratch.alloc);
                    MArenaReset(&scratch);
                    std::lock_guard lock(mutex);
                    latest = std::move(updated);
                }
                // Avoid delaying a shutter release behind a large RAW transfer.
                if (result.code == AW_RESULT_OK && controls.shutter.empty() && !controls.held[Capture]) {
                    auto transfer = captures.Download(aw, latest->pendingFiles);
                    if (transfer == CameraCaptures::Transfer::Disconnected) {
                        break;
                    }
                    if (transfer == CameraCaptures::Transfer::Saved) {
                        refresh = Clock::now() + 50ms;
                    }
                }
            }
            if (now < frame) {
                continue;
            }
            frame = now + 100ms;
            auto* prop = AwControl_GetPropertyByCode(&aw, DPC_LIVE_VIEW_STATUS);
            if (!live) {
                status = "Live view paused";
            } else if (prop && prop->value.u8 != 1) {
                status = prop->value.u8 == 2 ? "Live view not supported" : "Live view disabled";
            } else {
                // Older bodies may omit the status property. Probe at a reduced rate on failure.
                MArrayClear(frames.focus.frames);
                auto r = AwControl_GetLiveViewImage(&aw, &image, &frames);
                if (LostConnection(r)) {
                    break;
                }
                if (r.code == AW_RESULT_OK && image.size) {
                    if (!latest || !latest->osd || AwControl_GetOSDImage(&aw, &osd).code != AW_RESULT_OK) {
                        osd.size = 0;
                    }
                    std::lock_guard lock(mutex);
                    std::swap(osd, pendingOsd);
                    std::swap(frames, pendingFrames);
                    std::swap(image, pending);
                    status = nullptr;
                } else {
                    status = "Live view unavailable";
                    frame = now + 1s;
                }
            }
        }
        controls.Release();
        AwControl_FreeLiveViewFrames(&aw, &frames);
        MArenaFreeGrowable(&scratch);
        MMemFree(&osd);
        MMemFree(&image);
    }

    void Draw(ImVec2 pos, ImVec2 size, const LiveViewOverlay& overlay) {
        {
            std::lock_guard lock(mutex);
            if (pending.size) {
                std::swap(display, pending);
                std::swap(displayFrames, pendingFrames);
                std::swap(displayOsd, pendingOsd);
            }
        }
        if (display.size) {
            if (!UiPtpLoadTextureFromMemory(&display, &texture, &width, &height)) {
                UiPtpTextureRelease(&texture);
            }
            i32 w{}, h{};
            if (!displayOsd.size || !UiPtpLoadTextureFromMemory(&displayOsd, &osdTexture, &w, &h)) {
                UiPtpTextureRelease(&osdTexture);
            }
            display.size = 0;
        }
        auto* draw = ImGui::GetWindowDrawList();
        ImVec2 end(pos.x + size.x, pos.y + size.y);
        draw->PushClipRect(pos, end, true);
        draw->AddRectFilled(pos, end, IM_COL32(12, 12, 12, 255));
        float header = ImGui::GetFrameHeight();
        draw->AddRectFilled(pos, ImVec2(end.x, pos.y + header), ImGui::GetColorU32(ImGuiCol_Header));
        std::string title;
        const char* saveError;
        {
            std::lock_guard lock(captures.mutex);
            title = std::string(captures.name) + "   " + label;
            if (!captures.lastSaved.empty()) {
                title += "   Saved " + captures.lastSaved;
            }
            saveError = captures.error;
        }
        draw->AddText(ImVec2(pos.x + 6, pos.y + ImGui::GetStyle().FramePadding.y),
                      ImGui::GetColorU32(ImGuiCol_Text), title.c_str());

        pos.y += header;
        size.y -= header;
        const char* message = status.load();
        if (!message && texture && size.y > 0) {
            float scale = std::min(size.x / width, size.y / height);
            ImVec2 start(pos.x + (size.x - width * scale) / 2, pos.y + (size.y - height * scale) / 2);
            ImVec2 bottom(start.x + width * scale, start.y + height * scale);
            draw->AddImage(texture, start, bottom);
            if (osdTexture) {
                draw->AddImage(osdTexture, start, bottom);
            }
            DrawLiveViewOverlay(overlay, displayFrames, start, width * scale, height * scale);
        } else {
            if (!message) {
                message = "Waiting for live view";
            }
            auto text = ImGui::CalcTextSize(message);
            draw->AddText(ImVec2(pos.x + (size.x - text.x) / 2, pos.y + (size.y - text.y) / 2),
                          ImGui::GetColorU32(ImGuiCol_TextDisabled), message);
        }
        const char* error = controlError.load();
        if (saveError || error) {
            std::string warning = saveError ? saveError : std::string(error) + " failed or unsupported";
            draw->AddRectFilled(ImVec2(pos.x, end.y - header), end, IM_COL32(80, 30, 10, 240));
            draw->AddText(ImVec2(pos.x + 6, end.y - header + 3), IM_COL32_WHITE, warning.c_str());
        }
        draw->PopClipRect();
    }
};

// Pick the grid that gives a typical 3:2 preview the most room.
int GridColumns(int count, ImVec2 size, float header, float gap) {
    int best = 1;
    float largest = 0;
    for (int cols = 1; cols <= count; ++cols) {
        int rows = (count + cols - 1) / cols;
        float width = (size.x + gap) / cols - gap;
        float height = (size.y + gap) / rows - gap - header;
        float scale = std::min(width / 3, height / 2);
        if (scale > largest) {
            largest = scale;
            best = cols;
        }
    }
    return best;
}

// SDL can return the folder on another thread, even while the app is closing.
std::mutex folderMutex;
std::string selectedFolder;

void SDLCALL FolderSelected(void*, const char* const* paths, int) {
    if (paths && paths[0]) {
        std::lock_guard lock(folderMutex);
        selectedFolder = paths[0];
    }
}

struct MulticamUi : UiApplication {
    AwDeviceList devices{};
    IpLogin login;
    std::set<std::string> sshCameras;
    Camera* pendingCamera = nullptr;
    AwDeviceInfo* pendingInfo = nullptr;
    std::map<std::string, CameraCaptures> captures;
    std::map<std::string, ConnectionState> connections;
    std::list<Camera> cameras;
    std::string startup;
    std::string directory;
    char directoryEdit[4096]{};
    bool automatic = true;
    Clock::time_point nextScan{};
    bool backendAvailable = false;
    bool live = true;
    LiveViewOverlay overlay{};
    bool pressed[std::size(buttons)]{};
    Intervalometer timer;
    CaptureTarget timerTarget;
    ImFont* captureFont = nullptr;

    void InitFonts() override {
        auto* fonts = ImGui::GetIO().Fonts;
        fonts->AddFontDefault();
        ImFontConfig config{};
        config.SizePixels = 16.0f;
        captureFont = fonts->AddFontDefault(&config);
    }

    void SetCaptureDirectory(const std::string& path) {
        std::error_code error;
        auto absolute = std::filesystem::absolute(std::u8string(path.begin(), path.end()), error);
        if (error) {
            directory = path;
        } else {
            auto utf8 = absolute.make_preferred().u8string();
            directory.assign(utf8.begin(), utf8.end());
        }
        std::snprintf(directoryEdit, sizeof(directoryEdit), "%s", directory.c_str());
    }

    void Init(MAllocator* allocator, MAllocator*) override {
        SetCaptureDirectory("captures");
        startup = CaptureTimestamp();
        backendAvailable = AwDeviceList_Open(&devices, allocator);
    }

    void Discover() {
        auto now = Clock::now();
        for (auto& camera : cameras) {
            // The IP worker detects timeouts itself and publishes completion via finished.
            if (camera.device && (camera.finished ||
                (camera.device->backendType != AW_BACKEND_IP && camera.device->disconnected))) {
                camera.status = "Disconnected - retrying";
                camera.Close();
            }
        }
        // Keep the selected device and its discovery entry stable while the dialog is open.
        if (pendingCamera) {
            return;
        }
        // libusb and libusbK have no hotplug notifications. IP results arrive
        // asynchronously and connected cameras may stop advertising altogether.
        bool scan = now >= nextScan || AwDeviceList_NeedsRefresh(&devices);
        if (scan) {
            AwDeviceList_RefreshList(&devices);
            nextScan = now + 3s;
        }
        if (!AwDeviceList_PollUpdates(&devices) && !scan) {
            return;
        }

        for (auto& camera : cameras) {
            camera.seen = false;
        }
        MArrayEachPtr(devices.devices, it) {
            auto& info = *it.p;
            auto locator = DeviceLocator(info);
            // A missing descriptor on a later scan must not downgrade automatic reconnects.
            if (info.sshRequired) {
                sshCameras.insert(locator);
            } else if (sshCameras.count(locator)) {
                info.sshRequired = TRUE;
                info.pairingRequired = FALSE;
            }
            auto camera = std::find_if(cameras.begin(), cameras.end(),
                [&](const Camera& c) { return c.locator == locator; });
            if (camera == cameras.end()) {
                auto& state = captures.try_emplace(locator, captures.size() + 1, startup).first->second;
                state.directory = directory;
                state.automatic = automatic;
                auto key = info.sshRequired ? IpLogin::CameraKey(info) : std::string{};
                auto& connection = connections[key.empty() ? locator : key];
                camera = cameras.emplace(cameras.end(), devices, info, state, connection);
            }
            camera->seen = true;
            camera->Open(info, live);
        }
        cameras.remove_if([](const Camera& c) {
            return !c.seen && !(c.device && c.device->backendType == AW_BACKEND_IP);
        });
    }

    static void CenteredSameLine(float spacing = -1) {
        float bottom = ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y;
        ImGui::SameLine(0, spacing);
        float top = ImGui::GetCursorPosY();
        float offset = (bottom - top - ImGui::GetFrameHeight()) * 0.5f;
        if (offset > 0) {
            ImGui::SetCursorPosY(top + static_cast<int>(offset));
        }
    }

    static void SameLineIfFits(const char* label, float extra = 40) {
        float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetItemRectMax().x + ImGui::CalcTextSize(label).x + extra < right) {
            CenteredSameLine();
        }
    }

    void CaptureControls() {
        bool changed = ImGui::Checkbox("Auto download", &automatic);
        bool manual = false;
        CenteredSameLine(ImGui::GetStyle().ItemInnerSpacing.x);
        if (ImGui::Button("...##AutoDownload")) {
            ImGui::OpenPopup("Download options");
        }
        ImGui::SetItemTooltip("Pending images and manual download");
        if (BeginSettingsPopup("Download options", 300)) {
            ImGui::SeparatorText("Pending images");
            bool connected = false;
            for (const auto& camera : cameras) {
                if (!camera.connected) {
                    continue;
                }
                connected = true;
                if (camera.snapshot) {
                    ImGui::Text("%d  %s  %s", camera.snapshot->pendingFiles, camera.captures.name, camera.label.c_str());
                } else {
                    ImGui::TextDisabled("...  %s  %s", camera.captures.name, camera.label.c_str());
                }
            }
            if (!connected) {
                ImGui::TextDisabled("No cameras connected");
            }
            ImGui::BeginDisabled(!connected || automatic);
            manual = ImGui::Button("Download pending");
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }
        SameLineIfFits("Camera names...");
        if (ImGui::Button("Camera names...")) {
            ImGui::OpenPopup("Camera names");
        }
        if (ImGui::BeginPopup("Camera names")) {
            if (cameras.empty()) {
                ImGui::TextDisabled("No cameras connected");
            }
            for (auto& camera : cameras) {
                auto& state = camera.captures;
                ImGui::PushID(&state);
                ImGui::SetNextItemWidth(160);
                bool enter = ImGui::InputText("##Name", camera.nameEdit, sizeof(camera.nameEdit),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
                bool valid = CameraCaptures::ValidName(camera.nameEdit);
                if (!valid) {
                    ImGui::SetItemTooltip("Use a filename without path separators or reserved characters");
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(!valid || std::strcmp(camera.nameEdit, state.name) == 0);
                if ((ImGui::Button("Apply") || enter) && valid) {
                    std::lock_guard lock(state.mutex);
                    std::snprintf(state.name, sizeof(state.name), "%s", camera.nameEdit);
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::TextUnformatted(camera.label.c_str());
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }

        {
            std::lock_guard lock(folderMutex);
            if (!selectedFolder.empty()) {
                SetCaptureDirectory(selectedFolder);
                selectedFolder.clear();
                changed = true;
            }
        }
        const auto& style = ImGui::GetStyle();
        float buttonWidth = ImGui::CalcTextSize("ApplyBrowse...Open...").x
                          + 6 * style.FramePadding.x + 3 * style.ItemSpacing.x;
        SameLineIfFits("Capture directory", buttonWidth + 80 + 2 * style.ItemSpacing.x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Capture directory");
        CenteredSameLine();
        ImGui::SetNextItemWidth(std::max(80.f, ImGui::GetContentRegionAvail().x - buttonWidth));
        bool apply = ImGui::InputText("##Directory", directoryEdit, sizeof(directoryEdit),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SetItemTooltip("%s", directory.c_str());
        CenteredSameLine();
        ImGui::BeginDisabled(!directoryEdit[0] || directory == directoryEdit);
        if ((ImGui::Button("Apply") || apply) && directoryEdit[0]) {
            SetCaptureDirectory(directoryEdit);
            changed = true;
        }
        ImGui::EndDisabled();
        CenteredSameLine();
        if (ImGui::Button("Browse...")) {
            SDL_ShowOpenFolderDialog(FolderSelected, nullptr, SDL_GetKeyboardFocus(), directory.c_str(), false);
        }
        CenteredSameLine();
        UiOpenCaptureDirectoryButton(directory);

        if (changed || manual) {
            for (auto& camera : cameras) {
                auto& state = camera.captures;
                std::lock_guard lock(state.mutex);
                state.directory = directory;
                state.automatic = automatic;
                if (automatic || (manual && camera.connected)) {
                    state.manual = manual;
                }
            }
        }
    }

    bool SettingControl(Button item) {
        std::vector<std::string> choices;
        std::map<std::string, int> counts;
        std::string preview;
        int targets = 0;
        bool notch = false;
        for (auto& camera : cameras) {
            auto* setting = camera.Find(item.code);
            if (!setting || (!setting->notch && setting->choices.empty())) {
                continue;
            }
            ++targets;
            if (targets == 1) {
                preview = setting->current;
            } else if (preview != setting->current) {
                preview = "Mixed";
            }
            notch |= setting->notch;
            for (const auto& [name, value] : setting->choices) {
                if (!counts[name]++) {
                    choices.push_back(name);
                }
            }
        }
        if (!targets) {
            return false;
        }
        ImGui::PushID(item.code);
        if (choices.empty()) {
            ImGui::Text("%s: %s", item.label, preview.c_str());
        } else {
            ImGui::SetNextItemWidth(195);
            if (ImGui::BeginCombo(item.label, preview.c_str())) {
                for (auto& name : choices) {
                    std::string label = name;
                    if (counts[name] < targets) {
                        label += " (" + std::to_string(counts[name]) + "/" + std::to_string(targets) + ")";
                    }
                    if (ImGui::Selectable(label.c_str(), name == preview)) {
                        for (auto& camera : cameras) {
                            auto* setting = camera.Find(item.code);
                            if (setting) {
                                for (auto& [choice, value] : setting->choices) {
                                    if (choice == name) {
                                        camera.Change(item, value);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                ImGui::EndCombo();
            }
        }
        if (notch) {
            for (int step : {-1, 1}) {
                ImGui::SameLine();
                if (ImGui::Button(step < 0 ? "-" : "+")) {
                    for (auto& camera : cameras) {
                        auto* setting = camera.Find(item.code);
                        if (setting && setting->notch) {
                            camera.Change(item, {}, static_cast<i8>(step));
                        }
                    }
                }
            }
        }
        ImGui::PopID();
        return true;
    }

    void FocusControls(bool connected) {
        ImGui::BeginDisabled(!connected);
        ImGui::Checkbox(buttons[AfOn].label, &pressed[AfOn]);
        ImGui::EndDisabled();
        SettingControl({"Focus Mode", DPC_FOCUS_MODE});
        SettingControl({"Focus Area", DPC_FOCUS_AREA});

        bool manual = false;
        for (auto& camera : cameras) {
            manual |= camera.snapshot && camera.snapshot->manual;
        }
        if (manual) {
            constexpr const char* labels[] = {
                "<<7", "<<6", "<<5", "<<4", "<<<", "<<", "<", nullptr, ">", ">>", ">>>", "4>>", "5>>", "6>>", "7>>"
            };
            for (int step = -7; step <= 7; ++step) {
                if (step == 0) {
                    continue;
                }
                if (step != -7) {
                    ImGui::SameLine();
                }
                if (ImGui::Button(labels[step + 7])) {
                    AwPtpPropValue value{};
                    value.i16 = static_cast<i16>(step);
                    for (auto& camera : cameras) {
                        if (camera.snapshot && camera.snapshot->manual) {
                            camera.Change({"Manual focus", DPC_MANUAL_FOCUS_ADJUST}, value);
                        }
                    }
                }
            }
        }
        for (auto& camera : cameras) {
            if (camera.snapshot) {
                std::string title = std::string(camera.captures.name) + "  " + camera.label;
                ImGui::SeparatorText(title.c_str());
                camera.ShowReading("AF status", DPC_AUTO_FOCUS_STATUS);
                camera.ShowReading("Distance", DPC_FOCAL_DISTANCE_METER);
                if (!camera.snapshot->focusPosition.empty()) {
                    ImGui::TextUnformatted(camera.snapshot->focusPosition.c_str());
                }
            }
        }
    }

    void SettingsTab(const char* title, const Button* items, size_t count) {
        if (!ImGui::BeginTabItem(title)) {
            return;
        }
        ImGui::TextDisabled("Changes apply to compatible cameras.");
        ImGui::TextDisabled("While focus lock is held many settings are read only.");
        bool shown = false;
        for (size_t i = 0; i < count; ++i) {
            shown |= SettingControl(items[i]);
        }
        if (!shown) {
            ImGui::TextDisabled("No settings available.");
        }
        ImGui::EndTabItem();
    }

    bool BeginSettingsPopup(const char* name, float minWidth) {
        ImGui::SetNextWindowSizeConstraints(ImVec2(minWidth, 0), ImVec2(FLT_MAX, ImGui::GetIO().DisplaySize.y * 0.85f));
        if (!ImGui::BeginPopup(name)) {
            return false;
        }
        for (auto& camera : cameras) {
            std::lock_guard lock(camera.mutex);
            camera.snapshot = camera.connected ? camera.latest : nullptr;
        }
        return true;
    }

    static void PlaceToggleWithOptions(const char* label) {
        const auto& style = ImGui::GetStyle();
        float extra = style.ItemSpacing.x + ImGui::GetFrameHeight() + 2 * style.ItemInnerSpacing.x
                    + 2 * style.FramePadding.x + ImGui::CalcTextSize("...").x;
        SameLineIfFits(label, extra);
    }

    void LiveViewControls() {
        PlaceToggleWithOptions("Live View");
        if (ImGui::Checkbox("Live View", &live)) {
            for (auto& camera : cameras) {
                camera.live = live;
            }
        }
        CenteredSameLine(ImGui::GetStyle().ItemInnerSpacing.x);
        if (ImGui::Button("...##LiveView")) {
            ImGui::OpenPopup("Live View options");
        }
        ImGui::SetItemTooltip("Live View options");
        if (BeginSettingsPopup("Live View options", 300)) {
            SettingControl({"OSD", DPC_OSD_IMAGE_MODE});
            ImGui::Checkbox("Show Focus", &overlay.liveFocusOverlay);
            LiveViewOverlayControls(overlay);
            ImGui::EndPopup();
        }
    }

    void CameraSettingsControls() {
        SameLineIfFits("Camera Settings...");
        if (ImGui::Button("Camera Settings...")) {
            ImGui::OpenPopup("Camera Settings");
        }
        if (BeginSettingsPopup("Camera Settings", 390)) {
            if (ImGui::BeginTabBar("Options")) {
                SettingsTab("Shooting", settings, std::size(settings));
                SettingsTab("Image", imageSettings, std::size(imageSettings));
                ImGui::EndTabBar();
            }
            ImGui::EndPopup();
        }

    }

    void FocusToggle(bool connected) {
        PlaceToggleWithOptions(buttons[Focus].label);
        if (!connected) {
            pressed[Focus] = false;
            pressed[AfOn] = false;
        }
        ImGui::BeginDisabled(!connected);
        ImGui::Checkbox(buttons[Focus].label, &pressed[Focus]);
        ImGui::SetItemTooltip("Hold the shutter halfway down on all connected cameras");
        ImGui::EndDisabled();
        CenteredSameLine(ImGui::GetStyle().ItemInnerSpacing.x);
        if (ImGui::Button("...##Focus")) {
            ImGui::OpenPopup("Focus");
        }
        ImGui::SetItemTooltip("Focus options");
        if (BeginSettingsPopup("Focus", 340)) {
            FocusControls(connected);
            ImGui::EndPopup();
        }
    }

    void UpdateTimer() {
        if (!timer.running) {
            return;
        }
        bool connected = false;
        bool ready = true;
        for (auto& camera : cameras) {
            if (camera.connected) {
                connected = true;
                if (camera.outstanding) {
                    ready = false;
                }
            }
        }
        if (!connected) {
            timer.running = false;
            return;
        }
        if (timer.Tick(Clock::now(), ready)) {
            for (auto& camera : cameras) {
                camera.Send({Capture, true, timerTarget});
                camera.Send({Capture, false});
            }
        }
    }

    static void TimeInput(const char* label, std::chrono::milliseconds& time) {
        int totalSeconds = static_cast<int>(time.count() / 1000);
        int millis = static_cast<int>(time.count() % 1000);
        int hours = totalSeconds / 3600;
        int minutes = totalSeconds / 60 % 60;
        int seconds = totalSeconds % 60;
        ImGui::PushID(label);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(ImGui::GetFontSize() * 5);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
        ImGui::InputInt("hours", &hours, 0, 0);
        ImGui::SameLine();
        ImGui::PushItemWidth(ImGui::GetFontSize() * 2.5f);
        ImGui::InputInt("min", &minutes, 0, 0);
        ImGui::SameLine();
        ImGui::InputInt("sec", &seconds, 0, 0);
        ImGui::PopItemWidth();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3);
        ImGui::InputInt("ms", &millis, 0, 0);
        ImGui::PopID();

        auto total = 3600LL * std::max(hours, 0) + 60 * std::clamp(minutes, 0, 59)
                     + std::clamp(seconds, 0, 59);
        time = std::chrono::seconds(std::min<long long>(total, INT_MAX))
               + std::chrono::milliseconds(std::clamp(millis, 0, 999));
    }

    void TimerControls(bool connected) {
        SameLineIfFits("Intervalometer...");
        if (ImGui::Button("Intervalometer...")) {
            ImGui::OpenPopup("Intervalometer");
        }
        if (ImGui::BeginPopup("Intervalometer")) {
            ImGui::BeginDisabled(timer.running);
            TimeInput("Delay", timer.delay);
            TimeInput("Interval", timer.interval);
            if (ImGui::RadioButton("Count", !timer.byDuration)) {
                timer.byDuration = false;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Duration", timer.byDuration)) {
                timer.byDuration = true;
            }
            if (timer.byDuration) {
                TimeInput("Duration", timer.duration);
            } else {
                ImGui::SetNextItemWidth(150);
                ImGui::InputInt("Shots", &timer.count);
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("Duration starts after the delay. Busy intervals are skipped.");
            ImGui::TextDisabled("Check \"Focus\" to keep focus between shots and avoid refocusing each shot.");
            ImGui::BeginDisabled(!connected || timer.running || !timer.Valid() || pressed[Capture]);
            if (ImGui::Button("Start")) {
                auto stamp = CaptureTimestamp();
                timerTarget = {stamp, directory, timer.FilenameDigits()};
                SDL_PathInfo info{};
                for (int suffix = 2; SDL_GetPathInfo(timerTarget.Folder().c_str(), &info); ++suffix) {
                    timerTarget.stamp = stamp + "_" + std::to_string(suffix);
                }
                auto folder = timerTarget.Folder();
                auto path = folder + "/intervalometer.json";
                auto settings = timer.SettingsJson();
                if (!SDL_CreateDirectory(folder.c_str()) ||
                    !SDL_SaveFile(path.c_str(), settings.data(), settings.size())) {
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Cannot save intervalometer settings",
                                             SDL_GetError(), SDL_GetKeyboardFocus());
                }
                timer.Start(Clock::now());
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(timerTarget.stamp.empty());
            UiOpenCaptureDirectoryButton(timerTarget.Folder());
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }
        if (timer.running) {
            SameLineIfFits("Stop", 220);
            if (ImGui::Button("Stop")) {
                timer.running = false;
            }
            CenteredSameLine();
            auto target = timer.byDuration ? std::min(timer.next, timer.end) : timer.next;
            double remaining = std::chrono::duration<double>(target - Clock::now()).count();
            ImGui::Text("%lld triggered, %s in %.3fs", timer.shots,
                        timer.byDuration && target == timer.end ? "end" : "next", std::max(0.0, remaining));
        }
    }

    void Controls() {
        int count = 0;
        for (auto& camera : cameras) {
            count += camera.connected ? 1 : 0;
        }
        ImGui::PushFont(captureFont);
        float captureHeight = ImGui::GetFrameHeight() + 2;
        float captureWidth = ImGui::CalcTextSize(buttons[Capture].label).x + 20;
        ImGui::PopFont();

        // Reserve the full row height without changing the normal text baseline.
        ImGui::Dummy(ImVec2(0, captureHeight));
        CenteredSameLine(0);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%d %s connected", count, count == 1 ? "camera" : "cameras");
        if (ImGui::GetContentRegionAvail().x > ImGui::GetItemRectSize().x + ImGui::GetStyle().ItemSpacing.x + captureWidth) {
            ImGui::SameLine();
        }
        ImGui::PushFont(captureFont);
        ImGui::BeginDisabled(!count || timer.running);
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(185, 47, 55, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(215, 57, 65, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(144, 30, 38, 255));
        ImGui::Button(buttons[Capture].label, ImVec2(captureWidth, captureHeight));
        bool active = ImGui::IsItemActive();
        ImGui::PopStyleColor(3);
        ImGui::PopFont();
        ImGui::SetItemTooltip("Wait up to 3 seconds for focus, then capture. Hold to keep the shutter pressed.");
        ImGui::EndDisabled();
        // A camera joining during a press should wait for the next shot.
        if (pressed[Capture] != active) {
            pressed[Capture] = active;
            std::string stamp = active ? CaptureTimestamp() : "";
            if (active && stamp == timerTarget.stamp && directory == timerTarget.directory) {
                stamp += "_manual";
            }
            for (auto& camera : cameras) {
                camera.Send({Capture, active, {stamp}});
            }
        }

        FocusToggle(count > 0);
        for (auto& camera : cameras) {
            camera.Send({Focus, pressed[Focus]});
            camera.Send({AfOn, pressed[AfOn]});
        }
        LiveViewControls();
        CameraSettingsControls();
        TimerControls(count > 0);

        // Usually new line
        CaptureControls();
        MArrayEachPtr(devices.devices, it) {
            auto& info = *it.p;
            if (!info.sshRequired && !info.pairingRequired) {
                continue;
            }
            for (auto& camera : cameras) {
                auto& connection = camera.connection;
                if (!camera.device && camera.locator == DeviceLocator(info) && Clock::now() >= connection.retry) {
                    std::string button = "Connect " + String(info.ipAddress);
                    bool clicked = ImGui::Button(button.c_str());
                    bool trySaved = info.sshRequired && !connection.triedSavedLogin;
                    if (!pendingCamera && (clicked || trySaved)) {
                        connection.triedSavedLogin = true;
                        if (connection.promptAfterFailure || !trySaved) {
                            login.Begin(info);
                            login.ClearPassword();
                            login.automatic = false;
                            if (connection.promptAfterFailure) {
                                connection.promptAfterFailure = false;
                                login.error = "Camera control connection failed.";
                            }
                        } else if (login.Begin(info, !clicked)) {
                            camera.Open(info, live, &login);
                            if (camera.device) {
                                continue;
                            }
                        } else if (!clicked) {
                            continue;
                        }
                        pendingCamera = &camera;
                        pendingInfo = &info;
                        ImGui::OpenPopup("Camera access");
                    }
                }
            }
        }
        if (login.saveFailed) {
            ImGui::TextUnformatted("Could not write the camera login file.");
        }
        if (pendingCamera && ImGui::BeginPopupModal("Camera access", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (login.Draw(*pendingInfo)) {
                pendingCamera->Open(*pendingInfo, live, &login);
                if (pendingCamera->device) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
        if (!ImGui::IsPopupOpen("Camera access")) {
            pendingCamera = nullptr;
            pendingInfo = nullptr;
        }
        ImGui::Separator();
    }

    void Frame(bool minimized) override {
        Discover();
        if (minimized) {
            UpdateTimer();
            for (size_t i = 0; i < std::size(buttons); ++i) {
                if (buttons[i].code == DPC_SHUTTER && pressed[i]) {
                    pressed[i] = false;
                    for (auto& camera : cameras) {
                        camera.Send({i, false});
                    }
                }
            }
            return;
        }
        auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("Multicam", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
        Controls();
        UpdateTimer();

        ImVec2 size = ImGui::GetContentRegionAvail();
        int count = static_cast<int>(cameras.size());
        if (!count) {
            ImGui::TextDisabled(backendAvailable ? "Waiting for cameras..." : "No camera backend available");
        } else if (size.x > 0 && size.y > 0) {
            float gap = ImGui::GetStyle().ItemSpacing.y;
            int cols = GridColumns(count, size, ImGui::GetFrameHeight(), gap);
            int rows = (count + cols - 1) / cols;
            ImVec2 step((size.x + gap) / cols, (size.y + gap) / rows);
            ImVec2 start = ImGui::GetCursorScreenPos();
            int i = 0;
            for (auto& camera : cameras) {
                ImVec2 pos(start.x + (i % cols) * step.x, start.y + (i / cols) * step.y);
                camera.Draw(pos, ImVec2(step.x - gap, step.y - gap), overlay);
                ++i;
            }
        }
        ImGui::End();
    }

    void Shutdown() override {
        for (auto& camera : cameras) camera.Stop();
        cameras.clear();
        AwDeviceList_Close(&devices);
    }
};
} // namespace

int main() {
    MulticamUi app;
    return UiRun("AlphaWire Multicam", app);
}
