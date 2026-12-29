#pragma once

#include "aw/platform/ip/aw-backend-ip.h"
#include "imgui/imgui.h"
#include "ui-credentials.h"
#include <cstring>
#include <chrono>
#include <future>
#include <string>
#include <sstream>

struct IpLogin {
    char username[128]{};
    char password[256]{};
    std::string address;
    std::string key;
    bool remember = false;
    bool automatic = false;
    bool saveFailed = false;
    bool showPassword = false;
    bool focusUsername = false;
    std::string trusted;
    std::string offered;
    std::future<AwSshFingerprint> probe;
    std::string error;

    void ClearPassword() {
        showPassword = false;
        volatile char* bytes = password;
        for (size_t i = 0; i < sizeof(password); ++i) {
            bytes[i] = 0;
        }
    }

    static AwSshFingerprint Fetch(std::string host) {
        AwSshFingerprint pin{};
        AwIp_GetSshFingerprint(MStrViewFromCStr(host.c_str()), 22, &pin);
        return pin;
    }

    void StartProbe() {
        trusted.clear();
        offered.clear();
        probe = std::async(std::launch::async, Fetch, address);
    }

    static std::string CameraKey(const AwDeviceInfo& info) {
        if (!MStrIsEmpty(info.serial)) {
            return "serial/" + std::string(info.serial.str, info.serial.size);
        }
        if (!MStrIsEmpty(info.macAddress)) {
            return "mac/" + std::string(info.macAddress.str, info.macAddress.size);
        }
        return {};
    }

    bool Restore(const AwDeviceInfo& info) {
        key = CameraKey(info);
        if (key.empty()) {
            return false;
        }
        std::istringstream record(LoadCameraLogin(key));
        std::string fingerprint, user, pass;
        if (!std::getline(record, fingerprint) || !std::getline(record, user) || !std::getline(record, pass) ||
            fingerprint.size() != sizeof(AwSshFingerprint::value) - 1 || fingerprint.compare(0, 7, "SHA256:") != 0 ||
            user.empty() || user.size() >= sizeof(username) || pass.empty() || pass.size() >= sizeof(password) ||
            fingerprint.find('\0') != std::string::npos || user.find('\0') != std::string::npos ||
            pass.find('\0') != std::string::npos) {
            return false;
        }
        trusted = offered = fingerprint;
        std::strcpy(username, user.c_str());
        std::strcpy(password, pass.c_str());
        remember = true;
        automatic = true;
        return true;
    }

    bool Begin(const AwDeviceInfo& info, bool savedOnly = false) {
        key.clear();
        username[0] = 0;
        remember = automatic = focusUsername = false;
        ClearPassword();
        // Discard a cancelled dialog's pending result before changing cameras.
        probe = {};
        error.clear();
        trusted.clear();
        offered.clear();
        if (!info.sshRequired || !AwHasFeature(AW_FEATURE_SSH)) {
            return false;
        }
        if (MStrIsEmpty(info.ipAddress)) {
            error = "Missing camera address.";
            return false;
        }
        address.assign(info.ipAddress.str, info.ipAddress.size);
        // Validate the address supplied by discovery.
        if (address.find_first_not_of(
                "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-_") != std::string::npos) {
            error = "Invalid camera address.";
            return false;
        }
        if (Restore(info)) {
            return true;
        }
        if (!savedOnly) {
            StartProbe();
        }
        return false;
    }

    bool DrawVerification() {
        if (probe.valid()) {
            if (probe.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                ImGui::TextUnformatted("Reading camera fingerprint...");
                return false;
            }
            offered = probe.get().value;
            if (offered.empty()) {
                error = "Could not read the camera fingerprint. Check the connection and try again.";
            }
        }
        if (offered.empty()) {
            return false;
        }
        if (offered == trusted) {
            return true;
        }
        ImGui::Text("Fingerprint  %s", offered.c_str());
        ImGui::TextUnformatted("Compare this fingerprint with the camera's Access Authentication screen.\n"
                               "Cancel if they do not match.");
        if (ImGui::Button("Confirm fingerprint")) {
            trusted = offered;
            focusUsername = true;
            error.clear();
        }
        ImGui::SameLine();
        return false;
    }

    bool Draw(const AwDeviceInfo& info) {
        ImGui::Text("Camera %.*s", info.ipAddress.size, info.ipAddress.str);
        bool ready = true;
        bool submit = false;
        if (info.sshRequired) {
            if (!AwHasFeature(AW_FEATURE_SSH)) {
                ImGui::TextUnformatted("This camera requires SSH.\n"
                                       "Use an AlphaWire build with SSH support to connect.");
                if (ImGui::Button("Close")) {
                    ImGui::CloseCurrentPopup();
                }
                return false;
            }
            ready = DrawVerification();
            if (ready) {
                if (focusUsername) {
                    ImGui::SetKeyboardFocusHere();
                    focusUsername = false;
                }
                if (ImGui::InputText("Username", username, sizeof(username), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    ImGui::SetKeyboardFocusHere();
                }
                ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue;
                if (!showPassword) {
                    flags |= ImGuiInputTextFlags_Password;
                }
                submit = ImGui::InputText("Password", password, sizeof(password), flags);
                ImGui::Checkbox("Show password", &showPassword);
                if (!key.empty()) {
                    ImGui::Checkbox("Save fingerprint, username and password", &remember);
                } else {
                    ImGui::TextUnformatted("Cannot save login without a serial number or MAC address.");
                }
            }
        } else {
            ImGui::TextUnformatted("For first pairing, open the camera's pairing menu now.\n"
                                   "After connecting, approve AlphaWire on the camera.");
        }
        if (!error.empty()) {
            ImGui::TextUnformatted(error.c_str());
        }
        bool connect = false;
        if (ready) {
            bool canConnect = !info.sshRequired || (username[0] && password[0]);
            ImGui::BeginDisabled(!canConnect);
            connect = (ImGui::Button("Connect") || submit) && canConnect;
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (ImGui::Button("Cancel")) {
            ClearPassword();
            error.clear();
            ImGui::CloseCurrentPopup();
        }
        return connect;
    }

    AwResult Open(AwDeviceList& list, AwDeviceInfo& info, AwDevice** device) {
        AwIpParams settings{username, password, trusted.c_str(), 0, nullptr, nullptr};
        AwResult result = AwIp_OpenDevice(&list, &info, info.sshRequired ? &settings : nullptr, device);
        if (result.code == AW_RESULT_OK && remember && !automatic) {
            saveFailed = !SaveCameraLogin(key, trusted + "\n" + username + "\n" + password);
        }
        ClearPassword();
        automatic = false;
        switch (result.code) {
            case AW_RESULT_OK:
                error.clear();
                break;
            case AW_RESULT_NOT_SUPPORTED:
                error = "This build has no SSH support.";
                break;
            case AW_RESULT_SSH_CONNECT_FAILED:
                error = "SSH connection failed.";
                break;
            case AW_RESULT_SSH_HOST_KEY_FAILED:
                error = "Host key mismatch. No credentials were sent.";
                StartProbe();
                break;
            case AW_RESULT_SSH_LOGIN_FAILED:
                error = "Camera login failed.";
                break;
            case AW_RESULT_SSH_FORWARD_FAILED:
                error = "Camera refused SSH forwarding.";
                break;
            default:
                error = "Camera connection failed.";
                break;
        }
        return result;
    }
};
