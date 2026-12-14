"""Exercise MoonNR's actual dropdown hit targets with an isolated settings file."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def check(exe, root, runtime, focus, keys, expected):
    config = root / "MoonSR" / "settings.ini"
    config.write_text(f"[Neural]\nRuntime={runtime}\nPasses=3\nPreset=1\nShaderPreset=2\n", encoding="utf-16")
    status = root / f"state-{runtime}.txt"
    subprocess.run(
        [exe, "--test-page", "neural", "--test-status-file", status, "--test-seconds", "2",
         "--test-effects", "0", "--test-models-dir", root / "models", "--test-focus", focus,
         "--test-keys", keys],
        env=dict(os.environ, LOCALAPPDATA=str(root)), check=True, timeout=20,
    )
    fields = dict(line.split("=", 1) for line in status.read_text(encoding="utf-8").splitlines() if "=" in line)
    for key, value in dict(nrRuntimes="2", nrVendorPreset="1", nrPasses="3", nrPassesHit="true", **expected).items():
        if fields.get(key) != value:
            raise RuntimeError(f"Starting runtime {runtime}, {key} expected {value}, got {fields.get(key)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("exe", type=Path, help="path to the built MoonSR.exe")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="moonsr-nr-ui-") as folder:
        root = Path(folder)
        (root / "MoonSR").mkdir()
        shader = dict(nrRuntime="0", nrQualityHit="true", nrNetworkHit="false", nrModels="false")
        vendor = dict(nrRuntime="1", nrQualityHit="false", nrNetworkHit="true", nrModels="true")
        check(args.exe, root, 0, "nrruntime", "END", dict(vendor, nrQuality="2"))
        check(args.exe, root, 1, "nrruntime", "HOME", dict(shader, nrQuality="2"))
        check(args.exe, root, 2, "nrquality", "HOME", dict(shader, nrQuality="0"))
    print("Runtime switching, preset isolation, quality, model visibility and pass hit targets passed.")
