// Capture-domain inputs for both passes of the shared motion-parallax estimator.
cbuffer SharedDepthCB : register(b0) {
    uint2 cSize;
    uint2 cCells;
    float2 cCellInv;
    uint cFlags;
    uint cSceneCutIndex;
};
