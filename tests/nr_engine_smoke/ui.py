"""Exercise MoonNR's hit targets and keyboard controls with isolated settings."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def check(exe, root, runtime, focus, keys, expected, *, enhance_faces=None, moon_model=None, texture_upscaling=None):
    config = root / "MoonSR" / "settings.ini"
    settings = f"[Neural]\nRuntime={runtime}\nPasses=3\nPreset=1\nShaderPreset=2\n"
    additional = dict(EnhanceFaces=enhance_faces, MoonModel=moon_model, NeuralTextureUpscaling=texture_upscaling)
    for key, value in additional.items():
        if value is not None:
            settings += f"{key}={int(value)}\n"
    config.write_text(settings, encoding="utf-16")
    status = root / f"state-{runtime}.txt"
    subprocess.run(
        [exe, "--test-page", "neural", "--test-status-file", status, "--test-seconds", "2",
         "--test-effects", "0", "--test-models-dir", root / "models", "--test-focus", focus,
         "--test-keys", keys],
        env=dict(os.environ, LOCALAPPDATA=str(root)), check=True, timeout=20,
    )
    fields = dict(line.split("=", 1) for line in status.read_text(encoding="utf-8").splitlines() if "=" in line)
    expected_fields = dict(
        nrRuntimes="2", nrVendorPreset="1", nrPasses="3", nrPassesHit="true",
        nrMoonModel="1", nrTextureUpscaling="false", nrTextureUpscalingHit="false",
    )
    expected_fields.update(expected)
    for key, value in expected_fields.items():
        if fields.get(key) != value:
            raise RuntimeError(f"Starting runtime {runtime}, {key} expected {value}, got {fields.get(key)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("exe", type=Path, help="path to the built MoonSR.exe")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="moonsr-nr-ui-") as folder:
        root = Path(folder)
        (root / "MoonSR").mkdir()
        shader = dict(
            nrRuntime="0", nrQualityHit="true", nrNetworkHit="false", nrModels="false",
            nrEnhanceFaces="true", nrEnhanceFacesHit="true", nrMoonModelHit="true",
        )
        vendor = dict(
            nrRuntime="1", nrQualityHit="false", nrNetworkHit="true", nrModels="true",
            nrEnhanceFaces="false", nrEnhanceFacesHit="false", nrMoonModelHit="false",
        )
        check(
            args.exe, root, 0, "nrruntime", "END",
            dict(vendor, nrQuality="2", nrMoonModel="2", nrTextureUpscaling="true"),
            enhance_faces=False, moon_model=2, texture_upscaling=True,
        )
        check(
            args.exe, root, 1, "nrruntime", "HOME",
            dict(
                shader, nrQuality="2", nrEnhanceFaces="false", nrMoonModel="2",
                nrTextureUpscaling="true", nrTextureUpscalingHit="true",
            ),
            enhance_faces=False, moon_model=2, texture_upscaling=True,
        )
        check(args.exe, root, 2, "nrquality", "HOME", dict(shader, nrQuality="0"))
        check(
            args.exe, root, 0, "nrintensity", "TAB,TAB,TAB,SPACE",
            dict(shader, nrQuality="2", nrEnhanceFaces="false"),
        )
        check(
            args.exe, root, 0, "nrruntime", "TAB,END",
            dict(shader, nrQuality="2", nrMoonModel="2", nrTextureUpscalingHit="true"),
        )
        check(
            args.exe, root, 0, "nrmodel", "END,TAB,SPACE",
            dict(shader, nrQuality="2", nrMoonModel="2", nrTextureUpscaling="true", nrTextureUpscalingHit="true"),
        )
        check(
            args.exe, root, 0, "nrmodel", "HOME",
            dict(shader, nrQuality="2", nrTextureUpscaling="true"), moon_model=2, texture_upscaling=True,
        )
        check(
            args.exe, root, 0, "nrreset", "ENTER",
            dict(shader, nrQuality="0", nrVendorPreset="0", nrPasses="1"),
            enhance_faces=False, moon_model=2, texture_upscaling=True,
        )
    print("MoonNR runtime, model, face and texture controls passed keyboard and visibility checks.")
