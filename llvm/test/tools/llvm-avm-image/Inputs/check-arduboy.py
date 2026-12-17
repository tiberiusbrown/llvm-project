import argparse
import json
from pathlib import Path
import zipfile

parser = argparse.ArgumentParser()
parser.add_argument("archive_path")
parser.add_argument("image_path")
parser.add_argument("hex_path")
parser.add_argument("--no-save", action="store_true")
parser.add_argument("--default-title")
parser.add_argument("--screenshot", type=Path)
args = parser.parse_args()
has_save = not args.no_save
with zipfile.ZipFile(args.archive_path) as archive:
    expected = {"info.json", "interp.hex", "fxdata.bin"}
    if has_save:
        expected.add("fxsave.bin")
    if args.screenshot:
        expected.add("screenshot.png")
    assert set(archive.namelist()) == expected
    assert archive.testzip() is None
    assert all(
        entry.compress_type == zipfile.ZIP_DEFLATED
        for entry in archive.infolist()
    )
    info = json.loads(archive.read("info.json"))
    assert info["schemaVersion"] == 3
    if args.screenshot:
        assert info["screenshots"] == [{"filename": "screenshot.png"}]
        assert archive.read("screenshot.png") == args.screenshot.read_bytes()
    else:
        assert "screenshots" not in info
    if has_save and not args.default_title:
        assert info["title"] == 'A "title"'
        assert info["description"] == "Line one"
        assert info["author"] == "Tester"
        assert info["genre"] == "Demo"
        assert info["version"] == "2.0"
    else:
        assert info["title"] == (args.default_title or "minimal")
        assert info["author"] == "Unknown"
        assert info["version"] == "1.0"
    binary = {
        "filename": "interp.hex",
        "flashdata": "fxdata.bin",
        "device": "ArduboyFX",
    }
    if has_save:
        binary["flashsave"] = "fxsave.bin"
    assert info["binaries"] == [binary]
    assert archive.read("interp.hex") == Path(args.hex_path).read_bytes()
    assert archive.read("fxdata.bin") == Path(args.image_path).read_bytes()
    assert archive.getinfo("fxdata.bin").compress_size < len(
        archive.read("fxdata.bin")
    )
    if has_save:
        assert archive.read("fxsave.bin") == b"\xff" * 4096
