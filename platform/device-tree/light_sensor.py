"""Device tree entry that tells CoreBrightness there is no color light sensor."""
import struct


def add_light_sensor(tree):
    """Keep macOS from offering True Tone on a built-in panel. See docs/uconsole.md."""
    # CoreBrightness reads als-supports-color from the direct children of iop-aop-nub. One named
    # "als" would announce a light sensor, and a "compatible" could attract a driver.
    node = "/device-tree/arm-io/aop/iop-aop-nub/color-sensor"
    tree.put(node, "als-supports-color", struct.pack("<I", 0))
