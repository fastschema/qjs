#!/bin/sh
# Compiles the engine and the other C files to machine code: qjs_amd64.bin, qjs_arm64.bin and
# qjs_arm.bin.
# Needs Zig 0.17.1, which contains Clang and LLD for all platforms. Other versions create
# other files. Usage: build.sh <directory for the results> [compiler options]
set -eu
# The order of the files must not depend on the language of the system.
export LC_ALL=C

source=$(cd "$(dirname "$0")" && pwd)
out=$(cd "$1" && pwd)
shift
zig=$(readlink -f "$(command -v zig)")
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT

# The built-ins in JavaScript become C strings.
for file in "$source"/engine/builtins/*.js; do
	echo "static const char builtin_$(basename "$file" .js | tr - _)[] ="
	sed 's/\\/\\\\/g; s/"/\\"/g; s/.*/"&\\n"/' "$file"
	echo ";"
done > "$build/builtins.inc"

# There is no floating point contraction, because all processors must have the same results.
flags="-std=gnu11 -O2 -fPIE -ffreestanding -fbuiltin -fvisibility=hidden -fdirect-access-external-data -DNDEBUG -DCONFIG_VERSION=\"qjs\"
	-funsigned-char -fwrapv -fno-math-errno -ffp-contract=off -U__FP_FAST_FMA -U__FP_FAST_FMAF -fno-strict-aliasing -fno-stack-protector
	-fno-asynchronous-unwind-tables -fomit-frame-pointer -ffunction-sections -fdata-sections
	-nostdinc -isystem $source/libc/include -isystem $(dirname "$zig")/lib/include -I$build"

# compile_arm <compiler options> compiles one file so that it does not use r10, which Go needs there.
# Clang can only leave r9 free, so r10 becomes r9 in its result. Thumb instructions do not need
# pairs of registers that are next to each other.
compile_arm() {
	"$zig" clang "$@" -S "$file" -o "$object.s"
	sed -i '/^[[:space:]]*\./!s/\br10\b/r9/g' "$object.s"
	"$zig" clang "$1" "$2" "$3" -c "$object.s" -o "$object"
}

# compile <architecture> <compiler options> compiles all files at the same time.
compile() {
	arch=$1
	shift
	mkdir "$build/$arch"
	pids=
	for file in "$source"/engine/*.c "$source"/*.c "$source"/std/*.c "$source"/libc/*.c "$source"/libc/math/*.c \
		"$source"/image/header.c "$source"/image/entry.S; do
		# quickjs.c includes this file.
		[ "$file" != "$source/engine/ext.c" ] || continue
		object=$build/$arch/$(echo "${file#"$source/"}" | tr / _).o
		extra="-w -include $source/image/hidden.h"
		case $file in
		*.S) extra=-w ;;
		*/engine/*) extra="$extra -mllvm -inline-threshold=400" ;;
		esac
		# shellcheck disable=SC2086
		if [ "$arch" = arm ] && [ "${file%.c}" != "$file" ]; then
			compile_arm "$@" $flags $extra 2> "$object.log" &
		else
			"$zig" clang "$@" $flags $extra -c "$file" -o "$object" 2> "$object.log" &
		fi
		pids="$pids $!"
	done
	failed=
	for pid in $pids; do wait "$pid" || failed=1; done
	cat "$build/$arch"/*.log >&2
	[ -z "$failed" ]
	"$zig" ld.lld -pie --no-dynamic-linker --gc-sections --pack-dyn-relocs=relr -z notext \
		-T "$source/image/link.ld" --oformat binary -o "$build/qjs_$arch.bin" "$build/$arch"/*.o
}

for arch in ${ARCH:-amd64 arm64 arm}; do
	case $arch in
	amd64) compile amd64 --target=x86_64-unknown-none-elf -march=x86-64-v2 -mno-red-zone -DQJS_JIT=1 "$@" ;;
	# x18 belongs to the operating system and x28 to Go.
	arm64) compile arm64 --target=aarch64-unknown-none-elf -march=armv8-a -mno-outline-atomics -ffixed-x18 -ffixed-x28 -DQJS_JIT=1 "$@" ;;
	# There is no JIT for it.
	arm) compile arm --target=armv7a-none-eabihf -mfpu=vfpv3-d16 -mthumb -ffixed-r9 -fno-unwind-tables "$@" ;;
	esac
done
cp "$build"/qjs_*.bin "$out"
