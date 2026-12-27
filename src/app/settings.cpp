#include "settings.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <string>

namespace moonsr::app {
namespace {

std::wstring SettingsPath() {
    const std::wstring dir = AppDataDirectory();
    return dir.empty() ? std::wstring() : dir + L"\\settings.ini";
}

// The private-profile APIs store text as ANSI unless the file already starts with a UTF-16 BOM.
// Creating the file with a BOM keeps device and adapter names intact.
void EnsureUnicodeFile(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const wchar_t bom = 0xFEFF;
    DWORD written = 0;
    WriteFile(f, &bom, sizeof(bom), &written, nullptr);
    CloseHandle(f);
}

std::wstring ReadString(const std::wstring& path, const wchar_t* section, const wchar_t* key) {
    wchar_t buf[512] = {};
    GetPrivateProfileStringW(section, key, L"", buf, static_cast<DWORD>(std::size(buf)), path.c_str());
    return buf;
}

int ReadInt(const std::wstring& path, const wchar_t* section, const wchar_t* key, int def) {
    return static_cast<int>(GetPrivateProfileIntW(section, key, static_cast<INT>(def), path.c_str()));
}

// GetPrivateProfileIntW parses negative numbers as 0, which breaks window positions left of / above the primary
// monitor. Read the text and parse it with wcstol instead.
int ReadSignedInt(const std::wstring& path, const wchar_t* section, const wchar_t* key, int def, bool strict = false) {
    const std::wstring text = ReadString(path, section, key);
    if (text.empty()) return def;
    wchar_t* end = nullptr;
    const long v = wcstol(text.c_str(), &end, 10);
    if (end == text.c_str() || (strict && *end != L'\0')) return def;
    return static_cast<int>(std::clamp<long>(v, -1000000, 1000000));
}

bool WriteString(const std::wstring& path, const wchar_t* section, const wchar_t* key, const std::wstring& value) {
    return WritePrivateProfileStringW(section, key, value.c_str(), path.c_str()) != FALSE;
}

bool WriteInt(const std::wstring& path, const wchar_t* section, const wchar_t* key, long long value) {
    return WriteString(path, section, key, std::to_wstring(value));
}

ScreenShaderSettings ReadScreenShader(const std::wstring& path, const wchar_t* section) {
    const auto preset = ScreenShaderPresetFromId(ReadSignedInt(path, section, L"Preset", 0, true));
    auto shader = ScreenShaderDefaults(preset);
    shader.pattern = ReadSignedInt(path, section, L"Pattern", shader.pattern, true);
    shader.beam = ReadSignedInt(path, section, L"Beam", shader.beam, true);
    shader.mask = ReadSignedInt(path, section, L"Mask", shader.mask, true);
    shader.brightness = ReadSignedInt(path, section, L"Brightness", shader.brightness, true);
    shader.bgr = ReadSignedInt(path, section, L"BGR", 0, true) == 1;
    shader.manualGrid = {static_cast<uint32_t>(ReadSignedInt(path, section, L"GridWidth", 0, true)),
                         static_cast<uint32_t>(ReadSignedInt(path, section, L"GridHeight", 0, true))};
    shader.curvature = ReadSignedInt(path, section, L"Curvature", shader.curvature, true);
    return shader;
}

bool WriteScreenShader(const std::wstring& path, const wchar_t* section, const ScreenShaderSettings& shader) {
    bool ok = true;
    ok &= WriteInt(path, section, L"Preset", static_cast<uint32_t>(shader.preset));
    ok &= WriteInt(path, section, L"Pattern", shader.pattern);
    ok &= WriteInt(path, section, L"Beam", shader.beam);
    ok &= WriteInt(path, section, L"Curvature", shader.curvature);
    ok &= WriteInt(path, section, L"Mask", shader.mask);
    ok &= WriteInt(path, section, L"Brightness", shader.brightness);
    ok &= WriteInt(path, section, L"BGR", shader.bgr ? 1 : 0);
    ok &= WriteInt(path, section, L"GridWidth", shader.manualGrid.width);
    ok &= WriteInt(path, section, L"GridHeight", shader.manualGrid.height);
    return ok;
}

} // namespace

std::wstring AppDataDirectory() {
    wchar_t base[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    const std::wstring dir = std::wstring(base) + L"\\MoonSR";
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    return dir;
}

std::vector<std::wstring> LoadDismissedNotices() {
    const auto path = SettingsPath();
    std::vector<std::wstring> messages;
    if (path.empty()) return messages;
    const int count = std::clamp(ReadInt(path, L"DismissedNotices", L"Count", 0), 0, 4096);
    for (int i = 0; i < count; ++i) {
        wchar_t text[32768] = {};
        GetPrivateProfileStringW(L"DismissedNotices", std::to_wstring(i).c_str(), L"",
                                text, static_cast<DWORD>(std::size(text)), path.c_str());
        std::wstring decoded;
        const std::wstring encoded(text);
        if (encoded.size() % 4) continue;
        bool valid = true;
        for (size_t j = 0; j < encoded.size(); j += 4) {
            const auto word = encoded.substr(j, 4);
            if (word.find_first_not_of(L"0123456789abcdef") != std::wstring::npos) { valid = false; break; }
            decoded.push_back(static_cast<wchar_t>(wcstoul(word.c_str(), nullptr, 16)));
        }
        if (valid && !decoded.empty()) messages.push_back(std::move(decoded));
    }
    return messages;
}
bool SaveDismissedNotices(const std::vector<std::wstring>& messages) {
    const auto path = SettingsPath();
    if (path.empty()) return false;
    EnsureUnicodeFile(path);
    bool ok = WritePrivateProfileStringW(L"DismissedNotices", nullptr, nullptr, path.c_str()) != FALSE;
    for (size_t i = 0; i < messages.size(); ++i) {
        // Hex preserves quotes, line breaks and Unicode exactly through the INI parser.
        std::wstring encoded;
        for (wchar_t ch : messages[i]) {
            wchar_t word[5] = {};
            swprintf_s(word, L"%04x", static_cast<unsigned>(ch));
            encoded += word;
        }
        ok &= WriteString(path, L"DismissedNotices", std::to_wstring(i).c_str(), encoded);
    }
    ok &= WriteInt(path, L"DismissedNotices", L"Count", messages.size());
    return ok;
}

AppSettings LoadSettings() {
    AppSettings s;
    const std::wstring path = SettingsPath();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return s;

    s.useForeground = ReadInt(path, L"Source", L"UseForeground", 1) != 0;
    s.frameGenModel = ReadSignedInt(path, L"FrameGen", L"Model", 0, true);
    if (s.frameGenModel < 0 || s.frameGenModel > 6) s.frameGenModel = 0;
    s.lsfg2Multiplier = std::clamp(ReadSignedInt(path, L"FrameGen", L"LSFG2Multiplier", 2, true), 2, 4);
    s.monitorDevice = ReadString(path, L"Output", L"MonitorDevice");
    {
        auto read = [&](const wchar_t* section, const wchar_t* prefix) {
            const std::wstring p = prefix;
            GpuPref g;
            g.vendorId = static_cast<unsigned>(ReadInt(path, section, (p + L"VendorId").c_str(), 0));
            g.deviceId = static_cast<unsigned>(ReadInt(path, section, (p + L"DeviceId").c_str(), 0));
            g.name = ReadString(path, section, (p + L"Name").c_str());
            return g;
        };
        s.recordingGpu = read(L"Gpu", L"Recording");
        s.softwareRecording = ReadInt(path, L"Gpu", L"RecordingSoftware", 0) != 0;
        if (ReadInt(path, L"Gpu", L"PerStage", 0) != 0) {
            static const wchar_t* const kPrefix[StageGpuCount] = {L"Neural", L"FrameGen", L"Upscaling", L"Relief",
                                                                  L"AntiAliasing"};
            for (int i = 0; i < StageGpuCount; ++i) s.stageGpu[i] = read(L"Gpu", kPrefix[i]);
        } else {
            // Older file: one processing GPU for everything.
            const GpuPref legacy = read(L"Output", L"Adapter");
            for (GpuPref& g : s.stageGpu) g = legacy;
        }
    }
    s.upscaling = ReadInt(path, L"Scaling", L"Enabled", 1) != 0;
    s.scalerName = ReadString(path, L"Scaling", L"Scaler");
    s.fitMode = std::clamp(ReadInt(path, L"Scaling", L"FitMode", 0), 0, 2);
    s.sharpnessPercent = std::clamp(ReadInt(path, L"Scaling", L"Sharpness", 0), 0, 100);
    s.vsync = ReadInt(path, L"Scaling", L"VSync", 0) != 0;
    s.showCursor = ReadInt(path, L"Scaling", L"ShowCursor", 1) != 0;
    s.losslessEnabled = ReadInt(path, L"App", L"LosslessEnabled", 0) == 1;
    s.confineCursor = ReadInt(path, L"Scaling", L"ConfineCursor", 1) != 0;
    s.closeToTray = ReadInt(path, L"App", L"CloseToTray", 0) != 0;
    s.neuralSetupCollapsed = ReadInt(path, L"Neural", L"SetupCollapsed", 0) != 0;
    s.recordSeconds = std::clamp(ReadInt(path, L"App", L"RecordSeconds", 10), 1, kMaxRecordingSeconds);
    s.recordingFormat = std::clamp(ReadInt(path, L"App", L"RecordingFormat",
        ReadInt(path, L"App", L"RecordVideo", 0) != 0 ? 1 : 0), 0, 2);
    s.visualEffects = ReadInt(path, L"App", L"VisualEffects", 1) != 0;
    s.theme = ReadString(path, L"App", L"Theme");
    if (s.theme.empty()) s.theme = L"dark";
    s.showFrameCounter = ReadInt(path, L"Scaling", L"ShowFrameCounter", 0) != 0;
    s.neuralRendering = ReadInt(path, L"Neural", L"Enabled", 0) != 0;
    s.neuralModelId = ReadString(path, L"Neural", L"ModelId");
    auto& nr = s.neuralSettings;
    // Runtime 2 was the discontinued experimental engine. Migrate it to the built-in shader.
    // Pre-1.4 releases had no selector. Preserve their DLSS preset independently.
    const int runtime = ReadSignedInt(path, L"Neural", L"Runtime", -1, true);
    nr.runtime = runtime == 1 ? NeuralRuntime::Vendor : NeuralRuntime::Shader;
    nr.passes = std::clamp(ReadSignedInt(path, L"Neural", L"Passes", 1), 1, 20);
    nr.resolutionPercent = std::clamp(ReadSignedInt(path, L"Neural", L"Resolution", 100), 25, 100);
    nr.preset = std::clamp(ReadSignedInt(path, L"Neural", L"Preset", 0), 0, 2);
    const int shaderPreset = ReadSignedInt(path, L"Neural", L"ShaderPreset", -1);
    if (shaderPreset == -1 && runtime == 0) {
        nr.shaderPreset = nr.preset; // Older profiles shared one key between the two selectors.
        nr.preset = 0;
    } else {
        nr.shaderPreset = std::clamp(shaderPreset, 0, 2);
    }
    nr.style = std::clamp(ReadSignedInt(path, L"Neural", L"Style", 0), 0, 2);
    nr.intensityPercent = std::clamp(ReadSignedInt(path, L"Neural", L"Intensity", 100), 0, 200);
    nr.structurePercent = std::clamp(ReadSignedInt(path, L"Neural", L"Structure", 80), 0, 200);
    nr.tonePercent = std::clamp(ReadSignedInt(path, L"Neural", L"Tone", 30), 0, 200);
    nr.skinPercent = std::clamp(ReadSignedInt(path, L"Neural", L"Skin", 80), 0, 200);
    nr.detailPercent = std::clamp(ReadSignedInt(path, L"Neural", L"Detail", 100), 0, 400);
    nr.colourPercent = std::clamp(ReadSignedInt(path, L"Neural", L"Colour", 100), 0, 400);
    nr.autoMask = ReadSignedInt(path, L"Neural", L"AutoSkin", 1) != 0;
    nr.superlite = ReadInt(path, L"Neural", L"Superlite", 0) != 0;
    nr.superliteQuality = std::clamp(ReadSignedInt(path, L"Neural", L"SuperliteQuality", 0), 0, 3);
    auto& pic = s.pictureSettings;
    pic.enabled = ReadSignedInt(path, L"Picture", L"Enabled", 0) != 0;
    pic.exposure = std::clamp(ReadSignedInt(path, L"Picture", L"Exposure", 0), -400, 400);
    pic.contrast = std::clamp(ReadSignedInt(path, L"Picture", L"Contrast", 0), -200, 200);
    pic.midtones = std::clamp(ReadSignedInt(path, L"Picture", L"Midtones", 0), -200, 200);
    pic.shadows = std::clamp(ReadSignedInt(path, L"Picture", L"Shadows", 0), -200, 200);
    pic.highlights = std::clamp(ReadSignedInt(path, L"Picture", L"Highlights", 0), -200, 200);
    pic.saturation = std::clamp(ReadSignedInt(path, L"Picture", L"Saturation", 100), 0, 400);
    pic.vibrance = std::clamp(ReadSignedInt(path, L"Picture", L"Vibrance", 0), -100, 200);
    pic.temperature = std::clamp(ReadSignedInt(path, L"Picture", L"Temperature", 0), -200, 200);
    pic.tint = std::clamp(ReadSignedInt(path, L"Picture", L"Tint", 0), -200, 200);
    pic.sharpen = std::clamp(ReadSignedInt(path, L"Picture", L"Sharpen", 0), 0, 400);
    s.alsrHistoryPercent = std::clamp(ReadSignedInt(path, L"Alsr", L"HistoryPercent", 85), 50, 95);
    s.reliefEnabled = ReadSignedInt(path, L"Relief", L"Enabled", 0) != 0;
    s.reliefMode = std::clamp(ReadSignedInt(path, L"Relief", L"Mode", 0), 0, 3);
    s.reliefStrengthPercent = std::clamp(ReadSignedInt(path, L"Relief", L"StrengthPercent", 50), 0, 100);
    s.reliefParallaxHundredths = std::clamp(ReadSignedInt(path, L"Relief", L"ParallaxPx100", 200), 0, 300);
    s.reliefDetailHundredths = std::clamp(ReadSignedInt(path, L"Relief", L"DetailPx100", 200), 75, 400);
    s.reliefSplit = ReadSignedInt(path, L"Relief", L"SplitView", 0) != 0;
    s.aaEnabled = ReadSignedInt(path, L"AntiAliasing", L"Enabled", 0) != 0;
    s.aaMode = std::clamp(ReadSignedInt(path, L"AntiAliasing", L"Mode", 0), 0, 2);
    s.aaQuality = std::clamp(ReadSignedInt(path, L"AntiAliasing", L"Quality", 1), 0, 2);
    s.aaStrengthPercent = std::clamp(ReadSignedInt(path, L"AntiAliasing", L"StrengthPercent", 70), 0, 100);
    s.aaProtectText = ReadSignedInt(path, L"AntiAliasing", L"ProtectText", 1) != 0;
    s.aaProtectHud = ReadSignedInt(path, L"AntiAliasing", L"ProtectHud", 1) != 0;
    const int shaderCount = ReadSignedInt(path, L"Shaders", L"StackCount", -1, true);
    if (shaderCount < 0) {
        s.screenShaders = {ReadScreenShader(path, L"Shaders")};
    } else {
        for (int i = 1; i <= std::min(shaderCount, static_cast<int>(kMaxScreenShaders)); ++i) {
            const auto section = L"Shader " + std::to_wstring(i);
            s.screenShaders.push_back(ReadScreenShader(path, section.c_str()));
        }
    }
    s.screenShaders = NormalizeScreenShaderStack(s.screenShaders);
    s.pipelineOrder = ReadString(path, L"Pipeline", L"Order");
    s.benchGpu.vendorId = static_cast<unsigned>(ReadInt(path, L"Benchmark", L"GpuVendorId", 0));
    s.benchGpu.deviceId = static_cast<unsigned>(ReadInt(path, L"Benchmark", L"GpuDeviceId", 0));
    s.benchGpu.name = ReadString(path, L"Benchmark", L"GpuName");
    s.benchFromWidth = ReadSignedInt(path, L"Benchmark", L"FromWidth", 1280);
    s.benchFromHeight = ReadSignedInt(path, L"Benchmark", L"FromHeight", 720);
    s.benchToWidth = ReadSignedInt(path, L"Benchmark", L"ToWidth", 0);
    s.benchToHeight = ReadSignedInt(path, L"Benchmark", L"ToHeight", 0);
    s.benchTargetFps = ReadSignedInt(path, L"Benchmark", L"TargetFps", 0);
    s.benchFlowPercent = std::clamp(((std::clamp(ReadSignedInt(path, L"Benchmark", L"FlowScalePercent", 50), 25, 100) + 2) / 5) * 5, 25, 100);
    s.benchPasses = std::clamp(ReadSignedInt(path, L"Benchmark", L"NeuralPasses", 3), 1, 20);
    s.benchGroup = ReadString(path, L"Benchmark", L"Group");
    s.hasWindowPos = ReadInt(path, L"Window", L"HasPosition", 0) != 0;
    s.windowX = ReadSignedInt(path, L"Window", L"X", 0);
    s.windowY = ReadSignedInt(path, L"Window", L"Y", 0);
    s.windowWidth = std::clamp(ReadSignedInt(path, L"Window", L"Width", 0), 0, 10000);
    s.windowHeight = std::clamp(ReadSignedInt(path, L"Window", L"Height", 0), 0, 10000);
    // Older files: Multiplier 1 = off, 2..6 = on (no Enabled / Mode / TargetFps keys); they map over unchanged.
    s.frameGenMultiplier = std::clamp(ReadSignedInt(path, L"FrameGen", L"Multiplier", 1), 1, 20);
    s.frameGenLastMultiplier =
        std::clamp(ReadSignedInt(path, L"FrameGen", L"LastMultiplier", s.frameGenMultiplier > 1 ? s.frameGenMultiplier : 2), 2, 20);
    s.frameGenEnabled = ReadSignedInt(path, L"FrameGen", L"Enabled", s.frameGenMultiplier > 1 ? 1 : 0) != 0;
    s.frameGenMode = std::clamp(ReadSignedInt(path, L"FrameGen", L"Mode", 0), 0, 1);
    s.frameGenTargetFps = std::clamp(ReadSignedInt(path, L"FrameGen", L"TargetFps", 120), 30, 1000);
    const int flow = std::clamp(ReadSignedInt(path, L"FrameGen", L"FlowScalePercent", 50), 25, 100);
    s.frameGenFlowPercent = std::clamp(((flow + 2) / 5) * 5, 25, 100);
    s.frameGenHudProtection = ReadSignedInt(path, L"FrameGen", L"HudProtection", 1) != 0;
    s.frameGenHardware = ReadSignedInt(path, L"FrameGen", L"HardwareAcceleration", 0) != 0;
    return s;
}

bool SaveSettings(const AppSettings& s) {
    const std::wstring path = SettingsPath();
    if (path.empty()) return false;
    EnsureUnicodeFile(path);

    bool ok = true;
    ok &= WriteInt(path, L"Source", L"UseForeground", s.useForeground ? 1 : 0);
    ok &= WriteInt(path, L"FrameGen", L"Model", s.frameGenModel);
    ok &= WriteInt(path, L"FrameGen", L"LSFG2Multiplier", s.lsfg2Multiplier);
    ok &= WriteString(path, L"Output", L"MonitorDevice", s.monitorDevice);
    ok &= WriteInt(path, L"Gpu", L"RecordingSoftware", s.softwareRecording ? 1 : 0);
    ok &= WriteInt(path, L"Gpu", L"RecordingVendorId", s.recordingGpu.vendorId);
    ok &= WriteInt(path, L"Gpu", L"RecordingDeviceId", s.recordingGpu.deviceId);
    ok &= WriteString(path, L"Gpu", L"RecordingName", s.recordingGpu.name);
    ok &= WriteInt(path, L"Gpu", L"PerStage", 1);
    {
        static const wchar_t* const kPrefix[StageGpuCount] = {L"Neural", L"FrameGen", L"Upscaling", L"Relief",
                                                              L"AntiAliasing"};
        for (int i = 0; i < StageGpuCount; ++i) {
            const std::wstring p = kPrefix[i];
            ok &= WriteInt(path, L"Gpu", (p + L"VendorId").c_str(), s.stageGpu[i].vendorId);
            ok &= WriteInt(path, L"Gpu", (p + L"DeviceId").c_str(), s.stageGpu[i].deviceId);
            ok &= WriteString(path, L"Gpu", (p + L"Name").c_str(), s.stageGpu[i].name);
        }
    }
    ok &= WriteInt(path, L"Scaling", L"Enabled", s.upscaling ? 1 : 0);
    ok &= WriteString(path, L"Scaling", L"Scaler", s.scalerName);
    ok &= WriteInt(path, L"Scaling", L"FitMode", s.fitMode);
    ok &= WriteInt(path, L"Scaling", L"Sharpness", s.sharpnessPercent);
    ok &= WriteInt(path, L"Scaling", L"VSync", s.vsync ? 1 : 0);
    ok &= WriteInt(path, L"Scaling", L"ShowCursor", s.showCursor ? 1 : 0);
    ok &= WriteInt(path, L"App", L"LosslessEnabled", s.losslessEnabled ? 1 : 0);
    ok &= WriteInt(path, L"Scaling", L"ConfineCursor", s.confineCursor ? 1 : 0);
    ok &= WriteInt(path, L"App", L"CloseToTray", s.closeToTray ? 1 : 0);
    ok &= WriteInt(path, L"Neural", L"SetupCollapsed", s.neuralSetupCollapsed ? 1 : 0);
    ok &= WriteInt(path, L"App", L"RecordSeconds", s.recordSeconds);
    ok &= WriteInt(path, L"App", L"RecordingFormat", s.recordingFormat);
    ok &= WriteInt(path, L"App", L"VisualEffects", s.visualEffects ? 1 : 0);
    ok &= WriteString(path, L"App", L"Theme", s.theme);
    ok &= WriteInt(path, L"Scaling", L"ShowFrameCounter", s.showFrameCounter ? 1 : 0);
    ok &= WriteInt(path, L"FrameGen", L"Enabled", s.frameGenEnabled ? 1 : 0);
    ok &= WriteInt(path, L"FrameGen", L"Mode", s.frameGenMode);
    ok &= WriteInt(path, L"FrameGen", L"Multiplier", s.frameGenMultiplier);
    ok &= WriteInt(path, L"FrameGen", L"TargetFps", s.frameGenTargetFps);
    ok &= WriteInt(path, L"FrameGen", L"LastMultiplier", s.frameGenLastMultiplier);
    ok &= WriteInt(path, L"FrameGen", L"FlowScalePercent", s.frameGenFlowPercent);
    ok &= WriteInt(path, L"FrameGen", L"HudProtection", s.frameGenHudProtection ? 1 : 0);
    ok &= WriteInt(path, L"FrameGen", L"HardwareAcceleration", s.frameGenHardware ? 1 : 0);
    ok &= WriteInt(path, L"Neural", L"Enabled", s.neuralRendering ? 1 : 0);
    ok &= WriteString(path, L"Neural", L"ModelId", s.neuralModelId);
    const auto& nr = s.neuralSettings;
    ok &= WriteInt(path, L"Neural", L"Runtime", static_cast<int>(nr.runtime));
    ok &= WriteInt(path, L"Neural", L"ShaderPreset", nr.shaderPreset);
    ok &= WriteInt(path, L"Neural", L"Passes", nr.passes);
    ok &= WriteInt(path, L"Neural", L"Resolution", nr.resolutionPercent);
    ok &= WriteInt(path, L"Neural", L"Preset", nr.preset);
    ok &= WriteInt(path, L"Neural", L"Style", nr.style);
    ok &= WriteInt(path, L"Neural", L"Intensity", nr.intensityPercent);
    ok &= WriteInt(path, L"Neural", L"Structure", nr.structurePercent);
    ok &= WriteInt(path, L"Neural", L"Tone", nr.tonePercent);
    ok &= WriteInt(path, L"Neural", L"Skin", nr.skinPercent);
    ok &= WriteInt(path, L"Neural", L"Detail", nr.detailPercent);
    ok &= WriteInt(path, L"Neural", L"Colour", nr.colourPercent);
    ok &= WriteInt(path, L"Neural", L"AutoSkin", nr.autoMask ? 1 : 0);
    ok &= WriteInt(path, L"Neural", L"Superlite", nr.superlite ? 1 : 0);
    ok &= WriteInt(path, L"Neural", L"SuperliteQuality", nr.superliteQuality);
    const auto& pic = s.pictureSettings;
    ok &= WriteInt(path, L"Picture", L"Enabled", pic.enabled ? 1 : 0);
    ok &= WriteInt(path, L"Picture", L"Exposure", pic.exposure);
    ok &= WriteInt(path, L"Picture", L"Contrast", pic.contrast);
    ok &= WriteInt(path, L"Picture", L"Midtones", pic.midtones);
    ok &= WriteInt(path, L"Picture", L"Shadows", pic.shadows);
    ok &= WriteInt(path, L"Picture", L"Highlights", pic.highlights);
    ok &= WriteInt(path, L"Picture", L"Saturation", pic.saturation);
    ok &= WriteInt(path, L"Picture", L"Vibrance", pic.vibrance);
    ok &= WriteInt(path, L"Picture", L"Temperature", pic.temperature);
    ok &= WriteInt(path, L"Picture", L"Tint", pic.tint);
    ok &= WriteInt(path, L"Picture", L"Sharpen", pic.sharpen);
    ok &= WriteInt(path, L"Alsr", L"HistoryPercent", s.alsrHistoryPercent);
    ok &= WriteInt(path, L"Relief", L"Enabled", s.reliefEnabled ? 1 : 0);
    ok &= WriteInt(path, L"Relief", L"Mode", s.reliefMode);
    ok &= WriteInt(path, L"Relief", L"StrengthPercent", s.reliefStrengthPercent);
    ok &= WriteInt(path, L"Relief", L"ParallaxPx100", s.reliefParallaxHundredths);
    ok &= WriteInt(path, L"Relief", L"DetailPx100", s.reliefDetailHundredths);
    ok &= WriteInt(path, L"Relief", L"SplitView", s.reliefSplit ? 1 : 0);
    ok &= WriteInt(path, L"AntiAliasing", L"Enabled", s.aaEnabled ? 1 : 0);
    ok &= WriteInt(path, L"AntiAliasing", L"Mode", s.aaMode);
    ok &= WriteInt(path, L"AntiAliasing", L"Quality", s.aaQuality);
    ok &= WriteInt(path, L"AntiAliasing", L"StrengthPercent", s.aaStrengthPercent);
    ok &= WriteInt(path, L"AntiAliasing", L"ProtectText", s.aaProtectText ? 1 : 0);
    ok &= WriteInt(path, L"AntiAliasing", L"ProtectHud", s.aaProtectHud ? 1 : 0);
    const auto stack = NormalizeScreenShaderStack(s.screenShaders);
    bool shadersSaved = true;
    for (size_t i = 0; i < stack.size(); ++i) {
        const auto section = L"Shader " + std::to_wstring(i + 1);
        shadersSaved &= WriteScreenShader(path, section.c_str(), stack[i]);
    }
    ok &= shadersSaved && WriteInt(path, L"Shaders", L"StackCount", stack.size());
    ok &= WriteString(path, L"Pipeline", L"Order", s.pipelineOrder);
    ok &= WriteInt(path, L"Benchmark", L"GpuVendorId", s.benchGpu.vendorId);
    ok &= WriteInt(path, L"Benchmark", L"GpuDeviceId", s.benchGpu.deviceId);
    ok &= WriteString(path, L"Benchmark", L"GpuName", s.benchGpu.name);
    ok &= WriteInt(path, L"Benchmark", L"FromWidth", s.benchFromWidth);
    ok &= WriteInt(path, L"Benchmark", L"FromHeight", s.benchFromHeight);
    ok &= WriteInt(path, L"Benchmark", L"ToWidth", s.benchToWidth);
    ok &= WriteInt(path, L"Benchmark", L"ToHeight", s.benchToHeight);
    ok &= WriteInt(path, L"Benchmark", L"TargetFps", s.benchTargetFps);
    ok &= WriteInt(path, L"Benchmark", L"FlowScalePercent", s.benchFlowPercent);
    ok &= WriteInt(path, L"Benchmark", L"NeuralPasses", s.benchPasses);
    ok &= WriteString(path, L"Benchmark", L"Group", s.benchGroup);
    ok &= WriteInt(path, L"Window", L"HasPosition", s.hasWindowPos ? 1 : 0);
    ok &= WriteInt(path, L"Window", L"X", s.windowX);
    ok &= WriteInt(path, L"Window", L"Y", s.windowY);
    ok &= WriteInt(path, L"Window", L"Width", s.windowWidth);
    ok &= WriteInt(path, L"Window", L"Height", s.windowHeight);
    return ok;
}

} // namespace moonsr::app
