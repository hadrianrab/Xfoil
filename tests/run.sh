#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
export TMPDIR="$build"
flags="-Wall -Wextra -Wno-missing-field-initializers -g ${CFLAGS:-}"
cc=${CC:-gcc}
$cc $flags -Isource -o "$build/test_catalog" tests/test_catalog.c
$cc $flags -o "$build/test_nxformat" tests/test_nxformat.c source/nxformat.c
$cc $flags -Itests/stubs -Isource -c tests/host_crypto.c -o "$build/host_crypto.o"
$cc $flags -Itests/stubs -Isource -c source/ncz.c -o "$build/ncz.o"
$cc $flags -Isource -o "$build/test_ncz" tests/test_ncz.c "$build/ncz.o" "$build/host_crypto.o" -lzstd -lcrypto
$cc $flags -c tests/fake_paths.c -o "$build/fake_paths.o"
$cc $flags -Dopendir=t_opendir -Dfopen=t_fopen -Itests/stubs -Isource -c source/installer.c -o "$build/installer.o"
$cc $flags -Itests/stubs -Isource -c source/nxformat.c -o "$build/nxformat.o"
$cc $flags -Itests/stubs -Isource -c tests/test_installer.c -o "$build/test_installer.o"
$cc $flags -o "$build/test_installer" "$build/test_installer.o" "$build/installer.o" "$build/nxformat.o" "$build/fake_paths.o" "$build/ncz.o" "$build/host_crypto.o" -lzstd -lcrypto
"$build/test_catalog"
"$build/test_nxformat"
"$build/test_ncz"
(cd "$build" && "$build/test_installer")
