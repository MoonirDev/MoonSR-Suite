#include "benchmark.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

namespace moonsr::app {
namespace {

namespace fs = std::filesystem;

std::wstring ExeDirectory() {
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (n == 0 || n >= std::size(buffer)) return {};
    return fs::path(buffer).parent_path().wstring();
}

std::wstring Trim(std::wstring value) {
    const auto notSpace = [](wchar_t c) { return c != L' ' && c != L'\t' && c != L'\r' && c != L'\n'; };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
    value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
    return value;
}

std::wstring Lower(std::wstring value) {
    for (wchar_t& c : value) c = static_cast<wchar_t>(std::towlower(c));
    return value;
}

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n,
                        nullptr, nullptr);
    return out;
}

std::wstring Quote(const std::wstring& value) {
    if (value.find_first_of(L" \t\"") == std::wstring::npos) return value;
    std::wstring out = L"\"";
    for (wchar_t c : value) {
        if (c == L'"') out += L'\\';
        out += c;
    }
    out += L'"';
    return out;
}

bool RunProcess(const std::wstring& exe, const std::vector<std::wstring>& args, const fs::path& workDir,
                std::wstring& output, DWORD& exitCode) {
    output.clear();
    exitCode = static_cast<DWORD>(-1);
    if (exe.empty() || !fs::exists(exe)) {
        output = L"missing executable";
        return false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        output = L"CreatePipe failed";
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    std::wstring command = Quote(exe);
    for (const std::wstring& arg : args) {
        command += L" ";
        command += Quote(arg);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, workDir.empty() ? nullptr : workDir.c_str(),
                                        &si, &pi);
    CloseHandle(writePipe);
    if (!started) {
        CloseHandle(readPipe);
        output = L"CreateProcess failed (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    std::string bytes;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        if (bytes.size() < 256 * 1024) bytes.append(buffer, buffer + read);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(readPipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (!bytes.empty()) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (n > 0) {
            output.resize(static_cast<size_t>(n));
            MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), output.data(), n);
        }
    }
    if (output.size() > 6000) output = output.substr(output.size() - 6000);
    return exitCode == 0;
}

std::wstring PrettyTag(const std::wstring& tag) {
    const std::wstring lower = Lower(tag);
    if (lower.rfind(L"gui_quick_", 0) == 0) return L"GUI quick run " + tag.substr(10);
    if (lower.rfind(L"gui_full_", 0) == 0) return L"GUI full run " + tag.substr(9);
    return tag;
}

std::wstring PrettyVariant(std::wstring name) {
    const std::wstring key = Lower(name);
    if (key == L"fsr1") return L"FSR 1";
    if (key == L"fsr2") return L"FSR 2";
    if (key == L"fsr3" || key == L"fsr3_1") return L"FSR 3.1";
    if (key == L"xess") return L"XeSS";
    if (key == L"taa") return L"TAA";
    if (key == L"moonsr") return L"MoonSR";
    if (key == L"seed_spatial" || key == L"seed spatial") return L"Seed Spatial";
    if (key == L"seed_lanczos_3" || key == L"seed lanczos-3") return L"Seed Lanczos-3";
    if (key == L"fast_footprint" || key == L"fast footprint") return L"Fast footprint";
    if (key == L"pooled_footprint" || key == L"pooled footprint") return L"Pooled footprint";
    for (wchar_t& c : name) {
        if (c == L'_') c = L' ';
    }
    return name;
}

bool HasVariantPng(const fs::path& directory) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (ec) return false;
        if (entry.is_regular_file(ec) && Lower(entry.path().extension().wstring()) == L".png") return true;
    }
    return false;
}

bool IsCaptureSet(const fs::path& directory) {
    std::error_code ec;
    if (!fs::is_directory(directory / "native", ec) || !fs::is_directory(directory / "input", ec)) return false;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (ec) return false;
        const std::wstring name = Lower(entry.path().filename().wstring());
        if (!entry.is_directory(ec) || name == L"native" || name == L"input") continue;
        if (HasVariantPng(entry.path())) return true;
    }
    return false;
}

std::wstring RelativeName(const fs::path& path) {
    std::error_code ec;
    const fs::path base = BenchmarkRoot() / "benchmarks" / "output";
    fs::path rel = fs::relative(path, base, ec);
    if (ec || rel.empty()) rel = path.filename();
    std::wstring text = rel.wstring();
    std::replace(text.begin(), text.end(), L'\\', L'/');
    return text;
}

bool ReadNumber(const std::vector<std::wstring>& row, size_t index, double& value) {
    if (index >= row.size()) return false;
    const std::wstring text = Trim(row[index]);
    if (text.empty() || text == L"nan" || text == L"-nan") return false;
    wchar_t* end = nullptr;
    const double parsed = std::wcstod(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(parsed)) return false;
    value = parsed;
    return true;
}

std::vector<std::wstring> SplitCsv(const std::wstring& line) {
    std::vector<std::wstring> fields;
    std::wstring current;
    for (wchar_t c : line) {
        if (c == L',') {
            fields.push_back(Trim(current));
            current.clear();
        } else {
            current += c;
        }
    }
    fields.push_back(Trim(current));
    return fields;
}

std::wstring EscapeHtml(std::wstring text) {
    std::wstring out;
    for (wchar_t c : text) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += c; break;
        }
    }
    return out;
}

std::wstring FormatNumber(double value, int decimals) {
    std::wostringstream stream;
    stream << std::fixed << std::setprecision(decimals) << value;
    return stream.str();
}

std::wstring FindPython() {
    wchar_t path[MAX_PATH * 4] = {};
    const DWORD n = SearchPathW(nullptr, L"python.exe", nullptr, static_cast<DWORD>(std::size(path)), path, nullptr);
    return n > 0 ? std::wstring(path) : std::wstring();
}

}  // namespace

fs::path BenchmarkRoot() {
    static const fs::path root = [] {
        fs::path dir = ExeDirectory();
        for (int i = 0; i < 7 && !dir.empty(); ++i) {
            std::error_code ec;
            if (fs::is_directory(dir / "benchmarks" / "output", ec)) return dir;
            const fs::path parent = dir.parent_path();
            if (parent == dir) break;
            dir = parent;
        }
        return fs::current_path();
    }();
    return root;
}

fs::path BenchmarkResultsDir() { return BenchmarkRoot() / "benchmarks" / "output" / "results"; }
fs::path BenchmarkReportsDir() { return BenchmarkRoot() / "benchmarks" / "output" / "reports"; }

fs::path BenchmarkExecutable() {
    static const fs::path exe = [] {
        const fs::path root = BenchmarkRoot();
        std::error_code ec;
        const fs::path beside = fs::path(ExeDirectory()) / "moonsr_bench.exe";
        if (fs::is_regular_file(beside, ec)) return beside;
        const fs::path known = root / "build" / "alsr-m0-verify" / "bin" / "moonsr_bench.exe";
        if (fs::is_regular_file(known, ec)) return known;
        const fs::path build = root / "build";
        if (fs::is_directory(build, ec)) {
            for (auto it = fs::recursive_directory_iterator(
                     build, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (it.depth() > 5) {
                    it.disable_recursion_pending();
                    continue;
                }
                const fs::directory_entry& entry = *it;
                if (entry.is_regular_file(ec) && Lower(entry.path().filename().wstring()) == L"moonsr_bench.exe")
                    return entry.path();
            }
        }
        return fs::path();
    }();
    return exe;
}

std::vector<BenchmarkSet> ListBenchmarkSets() {
    std::vector<BenchmarkSet> sets;
    std::error_code ec;
    const fs::path output = BenchmarkRoot() / "benchmarks" / "output";
    const fs::path compare = output / "sr_compare";
    if (fs::is_directory(compare, ec)) {
        for (const auto& entry : fs::directory_iterator(compare, ec)) {
            if (ec) break;
            if (entry.is_directory(ec) && IsCaptureSet(entry.path())) {
                sets.push_back({RelativeName(entry.path()), entry.path()});
            }
        }
    }
    const fs::path captures = output / "captures";
    if (fs::is_directory(captures, ec)) {
        std::function<void(const fs::path&, int)> scan = [&](const fs::path& dir, int depth) {
            if (depth > 4) return;
            std::error_code local;
            if (IsCaptureSet(dir)) {
                sets.push_back({RelativeName(dir), dir});
                return;
            }
            for (const auto& entry : fs::directory_iterator(
                     dir, fs::directory_options::skip_permission_denied, local)) {
                if (local) break;
                if (entry.is_directory(local)) scan(entry.path(), depth + 1);
            }
        };
        scan(captures, 0);
    }

    std::sort(sets.begin(), sets.end(), [](const BenchmarkSet& a, const BenchmarkSet& b) {
        return Lower(a.name) < Lower(b.name);
    });
    sets.erase(std::unique(sets.begin(), sets.end(),
                           [](const BenchmarkSet& a, const BenchmarkSet& b) { return a.path == b.path; }),
               sets.end());
    return sets;
}

std::vector<fs::path> ListBenchmarkResults() {
    std::vector<fs::path> results;
    std::error_code ec;
    const fs::path dir = BenchmarkResultsDir();
    if (!fs::is_directory(dir, ec)) return results;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::wstring name = entry.path().filename().wstring();
        const std::wstring lower = Lower(name);
        const bool comparison = lower.rfind(L"comparison_", 0) == 0 && lower.size() > 11;
        const bool summary = lower.rfind(L"capture_set_", 0) == 0 &&
                             lower.size() > 20 && lower.substr(lower.size() - 12) == L"_summary.csv";
        if ((comparison || summary) && lower.size() > 4 && lower.substr(lower.size() - 4) == L".csv")
            results.push_back(entry.path());
    }
    std::sort(results.begin(), results.end(), [](const fs::path& a, const fs::path& b) {
        std::error_code e1, e2;
        const auto ta = fs::last_write_time(a, e1);
        const auto tb = fs::last_write_time(b, e2);
        if (!e1 && !e2 && ta != tb) return ta > tb;
        return a.filename().wstring() > b.filename().wstring();
    });
    if (results.size() > 200) results.resize(200);
    return results;
}

bool LoadBenchmarkResult(const fs::path& path, BenchmarkResult& out, std::wstring& error) {
    out = {};
    out.source = path;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = L"cannot open " + path.wstring();
        return false;
    }
    std::string first;
    if (!std::getline(input, first)) {
        error = L"empty result file";
        return false;
    }
    // The files are ASCII CSV; read the lines as bytes and widen each one.
    std::vector<std::wstring> header;
    {
        std::wstring line(first.begin(), first.end());
        header = SplitCsv(line);
    }
    auto column = [&](const wchar_t* name) -> size_t {
        for (size_t i = 0; i < header.size(); ++i)
            if (Lower(header[i]) == name) return i;
        return static_cast<size_t>(-1);
    };
    const size_t psnr = column(L"psnr_luma_db_mean");
    const size_t ssim = column(L"ssim_mean");
    const size_t flicker = column(L"flicker_mean");
    const size_t flip = column(L"flip_mean");
    const size_t msssim = column(L"msssim_mean");
    const size_t lpips = column(L"lpips_mean");
    const size_t variant = column(L"variant");
    const size_t captureSet = column(L"capture_set");
    if (variant == static_cast<size_t>(-1)) {
        error = L"result file has no variant column";
        return false;
    }
    out.perceptual = flip != static_cast<size_t>(-1) || msssim != static_cast<size_t>(-1) ||
                     lpips != static_cast<size_t>(-1);

    std::string line;
    std::wstring captureName;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        std::vector<std::wstring> row = SplitCsv(std::wstring(line.begin(), line.end()));
        if (captureName.empty() && captureSet != static_cast<size_t>(-1) && captureSet < row.size())
            captureName = Trim(row[captureSet]);
        if (variant >= row.size()) continue;
        BenchmarkVariant v;
        v.name = PrettyVariant(Trim(row[variant]));
        v.hasPsnr = ReadNumber(row, psnr, v.psnr);
        v.hasSsim = ReadNumber(row, ssim, v.ssim);
        v.hasFlicker = ReadNumber(row, flicker, v.flicker);
        v.hasFlip = ReadNumber(row, flip, v.flip);
        v.hasMsssim = ReadNumber(row, msssim, v.msssim);
        v.hasLpips = ReadNumber(row, lpips, v.lpips);
        if (!v.name.empty()) out.variants.push_back(std::move(v));
    }
    if (out.variants.empty()) {
        error = L"result file has no rows";
        return false;
    }

    const std::wstring filename = path.filename().wstring();
    const std::wstring lower = Lower(filename);
    if (lower.rfind(L"comparison_", 0) == 0) {
        out.tag = filename.substr(11, filename.size() - 15);
    } else if (lower.rfind(L"capture_set_", 0) == 0) {
        out.tag = filename.substr(12, filename.size() - 24);
    } else {
        out.tag = filename;
    }
    out.setName = captureName.empty() ? PrettyTag(out.tag) : captureName;
    return true;
}

std::vector<BenchmarkArtifact> ListBenchmarkArtifacts(const std::wstring& tag) {
    std::vector<BenchmarkArtifact> artifacts;
    if (tag.empty()) return artifacts;
    const fs::path heatmaps = BenchmarkRoot() / L"benchmarks" / L"output" / L"heatmaps" / tag;

    auto readCsv = [](const fs::path& path, std::vector<std::wstring>& header,
                      std::vector<std::vector<std::wstring>>& rows) {
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        std::string first;
        if (!std::getline(input, first)) return false;
        header = SplitCsv(std::wstring(first.begin(), first.end()));
        std::string line;
        while (std::getline(input, line)) {
            if (line.empty()) continue;
            rows.push_back(SplitCsv(std::wstring(line.begin(), line.end())));
        }
        return true;
    };
    auto column = [](const std::vector<std::wstring>& header, const wchar_t* name) -> size_t {
        for (size_t i = 0; i < header.size(); ++i)
            if (Lower(header[i]) == name) return i;
        return static_cast<size_t>(-1);
    };
    auto cell = [](const std::vector<std::wstring>& row, size_t index) -> std::wstring {
        return index < row.size() ? Trim(row[index]) : std::wstring();
    };
    auto prettyKind = [](const std::wstring& kind) -> std::wstring {
        if (kind == L"lowest_psnr") return L"lowest PSNR";
        if (kind == L"highest_flip") return L"highest FLIP";
        if (kind == L"highest_lpips") return L"highest LPIPS";
        if (kind == L"highest_temporal_excess") return L"highest temporal excess";
        if (kind == L"highest_flip_mc") return L"highest MC FLIP";
        if (kind == L"highest_temporal_excess_mc") return L"highest MC excess";
        return kind;
    };
    auto add = [&](const fs::path& path, std::wstring label, const fs::path& frame) {
        std::error_code fileEc;
        if (!path.empty() && fs::is_regular_file(path, fileEc))
            artifacts.push_back({std::move(label), path, frame});
    };

    // The comparison CSV records the capture-set folder; use it to resolve the
    // full output frame behind a worst heatmap/region crop.
    fs::path captureSet;
    {
        std::vector<std::wstring> compHeader;
        std::vector<std::vector<std::wstring>> compRows;
        if (readCsv(BenchmarkResultsDir() / (L"comparison_" + tag + L".csv"), compHeader, compRows) &&
            !compRows.empty()) {
            const size_t setName = column(compHeader, L"capture_set");
            const std::wstring name = cell(compRows.front(), setName);
            if (!name.empty()) {
                const fs::path output = BenchmarkRoot() / L"benchmarks" / L"output";
                const fs::path roots[] = {output / L"sr_compare", output / L"captures",
                                          output / L"moonsr_offline" / L"captures", output};
                for (const fs::path& root : roots) {
                    std::error_code setEc;
                    const fs::path candidate = root / name;
                    if (fs::is_directory(candidate, setEc)) {
                        captureSet = candidate;
                        break;
                    }
                }
            }
        }
    }

    std::vector<std::wstring> header;
    std::vector<std::vector<std::wstring>> rows;
    if (readCsv(BenchmarkResultsDir() / (L"analysis_" + tag + L"_worst.csv"), header, rows)) {
        const size_t variant = column(header, L"variant");
        const size_t kind = column(header, L"kind");
        const size_t rank = column(header, L"rank");
        const size_t frame = column(header, L"frame");
        const size_t mcExcess = column(header, L"temporal_excess_mc");
        const size_t artifact = column(header, L"artifact");
        for (const auto& row : rows) {
            if (cell(row, rank) != L"1") continue;
            const std::wstring kindName = cell(row, kind);
            if (kindName != L"lowest_psnr" && kindName != L"highest_flip" &&
                kindName != L"highest_lpips" && kindName != L"highest_temporal_excess" &&
                kindName != L"highest_flip_mc" && kindName != L"highest_temporal_excess_mc")
                continue;
            const std::wstring artifactName = cell(row, artifact);
            if (artifactName.empty()) continue;
            const std::wstring variantName = cell(row, variant);
            const std::wstring frameName = cell(row, frame);
            fs::path framePath;
            if (!captureSet.empty() && !variantName.empty() && !frameName.empty())
                framePath = captureSet / variantName / frameName;
            std::wstring label = PrettyVariant(cell(row, variant)) + L" / " + prettyKind(kindName) +
                                 L" / " + cell(row, frame);
            const std::wstring mc = cell(row, mcExcess);
            if (!mc.empty() && mc != L"nan")
                label += L" / MC excess " + mc;
            add(heatmaps / artifactName, std::move(label), framePath);
        }
    }

    header.clear();
    rows.clear();
    if (readCsv(BenchmarkResultsDir() / (L"analysis_" + tag + L"_regions.csv"), header, rows)) {
        const size_t variant = column(header, L"variant");
        const size_t rank = column(header, L"rank");
        const size_t x0 = column(header, L"x0");
        const size_t y0 = column(header, L"y0");
        const size_t x1 = column(header, L"x1");
        const size_t y1 = column(header, L"y1");
        const size_t flip = column(header, L"flip_mean");
        const size_t artifact = column(header, L"artifact");
        for (const auto& row : rows) {
            if (cell(row, rank) != L"1") continue;
            const std::wstring artifactName = cell(row, artifact);
            if (artifactName.empty()) continue;
            std::wstring label = PrettyVariant(cell(row, variant)) + L" / worst region 1 / [" +
                                 cell(row, x0) + L":" + cell(row, x1) + L", " +
                                 cell(row, y0) + L":" + cell(row, y1) + L"] / mean FLIP " +
                                 cell(row, flip);
            add(heatmaps / artifactName, std::move(label), {});
        }
    }
    return artifacts;
}

bool RunBenchmarkSet(const BenchmarkSet& set, const std::wstring& tag, std::wstring& message) {
    const fs::path exe = BenchmarkExecutable();
    if (exe.empty()) {
        message = L"moonsr_bench.exe was not found. Build the bench or run it from a developer checkout.";
        return false;
    }
    std::vector<std::wstring> args{
        L"--capture-set", set.path.wstring(),
        L"--out-dir", (BenchmarkRoot() / "benchmarks" / "output").wstring(),
        L"--tag", tag,
    };
    std::wstring output;
    DWORD code = 0;
    const bool ok = RunProcess(exe.wstring(), args, BenchmarkRoot(), output, code);
    if (!ok) {
        message = L"moonsr_bench failed (exit " + std::to_wstring(code) + L"). " + output;
        return false;
    }
    message = L"Scored " + set.name + L" (" + tag + L")";
    return true;
}

bool RunBenchmarkPerceptual(const BenchmarkSet& set, const std::wstring& tag, std::wstring& message) {
    const std::wstring python = FindPython();
    const fs::path scripts = BenchmarkRoot() / L"tools" / L"benchmarks";
    if (python.empty()) {
        message = L"Perceptual metrics skipped: python.exe was not found on PATH.";
        return false;
    }
    const std::pair<const wchar_t*, const wchar_t*> scorers[] = {
        {L"score_flip.py", L"FLIP"},
        {L"score_msssim.py", L"MS-SSIM"},
        {L"score_lpips.py", L"LPIPS"},
    };
    int okCount = 0;
    std::wstring failures;
    for (const auto& [file, label] : scorers) {
        const fs::path script = scripts / file;
        std::error_code ec;
        if (!fs::is_regular_file(script, ec)) continue;
        std::vector<std::wstring> args{
            script.wstring(), L"--capture-set", set.path.wstring(), L"--tag", tag, L"--psnr-summary"};
        std::wstring output;
        DWORD code = 0;
        if (RunProcess(python, args, BenchmarkRoot(), output, code)) {
            ++okCount;
        } else {
            failures += L" ";
            failures += label;
            failures += L"(exit " + std::to_wstring(code) + L")";
        }
    }
    if (okCount == 0) {
        message = L"Perceptual metrics unavailable." + failures;
        return false;
    }
    message = L"Perceptual metrics: " + std::to_wstring(okCount) + L" of 3.";
    if (!failures.empty()) message += L" Failed:" + failures;
    return true;
}

bool RunBenchmarkAnalysis(const BenchmarkSet& set, const std::wstring& tag, std::wstring& message) {
    const std::wstring python = FindPython();
    const fs::path script = BenchmarkRoot() / L"tools" / L"benchmarks" / L"analyze_capture_set.py";
    std::error_code ec;
    if (python.empty() || !fs::is_regular_file(script, ec)) {
        message = L"Artifact analysis skipped: python.exe or analyze_capture_set.py was not found.";
        return false;
    }
    std::vector<std::wstring> args{
        script.wstring(), L"--capture-set", set.path.wstring(), L"--tag", tag,
        L"--depth-reject", L"0.1"};
    std::wstring output;
    DWORD code = 0;
    if (!RunProcess(python, args, BenchmarkRoot(), output, code)) {
        message = L"Artifact analysis failed (exit " + std::to_wstring(code) + L"). " + output;
        return false;
    }
    message = L"Heatmaps and worst-frame/region reports written for " + set.name + L".";
    return true;
}

std::wstring NewBenchmarkTag(bool full) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t buffer[64];
    swprintf_s(buffer, L"%s_%04u%02u%02u_%02u%02u%02u", full ? L"gui_full" : L"gui_quick",
               t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return buffer;
}

bool ExportBenchmarkHtml(const BenchmarkResult& result, const std::wstring& title,
                         const fs::path& path, std::wstring& error) {
    if (result.variants.empty()) {
        error = L"no result is loaded";
        return false;
    }
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        const std::string message = ec.message();
        error = L"cannot create reports folder: " + std::wstring(message.begin(), message.end());
        return false;
    }

    std::wostringstream html;
    html << L"<!doctype html><html><head><meta charset=\"utf-8\"><title>" << EscapeHtml(title)
         << L"</title><style>"
         << L"body{font-family:Segoe UI,sans-serif;background:#12151b;color:#e8edf5;margin:28px;}"
         << L"h1{font-size:24px;margin:0 0 4px;}h2{font-size:16px;margin:24px 0 8px;color:#9fb0c6;}"
         << L"p{color:#9fb0c6;}table{border-collapse:collapse;width:100%;max-width:1100px;}"
         << L"th,td{padding:8px 10px;border-bottom:1px solid #2a3240;text-align:right;}"
         << L"th:first-child,td:first-child{text-align:left;}th{color:#9fb0c6;font-weight:600;}"
         << L"tr:hover td{background:#1b2230;}.good{color:#69d19b;}.warn{color:#f0c674;}"
         << L"</style></head><body>";
    html << L"<h1>" << EscapeHtml(title) << L"</h1>";
    html << L"<p>Result <code>" << EscapeHtml(result.tag) << L"</code> &middot; source <code>"
         << EscapeHtml(result.source.filename().wstring()) << L"</code></p>";
    html << L"<table><thead><tr><th>Variant</th><th>PSNR (dB)</th><th>SSIM</th><th>Flicker</th>"
         << L"<th>FLIP</th><th>MS-SSIM</th><th>LPIPS</th></tr></thead><tbody>";
    for (const BenchmarkVariant& v : result.variants) {
        html << L"<tr><td>" << EscapeHtml(v.name) << L"</td>";
        html << L"<td>" << (v.hasPsnr ? FormatNumber(v.psnr, 3) : L"-") << L"</td>";
        html << L"<td>" << (v.hasSsim ? FormatNumber(v.ssim, 5) : L"-") << L"</td>";
        html << L"<td>" << (v.hasFlicker ? FormatNumber(v.flicker, 3) : L"-") << L"</td>";
        html << L"<td>" << (v.hasFlip ? FormatNumber(v.flip, 5) : L"-") << L"</td>";
        html << L"<td>" << (v.hasMsssim ? FormatNumber(v.msssim, 6) : L"-") << L"</td>";
        html << L"<td>" << (v.hasLpips ? FormatNumber(v.lpips, 5) : L"-") << L"</td></tr>";
    }
    html << L"</tbody></table>";
    html << L"<h2>Notes</h2><p>PSNR/SSIM/flicker come from the MoonSR bench; FLIP, MS-SSIM and LPIPS "
            L"are the shared perceptual scorers. Lower FLIP and LPIPS are better; higher PSNR, SSIM "
            L"and MS-SSIM are better. Vendor timings and capture-path details live in "
            L"documentation/BENCHMARK_FRAMEWORK.md.</p>";
    html << L"</body></html>";

    std::ofstream output(path, std::ios::binary);
    if (!output) {
        error = L"cannot write " + path.wstring();
        return false;
    }
    const std::string bytes = Utf8(html.str());
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!output) {
        error = L"write failed for " + path.wstring();
        return false;
    }

    if (fs::is_regular_file(result.source, ec)) {
        const fs::path copy = path.parent_path() / result.source.filename();
        fs::copy_file(result.source, copy, fs::copy_options::overwrite_existing, ec);
    }
    return true;
}

}  // namespace moonsr::app
