# Adding a feature to the performance test

The Performance section of the Benchmark page is built from a registry. A feature that is added to it appears in the "What to
test" selector, the result table, the text copy, the CSV file and the smoke test. No interface code changes.

| File | Holds |
|---|---|
| `src/engine/cost_benchmark.h` | What the interface uses: request, results, `CostBenchmark` |
| `src/engine/cost_features.h` | What a feature sees while it runs: `CostRun` |
| `src/engine/cost_features.cpp` | The features. `Build()` at the end is the registry |
| `src/engine/cost_benchmark.cpp` | Test picture, timing, test thread |

## Steps

1. Write a function in `cost_features.cpp` that creates the pass on `run.Device()` and times it:

   ```cpp
   void RunGlow(CostRun& run) {
       std::wstring error;
       const auto pass = GlowPass::Create(run.Device(), error);
       ID3D11RenderTargetView* rtv = run.Target(run.Request().to);
       if (!pass || !rtv) return run.AddReason(L"Glow", error.empty() ? run.Fail() : error);
       uint64_t i = 0;
       const auto t = run.Time({[&] { return pass->Apply(run.Scaled(++i), rtv); }});
       run.Add(L"Glow", t.empty() ? CostTiming{} : t[0], L"At the output resolution");
   }
   ```

2. Register it in `Build()`: `add(L"glow", L"Glow", L"Effects", RunGlow);`. The id is unique and never changes. A new group name
   creates a new entry in the selector. The optional last argument says in plain words why the feature cannot run on a GPU; it
   must be cheap (no device).
3. Run `moonsr_cost_benchmark_smoke`.

## Rules

- A feature must add at least one result: `Add` with a timing, or `AddReason`. Passing an empty timing to `Add` reports the
  reason by itself (stopped by the time limit, or `Fail()`).
- `Time` gives GPU timestamps per section (median, 95th percentile). Use it for work on one D3D11 device.
- `Sustained` gives the time per step with two in flight. Use it when the work runs on another GPU, another API or another process.
- `perDisplayedFrame` is how often the work runs per displayed frame. The share is `ms * target fps * perDisplayedFrame / 10`.
- Use the real pass with its normal settings. Show differences below the noise as text, not as a number.
- Do not run for long between two `Time` or `Sustained` calls: they are where a stop and the 60 s limit take effect.
