"""Force actual LTO on the classic CYD profiles and the Freenove 3.2.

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
    # Freenove 3.2 (classic ESP32, same 4 MB layout): the MORE INFO card took
    # it under the 8 KiB OTA reserve without real LTO (2026-11-30).
    "freenove32",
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
        names = ("liblto_plugin-0.dll",) if os.name == "nt" else (
            "liblto_plugin.so", "liblto_plugin.so.0", "liblto_plugin.so.0.*")
        candidates = [p for name in names for p in Path(pkg).rglob(name) if p.is_file()]
        if not candidates:
            raise RuntimeError("Pinned GCC contains no usable LTO plugin: " + plugin)
        plugin = str(candidates[0].resolve())
    plugin_dir = str(Path(plugin).parent) + os.sep
    prefix = "-B" + plugin_dir
    # Arduino's explicit -fno-lto is incompatible with this experiment.
    # Keep all other framework compile/link options, including ROM scripts,
    # entry-point retention and section garbage collection.
    for key in ("CCFLAGS", "CFLAGS", "CXXFLAGS", "LINKFLAGS"):
        flags = env.get(key, [])
        env.Replace(**{key: [f for f in flags if str(f) != "-fno-lto"]})
    env.Replace(LINK=tool("g++"), AR=tool("ar"), RANLIB=tool("ranlib"))
    env.Prepend(ARFLAGS=["--plugin", plugin])
    env.Replace(RANLIBCOM='$RANLIB --plugin "' + plugin + '" $TARGET')
    env.AppendUnique(CCFLAGS=[prefix, "-flto=4", "-ffat-lto-objects"])
    env.AppendUnique(LINKFLAGS=[prefix, "-Os", "-flto=4", "-fuse-linker-plugin", "-Wl,-u,app_main"])
    print("CLASSIC LTO:", env["PIOENV"], "LINK:", env["LINK"],
          "AR:", env["AR"], "LINKFLAGS:", env["LINKFLAGS"], "plugin:", plugin)
