# /// script
# requires-python = ">=3.11"
# ///
import pathlib
import os
import subprocess
import sys
import tempfile

executable = sys.argv[1]


def run(*args):
    return subprocess.run(
        [executable, *args], capture_output=True, text=True, encoding="utf-8"
    )


help_result = run("--help")
assert help_result.returncode == 0
assert "--models-dir" in help_result.stdout and "--no-hotkey" in help_result.stdout
version = run("--version")
assert version.returncode == 0 and "ZennyHeadless" in version.stdout
for args in (("--port", "0"), ("--port", "65536"), ("--port", "12abc"),
             ("--port",), ("--unknown",)):
    assert run(*args).returncode != 0, args

with tempfile.TemporaryDirectory() as tmp:
    root = pathlib.Path(tmp)
    (root / "resources" / "misc").mkdir(parents=True)
    source = pathlib.Path(sys.argv[2]) / "resources" / "misc" / "config.json"
    (root / "resources" / "misc" / "config.json").write_bytes(source.read_bytes())
    result = run("--root", str(root), "--port=12345", "--validate")
    assert result.returncode == 0, result.stderr
    assert "configuration is valid" in result.stdout
    rejected = run("--root", str(root), "--host", "0.0.0.0", "--no-hotkey")
    assert rejected.returncode != 0 and "loopback" in rejected.stderr

source_root = pathlib.Path(sys.argv[2]).resolve()
temp_parent = source_root / "temp"
temp_parent.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=temp_parent) as tmp:
    prefix = pathlib.Path(tmp)
    (prefix / "bin").mkdir()
    (prefix / "share/zenny/resources/misc").mkdir(parents=True)
    (prefix / "share/zenny/resources/misc/config.json").write_bytes(
        (source_root / "resources/misc/config.json").read_bytes())
    installed = prefix / "bin" / pathlib.Path(executable).name
    os.link(executable, installed)
    checked = subprocess.run([str(installed), "--validate"], cwd=prefix / "bin",
                             capture_output=True, text=True, encoding="utf-8")
    assert checked.returncode == 0, checked.stderr
