# /// script
# requires-python = ">=3.11"
# ///
import pathlib
import shutil
import subprocess
import sys

dumpbin = shutil.which("dumpbin")
if not dumpbin:
    print("dumpbin is unavailable; run ctest in the MSVC environment")
    sys.exit(77)

result = subprocess.run(
    [dumpbin, "/dependents", str(pathlib.Path(sys.argv[1]))],
    check=True,
    capture_output=True,
    text=True,
    errors="replace",
)
for line in result.stdout.splitlines():
    dependency = line.strip().lower()
    if dependency.endswith(".dll") and dependency.startswith(
        ("qt5", "qt6", "opencv", "onnxruntime")
    ):
        raise SystemExit(f"Unexpected runtime dependency: {line.strip()}")
