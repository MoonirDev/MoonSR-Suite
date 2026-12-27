#include "app/settings.h"

#include <cstdio>
#include <filesystem>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
    using namespace moonsr;
    using namespace moonsr::app;
    const bool verify = argc == 3 && std::wstring_view(argv[2]) == L"--verify";
    if (argc != 2 && !verify) {
        std::fprintf(stderr, "Pass a new scratch directory, or an existing scratch directory with --verify.\n");
        return 2;
    }
    const auto scratch = std::filesystem::absolute(argv[1]);
    if ((!verify && !std::filesystem::create_directories(scratch)) ||
        !SetEnvironmentVariableW(L"LOCALAPPDATA", scratch.c_str()))
        return 2;

    auto expected = ScreenShaderDefaults(ScreenShaderPreset::PocketLcd);
    expected.pattern = 81;
    expected.beam = 20;
    expected.mask = 39;
    expected.brightness = 114;
    expected.bgr = true;
    expected.manualGrid = {240, 160};
    expected.curvature = 67;
    auto vignette = ScreenShaderDefaults(ScreenShaderPreset::Vignette);
    vignette.pattern = 73;
    const ScreenShaderStack stack{vignette, expected};
    if (verify) {
        const auto saved = LoadSettings();
        if (!saved.losslessEnabled) return 1;
        if (saved.frameGenModel != 4 || saved.lsfg2Multiplier != 3 || saved.scalerName != L"LS • LS1 Balanced" ||
            saved.pipelineOrder != L"aa,upscaling,framegen,neural,relief" ||
            saved.stageGpu[StageGpuFrameGen].name != L"Interpolation GPU") return 1;
        if (saved.recordingGpu.vendorId != 0x10de || saved.recordingGpu.deviceId != 0x2507 ||
            saved.recordingGpu.name != L"Recording test GPU" || saved.softwareRecording) return 1;
        if (LoadSettings().screenShaders != stack || LoadSettings().reliefMode != 3) return 1;
        std::puts("A new process read the saved shader stack in order.");
        return 0;
    }

    if (!LoadSettings().screenShaders.empty()) return 1;
    const auto path = AppDataDirectory() + L"\\settings.ini";
    if (!WritePrivateProfileStringW(L"FrameGeneration", L"Enabled", L"1", path.c_str()) ||
        !LoadSettings().screenShaders.empty()) return 1;

    // Profiles without a runtime key used Preset for DLSS. Early MoonNR previews
    // used the same key for shader quality only when Runtime was explicitly zero.
    if (!WritePrivateProfileStringW(L"Neural", L"Preset", L"2", path.c_str())) return 1;
    auto nr = LoadSettings().neuralSettings;
    if (nr.runtime != NeuralRuntime::Shader || nr.preset != 2 || nr.shaderPreset != 0) return 1;
    if (!WritePrivateProfileStringW(L"Neural", L"Runtime", L"0", path.c_str())) return 1;
    nr = LoadSettings().neuralSettings;
    if (nr.preset != 0 || nr.shaderPreset != 2) return 1;
    if (!WritePrivateProfileStringW(L"Neural", L"Runtime", L"1", path.c_str()) ||
        !WritePrivateProfileStringW(L"Neural", L"ShaderPreset", L"1", path.c_str())) return 1;
    nr = LoadSettings().neuralSettings;
    if (nr.runtime != NeuralRuntime::Vendor || nr.preset != 2 || nr.shaderPreset != 1) return 1;

    if (!WritePrivateProfileStringW(L"Shaders", L"Preset", L"71", path.c_str()) ||
        !LoadSettings().screenShaders.empty() ||
        !WritePrivateProfileStringW(L"Shaders", L"Preset", L"1x", path.c_str()) ||
        !LoadSettings().screenShaders.empty()) return 1;
    if (!WritePrivateProfileStringW(L"Shaders", L"Preset", L"2", path.c_str()) ||
        !WritePrivateProfileStringW(L"Shaders", L"Pattern", L"104", path.c_str()) ||
        !WritePrivateProfileStringW(L"Shaders", L"GridWidth", L"-200", path.c_str())) return 1;
    auto migrated = ScreenShaderDefaults(ScreenShaderPreset::CrtTv);
    migrated.pattern = 100;
    if (LoadSettings().screenShaders != ScreenShaderStack{migrated}) return 1;
    if (!WritePrivateProfileStringW(L"Shaders", L"Curvature", L"115", path.c_str())) return 1;
    migrated.curvature = 100;
    if (LoadSettings().screenShaders != ScreenShaderStack{migrated}) return 1;

    auto settings = LoadSettings();
    if (settings.frameGenModel != 0 || settings.lsfg2Multiplier != 2) return 1;
    if (settings.losslessEnabled) return 1;
    settings.losslessEnabled = true;
    settings.frameGenModel = 4;
    settings.lsfg2Multiplier = 3;
    settings.scalerName = L"LS • LS1 Balanced";
    settings.pipelineOrder = L"aa,upscaling,framegen,neural,relief";
    settings.stageGpu[StageGpuFrameGen] = {0x10de, 0x2507, L"Interpolation GPU"};
    settings.softwareRecording = true;
    if (!SaveSettings(settings) || !LoadSettings().softwareRecording) return 1;
    settings.softwareRecording = false;
    settings.recordingGpu = {0x10de, 0x2507, L"Recording test GPU"};
    settings.screenShaders = {vignette, expected, vignette, {}};
    if (!SaveSettings(settings) || LoadSettings().screenShaders != stack) return 1;
    settings.screenShaders.clear();
    if (!SaveSettings(settings) || !LoadSettings().screenShaders.empty()) return 1;
    settings.screenShaders = stack;
    for (int mode = 0; mode <= 3; ++mode) {
        settings.reliefMode = mode;
        if (!SaveSettings(settings) || LoadSettings().reliefMode != mode) return 1;
    }
    std::puts("Shader stack order, per-effect settings, empty stack, and legacy migration passed.");
    return 0;
}
