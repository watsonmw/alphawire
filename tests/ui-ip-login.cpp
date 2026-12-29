// Headless ImGui test for the shared SSH login dialog.
#include "ui/ui-ip-login.h"
#include "imgui/imgui_internal.h"
#include <cassert>
#include <cstdlib>
#include <cstring>

static const std::string original = "SHA256:" + std::string(43, 'A');
static const std::string replacement = "SHA256:" + std::string(42, 'B') + "E";
static std::string current = original;

b32 AwHasFeature(u32 flags) {
    return flags == AW_FEATURE_SSH;
}

AwResult AwIp_GetSshFingerprint(MStrView, u16 port, AwSshFingerprint* pin) {
    assert(port == 22);
    std::memcpy(pin->value, current.c_str(), sizeof(pin->value));
    return {AW_RESULT_OK};
}

static std::string savedKey, savedValue;
static bool rejectLogin = false;

std::string LoadCameraLogin(const std::string& key) {
    return key == savedKey ? savedValue : "";
}

bool SaveCameraLogin(const std::string& key, const std::string& value) {
    savedKey = key;
    savedValue = value;
    return true;
}

AwResult AwIp_OpenDevice(AwDeviceList*, AwDeviceInfo*, const AwIpParams* ssh, AwDevice**) {
    assert(ssh->sshFingerprint && ssh->sshFingerprint == original);
    assert(std::strcmp(ssh->sshUsername, "operator") == 0);
    assert(std::strcmp(ssh->sshPassword, "dummy") == 0);
    if (current != original) {
        return {AW_RESULT_SSH_HOST_KEY_FAILED};
    }
    return {rejectLogin ? AW_RESULT_SSH_LOGIN_FAILED : AW_RESULT_OK};
}

static std::string Render(IpLogin& login, const AwDeviceInfo& info, const char* activate = nullptr,
                          bool expectConnect = false) {
    if (login.probe.valid()) {
        login.probe.wait();
    }
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(760, 400));
    ImGui::Begin("Camera access");
    ImGui::LogToBuffer();
    bool connect = login.Draw(info);
    assert(connect == expectConnect);
    if (activate) {
        ImGui::ActivateItemByID(ImGui::GetID(activate));
    }
    std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::EndFrame();
    return text;
}

static void ConfirmFingerprint(IpLogin& login, const AwDeviceInfo& info) {
    auto text = Render(login, info, "Confirm fingerprint");
    assert(text.find(current) != std::string::npos && text.find("Password") == std::string::npos);
    Render(login, info); // Process the queued button press.
    Render(login, info); // Draw the fields and request focus.
    Render(login, info); // Apply keyboard focus.
}

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1024, 768);
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    unsigned char* pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);

    AwDeviceInfo info{};
    info.ipAddress = MStrMakeStaticCStr("192.0.2.1");
    info.sshRequired = TRUE;
    IpLogin login;
    login.Begin(info);
    ConfirmFingerprint(login, info);

    io.AddInputCharactersUTF8("operator");
    Render(login, info);
    assert(std::strcmp(login.username, "operator") == 0);
    io.AddKeyEvent(ImGuiKey_Enter, true);
    Render(login, info);
    io.AddKeyEvent(ImGuiKey_Enter, false);
    Render(login, info);
    io.AddInputCharactersUTF8("dummy");
    auto text = Render(login, info);
    assert(std::strcmp(login.password, "dummy") == 0 && text.find("dummy") == std::string::npos);
    io.AddKeyEvent(ImGuiKey_Enter, true);
    Render(login, info, nullptr, true);
    io.AddKeyEvent(ImGuiKey_Enter, false);

    // A key change between confirmation and authentication requires a fresh check.
    current = replacement;
    AwDeviceList list{};
    AwDevice* device = nullptr;
    login.Open(list, info, &device);
    assert(!login.password[0]);
    ConfirmFingerprint(login, info);
    std::strcpy(login.password, "dummy");
    Render(login, info, "Show password");
    Render(login, info);
    text = Render(login, info, "Show password");
    assert(text.find("dummy") != std::string::npos);
    Render(login, info);
    text = Render(login, info);
    assert(text.find("dummy") == std::string::npos && std::strcmp(login.password, "dummy") == 0);

    // Even an unchanged key needs confirmation when reopening the dialog.
    login.Begin(info);
    text = Render(login, info);
    assert(!login.password[0] && !login.showPassword);
    assert(text.find(replacement) != std::string::npos && text.find("Password") == std::string::npos);
    info.macAddress = MStrMakeStaticCStr("001122334455");
    current = original;
    assert(!login.Begin(info));
    ConfirmFingerprint(login, info);
    std::strcpy(login.username, "operator");
    std::strcpy(login.password, "dummy");
    login.remember = true;
    rejectLogin = true;
    login.Open(list, info, &device);
    assert(savedValue.empty());
    rejectLogin = false;
    std::strcpy(login.password, "dummy");
    ImGui::NewFrame();
    ImGui::OpenPopup("Login");
    assert(ImGui::BeginPopupModal("Login"));
    login.Open(list, info, &device);
    ImGui::EndPopup();
    ImGui::EndFrame();
    assert(!savedValue.empty());
    info.ipAddress = MStrMakeStaticCStr("192.0.2.2");
    assert(login.Begin(info));
    assert(login.Open(list, info, &device).code == AW_RESULT_OK);
    info.serial = MStrMakeStaticCStr("serial1");
    assert(!login.Begin(info, true));
    assert(!login.password[0]);
    info.serial = {};
    rejectLogin = true;
    assert(login.Begin(info));
    login.Open(list, info, &device);
    assert(!login.password[0] && Render(login, info).find("Camera login failed") != std::string::npos);
    current = replacement;
    assert(login.Begin(info));
    login.Open(list, info, &device);
    assert(!login.password[0]);
    ConfirmFingerprint(login, info);
    ImGui::DestroyContext();
}
