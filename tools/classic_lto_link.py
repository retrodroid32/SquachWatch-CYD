"""Force actual LTO on the six classic CYD profiles.

CI 1233 linked fat objects as normal machine code: the core's -fno-lto
was still present and gcc reported only the unresolved plugin basename.
Do not silently accept a missing plugin or conflicting options.
"""
Import("env")
import os
import subprocess
from pathlib import Path

PROFILES = {
    "cyd", "cyd-ili9341", "cyd32-st7798",
    "cyd-fast", "cyd-ili9341-fast", "cyd32-st7798-fast",
    "cyd-fast-crowd", "cyd-fast-flood", "cyd-crowd", "cyd-ili9341-crowd",
}
if env["PIOENV"] in PROFILES:
    pkg = env.PioPlatform().get_package_dir("toolchain-xtensa-esp32")
    if not pkg:
        raise RuntimeError("classic ESP32 toolchain package missing")
    def tool(name):
        path = os.path.join(pkg, "bin", "xtensa-esp32-elf-" + name)
        if os.name == "nt":
            path += ".exe"
        if not os.path.isfile(path):
            raise RuntimeError("LTO tool missing: " + path)
        return path
    cc = tool("gcc")
    plugin = subprocess.check_output(
        [cc, "-print-file-name=liblto_plugin.so" if os.name != "nt"
         else "-print-file-name=liblto_plugin-0.dll"], text=True
    ).strip()
    if not Path(plugin).is_file():
        raise RuntimeError("GCC did not resolve the LTO plugin: " + plugin)
    # Arduino's explicit -fno-lto is incompatible with this experiment.
    # Keep all other framework compile/link options, including ROM scripts,
    # entry-point retention and section garbage collection.
    for key in ("CCFLAGS", "CFLAGS", "CXXFLAGS", "LINKFLAGS"):
        flags = env.get(key, [])
        env.Replace(**{key: [f for f in flags if str(f) != "-fno-lto"]})
    env.Replace(LINK=tool("g++"), AR=tool("gcc-ar"), RANLIB=tool("gcc-ranlib"))
    env.AppendUnique(CCFLAGS=["-flto=4", "-ffat-lto-objects"])
    env.AppendUnique(LINKFLAGS=["-Os", "-flto=4", "-fuse-linker-plugin", "-Wl,-u,app_main"])
    print("CLASSIC LTO:", env["PIOENV"], "LINK:", env["LINK"],
          "AR:", env["AR"], "LINKFLAGS:", env["LINKFLAGS"], "plugin:", plugin)
