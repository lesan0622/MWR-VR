"""Check the embedded WebView2/React bridge and fonts without loading the game."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, required=True)
    parser.add_argument("--output", type=Path, default=ROOT / "output/launcher-smoke")
    parser.add_argument("--size", choices=("1040x720", "760x560", "640x480"), default="1040x720")
    parser.add_argument("--page", choices=("settings", "home"), default="settings")
    parser.add_argument("--campaigns", "--gfl", action="store_true", help="Check discovery, names and the stock default in the home campaign selector")
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("The native launcher probe requires Windows")
    if args.campaigns:
        for scenario in ("absent", "installed", "command-line"):
            verify(args, scenario)
    else:
        verify(args)


def verify(args: argparse.Namespace, campaign_scenario: str | None = None) -> None:
    client = args.client.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    fixture = Path(tempfile.mkdtemp(prefix="probe-", dir=output)).resolve()
    if not fixture.is_relative_to(output):
        raise ValueError("Probe directory must stay under its output directory")
    page = "campaigns" if campaign_scenario else args.page
    suffix = f"-{campaign_scenario}" if campaign_scenario else ""
    report = output / f"{client.stem}-{page}-{args.size}{suffix}.json"
    try:
        executable = fixture / client.name
        shutil.copyfile(client, executable)
        campaigns = {"mods/First campaign": "First campaign 1.0", "mods/second": "第二战役",
                     "mods/scripts": "Scripts only", "mods/menu": "Menu only"}
        if campaign_scenario in ("installed", "command-line"):
            payload = zlib.compress(b"campaign probe")
            size = 44 + len(payload)
            zone = struct.pack("<8sI4B3I2Q", b"S1ffu100", 66, 1, 1, 8, 4, 0, 0, 0, size, size) + payload
            fixtures = [("mods/First campaign", {"name": "First campaign", "version": "1.0"}, "zone/mod.ff", zone),
                        ("mods/second", {"name": "第二战役"}, "mod.ff", zone),
                        ("mods/scripts", {"name": "Scripts only"}, "maps/test.gsc", b"main() {}"),
                        ("mods/menu", {"name": "Menu only"}, "ui_scripts/probe/__init__.lua", b"return")]
            for directory, info, relative, content in fixtures:
                mod = fixture / directory
                asset = mod / relative
                asset.parent.mkdir(parents=True, exist_ok=True)
                asset.write_bytes(content)
                (mod / "info.json").write_text(json.dumps(info), encoding="utf-8")
            invalid = fixture / "mods/Unsupported"
            invalid.mkdir()
            (invalid / "info.json").write_text('{"name":"Unsupported"}', encoding="utf-8")
            (invalid / "mod.ff").write_bytes(b"other format")
        profile = fixture / "players2/h2-mod/config.cfg"
        profile.parent.mkdir(parents=True)
        profile.write_text('seta r_ssaaSamples "1"\nseta 0x70BF1633 "4"\n'
                           'seta r_preloadShadersFrontendAllow "1"\nseta r_preloadShaders "0"\n'
                           'seta sm_cacheSunShadow "Enabled"\nseta sm_cacheSpotShadows "Disabled"\n', encoding="utf-8")
        probe_report = fixture / "renderer.json"
        flags = ["-mod", next(iter(campaigns))] if campaign_scenario == "command-line" else []
        result = subprocess.run([str(executable), "-launcher-smoke", str(probe_report), "-launcher-probe-size", args.size, "-launcher-probe-page", page, *flags],
                                cwd=fixture, creationflags=subprocess.CREATE_NO_WINDOW,
                                timeout=35, check=False)
        if not probe_report.is_file():
            raise RuntimeError(f"Launcher did not produce a renderer report (exit {result.returncode})")
        data = json.loads(probe_report.read_text(encoding="utf-8"))
        report.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        if campaign_scenario:
            visible = campaign_scenario == "installed"
            options = data["options"]
            if visible:
                stock = options[0] if options else {}
                listed = {item["value"]: item["label"] for item in options[1:]}
                choices_ok = (stock.get("value") == "" and stock.get("label")
                              and listed == campaigns and len(options) == len(campaigns) + 1)
            else:
                choices_ok = not options
            if (result.returncode or not data.get("ok") or not choices_ok
                    or data["labelVisible"] is not visible or data["selected"] != ("" if visible else None)):
                raise RuntimeError(f"Campaign launcher probe failed ({campaign_scenario}): {data}")
            print(f"Campaign launcher probe passed ({campaign_scenario}): {report}")
            return
        if result.returncode or not data.get("ok") or data.get("controls", 0) < 1:
            raise RuntimeError(f"Launcher renderer probe failed: {data}")
        if not data.get('declaration', {}).get('ok'):
            raise RuntimeError('Startup declaration did not render or dismiss correctly')
        expected_version = json.loads((ROOT / 'version.json').read_text(encoding='utf-8'))['name']
        if data.get('version') != expected_version:
            raise RuntimeError('Embedded product version differs from version.json')
        expected = [field['name'] for field in json.loads(
            (ROOT / 'src/client/resources/launcher/settings-schema.json').read_text(encoding='utf-8'))]
        if data.get('settingNames') != expected:
            raise RuntimeError('Embedded launcher schema differs from the current source; rebuild launcher assets and the client')
        if args.page == 'settings' and (not data.get('presetFields') or
                not set(data['presetFields']).issubset(data.get('controlNames', []))):
            raise RuntimeError('The controller preset edits fields that are not displayed by the launcher')
        if args.page == 'settings' and not data.get('nativeComfort', {}).get('ok'):
            raise RuntimeError('Comfort switches or the second Other subtitle option did not render correctly')
        print(f"Launcher renderer passed ({args.page}, {args.size}): {data['settings']} settings, page layout, borderless frame and embedded assets")
        print(f"Report: {report}")
    finally:
        # The target was created here and checked before recursive cleanup.
        if fixture.resolve().is_relative_to(output):
            shutil.rmtree(fixture)


if __name__ == "__main__":
    main()
