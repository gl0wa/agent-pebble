"""Write the release index and one ESP Web Tools manifest per hardware variant."""

import json
import sys
from pathlib import Path

BOARDS = {
    "ws_amoled_175c": ("Waveshare 1.75C AMOLED", "ESP32-S3"),
    "m5_cores3": ("M5Stack CoreS3 SE", "ESP32-S3"),
    "m5_core2": ("M5Stack Core2 v1.0", "ESP32"),
    "m5_core2_v11": ("M5Stack Core2 v1.1", "ESP32"),
}


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def main(directory, tag, release_url):
    directory = Path(directory)
    boards = {}
    for board, (label, chip) in BOARDS.items():
        factory = f"{board}-factory.bin"
        ota = f"{board}-ota.bin"
        manifest = f"manifest-{board}.json"
        for image in (factory, ota):
            if (directory / image).stat().st_size == 0:
                raise SystemExit(f"Empty firmware image: {image}")

        write_json(directory / manifest, {
            "name": f"AgentPebble · {label}",
            "version": tag.removeprefix("v"),
            "new_install_prompt_erase": True,
            "builds": [{"chipFamily": chip, "parts": [{"path": factory, "offset": 0}]}],
        })
        boards[board] = {"manifest": manifest, "factory": factory, "ota": ota}

    write_json(directory / "manifest.json", {
        "version": tag,
        "release_url": release_url,
        "boards": boards,
    })


if __name__ == "__main__":
    main(*sys.argv[1:])
