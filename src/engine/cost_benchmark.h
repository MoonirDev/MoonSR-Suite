// Measures what each MoonSR feature costs on a chosen GPU. The user interface may include this header, like engine.h.
//
// The list of features is a registry (cost_features.cpp). The interface builds its selector and its result table from it, so
// a feature that is added there appears by itself. See documentation/ADDING_A_BENCHMARK.md.
//
// Method: the real passes run on a device of their own on the chosen GPU, at MoonSR's GPU priority, on a detailed moving test
// picture, back to back (so that the clock is up) and after a warm-up. Single-GPU passes are timed with GPU timestamps
// (median and 95th percentile, disjoint intervals are thrown away). Work that D3D11 timestamps cannot see (another GPU, the
// neural rendering helper process) is timed as completed frames per second with two frames in flight.
//
// Threading: CostFeatures, CostUnavailable, CostPercent and the other free functions may be called from any thread. A
// CostBenchmark object belongs to one thread (the UI thread). Its work runs on its own thread, and no method waits for
// GPU work except Wait and the destructor. Never run it while an Engine runs: the caller checks.
#pragma once

#include "core/types.h"
#include "neural/neural_settings.h"

#include <memory>
#include <string>
#include <vector>

namespace moonsr {

struct CostRequest {
    LUID gpu{};              // the GPU to test
    // The GPU that upscales and shows the picture. When it is another GPU, frame generation is also measured with the
    // frames copied from it to the tested GPU and back. Zero = the tested GPU.
    LUID mainGpu{};
    Size from, to;           // game resolution and output resolution
    float flowScale = 0.5f;  // frame generation, 0.25 .. 1
    std::wstring group;      // empty = everything, else the group of the features to run
    std::wstring neuralModelPath;  // NVIDIA: file of the imported model (empty = none). AMD and Intel carry their own
    NeuralSettings neural;         // `passes` = how many passes to measure
};

struct CostFeatureInfo {
    std::wstring id;    // unique and stable
    std::wstring name;
    std::wstring group; // selector entry and heading of the results
};

// One line of the results. With a reason there is no measurement: it says in plain words why.
struct CostResult {
    std::wstring featureId, group, name;
    std::wstring info;   // how to read it
    std::wstring reason;
    double ms = 0.0, p95Ms = 0.0;
    uint32_t samples = 0;
    // How often this runs per displayed frame: 1, or 0.5 for work of 2x frame generation (one real frame in two).
    double perDisplayedFrame = 1.0;
    double framesPerSecond = 0.0; // largest number of generated frames per second; 0 = does not apply
};

struct CostProgress {
    bool running = false, finished = false, cancelled = false;
    double fraction = 0.0;            // 0..1
    std::wstring current;             // what is being measured
    std::wstring error;               // the test could not start
    std::wstring gpuName;
    std::vector<CostResult> results;
    std::vector<std::wstring> summary; // plain sentences
    uint32_t discardedIntervals = 0;   // disjoint timestamp intervals that were thrown away
    double seconds = 0.0;
};

std::vector<CostFeatureInfo> CostFeatures();
std::vector<std::wstring> CostGroups(); // in display order, each once

// Why the feature cannot run for this request on this GPU; empty = it can be tried.
std::wstring CostUnavailable(const std::wstring& featureId, const CostRequest& request, const AdapterInfo& gpu);

// Share of the GPU's time, in percent, of work that takes `ms` and runs `perDisplayedFrame` times per displayed frame.
double CostPercent(double ms, double targetFps, double perDisplayedFrame = 1.0);

std::wstring CostCsv(const CostRequest& request, const CostProgress& progress, double targetFps);
std::wstring CostText(const CostRequest& request, const CostProgress& progress, double targetFps);

class CostBenchmark {
public:
    CostBenchmark();
    ~CostBenchmark(); // cancels and waits
    CostBenchmark(const CostBenchmark&) = delete;
    CostBenchmark& operator=(const CostBenchmark&) = delete;

    // False (with the reason) when the request is invalid or a test already runs.
    bool Start(const CostRequest& request, std::wstring& error);
    void Cancel();               // returns at once
    void Wait();                 // blocks until the test thread has ended
    bool Running() const;
    CostProgress Progress() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace moonsr
