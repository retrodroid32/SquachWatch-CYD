#!/usr/bin/env bash
# Validate the pinned compiler using an actual slim-LTO archive and link.
set -Eeuo pipefail
trap 'echo "::error::LTO preflight failed at line $LINENO: $BASH_COMMAND"' ERR
pkg="$HOME/.platformio/packages/toolchain-xtensa-esp32"
cc="$pkg/bin/xtensa-esp32-elf-gcc"
test -x "$cc"
"$cc" -v
smoke="$(mktemp -d)"
trap 'rm -rf "$smoke"' EXIT

# GCC's -print-file-name can return just a basename even though the
# executable-side plugin exists. Inspect both the driver and its libexec
# directory; ultimately the actual link, not this lookup, is authoritative.
locate_plugin() {
    local candidate
    candidate="$("$cc" -print-file-name=liblto_plugin.so)"
    if test -f "$candidate"; then
        realpath "$candidate"; return 0
    fi
    find -L "$pkg" -type f \( -name 'liblto_plugin.so' -o -name 'liblto_plugin.so.0' -o -name 'liblto_plugin.so.0.*' \) -print -quit
}
plugin="$(locate_plugin)"
if ! test -f "$plugin"; then
    echo "No installed plugin located; retrieving checksum-verified exact GCC 8.4.0 patch5 archive"
    curl --fail --location --retry 3 --silent --show-error \
      'https://github.com/espressif/crosstool-NG/releases/download/esp-2021r2-patch5/xtensa-esp32-elf-gcc8_4_0-esp-2021r2-patch5-linux-amd64.tar.gz' \
      -o "$smoke/toolchain.tar.gz"
    echo "8ef14e0409c2011b41e504a30f70d3e35287313a795d1f2462ad2cd0e2052d37  $smoke/toolchain.tar.gz" | sha256sum -c -
    mkdir "$smoke/unpacked"
    tar -xzf "$smoke/toolchain.tar.gz" -C "$smoke/unpacked"
    restored_cc="$(find "$smoke/unpacked" -type f -name xtensa-esp32-elf-gcc -print -quit)"
    if ! test -x "$restored_cc"; then
        echo "::error::Compiler executable not found in verified archive"
        find "$smoke/unpacked" -maxdepth 3 -type d
        exit 1
    fi
    restored_root="$(dirname "$(dirname "$restored_cc")")"
    echo "Restored compiler root: $restored_root"
    find "$restored_root" -iname '*lto*' -print
    cp -a "$restored_root/." "$pkg/"
    plugin="$(locate_plugin)"
fi
if ! test -f "$plugin"; then
    echo "::error::Pinned compiler contains no usable LTO plugin; do not fake LTO using fat objects"
    find "$pkg" -iname '*lto*' -print
    "$cc" -print-search-dirs
    exit 1
fi
plugin="$(realpath "$plugin")"
plugin_dir="$(dirname "$plugin")"
echo "Resolved LTO plugin: $plugin"
ldd "$plugin"
# If the package has only the versioned library, provide GCC's expected
# filename in its own directory, never a library from a different compiler.
if ! test -f "$plugin_dir/liblto_plugin.so"; then
    ln -s "$(basename "$plugin")" "$plugin_dir/liblto_plugin.so"
fi
printf '%s\n' 'extern int helper(void); int app_main(void) { return helper(); }' > "$smoke/main.c"
printf '%s\n' 'int helper(void) { return 42; }' > "$smoke/helper.c"
"$cc" -B"$plugin_dir/" -Os -flto -fno-fat-lto-objects -c "$smoke/main.c" -o "$smoke/main.o"
"$cc" -B"$plugin_dir/" -Os -flto -fno-fat-lto-objects -c "$smoke/helper.c" -o "$smoke/helper.o"
"$pkg/bin/xtensa-esp32-elf-ar" --plugin "$plugin" rcs "$smoke/libhelper.a" "$smoke/helper.o"
"$pkg/bin/xtensa-esp32-elf-ranlib" --plugin "$plugin" "$smoke/libhelper.a"
"$cc" -B"$plugin_dir/" -v -Os -flto -fuse-linker-plugin -nostdlib -Wl,-e,app_main -Wl,-u,app_main \
  "$smoke/main.o" "$smoke/libhelper.a" -o "$smoke/smoke.elf" 2>&1 | tee "$smoke/link.log"
grep -E 'lto-wrapper|lto1' "$smoke/link.log"
"$pkg/bin/xtensa-esp32-elf-nm" "$smoke/smoke.elf" | grep ' T app_main$'
echo "PASS: real slim-object GCC LTO archive and link"
