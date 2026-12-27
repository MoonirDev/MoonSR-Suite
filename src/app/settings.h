// Persistent application settings (%LOCALAPPDATA%\MoonSR\settings.ini) via the Win32 private-profile APIs.
#pragma once

#include <string>
#include <vector>
#include "present/screen_shader_settings.h"
#include "neural/neural_settings.h"

namespace moonsr::app {

// A GPU choice, matched by vendorId + deviceId + name. All empty / zero = Auto (the GPU driving the output monitor).
struct GpuPref {
    unsigned vendorId = 0;
    unsigned deviceId = 0;
    std::wstring name;
    bool IsAuto() const { return vendorId == 0 && deviceId == 0 && name.empty(); }
};

// Indexes of AppSettings::stageGpu; the values match moonsr::PipelineStage.
enum StageGpuIndex { StageGpuNeural = 0, StageGpuFrameGen = 1, StageGpuUpscaling = 2, StageGpuRelief = 3,
                     StageGpuAntiAliasing = 4, StageGpuCount = 5 };

struct AppSettings {
    bool losslessEnabled = false;
    int frameGenModel = 0; // Stable ls::Model ID, independent of which models are installed.
    int lsfg2Multiplier = 2;
    // Source
    bool useForeground = true;
    // Output: monitors are matched by device name. Empty = Auto.
    std::wstring monitorDevice;
    // GPU per stage (the old single processing GPU is migrated into every stage when reading an old settings.ini).
    GpuPref recordingGpu;
    bool softwareRecording = false;
    GpuPref stageGpu[StageGpuCount];
    // Scaling
    bool upscaling = true;    // false = upscaling off: the image is shown 1:1 (frame generation can still run)
    std::wstring scalerName;  // empty = default
    int fitMode = 0;          // moonsr::FitMode
    int sharpnessPercent = 0; // 0..100
    bool vsync = false;
    bool showCursor = true;
    bool confineCursor = true;
    std::wstring theme = L"dark";   // [App] Theme: light | dark | retro or the file stem of an imported theme
    bool closeToTray = false;       // window close hides to the notification area instead of exiting
    bool neuralSetupCollapsed = false;  // Neural rendering page: setup details hidden (only offered once everything is ready)
    int recordSeconds = 10;
    int recordingFormat = 0;  // PNG, MOV, MP4
    bool visualEffects = true;      // [App] VisualEffects: transparency, glow and animations of the window
    bool showFrameCounter = false; // "<game fps>/<displayed fps>" in the top-left corner of the output
    // Frame generation
    bool frameGenEnabled = false;
    int frameGenMode = 0;         // 0 = Fixed (multiplier), 1 = Auto (target fps); moonsr::FrameGenMode
    int frameGenMultiplier = 1;   // Fixed multiplier in effect: 1 = off, 2..20 (kept for older readers)
    int frameGenLastMultiplier = 2;  // Fixed multiplier 2..20, restored when frame generation is switched back on
    int frameGenTargetFps = 120;  // Auto: desired frames per second, 30..1000
    int frameGenFlowPercent = 50; // 25..100 in steps of 5
    bool frameGenHudProtection = true;
    bool frameGenHardware = false; // FrameGenSettings::hardwareAcceleration
    // Neural rendering (user-supplied model; see ModelStore)
    bool neuralRendering = false;
    std::wstring neuralModelId;
    NeuralSettings neuralSettings;
    PictureSettings pictureSettings;
    // MoonSR temporal upscaler. Keys that older versions wrote and this one no longer uses stay in the file and
    // are ignored when loading.
    int alsrHistoryPercent = 85;  // 50..95
    // Smart parallax ([Relief]). Files without the section load these defaults (off).
    bool reliefEnabled = false;
    int reliefMode = 0;                // 0 = Shading, 1 = Parallax, 2 = Motion depth, 3 = Occlusion mapping
    int reliefStrengthPercent = 50;    // 0..100
    int reliefParallaxHundredths = 200; // output pixels x 100, 0..300 (all modes except Shading)
    int reliefDetailHundredths = 200;  // game pixels x 100, 75..400
    bool reliefSplit = false;          // A/B split view (left half off, right half on)
    // Anti-aliasing ([AntiAliasing], experimental). Files without the section load these defaults (off).
    bool aaEnabled = false;
    int aaMode = 0;                   // 0 = Spatial, 1 = Directional, 2 = Temporal (moonsr::AaMode - 1)
    int aaQuality = 1;                // 0 = Performance, 1 = Balanced, 2 = Quality
    int aaStrengthPercent = 70;       // 0..100; 70 is the benchmark-selected spatial default
    bool aaProtectText = true;
    bool aaProtectHud = true;
    // Processing order, e.g. "neural,framegen,upscaling,aa,relief"; empty / invalid = default
    ScreenShaderStack screenShaders;
    std::wstring pipelineOrder;
    // Benchmark page, Performance ([Benchmark]). 0 = automatic (the monitor).
    GpuPref benchGpu;
    int benchFromWidth = 1280, benchFromHeight = 720;
    int benchToWidth = 0, benchToHeight = 0;
    int benchTargetFps = 0;
    int benchFlowPercent = 50;        // 25..100 in steps of 5
    int benchPasses = 3;              // neural rendering passes, 1..20
    std::wstring benchGroup;          // what to test; empty = everything
    // Window position (top-left, virtual-desktop pixels)
    bool hasWindowPos = false;
    int windowX = 0;
    int windowY = 0;
    int windowWidth = 0;   // client size in DIPs; 0 = default
    int windowHeight = 0;
};

// %LOCALAPPDATA%\MoonSR, created on demand. Empty on failure.
std::wstring AppDataDirectory();

std::vector<std::wstring> LoadDismissedNotices();
bool SaveDismissedNotices(const std::vector<std::wstring>& messages);

AppSettings LoadSettings();
bool SaveSettings(const AppSettings& settings);

} // namespace moonsr::app
