"""Fit and export MoonNR's single-pass luma texture reconstruction filter."""

import argparse
import json
import re
from pathlib import Path

import numpy as np
import scipy
from scipy.ndimage import gaussian_filter, map_coordinates
import torch
from torch import nn


SIZE = 80
WIDTH = 12
HOST_STRENGTH = 1.75 * 0.65 * 0.80
TRAINING_IMAGES = 720
SCALES = (1.25, 1.5, 2.0)
TEXTURES = ("mineral", "woven", "grain", "masonry")
PRESERVE = ("edge", "hud", "ramp", "flat")
SEED = 792241
HOLDOUT_SEED = 792269
Y, X = np.mgrid[:SIZE, :SIZE].astype(np.float32)
X -= (SIZE - 1) / 2
Y -= (SIZE - 1) / 2


def field(rng, radius):
    noise = gaussian_filter(rng.standard_normal(X.shape, dtype=np.float32), radius)
    return noise / max(float(noise.std()), 1e-6)


def texture(rng, kind):
    orientation = rng.uniform(0, 2 * np.pi)
    u = np.cos(orientation) * X + np.sin(orientation) * Y
    v = -np.sin(orientation) * X + np.cos(orientation) * Y
    drift = field(rng, rng.uniform(4.0, 7.0))
    face = field(rng, rng.uniform(1.2, 2.4))
    phase = rng.uniform(0, 2 * np.pi, 2)
    fx, fy = rng.uniform(0.06, 0.24, 2)
    cycle_u = phase[0] + 2 * np.pi * fx * u + 0.35 * drift
    cycle_v = phase[1] + 2 * np.pi * fy * v + 0.42 * drift
    if kind == "mineral":
        detail = 0.75 * face + 0.34 * field(rng, 0.68) + 0.18 * field(rng, 0.40)
    elif kind == "woven":
        warp, weft = np.sin(cycle_u), np.sin(cycle_v)
        detail = warp + 0.70 * weft + 0.42 * warp * weft + 0.17 * face
    elif kind == "grain":
        timber = np.sin(cycle_u + 0.8 * face + 0.7 * np.sin(cycle_v * 0.47))
        detail = 1.22 * timber + 0.28 * np.cos(2 * cycle_u + 0.5 * drift)
        detail += 0.20 * face + 0.14 * field(rng, 0.50)
    elif kind == "masonry":
        bricks = np.floor(cycle_v / (2 * np.pi))
        joints = (np.cos(cycle_v) > 0.88) | (np.cos(cycle_u + np.pi * bricks) > 0.94)
        detail = 0.60 * face + 0.37 * field(rng, 0.75) - 1.25 * joints
    else:
        raise ValueError(kind)
    amount = rng.uniform(0.026, 0.118)
    contrast = np.clip(1 + 0.24 * drift, 0.52, 1.48)
    return np.clip(rng.uniform(0.20, 0.80) + 0.035 * drift + amount * contrast * detail, 0, 1)


def preserve(rng, kind):
    level = rng.uniform(0.14, 0.76)
    angle = rng.uniform(0, 2 * np.pi)
    u = np.cos(angle) * X + np.sin(angle) * Y
    offset = rng.uniform(-9, 9)
    if kind == "edge":
        image = level + rng.uniform(0.09, min(0.66, 1 - level)) * (u > offset)
        return degrade(image, rng.choice(SCALES), rng.uniform(0.33, 0.75))
    if kind == "hud":
        # A panel outline and small upright glyph-like strokes with open counters.
        u, v = X - rng.uniform(-1, 1), Y - rng.uniform(-1, 1)
        panel = (np.abs(u) < 31) & (np.abs(v) < 22)
        rim = panel & ((np.abs(u) > 28) | (np.abs(v) > 20))
        glyph_u = np.mod(u + 27, 8)
        glyph_v = np.mod(v + 17, 11)
        glyph = (np.abs(u) < 25) & (np.abs(v) < 18) & (glyph_u < 6) & (glyph_v < 8)
        glyph &= (glyph_u < 1.6) | (glyph_v < 1.6) | ((glyph_v > 5.7) & (glyph_u < 4.8))
        overlay = rng.uniform(0.12, min(0.73, 1 - level)) * (rim | glyph)
        if rng.random() < 0.25:
            overlay *= -0.6
        image = np.clip(level + overlay, 0, 1)
        return degrade(image, rng.choice((1.0, 1.25, 1.5)), rng.uniform(0.12, 0.55))
    if kind == "ramp":
        image = np.clip(level + rng.uniform(0.001, 0.018) * u, 0, 1)
        return (np.round(image * 255) / 255).astype(np.float32)
    if kind == "flat":
        return np.full_like(X, round(level * 255) / 255)
    raise ValueError(kind)


def resize(image, height, width):
    y = (np.arange(height, dtype=np.float32) + 0.5) * (image.shape[0] / height) - 0.5
    x = (np.arange(width, dtype=np.float32) + 0.5) * (image.shape[1] / width) - 0.5
    y, x = np.meshgrid(y, x, indexing="ij")
    return map_coordinates(image, (y, x), order=1, mode="nearest")


def degrade(image, scale, blur):
    side = round(SIZE / scale)
    softened = gaussian_filter(image.astype(np.float32), blur, mode="nearest")
    return resize(resize(softened, side, side), SIZE, SIZE)


def smoothstep(start, end, value):
    t = np.clip((value - start) / (end - start), 0, 1)
    return t * t * (3 - 2 * t)


def sample_features(image):
    top, bottom = slice(1, -3), slice(3, -1)
    left, right = top, bottom
    inner = slice(2, -2)
    center = image[inner, inner]
    cross = np.stack((image[inner, left], image[inner, right], image[top, inner], image[bottom, inner]))
    diag = np.stack((image[top, left], image[top, right], image[bottom, left], image[bottom, right]))
    outer = np.stack((image[inner, :-4], image[inner, 4:], image[:-4, inner], image[4:, inner]))
    low = np.minimum(center, np.minimum(np.minimum(cross.min(0), diag.min(0)), outer.min(0)))
    high = np.maximum(center, np.maximum(np.maximum(cross.max(0), diag.max(0)), outer.max(0)))
    near_range = np.maximum(center, cross.max(0)) - np.minimum(center, cross.min(0))
    patch_range = high - low
    inverse_range = 1 / np.maximum(patch_range, 0.008)
    axial_span = np.maximum(np.abs(outer[0] - outer[1]), np.abs(outer[2] - outer[3]))
    diagonal_span = np.maximum(np.abs(diag[0] - diag[3]), np.abs(diag[1] - diag[2]))
    straightness = np.maximum(axial_span, diagonal_span) * inverse_range
    near_mean = cross.mean(0)
    diag_mean = diag.mean(0)
    fine = center - (near_mean + 0.25 * (diag_mean - near_mean))
    broad = near_mean - outer.mean(0)
    near_curvature = np.abs(center - 0.5 * (cross[[0, 2]] + cross[[1, 3]]))
    balance = near_curvature.min(0) / np.maximum(near_curvature.max(0), 0.005)
    inputs = np.stack((
        np.clip(np.abs(fine) * 18, 0, 1),
        np.clip(np.abs(broad) * 14, 0, 1),
        np.clip(patch_range * 5, 0, 1),
        straightness,
        near_range * inverse_range,
        np.clip(np.abs(center - diag_mean) * inverse_range, 0, 1),
        (np.abs(fine + broad) - np.abs(fine - broad)) * inverse_range,
        balance,
    ), axis=-1)
    guard = smoothstep(0.012, 0.034, patch_range) * (1 - smoothstep(0.084, 0.20, patch_range))
    guard *= 1 - smoothstep(0.59, 0.86, straightness) * smoothstep(0.011, 0.028, patch_range)
    guard = np.where((near_range < 0.002) | (near_range >= 0.20), 0, guard)
    allowance = 0.12 * patch_range
    limits = np.stack((np.maximum(-0.035, low - center - allowance),
                       np.minimum(0.035, high - center + allowance)), axis=-1)
    return inputs, np.stack((fine, broad), axis=-1), guard, limits


def reconstruction_features(image):
    # Invariant to 90 degree rotations, reflections and contrast inversion.
    inner = slice(2, -2)
    top, bottom = slice(1, -3), slice(3, -1)
    center = image[inner, inner]
    cross = np.stack((image[inner, top], image[inner, bottom], image[top, inner], image[bottom, inner]))
    diag = np.stack((image[top, top], image[top, bottom], image[bottom, top], image[bottom, bottom]))
    outer = np.stack((image[inner, :-4], image[inner, 4:], image[:-4, inner], image[4:, inner]))
    local_low = np.minimum(center, np.minimum(np.minimum(cross.min(0), diag.min(0)), outer.min(0)))
    local_high = np.maximum(center, np.maximum(np.maximum(cross.max(0), diag.max(0)), outer.max(0)))
    near_range = np.maximum(center, cross.max(0)) - np.minimum(center, cross.min(0))
    patch_range = local_high - local_low
    inverse_range = 1 / np.maximum(patch_range, 0.008)
    near_span = np.max(np.abs(cross[[0, 2]] - cross[[1, 3]]), axis=0)
    axial_span = np.max(np.abs(outer[[0, 2]] - outer[[1, 3]]), axis=0)
    diagonal_span = np.max(np.abs(diag[:2] - diag[[3, 2]]), axis=0)
    straightness = np.maximum(axial_span, diagonal_span) * inverse_range
    near_mean = cross.mean(0)
    diag_mean = diag.mean(0)
    fine = center - (near_mean + 0.25 * (diag_mean - near_mean))
    broad = near_mean - outer.mean(0)
    axis_curve = center - 0.5 * (cross[[0, 2]] + cross[[1, 3]])
    diag_curve = 0.5 * (center - 0.5 * (diag[:2] + diag[[3, 2]]))
    directions = np.concatenate((axis_curve, diag_curve), axis=0)
    abs_directions = np.abs(directions)
    directional = (directions * abs_directions).sum(0) / (abs_directions.sum(0) + 0.001)
    directional -= directions.mean(0)
    near_curve = np.abs(axis_curve)
    side_curve = np.abs(2 * cross - center - outer).max(0)
    inputs = np.stack((
        np.clip(np.abs(fine) * 18, 0, 1),
        np.clip(np.abs(broad) * 14, 0, 1),
        np.clip(patch_range * 5, 0, 1),
        straightness,
        near_range * inverse_range,
        np.clip(np.abs(center - diag_mean) * inverse_range, 0, 1),
        (np.abs(fine + broad) - np.abs(fine - broad)) * inverse_range,
        near_curve.min(0) / np.maximum(near_curve.max(0), 0.005),
        np.abs(fine) * inverse_range,
        np.abs(broad) * inverse_range,
        side_curve * 0.5 * inverse_range,
        near_span * inverse_range,
    ), axis=-1)
    opposing = np.concatenate((np.abs(cross[[0, 2]] - cross[[1, 3]]),
                               0.5 * np.abs(diag[:2] - diag[[3, 2]])), axis=0)
    reversal = (abs_directions - 0.5 * opposing).max(0) * inverse_range
    across_x = np.stack((center - cross[0], cross[1] - center, diag[1] - diag[0],
                         diag[3] - diag[2], cross[0] - outer[0], outer[1] - cross[1]))
    across_y = np.stack((center - cross[2], cross[3] - center, diag[2] - diag[0],
                         diag[3] - diag[1], cross[2] - outer[2], outer[3] - cross[3]))
    reversal_x = np.minimum(across_x.max(0), -across_x.min(0))
    reversal_y = np.minimum(across_y.max(0), -across_y.min(0))
    crossed = np.maximum(reversal_x, reversal_y) * inverse_range
    guard = smoothstep(0.009, 0.028, patch_range) * (1 - smoothstep(0.115, 0.265, patch_range))
    guard *= 1 - smoothstep(0.60, 0.88, straightness) * (1 - smoothstep(0.042, 0.24, reversal))
    guard *= smoothstep(0.02, 0.15, crossed)
    guard = np.where((near_range < 0.002) | (near_range >= 0.28), 0, guard)
    allowance = 0.12 * patch_range
    limits = np.stack((np.maximum(-0.035, local_low - center - allowance),
                       np.minimum(0.035, local_high - center + allowance)), axis=-1)
    side = cross - center
    tail_slope = (outer - cross) * np.sign(side)
    span = np.abs(cross[::2] - cross[1::2])
    inv = 1 / np.maximum(span, 0.004)
    slope = np.minimum(np.abs(side[::2]), np.abs(side[1::2])) * inv
    tail = np.maximum(tail_slope[::2], tail_slope[1::2]) * inv
    support = smoothstep(0.08, 0.29, slope) * smoothstep(0.125, 0.36, tail)
    support *= 1 - smoothstep(0.61, 1.20, tail)
    support *= (side[::2] * side[1::2] <= 0) * smoothstep(0.006, 0.041, span)
    flat_axis = np.maximum(np.abs(side[::2]), np.abs(side[1::2]))
    straight = 1 - smoothstep(0.025, 0.183, flat_axis.min(0) * inverse_range)
    stroke = smoothstep(0.062, 0.153, patch_range) * (0.25 + 0.75 * straight)
    guard *= 1 - 0.71 * stroke
    transition = (1.03 * axis_curve * support).sum(0) * smoothstep(0.006, 0.044, crossed)
    transition *= (1 - smoothstep(0.22, 0.42, patch_range)) * (1 - 0.93 * stroke)
    transition = np.clip(transition, -0.032, 0.032)
    transition = np.clip(transition, np.minimum(0, side.min(0)) * 0.65,
                         np.maximum(0, side.max(0)) * 0.65)
    transition[(near_range < 0.002) | (near_range >= 0.28) | (patch_range <= 0.010)] = 0

    return inputs, np.stack((fine, broad, directional), axis=-1), guard, limits, transition


class Filter(nn.Module):
    def __init__(self):
        super().__init__()
        self.hidden = nn.Linear(12, WIDTH)
        self.output = nn.Linear(WIDTH, 3)
        with torch.no_grad():
            self.output.weight.mul_(0.25)
            self.output.bias.copy_(torch.tensor((0.45, 0.30, 0.10)))

    def forward(self, inputs):
        return self.output(self.hidden(inputs).relu())


def apply_gains(gains, band, guard, limits):
    fine = gains[..., 0].clip(0, 2.8) * band[..., 0]
    broad = gains[..., 1].clip(-0.45, 1.65) * band[..., 1]
    directional = gains[..., 2].clip(-0.40, 1.10) * band[..., 2]
    return (fine + broad + directional).clip(limits[..., 0], limits[..., 1]) * guard


def preview_model(filename):
    source = filename.read_text(encoding="utf-8").split("float TextureResidual(", 1)[0]
    numbers = [float(n) for n in re.findall(r"[-+]?[0-9]+\.[0-9]+", source)]
    if len(numbers) != 90:
        raise ValueError("Expected 90 scalar weights in the Lighting Preview include")
    hidden = np.array(numbers[:72], dtype=np.float32).reshape(8, 9)
    output = np.array(numbers[72:], dtype=np.float32).reshape(2, 9)

    def predict(image):
        inputs, bands, guard, limits = sample_features(image)
        vector = np.maximum(inputs @ hidden[:, :8].T + hidden[:, 8], 0)
        gains = vector @ output[:, :8].T + output[:, 8]
        gains = np.clip(gains, [0, -0.45], [2.8, 1.65])
        return (gains * bands).sum(-1).clip(limits[..., 0], limits[..., 1]) * guard

    return predict


def softened(rng, high, scale):
    if scale == 1:
        blur = rng.uniform(0.50, 1.04, 2)
        return gaussian_filter(high.astype(np.float32), blur, mode="nearest")
    if rng.random() < 0.65:
        return degrade(high, scale, rng.uniform(0.35, 0.81))
    # Alternate bilinear sample phases and mildly anisotropic blur.
    blur = rng.uniform(0.38, 0.84, 2)
    high_blurred = gaussian_filter(high.astype(np.float32), blur, mode="nearest")
    offset = rng.uniform(-0.45, 0.45, 2)
    side = round(SIZE / scale)
    taps = (np.arange(side, dtype=np.float32) + 0.5) * SIZE / side - 0.5
    yy, xx = np.meshgrid(taps + offset[0], taps + offset[1], indexing="ij")
    low = map_coordinates(high_blurred, (yy, xx), order=1, mode="nearest")
    taps = (np.arange(SIZE, dtype=np.float32) + 0.5) * side / SIZE - 0.5
    yy, xx = np.meshgrid(taps - offset[0] * side / SIZE, taps - offset[1] * side / SIZE, indexing="ij")
    return map_coordinates(low, (yy, xx), order=1, mode="nearest")


def control(rng, kind):
    if kind in PRESERVE:
        image = preserve(rng, kind)
        if kind in ("edge", "hud") and rng.random() < 0.60:
            image = image.mean() + rng.uniform(0.18, 0.72) * (image - image.mean())
        return image
    if kind == "native_texture":
        return texture(rng, rng.choice(TEXTURES))
    if kind == "thin_line":
        orientation = rng.uniform(0, 2 * np.pi)
        u = np.cos(orientation) * X + np.sin(orientation) * Y
        line = np.clip(0.5 + rng.uniform(0.40, 1.2) - np.abs(u - rng.uniform(-17, 17)), 0, 1)
        return rng.uniform(0.22, 0.70) + rng.uniform(-0.15, 0.15) * line
    if kind == "fine_grid":
        angle = rng.uniform(0, np.pi)
        u = np.cos(angle) * X + np.sin(angle) * Y
        v = -np.sin(angle) * X + np.cos(angle) * Y
        period = rng.uniform(2.5, 5.0)
        mesh = np.minimum(np.abs(np.remainder(u, period) - period * 0.5),
                          np.abs(np.remainder(v, period) - period * 0.5))
        return rng.uniform(0.29, 0.65) + rng.uniform(-0.12, 0.12) * np.clip(1 - mesh, 0, 1)
    raise ValueError(kind)


CONTROL_TYPES = (*PRESERVE, "native_texture", "thin_line", "fine_grid")
TRAIN_SCALES = (1.0, *SCALES)


def make_training(seed):
    rng = np.random.default_rng(seed)
    buffer = [[] for _ in range(7)]
    for i in range(TRAINING_IMAGES):
        group, member = divmod(i, 5)
        if member >= 3:
            kind = CONTROL_TYPES[(2 * group + member - 3) % len(CONTROL_TYPES)]
            low = control(rng, kind)
            high = low
            weight = {"flat": 8., "ramp": 8., "hud": 13., "edge": 12., "thin_line": 7.,
                      "native_texture": 2.7, "fine_grid": 7.}[kind]
        else:
            index = 3 * group + member
            scale_index, texture_index = divmod(index, len(TEXTURES))
            high = texture(rng, TEXTURES[texture_index])
            low = softened(rng, high, TRAIN_SCALES[scale_index % len(TRAIN_SCALES)])
            weight = 1.0
        if i % 5 != 0:
            low = np.round(low * 255) / 255
            if member >= 3:
                high = low
        # A subpixel shift changes the sampling phase of the same material.
        # Match both target detail and the change in restoration across phases.
        dy, dx = rng.uniform(-0.5, 0.5, 2)
        phase = np.array(np.indices(low.shape), dtype=np.float32)
        phase[0] += dy
        phase[1] += dx
        shifted = map_coordinates(low, phase, order=3, mode="reflect").clip(0, 1)
        shifted = np.rint(shifted * 255) / 255
        target_shift = map_coordinates(high, phase, order=3, mode="reflect") if member < 3 else shifted
        features = reconstruction_features(low)
        shifted_features = reconstruction_features(shifted)
        target = high[2:-2, 2:-2] - low[2:-2, 2:-2]
        indices = rng.choice(target.size, 896, replace=False)
        other = target_shift[2:-2, 2:-2] - shifted[2:-2, 2:-2]
        weights = np.full_like(target, weight)
        for store, array, shifted_array in zip(buffer, (*features, target, weights),
                                               (*shifted_features, other, weights)):
            a = array.reshape((-1,) + array.shape[2:])[indices]
            b = shifted_array.reshape((-1,) + array.shape[2:])[indices]
            store.append(np.stack((a, b), axis=1))
    return [torch.from_numpy(np.concatenate(items).astype(np.float32)) for items in buffer]


def fit_model(training, epochs):
    model = Filter()
    optimizer = torch.optim.AdamW(model.parameters(), lr=0.008, weight_decay=0.0005)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(optimizer, epochs, eta_min=0.00030)
    inputs, bands, guard, limits, transition, target, weight = training
    for _ in range(epochs):
        for indices in torch.randperm(len(inputs)).split(12288):
            gains = model(inputs[indices])
            local = apply_gains(gains, bands[indices], guard[indices], limits[indices])
            residual = local + transition[indices] * (1 - .72 * guard[indices])
            predicted = HOST_STRENGTH * residual.clip(-.035, .035)
            error = predicted - target[indices]
            temporal = error[:, 1] - error[:, 0]
            error_loss = error.square().mean(dim=1) + .38 * temporal.square()
            loss = (error_loss * weight[indices, 0]).mean() * 1500
            optimizer.zero_grad(set_to_none=True)
            loss.backward()
            optimizer.step()
        scheduler.step()
    with torch.no_grad():
        for parameter in model.parameters():
            parameter.copy_(parameter.mul(1e7).round().div(1e7))
    return model


def curvature(image):
    return image[1:-1, 1:-1] - 0.25 * (
        image[1:-1, :-2] + image[1:-1, 2:] + image[:-2, 1:-1] + image[2:, 1:-1]
    )


def predict(model, image):
    inputs, bands, guard, limits, transition = reconstruction_features(image)
    with torch.no_grad():
        gains = model(torch.from_numpy(inputs.astype(np.float32))).numpy()
    result = apply_gains(gains, bands, guard, limits)
    return np.clip(result + transition * (1 - 0.72 * guard), -0.035, 0.035)


def scoreboard(model, baseline, holdout_seed):
    generator = np.random.default_rng(holdout_seed)
    novel = np.random.default_rng(holdout_seed + 1)
    names = ("input", "lighting_preview", "learned") if baseline else ("input", "learned")
    groups = {}

    def add_restoration(keys, low, high):
        center = low[2:-2, 2:-2]
        target = high[2:-2, 2:-2]
        values = [center]
        if baseline:
            values.append(np.clip(center + HOST_STRENGTH * baseline(low), 0, 1))
        values.append(np.clip(center + HOST_STRENGTH * predict(model, low), 0, 1))
        expected = curvature(target)
        entries = np.array([(
            np.square(actual - target, dtype=np.float64).mean(),
            np.square(curvature(actual) - expected, dtype=np.float64).mean(),
        ) for actual in values])
        for key in keys:
            groups.setdefault(key, []).append(entries)

    for scale in SCALES:
        for kind in TEXTURES:
            for i in range(32):
                high = texture(generator, kind)
                low = degrade(high, scale, generator.uniform(0.35, 0.81))
                low = np.round(low * 255) / 255
                add_restoration(("all", f"{scale:g}x", kind), low, high)
    for scale in TRAIN_SCALES:
        for kind in TEXTURES:
            for _ in range(20):
                high = texture(novel, kind)
                low = softened(novel, high, scale)
                add_restoration(("mixed_degradation", f"mixed {scale:g}x"), low, high)

    preservation = {}
    for kind in CONTROL_TYPES:
        rng = generator if kind in PRESERVE else novel
        prior, learned = [], []
        for _ in range(64):
            image = preserve(rng, kind) if kind in PRESERVE else control(rng, kind)
            image = np.round(image * 255) / 255
            if baseline:
                prior.append(HOST_STRENGTH * baseline(image))
            learned.append(HOST_STRENGTH * predict(model, image))
        controls = {"learned": summarize_change(learned)}
        if baseline:
            controls["lighting_preview"] = summarize_change(prior)
        preservation[kind] = controls

    return {
        "seed": SEED,
        "holdout_seed": holdout_seed,
        "training_images": TRAINING_IMAGES,
        "host_strength": HOST_STRENGTH,
        "held_out_texture_images": 384,
        "held_out_mixed_degradation_images": 320,
        "held_out_preservation_images": 64 * len(CONTROL_TYPES),
        "restoration": {key: dict(zip(names, [
            dict(zip(("luma_rmse", "curvature_rmse"), row))
            for row in np.sqrt(np.mean(samples, axis=0)).round(7).tolist()
        ])) for key, samples in groups.items()},
        "preservation": preservation,
    }


def summarize_change(changes):
    absolute = np.abs(np.concatenate(changes)).ravel()
    nonzero = absolute[absolute > 0]
    return {
        "absolute_change_rms": round(float(np.sqrt(np.mean(absolute ** 2))), 7),
        "absolute_change_max": round(float(absolute.max()), 7),
        "absolute_change_p99": round(float(np.quantile(absolute, 0.99)), 7),
        "active_fraction": round(nonzero.size / absolute.size, 7),
    }


def hlsl_vector(values):
    return "float4(" + ", ".join(f"{float(w):.7f}" for w in values) + ")"


def export(model, filename):
    hidden_w = model.hidden.weight.detach().numpy()
    hidden_b = model.hidden.bias.detach().numpy()
    out_w = model.output.weight.detach().numpy()
    out_b = model.output.bias.detach().numpy()
    source = ["""// MoonNR's learned directional texture reconstruction.
// Weights generated by train_shader_nr_texture.py. Tap() and Spread() are supplied by the caller.
#ifndef MOONSR_SHADER_NR_TEXTURE_HLSLI
#define MOONSR_SHADER_NR_TEXTURE_HLSLI

float3 MoonNRTextureGains(float4 a, float4 b, float4 c) {
    float4 h0;
    float4 h1;
    float4 h2;"""]
    for i in range(WIDTH):
        name = f"h{i // 4}.{'xyzw'[i % 4]}"
        source.append(f"    {name} = dot(a, {hlsl_vector(hidden_w[i, :4])}) +")
        source.append(f"           dot(b, {hlsl_vector(hidden_w[i, 4:8])}) +")
        source.append(f"           dot(c, {hlsl_vector(hidden_w[i, 8:])}) {hidden_b[i]:+.7f};")
    source.extend(("    h0 = max(h0, 0);", "    h1 = max(h1, 0);", "    h2 = max(h2, 0);", "    return float3("))
    for i in range(3):
        source.append(f"        dot(h0, {hlsl_vector(out_w[i, :4])}) +")
        source.append(f"        dot(h1, {hlsl_vector(out_w[i, 4:8])}) +")
        source.append(f"        dot(h2, {hlsl_vector(out_w[i, 8:])}) {out_b[i]:+.7f}{',' if i < 2 else ');'}")
    source.append("}" + HLSL_FILTER)
    filename.write_text("\n".join(source), encoding="utf-8", newline="\n")


HLSL_FILTER = """

// The caller supplies center luma and the left, right, up and down taps at radius one.
float TextureResidual(float2 p, float center, float4 neighbours) {
    float nearRange = Spread(center, neighbours);
    if (nearRange < .002 || nearRange >= .28) return 0;

    float4 diag = float4(Tap(p + float2(-1, -1)), Tap(p + float2(1, -1)),
                         Tap(p + float2(-1, 1)), Tap(p + float2(1, 1)));
    float4 outer = float4(Tap(p - float2(2, 0)), Tap(p + float2(2, 0)),
                          Tap(p - float2(0, 2)), Tap(p + float2(0, 2)));
    float4 low4 = min(min(neighbours, diag), outer);
    float4 high4 = max(max(neighbours, diag), outer);
    float localLow = min(center, min(min(low4.x, low4.y), min(low4.z, low4.w)));
    float localHigh = max(center, max(max(high4.x, high4.y), max(high4.z, high4.w)));
    float patchRange = localHigh - localLow;
    if (patchRange <= .010 || patchRange >= .44) return 0;

    float inverseRange = rcp(max(patchRange, .008));
    float2 nearSpan = abs(neighbours.xz - neighbours.yw);
    float2 axisSpan = abs(outer.xz - outer.yw);
    float2 diagSpan = abs(diag.xy - diag.wz);
    float2 spans = max(axisSpan, diagSpan);
    float straightness = max(spans.x, spans.y) * inverseRange;
    float2 axisCurve = center - .5 * (neighbours.xz + neighbours.yw);
    float2 diagCurve = .5 * (center - .5 * (diag.xy + diag.wz));
    float4 directions = float4(axisCurve, diagCurve);
    float4 absDirections = abs(directions);
    float2 axisAbs = absDirections.xy;

    // A monotonic transition lacks a local reversal even when its curvature is high.
    float4 reversals = absDirections - float4(nearSpan * .5, diagSpan * .25);
    float2 reversalMax = max(reversals.xy, reversals.zw);
    float reversal = max(reversalMax.x, reversalMax.y) * inverseRange;
    float2 fromLeftUp = center - neighbours.xz;
    float2 toRightDown = neighbours.yw - center;
    float2 upperLeft = diag.yz - diag.xx;
    float2 lowerRight = diag.ww - diag.zy;
    float2 fromOuter = neighbours.xz - outer.xz;
    float2 toOuter = outer.yw - neighbours.yw;
    float2 stepHigh = max(max(fromLeftUp, toRightDown), max(upperLeft, lowerRight));
    float2 stepLow = min(min(fromLeftUp, toRightDown), min(upperLeft, lowerRight));
    float2 crossed = min(max(stepHigh, max(fromOuter, toOuter)), -min(stepLow, min(fromOuter, toOuter)));
    float guard = smoothstep(.009, .028, patchRange) * (1 - smoothstep(.115, .265, patchRange));
    guard *= 1 - smoothstep(.60, .88, straightness) * (1 - smoothstep(.042, .24, reversal));
    // Require a sign change across the patch to exclude monotonic geometry and ramps.
    guard *= smoothstep(.02, .15, max(crossed.x, crossed.y) * inverseRange);
    // A softened transition has slopes on both sides of the center and
    // a gradual shoulder beyond at least one of them. Reconstruct that
    // shoulder only inside the range of the two immediate neighbours.
    float4 side = neighbours - center;
    float4 next = outer - neighbours;
    float2 inv = rcp(max(nearSpan, .004));
    float2 slope = min(abs(side.xz), abs(side.yw)) * inv;
    float2 tail = max(next.xz * sign(side.xz), next.yw * sign(side.yw)) * inv;
    float2 support = smoothstep(.08, .29, slope) * smoothstep(.125, .36, tail);
    support *= 1 - smoothstep(.61, 1.20, tail);
    support *= step(side.xz * side.yw, 0) * smoothstep(.006, .041, nearSpan);
    // Repeated, straight strokes are poor candidates for added relief.
    float2 flatAxis = max(abs(side.xz), abs(side.yw));
    float straightStroke = 1 - smoothstep(.025, .183, min(flatAxis.x, flatAxis.y) * inverseRange);
    float thinStroke = smoothstep(.062, .153, patchRange) * (.25 + .75 * straightStroke);
    guard *= 1 - .71 * thinStroke;
    float2 shoulder = 1.03 * axisCurve * support;
    float textured = smoothstep(.006, .044, max(crossed.x, crossed.y) * inverseRange);
    float resolve = (shoulder.x + shoulder.y) * textured * (1 - smoothstep(.22, .42, patchRange));
    resolve *= 1 - .93 * thinStroke;
    resolve = clamp(resolve, -.032, .032);
    float within = .68 * min(patchRange, nearRange);
    float lo = min(min(side.x, side.y), min(side.z, side.w));
    float hi = max(max(side.x, side.y), max(side.z, side.w));
    resolve = clamp(resolve, max(-within, min(0, lo) * .65), min(within, max(0, hi) * .65));

    if (guard <= 0) return resolve;

    float nearMean = dot(neighbours, .25);
    float diagMean = dot(diag, .25);
    float fine = center - lerp(nearMean, diagMean, .25);
    float broad = nearMean - dot(outer, .25);
    // Even curvature selects the locally strongest direction without a discontinuous switch.
    float directional = dot(directions, absDirections) / (dot(absDirections, 1.) + .001)
                      - dot(directions, .25);
    float4 sideCurve = abs(2 * neighbours - center - outer);
    float sideMax = max(max(sideCurve.x, sideCurve.y), max(sideCurve.z, sideCurve.w));
    float4 a = float4(saturate(abs(fine) * 18), saturate(abs(broad) * 14),
                      saturate(patchRange * 5), straightness);
    float4 b = float4(nearRange * inverseRange, saturate(abs(center - diagMean) * inverseRange),
                      (abs(fine + broad) - abs(fine - broad)) * inverseRange,
                      min(axisAbs.x, axisAbs.y) / max(max(axisAbs.x, axisAbs.y), .005));
    float4 c = float4(abs(fine), abs(broad), sideMax * .5, max(nearSpan.x, nearSpan.y)) * inverseRange;
    float3 gains = clamp(MoonNRTextureGains(a, b, c), float3(0, -.45, -.40), float3(2.8, 1.65, 1.10));
    float residual = dot(gains, float3(fine, broad, directional));
    float allowance = .12 * patchRange;
    float restored = clamp(residual, max(-.035, localLow - center - allowance),
                           min(.035, localHigh - center + allowance)) * guard;
    return clamp(restored + resolve * (1 - .72 * guard), -.035, .035);
}

#endif
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--epochs", type=int, default=32)
    parser.add_argument("--baseline-shader", type=Path,
                        help="Score the original Lighting Preview include at the same host strength")
    parser.add_argument("--development-score", action="store_true", help="Score a separate development seed without writing outputs")
    args = parser.parse_args()
    if args.epochs < 1:
        parser.error("--epochs must be positive")
    torch.set_num_threads(4)
    torch.use_deterministic_algorithms(True)
    torch.manual_seed(SEED)
    model = fit_model(make_training(SEED), args.epochs)
    baseline = preview_model(args.baseline_shader) if args.baseline_shader else None
    results = scoreboard(model, baseline, SEED + 1 if args.development_score else HOLDOUT_SEED)
    results["epochs"] = args.epochs
    results["versions"] = {"numpy": np.__version__, "scipy": scipy.__version__, "torch": torch.__version__}
    if not args.development_score:
        args.output.mkdir(parents=True, exist_ok=True)
        export(model, args.output / "shader_nr_texture.hlsli")
        (args.output / "texture_validation.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"restoration": results["restoration"]["all"], "preservation": results["preservation"]}, indent=2))


if __name__ == "__main__":
    main()
