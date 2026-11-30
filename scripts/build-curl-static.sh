#!/bin/sh
#
# Builds a static libcurl prefix for the record system server's HTTP data backend
# (oDFe.rs.ded, see "Record system server" in BUILD.md).  HTTP(S) only, one TLS
# backend, no other protocol, no proxy libraries, no libpsl/brotli/zstd/nghttp2/idn.
#
# The prefix holds everything the static link needs:
#
#   include/curl/curl.h ...          libcurl headers
#   lib/libcurl.a                    static libcurl
#   lib/libssl.a libcrypto.a         static TLS library (Linux and macOS: OpenSSL)
#   lib/libz.a                       static zlib (Linux and Windows)
#
# TLS backend: OpenSSL on Linux and macOS, Schannel on Windows (MSYS2/MinGW),
# so no OpenSSL there and the Windows certificate store is
# the trust store.  Certificate verification is always on in the game; on Linux
# and macOS the CA file is found through the cvar rs_api_ca or the CA path this
# build detected (override with CA_BUNDLE=<file> / CA_PATH=<dir> below).
#
# Usage:
#   scripts/build-curl-static.sh [VARIABLE=value ...]
#
#   PREFIX=<dir>     install prefix (default: build/curl-static/<version>-<os>-<arch>)
#   ARCH=<arch>      target architecture (default: uname -m); ARCH=x86 builds
#                    with -m32 for i386, needs gcc-multilib and 32-bit libs
#   CACHE=<dir>      download cache (default: build/curl-static/cache)
#   JOBS=<n>         parallel build jobs (default: number of CPUs)
#   FORCE=1          rebuild even when the prefix is up to date
#   CC=<compiler>    C compiler (default: cc / gcc from PATH)
#   CA_BUNDLE=<file> default CA bundle compiled into libcurl (default: detect)
#   CA_PATH=<dir>    default CA directory compiled into libcurl (default: detect)
#   OPENSSL_ROOT_DIR=<dir>  OpenSSL prefix (default: /usr, Homebrew openssl@3 on macOS)
#   CMAKE_GENERATOR=<gen>   CMake generator (default "Unix Makefiles")
#
# The prefix path is printed on stdout as the last line; progress and warnings
# go to stderr.  An up-to-date prefix is reused without a download or a build.
#
# Examples:
#   CURL_PREFIX=$(scripts/build-curl-static.sh)                      # host
#   CURL_PREFIX=$(scripts/build-curl-static.sh ARCH=x86)             # linux i386
#   make BUILD_CLIENT=0 USE_RECORDSYSTEM=1 RS_STATIC=1 \
#        RS_CURL_PREFIX="$CURL_PREFIX"
#
# Requires: a POSIX shell, curl or wget, tar, CMake >= 3.16, make and a C
# compiler.  Linux also needs libssl-dev and zlib1g-dev (32-bit variants for
# ARCH=x86), macOS needs openssl@3 from Homebrew, MSYS2 needs
# mingw-w64-<prefix>-cmake, -gcc, -zlib and make.
#
# Tested: macOS arm64 (this script, OpenSSL).  Linux i386/x86_64/arm64 and
# MSYS2/Schannel follow the same code path but were not built by the author.

set -eu

# Pinned release.  The checksum was computed from the downloaded tarball of
# https://curl.se/download/curl-<version>.tar.gz, update both when the version
# changes (curl security releases are ours to follow: this is a static build).
version=8.23.0
sha256=e3de77cfa6367083c776a26647fc9f633b538c06c3baa73d931a252ac8f72b49

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)

say() {
	printf '%s\n' "$*" >&2
}

die() {
	printf 'build-curl-static: %s\n' "$*" >&2
	exit 1
}

# VARIABLE=value arguments are exported, so both "PREFIX=... script" and
# "script PREFIX=..." work
for arg in "$@"; do
	case "$arg" in
	*=*) export "$arg" ;;
	*) die "unknown argument: $arg (expected VARIABLE=value)" ;;
	esac
done

case "$(uname -s)" in
Darwin)
	os=macos
	;;
Linux)
	os=linux
	;;
MINGW* | MSYS* | CYGWIN*)
	os=windows
	;;
*)
	die "unsupported platform $(uname -s): linux, macOS and MSYS2/MinGW only"
	;;
esac

arch=${ARCH:-$(uname -m)}
case "$arch" in
i386 | i486 | i586 | i686 | x86)
	arch=x86
	;;
amd64 | x64)
	arch=x86_64
	;;
arm64)
	arch=aarch64
	;;
esac

prefix=${PREFIX:-$repo/build/curl-static/$version-$os-$arch}
cache=${CACHE:-$repo/build/curl-static/cache}
force=${FORCE:-0}

jobs=${JOBS:-}
if [ -z "$jobs" ]; then
	if command -v nproc >/dev/null 2>&1; then
		jobs=$(nproc)
	elif command -v sysctl >/dev/null 2>&1; then
		jobs=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
	else
		jobs=4
	fi
fi

cflags=
ldflags=
case "$os:$arch" in
linux:x86)
	cflags="-m32"
	ldflags="-m32"
	;;
esac

tarball=curl-$version.tar.gz
url=https://curl.se/download/$tarball

# "Unix Makefiles" works in MSYS2 too ("MinGW Makefiles" refuses sh.exe in PATH)
generator=${CMAKE_GENERATOR:-Unix Makefiles}

case "$os" in
windows)
	with_ssl=SCHANNEL
	;;
*)
	with_ssl=OPENSSL
	;;
esac

# --- static libraries the prefix must provide -------------------------------

# find_static_lib <name> <dir>...: prints the path of the first match
find_static_lib() {
	name=$1
	shift
	for dir in "$@"; do
		if [ -f "$dir/$name" ]; then
			printf '%s\n' "$dir/$name"
			return 0
		fi
	done
	return 1
}

multiarch_dir() {
	case "$arch" in
	x86) echo i386-linux-gnu ;;
	x86_64) echo x86_64-linux-gnu ;;
	aarch64) echo aarch64-linux-gnu ;;
	arm) echo arm-linux-gnueabihf ;;
	*) echo "$(uname -m)-linux-gnu" ;;
	esac
}

# gcc's own library directory, where MSYS2 puts libz.a
cc_prefix() {
	cc_bin=$(command -v "${CC:-cc}" 2>/dev/null || command -v gcc 2>/dev/null || true)
	[ -n "$cc_bin" ] || return 1
	cc_dir=$(cd "$(dirname "$cc_bin")" && pwd)
	dirname "$cc_dir"
}

stamp="version=$version os=$os arch=$arch ssl=$with_ssl ca=${CA_BUNDLE:-}:${CA_PATH:-}"

prefix_ok() {
	[ -f "$prefix/.curl-static-stamp" ] || return 1
	[ "$(cat "$prefix/.curl-static-stamp")" = "$stamp" ] || return 1
	[ -f "$prefix/lib/libcurl.a" ] || return 1
	[ -f "$prefix/include/curl/curl.h" ] || return 1
	if [ "$with_ssl" = OPENSSL ]; then
		[ -f "$prefix/lib/libssl.a" ] && [ -f "$prefix/lib/libcrypto.a" ] || return 1
	fi
	return 0
}

if [ "$force" != 1 ] && prefix_ok; then
	say "build-curl-static: reusing $prefix"
	printf '%s\n' "$prefix"
	exit 0
fi

# --- download ---------------------------------------------------------------

download() {
	url=$1
	out=$2
	if command -v curl >/dev/null 2>&1; then
		curl -fsSL --max-time 600 "$url" -o "$out"
	elif command -v wget >/dev/null 2>&1; then
		wget -q -O "$out" "$url"
	else
		die "curl or wget is required"
	fi
}

checksum() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d' ' -f1
	elif command -v shasum >/dev/null 2>&1; then
		shasum -a 256 "$1" | cut -d' ' -f1
	else
		die "sha256sum or shasum is required to verify the download"
	fi
}

mkdir -p "$cache"

if [ -f "$cache/$tarball" ] && [ "$(checksum "$cache/$tarball")" = "$sha256" ]; then
	say "build-curl-static: using cached $cache/$tarball"
else
	say "build-curl-static: downloading $url"
	rm -f "$cache/$tarball"
	download "$url" "$cache/$tarball" || die "download failed: $url"
	got=$(checksum "$cache/$tarball")
	if [ "$got" != "$sha256" ]; then
		rm -f "$cache/$tarball"
		die "checksum mismatch for $tarball: got $got, expected $sha256"
	fi
fi

# --- source and build directory ---------------------------------------------

work=$prefix.build
rm -rf "$work"
mkdir -p "$work"
tar -xzf "$cache/$tarball" -C "$work" || die "cannot extract $cache/$tarball"
src=$work/curl-$version
[ -d "$src" ] || die "unexpected tarball layout: $src not found"

# --- TLS and zlib libraries -------------------------------------------------

cmake_args=
if [ "$with_ssl" = OPENSSL ]; then
	# openssl_hint is passed to CMake only when OpenSSL lives in a non-default
	# prefix (Homebrew openssl@3, a custom OPENSSL_ROOT_DIR); see
	# CMake finds an OpenSSL in /usr without a hint, so /usr is not passed as one.
	openssl_hint=${OPENSSL_ROOT_DIR:-}
	if [ -z "$openssl_hint" ] && [ "$os" = macos ]; then
		if command -v brew >/dev/null 2>&1; then
			openssl_hint=$(brew --prefix openssl@3 2>/dev/null || true)
		fi
	fi
	openssl_root=${openssl_hint:-/usr}
	[ -d "$openssl_root/include" ] || die "no OpenSSL headers in $openssl_root/include (set OPENSSL_ROOT_DIR)"
	ssl_lib=$(find_static_lib libssl.a "$openssl_root/lib" "$openssl_root/lib/$(multiarch_dir)" || true)
	crypto_lib=$(find_static_lib libcrypto.a "$openssl_root/lib" "$openssl_root/lib/$(multiarch_dir)" || true)
	[ -n "$ssl_lib" ] || die "no static libssl.a under $openssl_root (install libssl-dev / brew openssl@3)"
	[ -n "$crypto_lib" ] || die "no static libcrypto.a under $openssl_root (install libssl-dev / brew openssl@3)"
	if [ -n "$openssl_hint" ]; then
		cmake_args="$cmake_args -DOPENSSL_ROOT_DIR=$openssl_hint"
	fi
	# hand the exact static libraries to CMake, so a 32-bit build does not pick
	# the 64-bit OpenSSL of the host
	cmake_args="$cmake_args -DOPENSSL_INCLUDE_DIR=$openssl_root/include"
	cmake_args="$cmake_args -DOPENSSL_SSL_LIBRARY=$ssl_lib"
	cmake_args="$cmake_args -DOPENSSL_CRYPTO_LIBRARY=$crypto_lib"
	cmake_args="$cmake_args -DCURL_USE_OPENSSL=ON"
	say "build-curl-static: OpenSSL from $openssl_root"

	# default trust store of the library (the cvar rs_api_ca overrides it)
	ca_bundle=${CA_BUNDLE:-}
	ca_path=${CA_PATH:-}
	if [ -z "$ca_bundle" ] && [ -z "$ca_path" ]; then
		for f in /etc/ssl/certs/ca-certificates.crt /etc/pki/tls/certs/ca-bundle.crt /etc/ssl/cert.pem \
			/opt/homebrew/etc/ca-certificates/cert.pem /usr/local/etc/ca-certificates/cert.pem; do
			if [ -f "$f" ]; then
				ca_bundle=$f
				break
			fi
		done
	fi
	if [ -n "$ca_bundle" ]; then
		cmake_args="$cmake_args -DCURL_CA_BUNDLE=$ca_bundle"
		say "build-curl-static: default CA bundle $ca_bundle"
	else
		cmake_args="$cmake_args -DCURL_CA_BUNDLE=none"
	fi
	if [ -n "$ca_path" ]; then
		cmake_args="$cmake_args -DCURL_CA_PATH=$ca_path"
	else
		cmake_args="$cmake_args -DCURL_CA_PATH=none"
	fi
else
	cmake_args="$cmake_args -DCURL_USE_SCHANNEL=ON -DCURL_USE_OPENSSL=OFF"
fi

zlib_lib=
if [ "$os" = linux ]; then
	zlib_lib=$(find_static_lib libz.a /usr/lib "/usr/lib/$(multiarch_dir)" /usr/local/lib || true)
elif [ "$os" = windows ]; then
	mp=${MINGW_PREFIX:-$(cc_prefix 2>/dev/null || true)}
	zlib_lib=$(find_static_lib libz.a "$mp/lib" || true)
fi
# macOS links the system zlib dynamically (the Makefile adds -lz), no copy

# --- configure and build ----------------------------------------------------

say "build-curl-static: building curl $version for $os/$arch in $work"
# cmake writes to stdout: send it to stderr, stdout carries the prefix only.
# HTTP_ONLY switches every other protocol off; the libraries that make curl
# bigger or add a runtime dependency are off explicitly.
(
	cd "$work" &&
		cmake -S "$src" -B build -G "$generator" \
			-DCMAKE_BUILD_TYPE=Release \
			-DCMAKE_COMPILE_WARNING_AS_ERROR=OFF \
			-DCMAKE_INSTALL_PREFIX="$prefix" \
			-DCMAKE_INSTALL_LIBDIR=lib \
			-DCMAKE_C_FLAGS="$cflags" \
			-DCMAKE_EXE_LINKER_FLAGS="$ldflags" \
			-DBUILD_SHARED_LIBS=OFF \
			-DBUILD_STATIC_LIBS=ON \
			-DBUILD_CURL_EXE=OFF \
			-DBUILD_LIBCURL_DOCS=OFF \
			-DBUILD_MISC_DOCS=OFF \
			-DBUILD_TESTING=OFF \
			-DENABLE_CURL_MANUAL=OFF \
			-DHTTP_ONLY=ON \
			-DCURL_ENABLE_SSL=ON \
			-DCURL_USE_PKGCONFIG=OFF \
			-DCURL_USE_LIBPSL=OFF \
			-DCURL_USE_LIBSSH2=OFF \
			-DCURL_USE_LIBSSH=OFF \
			-DUSE_NGHTTP2=OFF \
			-DUSE_LIBIDN2=OFF \
			-DUSE_APPLE_IDN=OFF \
			-DCURL_BROTLI=OFF \
			-DCURL_ZSTD=OFF \
			-DCURL_ZLIB=ON \
			-DCURL_DISABLE_LDAP=ON \
			-DCURL_DISABLE_LDAPS=ON \
			-DENABLE_UNICODE=OFF \
			$cmake_args &&
		cmake --build build --parallel "$jobs" &&
		cmake --install build
) 1>&2 || die "curl build failed"

# --- collect the static libraries into the prefix ---------------------------

[ -f "$prefix/lib/libcurl.a" ] || die "no libcurl.a in $prefix/lib after the install"

if [ "$with_ssl" = OPENSSL ]; then
	cp -f "$ssl_lib" "$prefix/lib/libssl.a"
	cp -f "$crypto_lib" "$prefix/lib/libcrypto.a"
fi
if [ -n "$zlib_lib" ]; then
	cp -f "$zlib_lib" "$prefix/lib/libz.a"
fi

printf '%s\n' "$stamp" >"$prefix/.curl-static-stamp"
rm -rf "$work"

say "build-curl-static: static prefix ready in $prefix"
ls -1 "$prefix/lib"/*.a >&2 2>/dev/null || true
printf '%s\n' "$prefix"
