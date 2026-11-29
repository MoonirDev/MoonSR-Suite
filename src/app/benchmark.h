// MoonSR benchmark page support: discover capture sets and result CSVs, run the existing
// moonsr_bench --capture-set CLI and the perceptual scorers, and export an HTML report.
//
// This module owns no window state. MainWindow runs the long calls from its worker thread and updates
// the UI through messages; every function here is safe to call off the UI thread.
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace moonsr::app {

struct BenchmarkSet {
    std::wstring name;              // display name, relative to benchmarks/output when possible
    std::filesystem::path path;     // directory containing native/, input/ and variant folders
};

struct BenchmarkVariant {
    std::wstring name;              // pretty name (FSR 1, XeSS, MoonSR, ...)
    double psnr = 0.0;
    double ssim = 0.0;
    double flicker = 0.0;
    double flip = 0.0;
    double msssim = 0.0;
    double lpips = 0.0;
    bool hasPsnr = false, hasSsim = false, hasFlicker = false;
    bool hasFlip = false, hasMsssim = false, hasLpips = false;
};

struct BenchmarkArtifact {
    std::wstring label;
    std::filesystem::path path;   // heatmap / region crop to open
    std::filesystem::path frame;  // full output frame for the worst row, when available
};

struct BenchmarkResult {
    std::filesystem::path source;
    std::wstring tag;
    std::wstring setName;
    std::vector<BenchmarkVariant> variants;
    bool perceptual = false;
};

using BenchmarkProgress = std::function<void(const std::wstring&)>;

std::filesystem::path BenchmarkRoot();
std::filesystem::path BenchmarkResultsDir();
std::filesystem::path BenchmarkReportsDir();
std::filesystem::path BenchmarkExecutable();

std::vector<BenchmarkSet> ListBenchmarkSets();
std::vector<std::filesystem::path> ListBenchmarkResults();

bool LoadBenchmarkResult(const std::filesystem::path& path, BenchmarkResult& out, std::wstring& error);
std::vector<BenchmarkArtifact> ListBenchmarkArtifacts(const std::wstring& tag);
bool RunBenchmarkSet(const BenchmarkSet& set, const std::wstring& tag, std::wstring& message);
bool RunBenchmarkPerceptual(const BenchmarkSet& set, const std::wstring& tag, std::wstring& message);
bool RunBenchmarkAnalysis(const BenchmarkSet& set, const std::wstring& tag, std::wstring& message);
bool ExportBenchmarkHtml(const BenchmarkResult& result, const std::wstring& title,
                         const std::filesystem::path& path, std::wstring& error);
std::wstring NewBenchmarkTag(bool full);

}  // namespace moonsr::app
