"""Use GCC's linker plugin with the pinned ESP32 Arduino toolchain.

PlatformIO 6.5.0's normal binutils archive and link commands reported
'plugin needed to handle lto object' in CI 1232. Compile fat LTO objects
so archives cloned before this post hook still contain real machine code
and an ordinary symbol index. Explicitly enable LTO on the final compiler
driver link command; build_flags alone does not guarantee LINKFLAGS.
"""
Import("env")
import os
import subprocess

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
    # Explicit linker-driver flags are necessary, not '-Wl,-flto'.
    env.Replace(AR=tool("gcc-ar"), RANLIB=tool("gcc-ranlib"))
    env.AppendUnique(LINKFLAGS=["-flto=4", "-fuse-linker-plugin", "-Wl,-u,app_main"])
    print("CLASSIC LTO:", env["PIOENV"], "AR:", env["AR"],
          "RANLIB:", env["RANLIB"], "LINKFLAGS:", env["LINKFLAGS"],
          "plugin:", plugin)
