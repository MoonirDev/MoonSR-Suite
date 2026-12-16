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
        const auto settings = LoadSettings();
        const auto& nr = settings.neuralSettings;
        if (settings.screenShaders != stack || settings.reliefMode != 3 || nr.enhanceFaces || !nr.autoMask ||
            nr.moonModel != 2 || !nr.neuralTextureUpscaling) return 1;
        std::puts("A new process read the shader stack and MoonNR settings.");
        return 0;
    }

    const auto fresh = LoadSettings();
    if (!fresh.screenShaders.empty() || fresh.neuralSettings.moonModel != 1 ||
        fresh.neuralSettings.neuralTextureUpscaling) return 1;
    const auto path = AppDataDirectory() + L"\\settings.ini";
    if (!WritePrivateProfileStringW(L"FrameGeneration", L"Enabled", L"1", path.c_str()) ||
        !LoadSettings().screenShaders.empty()) return 1;

    // Profiles without a runtime key used Preset for DLSS. Early MoonNR previews
    // used the same key for shader quality only when Runtime was explicitly zero.
    if (!WritePrivateProfileStringW(L"Neural", L"Preset", L"2", path.c_str()) ||
        !WritePrivateProfileStringW(L"Neural", L"AutoSkin", L"0", path.c_str())) return 1;
    auto nr = LoadSettings().neuralSettings;
    if (nr.runtime != NeuralRuntime::Shader || nr.preset != 2 || nr.shaderPreset != 0 ||
        !nr.enhanceFaces || nr.autoMask || nr.moonModel != 1 || nr.neuralTextureUpscaling) return 1;
    if (!WritePrivateProfileStringW(L"Neural", L"Runtime", L"0", path.c_str())) return 1;
    nr = LoadSettings().neuralSettings;
    if (nr.preset != 0 || nr.shaderPreset != 2) return 1;
    if (!WritePrivateProfileStringW(L"Neural", L"Runtime", L"1", path.c_str()) ||
        !WritePrivateProfileStringW(L"Neural", L"ShaderPreset", L"1", path.c_str())) return 1;
    nr = LoadSettings().neuralSettings;
    if (nr.runtime != NeuralRuntime::Vendor || nr.preset != 2 || nr.shaderPreset != 1) return 1;
    if (!WritePrivateProfileStringW(L"Neural", L"MoonModel", L"41", path.c_str()) ||
        !WritePrivateProfileStringW(L"Neural", L"NeuralTextureUpscaling", L"1x", path.c_str())) return 1;
    nr = LoadSettings().neuralSettings;
    if (nr.moonModel != 1 || nr.neuralTextureUpscaling) return 1;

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
    settings.screenShaders = {vignette, expected, vignette, {}};
    if (!SaveSettings(settings) || LoadSettings().screenShaders != stack) return 1;
    settings.screenShaders.clear();
    if (!SaveSettings(settings) || !LoadSettings().screenShaders.empty()) return 1;
    settings.screenShaders = stack;
    for (int mode = 0; mode <= 3; ++mode) {
        settings.reliefMode = mode;
        if (!SaveSettings(settings) || LoadSettings().reliefMode != mode) return 1;
    }
    settings.neuralSettings.enhanceFaces = false;
    settings.neuralSettings.autoMask = true;
    settings.neuralSettings.moonModel = 2;
    settings.neuralSettings.neuralTextureUpscaling = true;
    if (!SaveSettings(settings) || LoadSettings().neuralSettings != settings.neuralSettings) return 1;
    std::puts("Shader stack settings, legacy migration, and MoonNR preferences passed.");
    return 0;
}
