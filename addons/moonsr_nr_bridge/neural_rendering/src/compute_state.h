// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d11.h>

namespace neural {
// Save every CS resource slot because D3D11 hazard handling can unbind aliases implicitly.
class ComputeStateGuard {
  public:
    explicit ComputeStateGuard(ID3D11DeviceContext *context) : context_(context) {
        context_->CSGetShader(&shader_, classes_, &classCount_);
        context_->CSGetShaderResources(0, 128, srvs_);
        context_->CSGetUnorderedAccessViews(0, 8, uavs_);
        ClearViews();
    }
    ComputeStateGuard(const ComputeStateGuard &) = delete;
    ComputeStateGuard &operator=(const ComputeStateGuard &) = delete;

    ~ComputeStateGuard() {
        ClearViews();
        context_->CSSetShader(shader_, classes_, classCount_);
        context_->CSSetShaderResources(0, 128, srvs_);
        context_->CSSetUnorderedAccessViews(0, 8, uavs_, nullptr);
        if (shader_) shader_->Release();
        for (UINT i = 0; i < classCount_; ++i)
            if (classes_[i]) classes_[i]->Release();
        for (auto *view : srvs_)
            if (view) view->Release();
        for (auto *view : uavs_)
            if (view) view->Release();
    }

  private:
    void ClearViews() {
        ID3D11UnorderedAccessView *noTargets[8]{};
        ID3D11ShaderResourceView *noSources[128]{};
        context_->CSSetUnorderedAccessViews(0, 8, noTargets, nullptr);
        context_->CSSetShaderResources(0, 128, noSources);
    }

    ID3D11DeviceContext *context_;
    ID3D11ComputeShader *shader_ = nullptr;
    ID3D11ClassInstance *classes_[256]{};
    UINT classCount_ = 256;
    ID3D11ShaderResourceView *srvs_[128]{};
    ID3D11UnorderedAccessView *uavs_[8]{};
};
} // namespace neural
