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
#include "ui-ip-login.h"
#include "ui-live-view.h"
#include "ui-multicam-capture.h"

#include "aw/aw-control.h"
#include "aw/aw-device-list.h"

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <list>
#include <set>
#include <map>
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

constexpr size_t shutterIndex = 0;
constexpr Button buttons[] = {
    {"Shutter", DPC_SHUTTER},
    {"Half-Press", DPC_SHUTTER_HALF_PRESS},
    {"AF-On", DPC_AUTO_FOCUS_HOLD},
};

struct Command {
    size_t button;
    bool down;
    std::string stamp{};
};

std::string String(MStr value) {
    return value.size ? std::string(value.str, value.size) : "";
}

std::string DeviceLocator(const AwDeviceInfo& info) {
    return std::to_string(info.backendType) + "/" + String(info.locator);
}

bool LostConnection(AwResult result) {
    return result.code == AW_RESULT_CONNECTION_CLOSED || result.code == AW_RESULT_TRANSPORT_ERROR ||
           result.code == AW_RESULT_TIMEOUT;
}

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
    std::atomic<bool> finished{false};
    std::atomic<const char*> status{"Connecting..."};
    std::atomic<const char*> controlError{nullptr};
    MMemIO pending{}, display{};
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
        bool held[std::size(buttons)]{};
        bool releasePending[std::size(buttons)]{};
        MMemIO image{};
        auto refresh = Clock::now();
        auto frame = Clock::now();
        std::vector<Command> work;
        while (true) {
            {
                std::unique_lock lock(mutex);
                wake.wait_until(lock, std::min(frame, refresh), [&]{ return stopping || !commands.empty(); });
                if (stopping) {
                    break;
                }
                work.swap(commands);
            }
            for (const auto& cmd : work) {
                releasePending[cmd.button] = false;
                if (held[cmd.button] == cmd.down) {
                    continue;
                }
                int pendingFiles = 0;
                if (!cmd.stamp.empty() && AwControl_RefreshProperties(&aw, TRUE).code == AW_RESULT_OK) {
                    pendingFiles = AwControl_GetPendingFiles(&aw);
                }
                auto r = AwControl_SetControlToggle(&aw, buttons[cmd.button].code, cmd.down);
                if (r.code == AW_RESULT_OK) {
                    held[cmd.button] = cmd.down;
                    if (!cmd.stamp.empty()) {
                        captures.StartBatch(cmd.stamp, pendingFiles);
                    }
                    if (buttons[cmd.button].code == DPC_SHUTTER && !cmd.down) {
                        refresh = Clock::now();
                    }
                    controlError = nullptr;
                } else {
                    releasePending[cmd.button] = !cmd.down;
                    controlError = buttons[cmd.button].label;
                }
            }
            work.clear();

            auto now = Clock::now();
            if (now >= refresh) {
                // A busy camera can reject a button release. Avoid leaving it held.
                for (size_t i = 0; i < std::size(buttons); ++i) {
                    if (releasePending[i] && AwControl_SetControlToggle(&aw, buttons[i].code, false).code == AW_RESULT_OK) {
                        held[i] = releasePending[i] = false;
                        controlError = nullptr;
                    }
                }
                AwPtpEventArray events{};
                AwControl_ReadEvents(&aw, -1, &allocator, &events);
                MArrayFree(&allocator, events);
                auto result = AwControl_RefreshProperties(&aw, TRUE);
                if (LostConnection(result)) {
                    break;
                }
                refresh = now + 1s;
                // Avoid delaying a shutter release behind a large RAW transfer.
                if (result.code == AW_RESULT_OK && !held[shutterIndex]) {
                    auto transfer = captures.Download(aw, AwControl_GetPendingFiles(&aw));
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
                auto r = AwControl_GetLiveViewImage(&aw, &image, nullptr);
                if (LostConnection(r)) {
                    break;
                }
                if (r.code == AW_RESULT_OK && image.size) {
                    std::lock_guard lock(mutex);
                    std::swap(image, pending);
                    status = nullptr;
                } else {
                    status = "Live view unavailable";
                    frame = now + 1s;
                }
            }
        }
        for (size_t i = 0; i < std::size(buttons); ++i) {
            if (held[i]) {
                AwControl_SetControlToggle(&aw, buttons[i].code, false);
            }
        }
        MMemFree(&image);
    }

    void Draw(ImVec2 pos, ImVec2 size) {
        {
            std::lock_guard lock(mutex);
            if (pending.size) {
                std::swap(display, pending);
            }
        }
        if (display.size) {
            if (!UiPtpLoadTextureFromMemory(&display, &texture, &width, &height)) {
                UiPtpTextureRelease(&texture);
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
            draw->AddImage(texture, start, ImVec2(start.x + width * scale, start.y + height * scale));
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
    std::string directory = "captures";
    char directoryEdit[4096] = "captures";
    bool automatic = true;
    Clock::time_point nextScan{};
    bool backendAvailable = false;
    bool live = true;
    bool pressed[std::size(buttons)]{};

    void Init(MAllocator* allocator, MAllocator*) override {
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

    static void SameLineIfFits(const char* label, float extra = 40) {
        float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetItemRectMax().x + ImGui::CalcTextSize(label).x + extra < right) {
            ImGui::SameLine();
        }
    }

    void CaptureControls() {
        bool changed = ImGui::Checkbox("Auto download", &automatic);
        bool manual = false;
        if (!automatic) {
            ImGui::SameLine();
            manual = ImGui::Button("Download pending");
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
                directory = selectedFolder;
                selectedFolder.clear();
                std::snprintf(directoryEdit, sizeof(directoryEdit), "%s", directory.c_str());
                changed = true;
            }
        }
        SameLineIfFits("Capture directory", 260);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Capture directory");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(80.f, ImGui::GetContentRegionAvail().x - 140));
        bool apply = ImGui::InputText("##Directory", directoryEdit, sizeof(directoryEdit),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        ImGui::BeginDisabled(!directoryEdit[0] || directory == directoryEdit);
        if ((ImGui::Button("Apply") || apply) && directoryEdit[0]) {
            directory = directoryEdit;
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            SDL_ShowOpenFolderDialog(FolderSelected, nullptr, SDL_GetKeyboardFocus(), directory.c_str(), false);
        }

        if (changed || manual) {
            for (auto& camera : cameras) {
                auto& state = camera.captures;
                std::lock_guard lock(state.mutex);
                state.directory = directory;
                state.automatic = automatic;
                if (automatic || manual) state.manual = manual;
            }
        }
    }

    void Controls() {
        int count = 0;
        for (auto& camera : cameras) {
            count += camera.connected ? 1 : 0;
        }
        ImGui::Text("All cameras  (%d connected)", count);
        ImGui::BeginDisabled(count == 0);
        for (size_t i = 0; i < std::size(buttons); ++i) {
            SameLineIfFits(buttons[i].label);
            if (buttons[i].code == DPC_SHUTTER) {
                ImGui::Button(buttons[i].label);
                ImGui::SetItemTooltip("Hold to press the shutter on all connected cameras");
                // A camera joining during a press should wait for the next shot.
                bool active = ImGui::IsItemActive();
                if (pressed[i] == active) {
                    continue;
                }
                pressed[i] = active;
            } else {
                if (!count) pressed[i] = false;
                ImGui::Checkbox(buttons[i].label, &pressed[i]);
            }
            std::string stamp;
            if (buttons[i].code == DPC_SHUTTER && pressed[i]) {
                stamp = CaptureTimestamp();
            }
            for (auto& camera : cameras) {
                camera.Send({i, pressed[i], stamp});
            }
        }
        ImGui::EndDisabled();
        SameLineIfFits("Live view");
        if (ImGui::Checkbox("Live view", &live)) {
            for (auto& camera : cameras) {
                camera.live = live;
            }
        }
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
                camera.Draw(pos, ImVec2(step.x - gap, step.y - gap));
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
