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
checks = {
    "desktop": re.search(r"project\(MyFolder VERSION ([\d.]+)", cmake)[1],
    "server": re.search(r"<artifactId>MyFolder_Sever</artifactId>\s*<version>([^<]+)", pom)[1],
    "web": json.loads((web / "package.json").read_text(encoding="utf-8"))["version"],
    "vcpkg": json.loads((client / "vcpkg.json").read_text(encoding="utf-8"))["version-string"],
}
if any(actual != version for actual in checks.values()):
    raise SystemExit(f"Stable release {version} is not aligned: {checks}")
print(f"All product components match {version}")
