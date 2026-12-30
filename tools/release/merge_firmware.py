#!/usr/bin/env python3
"""Packages a PlatformIO build into docs/firmware/ and writes the ESP Web Tools install
manifest (docs/manifest.json) and the device-facing OTA manifest
(docs/firmware/ota/manifest.json, or docs/firmware/ota/<board-slug>/manifest.json for a
non-default board — see --board-slug), signing the firmware's sha256 digest with the
project's Ed25519 release key via `openssl` (see include/ota_signing_pubkey.h).

Run once per board per release (pages.yml does this): each run adds/replaces that
board's entry in the shared install manifest, and writes that board's own OTA manifest
— devices only ever fetch the OTA manifest for their own board (see
DEFAULT_OTA_MANIFEST_URL in include/app_config_build.h), so there's no risk of one
board being offered another's firmware.

Usage:
    python3 merge_firmware.py --build-dir .pio/build/guition_4848s040c \\
        --project-dir . --version 1.2.0 --base-url https://<user>.github.io/openwb-simple-display \\
        --private-key-file /path/to/ota_signing_private.pem
"""

import argparse
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

# The board every already-deployed device defaults to before this script supported more
# than one — its artifact/manifest paths must stay exactly where they've always been, so
# those devices' existing (compiled-in) ota_manifest_url keeps working unchanged.
DEFAULT_BOARD_SLUG = "guition_4848s040c"


def parse_partitions_csv(path: Path):
    """Returns {name: (offset:int, size:int)} from a PlatformIO partitions.csv."""
    partitions = {}
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = [f.strip() for f in line.split(",")]
        if len(fields) < 5:
            continue
        name, offset, size = fields[0], fields[3], fields[4]
        partitions[name] = (int(offset, 0), int(size, 0))
    return partitions


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def sign_digest_hex(digest_hex: str, private_key_file: Path) -> str:
    """Ed25519-signs the raw sha256 digest bytes via `openssl`, returns hex."""
    digest_bytes = bytes.fromhex(digest_hex)
    with tempfile.TemporaryDirectory() as tmp:
        digest_path = Path(tmp) / "digest.bin"
        sig_path = Path(tmp) / "sig.bin"
        digest_path.write_bytes(digest_bytes)
        subprocess.run(
            ["openssl", "pkeyutl", "-sign", "-inkey", str(private_key_file),
             "-rawin", "-in", str(digest_path), "-out", str(sig_path)],
            check=True, capture_output=True,
        )
        return sig_path.read_bytes().hex()


def upsert_install_manifest(docs_dir: Path, version: str, chip_family: str, build_entry: dict):
    """Adds/replaces `build_entry` (keyed by chipFamily) in docs/manifest.json, preserving
    whatever other boards' entries a previous run (earlier in this same release) already
    wrote — each board calls this script once, and ESP Web Tools' install manifest format
    supports multiple "builds" entries, picking the one matching the connected chip."""
    manifest_path = docs_dir / "manifest.json"
    if manifest_path.exists():
        manifest = json.loads(manifest_path.read_text())
    else:
        manifest = {
            "name": "openwb-simple-display",
            # See new_install_prompt_erase's comment at its original call site (now
            # inlined below) for why this is set.
            "new_install_prompt_erase": True,
            "builds": [],
        }
    manifest["version"] = version
    manifest["builds"] = [b for b in manifest["builds"] if b.get("chipFamily") != chip_family]
    manifest["builds"].append(build_entry)
    manifest_path.write_text(json.dumps(manifest, indent=2))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--project-dir", required=True, type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--base-url", required=True,
                         help="e.g. https://<user>.github.io/openwb-simple-display")
    parser.add_argument("--board-slug", default=DEFAULT_BOARD_SLUG)
    parser.add_argument("--partitions-file", default="partitions.csv",
                         help="Project-relative path to this board's partitions.csv.")
    parser.add_argument("--chip-family", default="ESP32-S3",
                         help="ESP Web Tools chipFamily for this board, e.g. ESP32-P4.")
    parser.add_argument("--bootloader-offset", default="0x0",
                         help="This chip's ROM-defined bootloader flash offset — NOT a "
                              "build convention, so it isn't derived from partitions.csv "
                              "like app0/littlefs below. Most ESP32 variants (including "
                              "ESP32-S3) use 0x0; ESP32-P4 uniquely uses 0x2000 (confirmed "
                              "against esptool's own BOOTLOADER_FLASH_OFFSET per chip). "
                              "Getting this wrong doesn't fail the build — it produces an "
                              "install that reports success but leaves the device boot-"
                              "looping (ROM reads garbage where it expects the bootloader "
                              "image header), since nothing checks it against the actual "
                              "chip at install time.")
    parser.add_argument("--private-key-file", type=Path, default=None,
                         help="Ed25519 private key (PEM) to sign the release with. "
                              "Required unless --allow-unsigned is passed.")
    parser.add_argument("--allow-unsigned", action="store_true",
                         help="Skip signing, for local testing only — no device will "
                              "accept the resulting manifest as an OTA update.")
    parser.add_argument("--min-supported-version", default="0.0.0",
                         help="Devices on an older firmware version refuse this OTA "
                              "(see ota_manager.cpp) and must be reflashed manually. "
                              "Default allows any version to update.")
    args = parser.parse_args()

    if args.private_key_file is None and not args.allow_unsigned:
        sys.exit("error: --private-key-file is required (or pass --allow-unsigned)")

    is_default_board = args.board_slug == DEFAULT_BOARD_SLUG

    project_dir = args.project_dir.resolve()
    build_dir = args.build_dir.resolve()
    docs_dir = project_dir / "docs"
    firmware_dir = docs_dir / "firmware"
    # Only the default board's OTA manifest keeps the original unnested path — see
    # DEFAULT_BOARD_SLUG's comment.
    ota_dir = firmware_dir / "ota" if is_default_board else firmware_dir / "ota" / args.board_slug
    ota_dir.mkdir(parents=True, exist_ok=True)

    partitions = parse_partitions_csv(project_dir / args.partitions_file)

    bootloader_src = build_dir / "bootloader.bin"
    partitions_bin_src = build_dir / "partitions.bin"
    app_src = build_dir / "firmware.bin"
    littlefs_src = build_dir / "littlefs.bin"

    # Bootloader/partition-table binaries and the littlefs image are board-specific (a
    # different chip, a different partition layout) — namespaced by board_slug so two
    # boards' releases don't overwrite each other's in the shared docs/firmware/
    # directory. The default board keeps its original unnamespaced filenames so its
    # already-published install manifest links don't break.
    bootloader_name = "bootloader.bin" if is_default_board else f"{args.board_slug}-bootloader.bin"
    partitions_bin_name = "partitions.bin" if is_default_board else f"{args.board_slug}-partitions.bin"
    littlefs_name = "littlefs.bin" if is_default_board else f"{args.board_slug}-littlefs.bin"
    app_name = f"openwb-simple-display-{args.version}-{args.board_slug}.bin"

    for src, dest_name in (
        (bootloader_src, bootloader_name),
        (partitions_bin_src, partitions_bin_name),
        (app_src, app_name),
        (littlefs_src, littlefs_name),
    ):
        if not src.exists():
            raise SystemExit(f"expected build artifact missing: {src}")
        (firmware_dir / dest_name).write_bytes(src.read_bytes())

    # The partition-table offset is fixed by convention (0x8000, CONFIG_PARTITION_TABLE_
    # OFFSET's default — true for every board this project builds); bootloader offset is
    # this chip's own ROM-defined value (see --bootloader-offset above); app/littlefs come
    # from this board's own partitions file.
    #
    # ESP Web Tools >=10.2 only shows the "erase before install" choice when
    # new_install_prompt_erase is set on the manifest — without it, it silently always
    # erases on first install (confirmed by reading install-dialog's own source: the
    # prompt step is skipped entirely and _startInstall(true) is called directly).
    # "new_install_skip_erase" is this option's deprecated old name, still recognized
    # but logged as a warning. upsert_install_manifest sets it on first creation; it's
    # not board-specific, so later runs for another board don't need to touch it again.
    build_entry = {
        "chipFamily": args.chip_family,
        "parts": [
            {"path": f"firmware/{bootloader_name}", "offset": int(args.bootloader_offset, 0)},
            {"path": f"firmware/{partitions_bin_name}", "offset": 0x8000},
            {"path": f"firmware/{app_name}", "offset": partitions["app0"][0]},
            {"path": f"firmware/{littlefs_name}", "offset": partitions["littlefs"][0]},
        ],
    }
    upsert_install_manifest(docs_dir, args.version, args.chip_family, build_entry)

    firmware_url = f"{args.base_url}/firmware/{app_name}"
    app_sha256 = sha256_of(firmware_dir / app_name)
    firmware_field = {
        "url": firmware_url,
        "sha256": app_sha256,
        "size_bytes": (firmware_dir / app_name).stat().st_size,
    }

    # Signed and included the same way as the app binary — without this, an OTA update
    # only ever replaces the app partition, never the LittleFS partition the web UI's
    # static assets live on, so devices updated purely via OTA would be stuck on
    # whatever web UI version was last written over USB, indefinitely.
    littlefs_url = f"{args.base_url}/firmware/{littlefs_name}"
    littlefs_sha256 = sha256_of(firmware_dir / littlefs_name)
    filesystem_field = {
        "url": littlefs_url,
        "sha256": littlefs_sha256,
        "size_bytes": (firmware_dir / littlefs_name).stat().st_size,
    }

    if args.private_key_file is not None:
        firmware_field["signature"] = sign_digest_hex(app_sha256, args.private_key_file)
        filesystem_field["signature"] = sign_digest_hex(littlefs_sha256, args.private_key_file)
    else:
        print("WARNING: --allow-unsigned set — manifest has no signature; "
              "no device will accept this as an OTA update", file=sys.stderr)

    # One shared changelog page (docs/changelog/), not a page per release — each version
    # is a section there with id "v" + the version with dots replaced by dashes (e.g.
    # "0.1.9" -> "v0-1-9"), kept in sync by hand when docs/changelog/index.html is edited.
    changelog_anchor = "v" + args.version.replace(".", "-")
    ota_manifest = {
        "latest_version": args.version,
        "min_supported_version": args.min_supported_version,
        "release_notes_url": f"{args.base_url}/changelog/#{changelog_anchor}",
        "firmware": firmware_field,
        "filesystem": filesystem_field,
    }
    (ota_dir / "manifest.json").write_text(json.dumps(ota_manifest, indent=2))

    print(f"wrote {docs_dir / 'manifest.json'} and {ota_dir / 'manifest.json'}")


if __name__ == "__main__":
    main()
