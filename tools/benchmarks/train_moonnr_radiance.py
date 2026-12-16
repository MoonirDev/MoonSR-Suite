"""Train a compact diffuse- and specular-residual model from independent Cycles pairs."""

import argparse
import csv
from pathlib import Path

import numpy as np
from PIL import Image
import torch
from torch import nn
from torch.nn import functional as F

HERE = Path(__file__).resolve().parent
LUMA = np.array([.2126, .7152, .0722], dtype=np.float32)
DIAGONAL = 0.7071067811865475
DIRECTIONS = ((1, 0), (DIAGONAL, DIAGONAL), (0, 1), (-DIAGONAL, DIAGONAL),
              (-1, 0), (-DIAGONAL, -DIAGONAL), (0, -1), (DIAGONAL, -DIAGONAL))
RADII = (1, 2, 4)
CAP = np.array([.046, .046, .046, .056], dtype=np.float32)


def smoothstep(lo, hi, x):
    t = np.clip((x - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def light_grid(image):
    height = 90
    width = round(image.shape[1] * height / image.shape[0])
    filt = Image.Resampling.BOX if height <= image.shape[0] else Image.Resampling.BILINEAR
    channels = (np.asarray(Image.fromarray(x).resize((width, height), filt))
                for x in np.moveaxis(image, -1, 0))
    return np.stack(tuple(channels), axis=-1)


def sample(grid, dx, dy):
    # Pixel centers match the HLSL UV sampling convention. Clamp offset taps.
    h, w = grid.shape[:2]
    x0, y0 = int(np.floor(dx)), int(np.floor(dy))
    tx, ty = np.float32(dx - x0), np.float32(dy - y0)
    x, y = np.arange(w), np.arange(h)[:, None]
    x0, x1 = np.clip(x + x0, 0, w - 1), np.clip(x + x0 + 1, 0, w - 1)
    y0, y1 = np.clip(y + y0, 0, h - 1), np.clip(y + y0 + 1, 0, h - 1)
    a = grid[y0, x0] * (1 - tx) + grid[y0, x1] * tx
    b = grid[y1, x0] * (1 - tx) + grid[y1, x1] * tx
    return a * (1 - ty) + b * ty


def chromaticity(rgb, luma):
    return np.stack((rgb[..., 0] - rgb[..., 1], rgb[..., 2] - rgb[..., 1]), -1) / (.10 + luma[..., None])


def make_features(center):
    y = center @ LUMA
    peak = center.max(-1)
    chroma = chromaticity(center, y)
    features = [center, (peak - center.min(-1))[..., None]]
    activity = np.zeros_like(y)
    for radius in RADII:
        ring = np.stack([sample(center, radius * dx, radius * dy) for dx, dy in DIRECTIONS])
        ring_y = ring @ LUMA
        d = ring_y - y
        color_difference = chromaticity(ring, ring_y) - chroma
        weight = 1 / (1 + 16 * np.sum(color_difference**2, -1))
        similar = ((ring - center) * weight[..., None]).sum(0) / (1.e-4 + weight.sum(0)[..., None])
        mean = (ring - center).mean(0)
        rms = np.sqrt((d**2).mean(0))
        opposite = abs(d[:4] - d[4:]).mean(0)
        features.extend((mean, abs(d).mean(0)[..., None],
                         np.stack((d.min(0), d.max(0), rms, opposite), -1),
                         similar, weight.mean(0)[..., None]))
        activity = np.maximum(activity, rms)
    activity = smoothstep(.002, .018, activity)
    specular_peak = 1 - smoothstep(.74, .98, peak)
    gate = np.stack((activity, activity, activity, activity * specular_peak), -1)
    return np.concatenate(features, -1).astype('f'), gate.astype('f')


def partition(seed):
    if seed < 0 or 32 <= seed < 48 or seed >= 224:
        return 'excluded'
    if seed % 11 == 7:
        return 'test'
    if seed % 11 == 4:
        return 'validation'
    return 'train'


def read_pairs(folders, selected=('train', 'validation', 'test')):
    groups = {name: [] for name in ('train', 'validation', 'test')}
    for folder in folders:
        for path in sorted(folder.glob('*.npz'), key=lambda item: int(item.stem)):
            with np.load(path, allow_pickle=False) as pair:
                seed = int(pair['seed'])
                split = partition(seed)
                if split not in selected or bool(pair.get('evaluation_only', False)):
                    continue
                images = [np.clip(pair[key].astype('f'), 0, 1) for key in ('rgb', 'diffuse', 'reference')]
                native_material = Image.fromarray(pair['material'])
            base, diffuse, ref = [light_grid(image) for image in images]
            material = np.asarray(native_material.resize(base.shape[:2][::-1], Image.Resampling.NEAREST))
            features, gate = make_features(base)
            diffuse_delta = diffuse - base
            gloss = (ref - diffuse) @ LUMA
            target = np.concatenate((diffuse_delta, gloss[..., None]), -1)
            groups[split].append((folder.name, seed, features, gate, base, diffuse, ref, target, material))
        print('loaded', folder.name, {key: len(value) for key, value in groups.items()}, flush=True)
    return groups


def flatten(pairs, maximum, rng):
    joined = [[], [], []]
    for _, _, feature, gate, _, _, _, target, _ in pairs:
        features = feature.reshape(-1, feature.shape[-1])
        picks = rng.choice(len(features), min(maximum, len(features)), replace=False)
        for acc, data in zip(joined, (features, gate.reshape(-1, 4), target.reshape(-1, 4))):
            acc.append(data[picks])
    return [np.concatenate(group) for group in joined]


def normalize(x, lo, hi):
    span = np.maximum(hi - lo, .025)
    overflow = np.maximum(lo - x, x - hi)
    fade = np.clip(1 - (overflow / np.maximum(.055, .45 * span)).max(-1), 0, 1)
    x = (np.clip(x, lo, hi) - (lo + hi) * .5) * (2 / span)
    return x.astype('f'), fade.astype('f')


def envelope(raw, gate):
    cap = raw.new_tensor(CAP)
    return gate * torch.clamp(raw / 32., -cap, cap)


def prepare(flat, lo, hi):
    features, gate, target = flat
    x, fade = normalize(features, lo, hi)
    return [torch.from_numpy(a) for a in (x, gate * fade[..., None], target)]


def fit(train, validation, steps):
    features, gate, target = train
    model = nn.Sequential(nn.Linear(40, 28), nn.ReLU(), nn.Linear(28, 20), nn.ReLU(), nn.Linear(20, 4))
    optimizer = torch.optim.AdamW(model.parameters(), lr=.002, weight_decay=.01)
    luma = features.new_tensor(LUMA)
    best, checkpoint = float('inf'), None
    for step in range(1, steps + 1):
        idx = torch.randint(len(features), (1024,))
        bx, bg, bt = features[idx], gate[idx], target[idx]
        pred = envelope(model(bx), bg)
        err = (pred - bt) * 32
        diffuse = F.smooth_l1_loss(err[..., :3], torch.zeros_like(err[..., :3]), beta=.22)
        gloss = F.smooth_l1_loss(err[..., 3], torch.zeros_like(err[..., 3]), beta=.22)
        combined = err[..., :3] @ luma + err[..., 3]
        combined = F.smooth_l1_loss(combined, torch.zeros_like(combined), beta=.25)
        loss = diffuse + .35 * gloss + .45 * combined
        optimizer.zero_grad(set_to_none=True)
        loss.backward()
        optimizer.step()
        if step == int(.70 * steps):
            optimizer.param_groups[0]['lr'] *= .35
        if step % 100 == 0 or step == steps:
            with torch.inference_mode():
                val_x, val_gate, val_target = validation
                val_e = envelope(model(val_x), val_gate) - val_target
                val_diffuse = val_e[:, :3].abs().mean()
                val_full = (val_e[:, :3] @ luma + val_e[:, 3]).abs().mean()
                score = float(val_diffuse + .45 * val_full)
            if score < best:
                best = score
                checkpoint = {key: value.detach().clone() for key, value in model.state_dict().items()}
            print(f'step {step} loss {loss.item():.4f} val diffuse {val_diffuse * 255:.3f} full {val_full * 255:.3f}',
                  flush=True)
    model.load_state_dict(checkpoint)
    return model.eval()


def affine_model(train):
    x, gate, target = train
    aug = torch.cat((x, torch.ones_like(x[:, :1])), -1)
    weights = []
    for channel in range(target.shape[1]):
        a = aug * gate[:, channel:channel + 1]
        b = target[:, channel]
        ridge = torch.eye(a.shape[1]) * 3.
        w = torch.linalg.solve(a.T @ a + ridge, a.T @ b)
        weights.append(w)
    w = torch.stack(weights, -1)
    return lambda samples: (samples @ w[:-1] + w[-1]) * 32


def write_evaluation(path, pairs, models, lo, hi):
    with path.open('w', newline='') as file:
        out = csv.writer(file)
        out.writerow(('set', 'seed', 'mode', 'region', 'pixels', 'diffuse_rgb_mae', 'diffuse_y_mae',
                      'full_y_mae', 'y_signed_error', 'change_y_rms'))
        for source, seed, features, gate, base, diffuse, reference, _, material in pairs:
            h, w = base.shape[:2]
            x, confidence = normalize(features.reshape(-1, 40), lo, hi)
            x = torch.from_numpy(x)
            g = torch.from_numpy(gate.reshape(-1, 4) * confidence[:, None])
            diffuse_y = diffuse @ LUMA
            ref_y = reference @ LUMA
            input_y = base @ LUMA
            diffuse_change = diffuse_y - input_y
            masks = {'all': np.ones((h, w), bool), 'diffuse_lift': diffuse_change > 4 / 255,
                     'diffuse_shade': diffuse_change < -4 / 255, 'gloss': ref_y - diffuse_y > 4 / 255,
                     'face': np.isin(material, [3, 7]), 'metal_glass': np.isin(material, [5, 6]),
                     'flat_reference': (abs(diffuse_change) < 1 / 255) & (abs(ref_y - diffuse_y) < 1 / 255)}
            for name, fn in models:
                pred = envelope(fn(x), g).numpy().reshape(h, w, 4)
                corrected = np.clip(base + pred[..., :3], 0, 1)
                y = corrected @ LUMA
                full = np.clip(y + pred[..., 3], 0, 1)
                for region, mask in masks.items():
                    if mask.sum() < 20:
                        continue
                    values = (abs((corrected - diffuse)[mask]).mean(), abs((y - diffuse_y)[mask]).mean(),
                              abs((full - ref_y)[mask]).mean(), (full - ref_y)[mask].mean(),
                              np.sqrt(((full - input_y)[mask]**2).mean()))
                    out.writerow((source, seed, name, region, int(mask.sum()), *[float(v * 255) for v in values]))


FEATURES = '''// Pair each direction with its opposite. Diagonals have equal physical reach.
static const float3 RadianceLuma = float3(.2126, .7152, .0722);
static const float2 RadianceAxes[4] = {
    float2(1, 0), float2(.7071067812, .7071067812),
    float2(0, 1), float2(-.7071067812, .7071067812)
};

float2 RadianceChroma(float3 rgb, float y) {
    return (rgb.rb - rgb.g) / (.10 + y);
}

void RadianceRing(Texture2D<float4> grid, SamplerState linearClamp, float2 uv,
                  float2 step, float3 center, float y, float2 chroma,
                  out float4 average, out float4 range, out float4 similar) {
    float3 sum = 0, matched = 0;
    float weightSum = 0, l1 = 0, l2 = 0, opposition = 0;
    float minDiff = 1, maxDiff = -1;
    [unroll] for (int d = 0; d < 4; ++d) {
        float2 offset = step * RadianceAxes[d];
        float3 a = saturate(grid.SampleLevel(linearClamp, uv + offset, 0).rgb);
        float3 b = saturate(grid.SampleLevel(linearClamp, uv - offset, 0).rgb);
        float ya = dot(a, RadianceLuma), yb = dot(b, RadianceLuma);
        float da = ya - y, db = yb - y;
        float2 ka = RadianceChroma(a, ya) - chroma, kb = RadianceChroma(b, yb) - chroma;
        float wa = rcp(1 + 16 * dot(ka, ka)), wb = rcp(1 + 16 * dot(kb, kb));
        sum += (a - center) + (b - center);
        matched += (a - center) * wa + (b - center) * wb;
        weightSum += wa + wb;
        minDiff = min(minDiff, min(da, db));
        maxDiff = max(maxDiff, max(da, db));
        l1 += abs(da) + abs(db);
        l2 += da * da + db * db;
        opposition += abs(da - db);
    }
    average = float4(sum, l1) * .125;
    range = float4(minDiff, maxDiff, sqrt(l2 * .125), opposition * .25);
    similar = float4(matched / (.0001 + weightSum), weightSum * .125);
}

float RadianceMax4(float4 x) {
    return max(max(x.x, x.y), max(x.z, x.w));
}

float4 NormalizeRadiance(float4 x, float4 lo, float4 hi, inout float distance) {
    float4 span = max(hi - lo, .025);
    float4 overflow = max(lo - x, x - hi);
    distance = max(distance, RadianceMax4(overflow / max(.055, .45 * span)));
    return (clamp(x, lo, hi) - .5 * (lo + hi)) * (2 / span);
}
'''


def vec(values):
    return 'float4(' + ', '.join(f'{float(x):.9f}' for x in values) + ')'


def emit(path, weights):
    lines = ['// Generated by tools/benchmarks/train_moonnr_radiance.py. Trained only on independent Cycles pairs.',
             '#ifndef MOONNR_RADIANCE_HLSLI', '#define MOONNR_RADIANCE_HLSLI', '', FEATURES,
             '// The grid is original display-referred RGB. Return signed diffuse RGB',
             '// correction and an optional signed specular-luma correction in alpha.',
             'float4 PredictRadiance(Texture2D<float4> grid, SamplerState linearClamp,',
             '                       float2 uv, float2 invGrid) {',
             '    float3 center = saturate(grid.SampleLevel(linearClamp, uv, 0).rgb);',
             '    float y = dot(center, RadianceLuma);',
             '    float peak = max(center.r, max(center.g, center.b));',
             '    float2 chroma = RadianceChroma(center, y);',
             '    float4 f0 = float4(center, peak - min(center.r, min(center.g, center.b)));']
    for i, radius in enumerate((1, 2, 4)):
        features = ', '.join(f'f{3 * i + j}' for j in (1, 2, 3))
        lines.append(f'    float4 {features};')
        lines.append(f'    RadianceRing(grid, linearClamp, uv, {radius}.0 * invGrid, center, y, chroma, {features});')
    lines += ['    float activity = smoothstep(.002, .018, max(f2.z, max(f5.z, f8.z)));',
              '    float specularPeak = 1 - smoothstep(.74, .98, peak);',
              '    float distance = 0;']
    inputs = []
    for i, (lo, hi) in enumerate(zip(weights['lo'].reshape(-1, 4), weights['hi'].reshape(-1, 4))):
        inputs.append(f'a{i}')
        lines.append(f'    float4 a{i} = NormalizeRadiance(f{i}, {vec(lo)}, {vec(hi)}, distance);')
    for name, layer in (('h', 0), ('k', 2), ('o', 4)):
        outputs = []
        for index, (row, bias) in enumerate(zip(weights[f'{layer}.weight'], weights[f'{layer}.bias'])):
            terms = '\n        + '.join(f'dot({v}, {vec(w)})' for v, w in zip(inputs, row.reshape(-1, 4)))
            expr = f'{bias:.9f}\n        + {terms}'
            expr = f'max(0, {expr})' if name != 'o' else expr
            lines.append(f'    float {name}{index} = {expr};')
            outputs.append(f'{name}{index}')
        inputs = ['float4(' + ', '.join(outputs[i:i + 4]) + ')' for i in range(0, len(outputs), 4)]
    lines += ['    const float4 cap = float4(.046, .046, .046, .056);',
              '    float4 pred = clamp(float4(o0, o1, o2, o3) / 32, -cap, cap);',
              '    pred.a *= specularPeak;',
              '    return pred * (activity * saturate(1 - distance));', '}', '', '#endif', '']
    path.write_text('\n'.join(lines), encoding='ascii')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--steps', type=int, default=1700)
    parser.add_argument('--threads', type=int, choices=(1, 2, 3, 4), default=4)
    parser.add_argument('--output', type=Path, default=HERE)
    parser.add_argument('closeups', type=Path)
    parser.add_argument('scenes', type=Path)
    parser.add_argument('--skip-test', action='store_true', help='train and check validation before opening test images')
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True, parents=True)
    torch.set_num_threads(args.threads)
    torch.set_num_interop_threads(1)
    torch.manual_seed(608119)
    rng = np.random.default_rng(58241)
    folders = args.closeups, args.scenes
    groups = read_pairs(folders, selected=('train', 'validation'))
    train = flatten(groups['train'], 1152, rng)
    valid = flatten(groups['validation'], 2048, rng)
    lo, hi = np.quantile(train[0], [.003, .997], axis=0).astype('f')
    train = prepare(train, lo, hi)
    valid = prepare(valid, lo, hi)
    model = fit(train, valid, args.steps)
    affine = affine_model(train)
    models = [('input', lambda x: torch.zeros_like(x[:, :4])), ('affine', affine),
              ('diffuse_only', lambda x: model(x) * x.new_tensor([1, 1, 1, 0])), ('radiance', model)]
    splits = ['validation']
    if not args.skip_test:
        splits.append('test')
        groups['test'] = read_pairs(folders, selected=('test',))['test']
    with torch.inference_mode():
        for split in splits:
            write_evaluation(args.output / (split + '.csv'), groups[split], models, lo, hi)
    params = {key: tensor.detach().numpy() for key, tensor in model.state_dict().items()}
    emit(args.output / 'shader_nr_radiance.hlsli', dict(lo=lo, hi=hi, **params))
    with (args.output / 'split.csv').open('w', newline='') as file:
        out = csv.writer(file)
        out.writerow(('partition', 'set', 'seed'))
        for split, pairs in groups.items():
            out.writerows((split, source, seed) for source, seed, *_ in pairs)


if __name__ == '__main__':
    main()
