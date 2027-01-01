// MoonSR main window: window procedure, navigation host and engine wiring. The visuals live in ui/ and pages.cpp.
// Threading: UI thread only; the engine is only used through engine.h and never blocks the UI thread except in
// Engine::Start / Engine::Stop (as before).
#pragma once

#include "benchmark.h"
#include "engine/cost_benchmark.h"
#include "engine/engine.h"
#include "nr_import.h"
#include "pages.h"
#include "settings.h"
#include "ui/gfx.h"
#include "ui/theme_file.h"
#include "ui/view.h"

#include <windows.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace moonsr::app {

// Command-line options for automated tests. None of them is persisted.
struct TestOptions {
    bool active = false;             // any --test-* option present
    std::wstring source;             // --test-source: select the window whose title contains this
    int frameGen = 0;                // --test-fg 1..20 (0 = not given; 1 = off)
    int frameGenMode = -1;           // --test-fg-mode fixed|auto (0 / 1)
    int frameGenModel = -1;
    int frameGenTarget = 0;          // --test-fg-target N (turns frame generation on in Auto mode)
    std::wstring focus;              // --test-focus fgmode|fgmultiplier|fgtarget: keyboard focus on that control at start-up
    int upscaling = -1;              // --test-upscaling on|off
    bool autostart = false;          // --test-autostart
    int seconds = 0;                 // --test-seconds
    std::wstring statusFile;         // --test-status-file
    std::wstring theme;              // --test-theme light|dark|retro|<imported theme key>: overrides the setting for this run
    std::wstring importTheme;        // --test-import-theme <path>: import a theme file (kept under %LOCALAPPDATA%, override it for tests)
    std::wstring themeSelfTest;      // --test-theme-selftest <report file>: run the theme parser / catalog tests and exit
    int dpi = 0;                     // --test-dpi
    std::wstring page;               // --test-page home|upscaling|framegen|neural|loadorder|settings (diagnostics is an alias)
    bool openDropdown = false;       // --test-open-dropdown
    int clientWidth = 0;             // --test-size W,H (client size in DIPs)
    int clientHeight = 0;
    bool noMica = false;             // --test-no-mica
    unsigned long fgBarVendor = 0;   // --test-fg-bar <hex PCI vendor id>: show the acceleration bar of that brand
    int hoverX = -1, hoverY = -1;    // --test-hover x,y (client DIPs): pretend the mouse is there
    bool press = false;              // --test-press: also hold the left button down there
    std::wstring keys;               // --test-keys TAB,SPACE,... : key presses posted to the window after start-up
    std::wstring inspectModel;       // --test-inspect-model <path>: open the confirmation dialog for this file
    std::wstring importModel;        // --test-import-model <path>: import without confirmation (test store only)
    std::wstring modelsDir;          // --test-models-dir <dir>: store directory for test runs (default: a folder under %TEMP%)
    std::wstring scaler;             // --test-scaler <name substring>: select the scaler whose name contains this
    int cursor = -1;                 // --test-cursor 0|1: overrides the cursor setting for this run
    int counter = -1;                // --test-counter 0|1: overrides the frame-counter setting for this run
    int sharpness = -1;              // --test-sharpness 0..100: overrides the output sharpen amount
    std::wstring recordDir;          // --test-record <dir>: record presented output frames after autostart
    int recordFrames = 120;          // --test-record-frames N (1..240)
    std::wstring benchmarkRun;       // --test-benchmark quick|full: start the benchmark page run at startup
    // --test-cost-benchmark "gpu=A400;from=1280x720;to=1920x1080;fps=140;flow=70;passes=2;what=Upscaling;model=<file>;stop=<ms>;
    // save=1;exit=1" (every part optional): run the performance test; the results go to the status file.
    std::wstring costBenchmark;
    bool benchAdvanced = false;      // --test-bench-advanced: show the image quality tools even without tools or sets
    std::wstring order;              // --test-order "neural,framegen,upscaling" (not persisted)
    bool drag = false;               // --test-drag x1,y1,x2,y2 (client DIPs): press at 1, move to 2 and keep holding
    int dragX1 = 0, dragY1 = 0, dragX2 = 0, dragY2 = 0;
    int closeToTray = -1;            // --test-close-to-tray 0|1: overrides the setting for this run
    int effects = -1;                // --test-effects 0|1: overrides the Visual effects setting for this run
    int scroll = -1;                 // --test-scroll N: page scroll position in DIPs after start-up
    bool wheel = false;              // --test-wheel x,y,notches (client DIPs; negative notches scroll down)
    int wheelX = 0, wheelY = 0, wheelNotches = 0;
    std::wstring themesDir;          // --test-themes-dir <dir>: imported-theme folder for this run (default %LOCALAPPDATA%)
    // --test-nr-import amd-zip|amd-files|intel-zip|intel-folder|intel-weights <path[;path...]>: run that import at start-up
    // (into the folders beside this MoonSR.exe, so use a scratch copy); the result goes to --test-nr-report <file>.
    std::wstring nrImportKind, nrImportPaths, nrReport;
    std::wstring fp16File;           // --test-fp16-file <file>: treat this file's SHA-256 as an FP16-patched model (test only)
    std::wstring nrGpu;              // --test-nr-gpu <name substring>: GPU for the Neural rendering stage (not persisted)
    int nrSetupExpand = -1;          // --test-nr-setup expand|collapse: overrides the remembered setup panel state
};

TestOptions ParseTestOptions();

// Posted by a second instance to ask the running one to show itself (it may be hidden in the tray).
constexpr UINT WM_APP_RESTORE = WM_APP + 3;

class MainWindow {
public:
    static constexpr const wchar_t* kClassName = L"MoonSR.MainWindow";

    MainWindow();
    ~MainWindow();
    static bool Register(HINSTANCE instance);
    bool Create(HINSTANCE instance, int showCmd, const TestOptions& test);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT OnMessage(UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(UINT msg, WPARAM wp, LPARAM lp);

    // Construction / presentation
    void OnCreate();
    void WireHandlers();
    void ApplyTheme();
    void RefreshThemes();                 // theme cards from the catalog
    void OnThemeChosen();
    void ImportThemeFile(const std::wstring& path, ui::ThemeCatalog::ImportMode mode);
    void OnImportTheme();
    void OnExportTheme();
    void ConfirmRemoveTheme(const std::wstring& key);
    void SetThemeMessage(const std::wstring& text, ui::InfoBar::Severity severity);
    void SetupBackdrop();
    // Visual effects: the setting, forced off when Windows animation effects or transparency effects are off.
    bool EffectsWanted() const;
    void ApplyEffects(bool force);
    void ApplyDpiAndSize(const RECT* suggested);
    UINT CurrentDpi() const;
    SIZE OuterSizeForClientDips(int w, int h) const;
    void OnDpiChanged(int newDpi, const RECT* suggested);
    void ApplyWindowIcons();
    void OnClose();

    // Notification-area icon (close to tray). The icon exists only while the window is hidden to the tray.
    bool CloseToTrayEnabled() const;
    void HideToTray();
    void RestoreFromTray();
    bool AddTrayIcon();
    void RemoveTrayIcon();
    void OnTrayMessage(WPARAM wp, LPARAM lp);
    void ShowTrayMenu(POINT anchor);

    // Population
    void PopulateWindows();
    void PopulateMonitors();
    void PopulateAdapters();
    void PopulateScalers();
    void ApplySettingsToUi();
    AppSettings CaptureSettings() const;
    void SaveNow();

    // Events
    void OnTimer(UINT_PTR id);
    void OnLiveChange();
    void OnFrameGenToggled();
    void OnFrameGenMode();
    void OnFrameGenValue();   // multiplier slider or target box changed
    void UpdateFrameGenUi();  // which controls of the Frame generation card are shown; help line; refresh hint

    // Neural rendering (user-supplied model)
    ModelStore& Models();
    void RefreshModels();
    void UpdateNeuralState();
    void OnNeuralChange();
    void SubmitNeuralSettings();
    void OnAddModel();
    void OpenModelsFolder();
    void BeginInspect(const std::wstring& path);
    void ShowImportDialog(const ModelInfo& info, const std::wstring& path);
    void BeginImport(const std::wstring& path);
    void BeginVerify(size_t index);
    void ConfirmRemove(size_t index);
    void SetNeuralMessage(const std::wstring& text, ui::InfoBar::Severity sev);
    void RunModelTask(std::function<std::function<void()>()> work);
    void OnModelTasksDone();
    Vendor NeuralAdapterVendor() const;
    const AdapterInfo* StageAdapter(PipelineStage stage) const;  // null = Auto (the monitor's GPU)
    const AdapterInfo* OutputAdapter() const;                    // the GPU driving the monitor that will show the image
    const ModelInfo* SelectedModel() const;
    NeuralSettings CurrentNeuralSettings() const;
    PictureSettings CurrentPictureSettings() const;
    void UpdatePictureState();
    void OnPictureChange();

    // Neural rendering guided setup (top of the Neural rendering page)
    enum class SetupAction { None, ImportNvidiaModel, ReviewLocalModel, UseFp16Model, AmdZip, AmdFiles, IntelZip, IntelFolder, IntelWeights };
    enum class SetupState { Ready, Needed, NotSupported, Checking };
    struct GpuSetup {
        SetupState state = SetupState::Needed;
        ui::InfoBar::Severity severity = ui::InfoBar::Severity::Info;
        std::wstring summary;   // row description: vendor and family
        std::wstring status;    // status bar text
        SetupAction primary = SetupAction::None, secondary = SetupAction::None;
        std::wstring primaryText, secondaryText, link, linkText, link2, link2Text;
    };
    GpuSetup EvaluateGpu(const AdapterInfo& adapter);
    static std::wstring Fp16NeededText(const ModelInfo& standard);
    std::wstring Fp16Problem() const;  // plain explanation when NR would run on RTX 20/30/40 without the FP16 model
    void UpdateSetupPanel();
    void OnSetupAction(SetupAction action);
    void BeginRuntimeImport(nr::ImportKind kind, std::vector<std::wstring> paths);
    void StartAmdLoadCheck();       // background load check of the installed AMDNR runtime (cached by file identity)
    std::wstring RuntimeFileKey(const std::wstring& path) const;  // size + write time, "" if missing
    void SetSetupMessage(const std::wstring& text, ui::InfoBar::Severity sev);
    void OpenUrl(const std::wstring& url);  // the user's browser (ShellExecute); MoonSR itself has no network code
    void RunTestImport();                    // --test-nr-import

    // MoonSR temporal upscaler
    bool AlsrSelected() const;
    AlsrSettings CurrentAlsr() const;
    void UpdateAlsrUi();
    ReliefSettings CurrentRelief() const;  // Smart parallax; tier Off while the switch is off
    void UpdateReliefUi();                 // enabled / visible state of the Smart parallax controls
    std::wstring ReliefSummary(const EngineStats* st) const;  // Home "Smart parallax" detail
    AaSettings CurrentAa() const;          // Anti-aliasing; mode Off while the switch is off
    void UpdateAaUi();                     // enabled / visible state of the anti-aliasing controls
    std::wstring AaSummary(const EngineStats* st) const;      // Home "Anti-aliasing" detail

    // Load order
    PipelineOrder CurrentOrder() const;
    void SetOrderUi(const PipelineOrder& order);
    void RefreshOrderUi();
    void RefreshOrderTimings(const EngineStats* stats);
    void OnOrderChanged();

    // Benchmark page, Performance section
    void PopulateCost();                  // GPU, resolution, frame rate and feature lists; selections from the settings
    CostRequest CurrentCostRequest() const;
    double CostTargetFps() const;
    void StartCost();
    void PollCost();                      // timer, while the test runs
    void UpdateCostUi();                  // button states and the reason why the test cannot run
    void ShowCostResults();
    bool SaveCostCsv(std::wstring& path);
    void RunTestCost();                   // --test-cost-benchmark
    const AdapterInfo* UpscalingAdapter() const;
    void UpdateBenchAdvanced();           // shows or hides the image quality tools

    // Benchmark page (capture-set CLI + result CSVs)
    void PopulateBenchmarkSets();
    void RefreshBenchmarkHistory();
    void StartBenchmark(bool full);
    void OnBenchmarkProgress();
    void OnBenchmarkDone();
    void OnBenchmarkCompare();
    void LoadBenchmarkResult(const std::filesystem::path& path);
    void ShowBenchmarkResult();
    void UpdateBenchmarkUi();
    void ExportBenchmarkReport();
    void OpenBenchmarkResults();
    void OpenBenchmarkAnalysis();
    void RefreshBenchmarkArtifacts();
    void OpenBenchmarkArtifact();
    void OpenBenchmarkFrame();

    // Scaling control
    void ToggleFromButton();
    void ToggleFromHotkey();
    void StartRecording();
    void OpenRecordingsFolder();
    void OpenLogFolder();
    void BeginCountdown();
    void CancelCountdown();
    void StartScaling(HWND target);
    void StopScaling();
    HWND ForegroundTarget() const;
    HWND SelectedWindow() const;
    ScaleSettings CurrentScaleSettings() const;
    void ApplyLiveSettings();
    FrameGenConfig CurrentFrameGen() const;
    void ShowHardwareBar(FrameGenAcceleration acceleration);
    void UpdateControlStates();

    // Status
    void PollEngine();
    void ShowStats(const EngineStats& st);
    void ClearStats(const wchar_t* stateText);
    void SetMessage(const std::wstring& text, ui::InfoBar::Severity sev = ui::InfoBar::Severity::Info);
    void SetStatusMessage(const std::wstring& text, ui::InfoBar::Severity sev);  // honours the hold after a recording

    // Test hooks
    void ApplyTestOptionsEarly();
    void ApplyTestOptionsLate();
    void WriteTestStatus();

    HWND hwnd_ = nullptr;
    HINSTANCE instance_ = nullptr;
    UINT dpi_ = 96;
    bool mica_ = false;
    bool effectsSetting_ = true;  // the Visual effects switch (persisted)
    int effectsApplied_ = -1;     // last effective state given to the view (-1 = none yet)
    bool trayIconShown_ = false;  // window hidden to the tray and the icon registered
    bool exiting_ = false;        // a real exit was requested: WM_CLOSE must not hide to the tray
    HICON trayIcon_ = nullptr;
    ui::Gfx gfx_;
    ui::View view_;
    AppUi ui_;
    TestOptions test_;

    // Data behind the combo boxes
    std::vector<WindowInfo> windows_;
    std::vector<MonitorInfo> monitors_;
    std::vector<AdapterInfo> adapters_;  // display order: hardware first, software last
    std::vector<ScalerDesc> scalers_;    // available scalers only

    ScreenShaderSettings CurrentScreenShader() const;
    void RefreshScreenShaderStack(int selection);
    void SelectScreenShader();
    void MoveScreenShader(int offset);
    void ChangeScreenShader();
    void UpdateShaderAddButton();
    void SetScreenShaderLook(const ScreenShaderSettings& settings);
    void UpdateScreenShaderUi();
    AppSettings settings_;
    ScreenShaderStack screenShaders_;
    Engine engine_;
    bool engineActive_ = false;  // Start() succeeded and Stop() has not been called since
    bool inStart_ = false;       // re-entrancy guard around Engine::Start
    bool lastFailed_ = false;
    // Models: the test store (only in test mode), the catalogue snapshot behind the list, the selection and the
    // single background task (hashing and copying must not block the window procedure).
    std::unique_ptr<ModelStore> testStore_;
    std::vector<ModelInfo> models_;
    std::wstring selectedModelId_;
    bool nvidiaPresent_ = false;
    bool amdPresent_ = false;
    bool intelPresent_ = false;
    bool neuralWanted_ = false;  // the user's switch position; the switch shows Off while unavailable
    bool busy_ = false;
    std::thread worker_;
    std::mutex doneMutex_;
    std::vector<std::function<void()>> done_;
    // Performance test. costRequest_ / costDone_ belong to the results that are shown.
    CostBenchmark cost_;
    CostRequest costRequest_;
    CostProgress costDone_;
    bool costPolling_ = false, costPopulated_ = false;
    std::wstring costError_;              // why the last test could not run
    std::wstring costTestModel_;          // --test-cost-benchmark model=
    ULONGLONG costStopAt_ = 0, costStopCalled_ = 0;
    bool costTestExit_ = false, costTestSave_ = false;
    std::wstring costStatusText_;         // finished results for the test status file
    bool benchOpen_ = false;              // image quality tools expanded
    // Benchmark page. The worker copies the selected set list; the shared status fields are guarded by doneMutex_.
    std::vector<BenchmarkSet> benchmarkSets_;
    std::vector<std::filesystem::path> benchmarkHistory_;
    std::thread benchmarkThread_;
    std::atomic<bool> benchmarkRunning_{false};
    std::wstring benchmarkProgress_, benchmarkResultTag_, benchmarkLastSetName_, benchmarkError_;
    BenchmarkResult benchmarkCurrent_;
    std::vector<BenchmarkArtifact> benchmarkArtifacts_;
    // Guided setup state. slotAdapter_: index into adapters_ shown in each setup slot (-1 = unused).
    int slotAdapter_[AppUi::kSetupSlots] = {-1, -1, -1, -1};
    GpuSetup slotSetup_[AppUi::kSetupSlots];
    bool setupCollapsed_ = false;
    bool modelFromSetup_ = false;     // the current model import was started from the setup panel
    int stageSwitchTo_ = -1;          // adapters_ index offered by "Use <GPU>" (-1 = none)
    std::wstring importProgress_;     // "Copying LmxxfNrRuntime.pak", written by the worker (guarded by doneMutex_)
    bool importing_ = false;
    // AMDNR load check result for the installed runtime, keyed by RuntimeFileKey (UI thread only).
    std::wstring amdCheckKey_;        // key of the checked file; empty = not checked
    bool amdCheckRunning_ = false, amdCheckOk_ = false;
    std::wstring amdCheckError_;
    std::thread amdCheckThread_;
    std::wstring intelCheckKey_, intelCheckError_;  // d5c_chain.dll export check, cached by file key
    bool intelCheckOk_ = false;
    int countdown_ = 0;          // seconds remaining; 0 = no countdown running
    bool hotkeyOk_ = false;
    DWORD hotkeyError_ = 0;
    bool recordHotkeyOk_ = false;
    DWORD recordHotkeyError_ = 0;
    std::unique_ptr<ui::ThemeCatalog> themes_;
    std::wstring themeKey_ = L"dark";      // selected theme: light | dark | retro | imported theme key
    bool recording_ = false;               // a diagnostic recording is in progress (or just requested)
    ULONGLONG recordingPendingUntil_ = 0;  // grace period until the engine reports recording=true
    ULONGLONG messageHoldUntil_ = 0;       // tick count until which ShowStats must not overwrite the message
    std::wstring lastRecordingDirSeen_;
    std::wstring targetTitle_;

    // Latest values for the test status file
    struct TestStatus {
        std::wstring state = L"Idle", frameGen = L"Off", scaler, engineOrder;
        bool alsrActive = false;
        std::wstring fgAcceleration = L"none";
        double game = 0, displayed = 0, generated = 0, latencyMs = 0;
    } status_;
};

}  // namespace moonsr::app
