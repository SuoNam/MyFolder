"""Reject a stable build if any shipped component advertises a different version."""
import json
import re
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[3]
version = sys.argv[1]
client = root / "Client/MyFolder"
web = root / "web"
cmake = (client / "CMakeLists.txt").read_text(encoding="utf-8")
pom = (root / "server/pom.xml").read_text(encoding="utf-8")
resource = (client / "app.rc").read_text(encoding="utf-8")
checks = {
    "desktop": re.search(r"project\(MyFolder VERSION ([\d.]+)", cmake)[1],
    "server": re.search(r"<artifactId>MyFolder_Sever</artifactId>\s*<version>([^<]+)", pom)[1],
    "web": json.loads((web / "package.json").read_text(encoding="utf-8"))["version"],
    "vcpkg": json.loads((client / "vcpkg.json").read_text(encoding="utf-8"))["version-string"],
}
for key in ("FILEVERSION", "PRODUCTVERSION"):
    value = re.search(rf"^\s*{key}\s+([\d, ]+)", resource, re.MULTILINE)
    if not value or value[1].replace(" ", "").replace(",", ".") != f"{version}.0":
        raise SystemExit(f"Windows {key} does not match {version}.0")
if any(actual != version for actual in checks.values()):
    raise SystemExit(f"Stable release {version} is not aligned: {checks}")
print(f"All product components match {version}")
