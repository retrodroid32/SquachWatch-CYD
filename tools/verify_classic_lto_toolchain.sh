#!/usr/bin/env bash
# The exact pinned Espressif compiler distribution (same GCC 8.4.0 patch5
# as PlatformIO 6.5.0). Only restore its contents when the installed
# Linux package cannot resolve its own LTO plugin. Keep PIO metadata.
set -euo pipefail
pkg="$HOME/.platformio/packages/toolchain-xtensa-esp32"
cc="$pkg/bin/xtensa-esp32-elf-gcc"
test -x "$cc"
"$cc" --version
plugin="$("$cc" -print-file-name=liblto_plugin.so)"
if ! test -f "$plugin"; then
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    curl --fail --location --retry 3 --silent --show-error \
      'https://github.com/espressif/crosstool-NG/releases/download/esp-2021r2-patch5/xtensa-esp32-elf-gcc8_4_0-esp-2021r2-patch5-linux-amd64.tar.gz' \
      -o "$tmp/toolchain.tar.gz"
    echo "8ef14e0409c2011b41e504a30f70d3e35287313a795d1f2462ad2cd0e2052d37  $tmp/toolchain.tar.gz" | sha256sum -c -
    tar -xzf "$tmp/toolchain.tar.gz" -C "$tmp"
    test -x "$tmp/xtensa-esp32-elf/bin/xtensa-esp32-elf-gcc"
    cp -a "$tmp/xtensa-esp32-elf/." "$pkg/"
fi
plugin="$("$cc" -print-file-name=liblto_plugin.so)"
test -f "$plugin"
echo "Resolved LTO plugin: $plugin"
# Real compiler/archive/link test with slim LTO objects: ordinary linking
# cannot pass. This tests toolchain support before a long firmware build.
smoke="$(mktemp -d)"
trap 'rm -rf "$smoke" ${tmp:+"$tmp"}' EXIT
printf '%s\n' 'extern int helper(void); int app_main(void) { return helper(); }' > "$smoke/main.c"
printf '%s\n' 'int helper(void) { return 42; }' > "$smoke/helper.c"
"$cc" -Os -flto -fno-fat-lto-objects -c "$smoke/main.c" -o "$smoke/main.o"
"$cc" -Os -flto -fno-fat-lto-objects -c "$smoke/helper.c" -o "$smoke/helper.o"
"$pkg/bin/xtensa-esp32-elf-gcc-ar" rcs "$smoke/libhelper.a" "$smoke/helper.o"
"$pkg/bin/xtensa-esp32-elf-gcc-ranlib" "$smoke/libhelper.a"
"$cc" -v -Os -flto -fuse-linker-plugin -nostdlib -Wl,-e,app_main \
  "$smoke/main.o" "$smoke/libhelper.a" -o "$smoke/smoke.elf" 2>&1 | tee "$smoke/link.log"
grep -E 'lto-wrapper|lto1' "$smoke/link.log"
"$pkg/bin/xtensa-esp32-elf-nm" "$smoke/smoke.elf" | grep ' T app_main$'
echo "PASS: real slim-object GCC LTO archive and link"
