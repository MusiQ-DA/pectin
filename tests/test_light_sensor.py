"""Device tree entry that states that there is no color light sensor."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "platform/device-tree"))
from appledt import DeviceTree
from light_sensor import add_light_sensor


class LightSensorTests(unittest.TestCase):
    def test_entry(self):
        tree = DeviceTree(struct.pack("<II32sI12s", 1, 0, b"name", 12, b"device-tree"))
        tree.set("/device-tree/arm-io", "ranges", bytes(24))
        add_light_sensor(tree)
        tree = DeviceTree(tree.serialize())
        nub = "/device-tree/arm-io/aop/iop-aop-nub"
        # CoreBrightness reads the children only. One named "als" would announce a light sensor.
        self.assertEqual(tree.children[nub], [nub + "/color-sensor"])
        self.assertEqual(tree.get(nub + "/color-sensor", "als-supports-color"), bytes(4))


if __name__ == "__main__":
    unittest.main()
