import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "third_party/macosonipad/interface.txt"


class CellularTest(unittest.TestCase):
    """The service for the uConsole's mobile data module speaks the interface the pinned app expects."""

    def test_status(self):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder) / "status"
            subprocess.run(["clang", "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-o", program,
                            ROOT / "tests/cellular/status_test.c"], check=True)
            lines = subprocess.run([program], check=True, capture_output=True, text=True).stdout.splitlines()
        status, states = json.loads(lines[0]), set(lines[1:])
        expected = APP.read_text()
        kinds = {"Bool": bool, "String": str}
        fields = dict(re.findall(r"^status (\w+): (\w+)$", expected, re.M))
        self.assertEqual({k: kinds.get(v, int) for k, v in fields.items()}, {k: type(v) for k, v in status.items()})
        # The app shows an unknown state as not connected, which is right for this one.
        self.assertEqual(states - set(re.findall(r"^state (\w+)$", expected, re.M)), {"disabled"})

    def test_names(self):
        source = (ROOT / "tools/uconsole/cellular/service.c").read_text()
        for path in re.findall(r"^path (\S+)$", APP.read_text(), re.M):
            self.assertIn(f'"{path}"', source)
        for name in ("on", "off", "state", "changed"):
            self.assertIn(f"notification com.macosonipad.cellular.{name}\n", APP.read_text())
            self.assertIn(f'NOTIFY "{name}"', source)


if __name__ == "__main__":
    unittest.main()
