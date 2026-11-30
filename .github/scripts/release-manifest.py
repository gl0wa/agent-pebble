"""Generate and verify the firmware release manifests and their assets."""

import argparse
import hashlib
import json
import re
from pathlib import Path

BOARDS = {
    "ws_amoled_175c": ("Waveshare 1.75C AMOLED", "ESP32-S3"),
    "m5_cores3": ("M5Stack CoreS3 SE", "ESP32-S3"),
    "m5_core2": ("M5Stack Core2 v1.0", "ESP32"),
    "m5_core2_v11": ("M5Stack Core2 v1.1", "ESP32"),
}


def release_manifests(tag, release_url):
    manifests = {}
    boards = {}
    for board, (label, chip) in BOARDS.items():
        factory = f"{board}-factory.bin"
        ota = f"{board}-ota.bin"
        manifest = f"manifest-{board}.json"
        manifests[manifest] = {
            "name": f"AgentPebble · {label}",
            "version": tag.removeprefix("v"),
            "new_install_prompt_erase": True,
            "builds": [{"chipFamily": chip, "parts": [{"path": factory, "offset": 0}]}],
        }
        boards[board] = {"manifest": manifest, "factory": factory, "ota": ota}

    manifests["manifest.json"] = {
        "version": tag,
        "release_url": release_url,
        "boards": boards,
    }
    return manifests


def read_checksums(path):
    checksums = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        entry = re.fullmatch(r"([0-9a-fA-F]{64}) [ *]([a-zA-Z0-9_.-]+)", line)
        if not entry:
            raise ValueError("Malformed SHA256SUMS entry")
        digest, name = entry.groups()
        if name in checksums:
            raise ValueError(f"Duplicate SHA-256 entry for {name}")
        checksums[name] = digest.lower()
    return checksums


def read_json_object(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"Duplicate manifest key: {key}")
        obj[key] = value
    return obj


def verify_release(directory, manifests, firmware):
    expected = manifests.keys() | firmware
    checksums = read_checksums(directory / "SHA256SUMS")
    if checksums.keys() != expected:
        missing = ", ".join(sorted(expected - checksums.keys()))
        unexpected = ", ".join(sorted(checksums.keys() - expected))
        raise ValueError(f"SHA256SUMS has missing [{missing}] or unexpected [{unexpected}] entries")

    if {path.name for path in directory.iterdir()} != expected | {"SHA256SUMS"}:
        raise ValueError("Downloaded files do not match the expected release assets")

    for name in sorted(expected):
        path = directory / name
        with path.open("rb") as asset:
            actual = hashlib.file_digest(asset, "sha256").hexdigest()
        if actual != checksums[name]:
            raise ValueError(f"SHA-256 mismatch for {name}")

    for name, manifest in manifests.items():
        with (directory / name).open(encoding="utf-8") as asset:
            actual = json.load(asset, object_pairs_hook=read_json_object)
        if json.dumps(actual, sort_keys=True) != json.dumps(manifest, sort_keys=True):
            raise ValueError(f"{name} does not match the requested release and board layout")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=["generate", "verify"])
    parser.add_argument("directory", type=Path)
    parser.add_argument("tag")
    parser.add_argument("release_url")
    args = parser.parse_args()
    manifests = release_manifests(args.tag, args.release_url)
    firmware = {
        board[key]
        for board in manifests["manifest.json"]["boards"].values()
        for key in ("factory", "ota")
    }

    try:
        for name in sorted(firmware):
            if (args.directory / name).stat().st_size == 0:
                raise ValueError(f"Empty firmware image: {name}")

        if args.command == "verify":
            verify_release(args.directory, manifests, firmware)
        else:
            for name, manifest in manifests.items():
                (args.directory / name).write_text(
                    json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
                )
    except (OSError, ValueError) as error:
        parser.exit(1, f"Release assets: {error}\n")


if __name__ == "__main__":
    main()
