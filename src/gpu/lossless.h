#pragma once
#include "core/types.h"

namespace moonsr::ls {

// Stable identifiers shared with the optional D3D11 add-on.
enum Model : unsigned {
    None, FG4, FG3, FG3Fast, FG2, FG1, FG2Fast,
    LS1 = 16, LS1Fast, AnimeS, AnimeM, AnimeL, AnimeVL, AnimeUL, Fsr, FsrFast, Nis, Bicubic, Sgsr, Sharp, Xbr, Nearest
};
struct Config {
    Model model;
    Size input, output;
    float flow = 1;
    bool hud = true;
    bool operator==(const Config&) const = default;
};

// No STL objects or ownership of COM references cross the module boundary.
struct Api {
    unsigned (*available)();
    void* (*create)(ID3D11Device*, const Config*);
    void (*destroy)(void*);
    void (*invalidateHistory)(void*);
    ID3D11ShaderResourceView* (*render)(void*, ID3D11ShaderResourceView*, ID3D11ShaderResourceView*, float, bool);
};
using GetApi = const Api* (*)(unsigned);
inline constexpr unsigned abi = 2;
void SetEnabled(bool enabled);
bool Available(Model model);
inline bool IsSecond(Model m) { return m == FG2 || m == FG2Fast; }
inline const wchar_t* Name(Model m) {
    switch (m) {
    case FG4: return L"LSFG 4";
    case FG3: return L"LSFG 3.1";
    case FG3Fast: return L"LSFG 3.1 Performance";
    case FG2: return L"LSFG 2";
    case FG2Fast: return L"LSFG 2 Performance";
    case FG1: return L"LSFG 1";
    default: return L"MoonFG";
    }
}

class Effect {
public:
    Effect() = default;
    ~Effect() { Reset(); }
    Effect(const Effect&) = delete;
    Effect& operator=(const Effect&) = delete;
    void Reset();
    void InvalidateHistory();
    // Returned view is borrowed until the next call. A new pair reuses the previous real frame.
    ID3D11ShaderResourceView* Run(ID3D11Device* device, Config config, ID3D11ShaderResourceView* src,
                                 ID3D11ShaderResourceView* previous = nullptr, float phase = 0, bool newPair = false);
private:
    Config config_{};
    void* state_ = nullptr;
};

} // namespace moonsr::ls
