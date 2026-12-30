"""Print what the app expects from the modem service: the socket, the files, the notifications,
the commands, and the states and fields of the status. build.sh compares it with interface.txt."""
import re
import sys
from pathlib import Path

text = "\n".join(p.read_text() for p in sorted(Path(sys.argv[1]).glob("*.swift")))
status = re.search(r"struct CellularStatus.*?\n    init\(\)", text, re.S)
found = {
    "path": re.findall(r'"(/var/run/[^"]+)"', text),
    "notification": re.findall(r'"(com\.macosonipad\.cellular\.[a-z]+)"', text),
    "command": re.findall(r"sendCommand\((?!_)(.+)\)", text),
    "state": re.findall(r'case "(\w+)"', text),
    "status": [f"{name}: {kind}" for name, kind in re.findall(r"var (\w+): (\w+) =", status[0])] if status else [],
    "state bit": re.findall(r"let kBit(\w+ *: UInt64 = 1 << \d+)", text),
}
for kind, values in found.items():
    if not values:
        sys.exit(f"No {kind} found: the app's sources have a new structure")
    for value in sorted(set(v.strip() for v in values)):
        print(f"{kind} {value}")
