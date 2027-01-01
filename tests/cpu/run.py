"""Run CPU entry, the EL1 fast path and the emulated instructions on an emulated Cortex-A76, without Apple media."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import re
import selectors
import time
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root))
from kernel.image import keep_panic_log, keep_suspend_trace

shim = root / "kernel/shim"
translation = root / "kernel/translation"
tests = root / "tests/cpu"
platform = root / "platform/bcm2712"
compiler = ["aarch64-elf-gcc", "-ffreestanding", "-nostdlib", "-mcpu=cortex-a76", "-mgeneral-regs-only"]


def run(image, machine, expected, seconds, *options, serial=("-serial", "stdio")):
    command = ["qemu-system-aarch64", "-machine", machine, "-cpu", "cortex-a76",
               "-nodefaults", "-display", "none", *serial, "-nic", "none",
               *(["-kernel", image] if image else []), *options]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as vm, selectors.DefaultSelector() as poll:
        try:
            poll.register(vm.stdout, selectors.EVENT_READ)
            deadline = time.monotonic() + 4 * seconds  # only a guest that hangs needs that long
            line = b""
            while b"\n" not in line:
                if not poll.select(max(0, deadline - time.monotonic())):
                    raise TimeoutError(f"Incomplete result: {line!r}")
                chunk = os.read(vm.stdout.fileno(), 128)
                if not chunk or len(line) > 256:
                    raise RuntimeError(f"Unexpected console: {line!r}")
                line += chunk
            if line != expected:
                raise RuntimeError(line)
            return line.decode().strip()
        finally:
            vm.terminate()
            vm.wait(timeout=3)


def entry(work):
    image = work / "entry.elf"
    build = [*compiler, "-Os", "-I", shim, "-T", shim / "resident.ld",
             "-Wl,--defsym=resident_base=0x40080000,-e,test_entry",
             shim / "cpu.S", tests / "entry.S", tests / "handlers.c", "-o", image]
    small = subprocess.run([*build, "-Wl,--defsym=resident_bytes=2048"], capture_output=True)
    if not small.returncode or b"resident" not in small.stderr:
        raise RuntimeError("The linker did not reject an undersized reservation")
    subprocess.run([*build, "-Wl,--defsym=resident_bytes=65536"], check=True)
    return run(image, "virt,virtualization=on", b"PASS CPU entry and frame\n", 5)


def fast_path(work):
    image = work / "fast_path.elf"
    subprocess.run([*compiler, "-O2", "-Wall", "-Wextra", "-Werror", "-ffixed-x18", "-mstrict-align",
                    "-I", translation, "-Wl,-Ttext=0x40080000,--no-warn-rwx-segments", tests / "fast_path_entry.S",
                    tests / "fast_path.c", translation / "fast_path.S", translation / "x86_float.S",
                    "-o", image], check=True)
    return run(image, "virt", b"PASS fast path for undefined instructions\n", 30)


def emulation(work):
    image = work / "emulation.elf"
    subprocess.run([*compiler, "-Os", "-Wall", "-Wextra", "-Werror", "-ffixed-x18", "-mstrict-align", "-fno-pic",
                    "-I", translation, "-Wl,-Ttext=0x40080000,--no-warn-rwx-segments", tests / "emulation_entry.S",
                    tests / "emulation.c", translation / "el1_shim.c", translation / "float_path.c",
                    translation / "x86_float.S", translation / "complex_float.S", translation / "unaligned.S",
                    "-o", image], check=True)
    return run(image, "virt", b"PASS unaligned atomics and runs of complex instructions\n", 120, "-smp", "4")


def device_memory(work):
    image = work / "device_memory.elf"
    subprocess.run([*compiler, "-O2", "-Wall", "-Wextra", "-ffixed-x18", "-mstrict-align",
                    "-I", translation, "-Wl,-Ttext=0x40080000,--no-warn-rwx-segments,-e,test_entry",
                    tests / "device_memory.c", translation / "float_path.c", translation / "x86_float.S",
                    translation / "complex_float.S", "-o", image], check=True)
    return run(image, "virt", b"PASS emulated access to device memory\n", 10)


def panic_log(work):
    image, source = work / "panic_log.elf", work / "keep.S"
    source.write_text(keep_panic_log(0x48200004, 0x4820002c, 0x42d00000, 0x100000, 0x4820003c))
    (work / "trace.S").write_text(keep_suspend_trace(0x48200004, 0x100000, 0x40090000))
    subprocess.run([*compiler, "-I", work, "-Wl,-Ttext=0x40080000,--no-warn-rwx-segments", tests / "panic_log.S",
                    "-o", image], check=True)
    return run(image, "virt", b"PASS panic log and watchdog marker\n", 10, "-m", "1G")


def sleep(work):
    image, guest = work / "shim.elf", work / "guest.elf"
    subprocess.run([*compiler, "-Os", "-Wall", "-Wextra", "-Werror", "-DTARGET_PI5", "-DGICD_BASE=0x08000000",
                    "-DGICC_BASE=0x08010000", "-DPOWER_BASE=0x5f000000", "-DCORE_AFFINITY_SHIFT=0",
                    "-DFIRMWARE_TREE_RECORD_PA=0x5e000000", "-I", platform, "-T", shim / "resident.ld",
                    "-Wl,--defsym=resident_base=0x40080000,--defsym=resident_bytes=65536",
                    shim / "cpu.S", shim / "el2.c", "-o", image], check=True)
    # KERNEL_ENTRY_PA of the shim
    subprocess.run([*compiler, "-O2", "-Wall", "-Wextra", "-Werror", "-mstrict-align", "-I", shim,
                    "-Wl,--section-start=.entry=0x45ed0480,-Ttext=0x45ed1000,--no-warn-rwx-segments",
                    tests / "sleep.c", "-o", guest], check=True)
    return run(image, "virt,virtualization=on,gic-version=2", b"PASS core off, suspend and wake\n", 20,
               "-smp", "4", "-m", "512", "-device", f"loader,file={guest}")


def suspend_to_ram(work):
    """The same on a uConsole, where EL2 looks at the power key meanwhile. QEMU keeps its device tree in the first
    megabyte of memory, so the shim is elsewhere here."""
    image, guest, firmware, rom = (work / f"ram_{name}" for name in ("shim.elf", "guest.elf", "firmware.elf", "firmware.bin"))
    flags = [*compiler, "-Wall", "-Wextra", "-Werror", "-mstrict-align", "-I", shim, "-I", platform,
             "-DFIRMWARE_TREE_RECORD_PA=0x5d001000UL"]
    subprocess.run([*flags, "-Os", "-DTARGET_PI5", "-DGICD_BASE=0x08000000", "-DGICC_BASE=0x08010000",
                    "-DPOWER_BASE=0x5f000000", "-DCORE_AFFINITY_SHIFT=0",
                    "-DBOARD_AT(address)=(0x5e000000 + ((address) & 0xffffff))", "-DBOARD_PATIENCE=100", "-T", shim / "resident.ld",
                    "-Wl,--defsym=resident_base=0x40200000,--defsym=resident_bytes=65536",
                    shim / "cpu.S", shim / "el2.c", "-o", image], check=True)
    # EL2 runs with its data cache off, where the Pi can't do an atomic update. QEMU can.
    code = subprocess.run(["aarch64-elf-objdump", "-d", image], check=True, capture_output=True, text=True).stdout
    if found := re.search(r"\t(swp|cas|ldadd|ldclr|ldeor|ldset|ldu?(min|max)|lda?xr|stl?xr)[a-z]*\t.*", code):
        raise RuntimeError(f"Atomic update in EL2: {found[0].strip()}")
    # KERNEL_ENTRY_PA of the shim
    subprocess.run([*flags, "-O2", "-Wl,--section-start=.entry=0x45ed0480,-Ttext=0x45ed1000,--no-warn-rwx-segments",
                    tests / "suspend_to_ram.c", "-o", guest], check=True)
    subprocess.run([*flags, "-O2", "-Wl,--section-start=.entry=0,-Ttext=0x4000,--no-warn-rwx-segments",
                    tests / "firmware.c", "-o", firmware], check=True)
    subprocess.run(["aarch64-elf-objcopy", "-O", "binary", firmware, rom], check=True)
    return run(None, "virt,secure=on,virtualization=on,gic-version=2", b"PASS suspend to RAM and resume\n", 30,
               "-smp", "5", "-m", "512", "-bios", rom, "-device", f"loader,file={image}",
               "-device", f"loader,file={guest}")


def key(work):
    program = work / "board_test"
    subprocess.run(["cc", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", shim, tests / "board_test.c", "-o", program], check=True)
    return subprocess.run([program], check=True, capture_output=True, text=True).stdout.strip()


def deep_sleep(work):
    # The production source with the addresses of QEMU's virt machine.
    source = (shim / "el2.c").read_text()
    for name, address in (("UART10_BASE", "0x09000000ULL"), ("KERNEL_ENTRY_PA", "0x45000000ULL")):
        source, count = re.subn(rf"^(#define {name}\s+).*$", rf"\g<1>{address}", source, flags=re.M)
        if count != 1:
            raise RuntimeError(f"{name} is defined {count} times")
    copy = work / "el2.c"
    copy.write_text(source)
    image = work / "deep_sleep.elf"
    subprocess.run([*compiler, "-Os", "-Wall", "-Wextra", "-Werror", "-mstrict-align", "-DTARGET_PI5",
                    "-DFIRMWARE_TREE_PA=0x46000000", "-DFIRMWARE_TREE_RECORD_PA=0x46001000ULL",
                    "-DGICD_BASE=0x08000000ULL", "-DGICC_BASE=0x08010000ULL", "-DPOWER_BASE=0x5f000000",
                    "-DCORE_AFFINITY_SHIFT=8", "-I", shim, "-I", platform, "-T", shim / "resident.ld",
                    "-Wl,--defsym=resident_base=0x40080000,--defsym=resident_bytes=65536,-e,monitor_entry",
                    "-Wl,--section-start=.monitor=0x44000000,--section-start=.monitor.c=0x44010000",
                    "-Wl,--section-start=.guest=0x45000000,--section-start=.guest.c=0x45010000",
                    shim / "cpu.S", copy, tests / "deep_sleep_entry.S", tests / "deep_sleep.c", "-o", image], check=True)
    return run(image, "virt,secure=on,virtualization=on,gic-version=2", b"PASS deep sleep and wake\n", 30,
               "-m", "512", "-smp", "4", serial=("-serial", "null", "-serial", "stdio"))


# Most guests have four CPUs. Some tests watch one CPU overtake another, which a busy computer prevents.
processors = len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count() or 4
guests = max(1, processors // 4)
with tempfile.TemporaryDirectory() as directory, ThreadPoolExecutor(guests) as pool:
    for result in pool.map(lambda test: test(Path(directory)), (entry, fast_path, emulation, device_memory, panic_log, sleep, deep_sleep,
                            suspend_to_ram, key)):
        print(result)
