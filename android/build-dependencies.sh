#!/bin/bash
#
# Builds everything pica-client needs to be cross-built for Android, from
# upstream sources:
#
#   - the Android SDK command line tools, NDK, SDK platform and build tools
#   - a host Qt: moc, uic and rcc for the cross build, androiddeployqt and the
#     Gradle templates for packaging, and what Qt for Android itself is
#     configured against (Qt 6 cannot be cross-built without a host Qt of the
#     same version)
#   - Qt for Android, one build per ABI
#   - OpenSSL, Opus, x264, libvpx, FFmpeg, miniupnpc, ZXing-C++ and
#     webrtc-audio-processing, one build per ABI
#
# Everything ends up under android/ in this source tree: downloads in
# distfiles/, the SDK in sdk/, build trees in build/ and the results in
# prefix/<abi>/ and prefix/host/. Like the MXE tree for the Windows build,
# what is already built is kept and reused on the next run - building Qt twice
# over takes a good hour - and only what is missing is built.
#
# The libraries are built static, to be linked into pica-client's own shared
# library, with two exceptions: Qt, which on Android only exists as shared
# libraries, and webrtc-audio-processing, see build_webrtc_audio_processing.
#
# For each ABI the last step writes prefix/<abi>/share/config.site, which
# carries the toolchain, the pkg-config setup and the paths into the SDK and
# Qt, for pica-pica's configure to pick up:
#
#   CONFIG_SITE=android/prefix/arm64-v8a/share/config.site \
#       ./configure --host=aarch64-linux-android ...
#
# Usage: build-dependencies.sh [-f] [STEP...]
#
# With no STEP all of them run, in order. The steps are:
#
#   fetch                    download every source archive (useful to do the
#                            rest offline)
#   sdk                      SDK command line tools, NDK, platform, build tools
#   host-qt                  the host Qt (Qt 6 only: Qt 5 builds its host
#                            tools along with each Qt for Android)
#   openssl opus x264 libvpx ffmpeg miniupnpc zxing-cpp webrtc-audio-processing qtbase
#                            the libraries, for every ABI in ANDROID_ABIS
#   qtandroidextras          Qt 5 only, after qtbase: Qt 5's Java access,
#                            which Qt 6 has in QtCore
#   config                   config.site, pkg-config wrapper and Qt .pc files,
#                            for every ABI
#
# and one that only runs when named, for testing:
#
#   emulator                 the Android emulator, an x86_64 system image and
#                            a virtual device to run the x86_64 APK on
#
# -f / --force rebuilds the named steps even when they are built already.
# Without it a package is rebuilt only when its version here changes.
#
# Environment variables understood by this script:
#   QT_VERSION_MAJOR             6 (default) or 5. 5 builds the Qt 5.15
#                                variant, for the phones Qt 6.12 does not run
#                                on: Android 8.x, which Qt 6.12 is too new
#                                for, and 32-bit ARM ones. It is built apart
#                                from the Qt 6 one, in build-qt5/ and
#                                prefix-qt5/, as the libraries are built for
#                                another API level.
#   ANDROID_ABIS                 ABIs to build for, default "arm64-v8a x86_64".
#                                x86_64 is there for the emulator. With Qt 5,
#                                "armeabi-v7a arm64-v8a".
#   ANDROID_API                  minimum Android API level, default 28 - the
#                                lowest Qt 6.12 supports, and the one AAudio
#                                gained its voice call usage and input preset
#                                in. With Qt 5, 27: Android 8.1, the first
#                                one with an AAudio that works, see
#                                nativeaudio_aaudio.cpp
#   ANDROID_SDK_ROOT             use an SDK installed elsewhere instead of
#                                android/sdk; the packages listed below are
#                                installed into it if missing. It needs
#                                command line tools 24 or newer, for the
#                                Android CLI.
#   JAVA_HOME                    the JDK to use, 21 or newer. Taken from javac
#                                in PATH when not set.
#   GRADLE_USER_HOME             Gradle's cache, android/gradle-home by default
#   JOBS                         parallel jobs, default $(nproc)
#
# (c) Copyright  2012 - 2026 Anton Sviridenko
# https://picapica.im
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, version 3.

set -o errexit
set -o errtrace
set -o nounset
set -o pipefail

# --- versions ---------------------------------------------------------------
#
# Qt and the SDK pieces go together: Qt 6.12 is built and tested with NDK
# 30.0.16248370, compiles its Java code against android-37.0 and packages with
# build tools 37.0.0 (see "Qt for Android - prerequisites" in the Qt 6.12
# documentation). Change them together. Since API 36.1 Android platforms carry
# a minor version in their name; there is no plain android-37.
#
# 6.12 rather than 6.11 because of how 6.11 creates a window's surface: it
# waits for the Android UI thread to do it, and aborts the app when that
# thread is itself waiting for the Qt one, which the keyboard's queries make
# happen whenever a window closes with a text field focused and another one
# opens - "Failed to acquire deadlock protector for
# QAndroidPlatformOpenGLWindow::eglSurface()". 6.12 creates the surface
# without waiting.

QT6_VERSION=6.12.1
ANDROID_NDK_VERSION=30.0.16248370

# Qt 5.15's last open source release, the variant for Android 8.x and 32-bit
# ARM phones. It builds with the same NDK: its Android mkspec uses the NDK's
# LLVM tools rather than the GNU binutils that NDK r23 dropped. The archive
# has MD5 sums only; the SHA-256 below were taken from files that matched
# them.
QT5_VERSION=5.15.19
# The Gradle and Android Gradle plugin Qt 5's own Gradle template is set to
# instead of its 7.2 and 7.0.2, which do not run on the JDKs Qt 6 needs: the
# ones Qt 6.12's template uses.
QT5_GRADLE_VERSION=9.5.1
QT5_ANDROID_GRADLE_PLUGIN_VERSION=9.2.1

QT_VERSION_MAJOR=${QT_VERSION_MAJOR:-6}
case "$QT_VERSION_MAJOR" in
	6) QT_VERSION=$QT6_VERSION ;;
	5) QT_VERSION=$QT5_VERSION ;;
	*) echo "ERROR: QT_VERSION_MAJOR=$QT_VERSION_MAJOR - it is 6 or 5" >&2; exit 1 ;;
esac
ANDROID_PLATFORM=android-37.0
ANDROID_BUILD_TOOLS_VERSION=37.0.0

# The SDK command line tools, from Google's repository index
# (https://dl.google.com/android/repository/repository2-3.xml, package
# "cmdline-tools;latest", revision 24.0). Google publishes SHA-1 only.
ANDROID_CMDLINE_TOOLS_ZIP=commandlinetools-linux-17093898_latest.zip
ANDROID_CMDLINE_TOOLS_SHA1=004febf4fc1c08a429c3a8bb9811ce5b48c69652

OPENSSL_VERSION=4.1.1
OPUS_VERSION=1.5.2
# x264 has no releases, only its stable branch. This is the commit
# distributions ship as the 2024-05-13 snapshot.
X264_COMMIT=4613ac3c15fd75cebc4b9f65b7fb95e70a3acce1
X264_VERSION=0.0.20240513
LIBVPX_VERSION=1.16.0
FFMPEG_VERSION=8.1.3
MINIUPNPC_VERSION=2.3.3
ZXING_CPP_VERSION=2.3.0
WEBRTC_AUDIO_PROCESSING_VERSION=2.1
# What webrtc-audio-processing 2.1's subprojects/abseil-cpp.wrap names. Meson
# would download these itself while configuring; fetching them here with the
# rest keeps every download in one step and lets the build run offline.
ABSEIL_CPP_VERSION=20240722.0
ABSEIL_CPP_WRAP_PATCH=abseil-cpp_20240722.0-3_patch.zip

# file name in distfiles/ | URL | SHA-256
if test "$QT_VERSION_MAJOR" = 5
then
	QT_SOURCES=(
		"qtbase-everywhere-opensource-src-$QT_VERSION.tar.xz|https://download.qt.io/archive/qt/${QT_VERSION%.*}/$QT_VERSION/submodules/qtbase-everywhere-opensource-src-$QT_VERSION.tar.xz|51e91c73abacab81e64efd01bf95794e79c0e605ad80947a024769f0dd620a32"
		"qtandroidextras-everywhere-opensource-src-$QT_VERSION.tar.xz|https://download.qt.io/archive/qt/${QT_VERSION%.*}/$QT_VERSION/submodules/qtandroidextras-everywhere-opensource-src-$QT_VERSION.tar.xz|fae0198a69f55f5b74df2e26623ccf015b14405d87a9a00b6b33d8f96db8836c"
	)
else
	QT_SOURCES=(
		"qtbase-everywhere-src-$QT_VERSION.tar.xz|https://download.qt.io/official_releases/qt/${QT_VERSION%.*}/$QT_VERSION/submodules/qtbase-everywhere-src-$QT_VERSION.tar.xz|cd837bb9fd631e20439a04eaa0c2f252f19ad92fdf5adf10229d0fbc2fab2d53"
	)
fi

SOURCES=(
	"${QT_SOURCES[@]}"
	"openssl-$OPENSSL_VERSION.tar.gz|https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/openssl-$OPENSSL_VERSION.tar.gz|cb6a1080edd2f71fd0cf785d57df479fe67998aa166151f407cb50e50db8fc62"
	"opus-$OPUS_VERSION.tar.gz|https://downloads.xiph.org/releases/opus/opus-$OPUS_VERSION.tar.gz|65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1"
	"x264-$X264_VERSION.tar.bz2|https://code.videolan.org/videolan/x264/-/archive/$X264_COMMIT/x264-$X264_COMMIT.tar.bz2|2a1b197fd1fbc85045794f18c9353648a9ae3cbe194b7b92d523d096f9445464"
	"libvpx-$LIBVPX_VERSION.tar.gz|https://github.com/webmproject/libvpx/archive/v$LIBVPX_VERSION.tar.gz|7a479a3c66b9f5d5542a4c6a1b7d3768a983b1e5c14c60a9396edc9b649e015c"
	"ffmpeg-$FFMPEG_VERSION.tar.xz|https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz|7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3"
	"miniupnpc-$MINIUPNPC_VERSION.tar.gz|https://miniupnp.tuxfamily.org/files/miniupnpc-$MINIUPNPC_VERSION.tar.gz|d52a0afa614ad6c088cc9ddff1ae7d29c8c595ac5fdd321170a05f41e634bd1a"
	"zxing-cpp-$ZXING_CPP_VERSION.tar.gz|https://github.com/zxing-cpp/zxing-cpp/archive/v$ZXING_CPP_VERSION.tar.gz|64e4139103fdbc57752698ee15b5f0b0f7af9a0331ecbdc492047e0772c417ba"
	"webrtc-audio-processing-$WEBRTC_AUDIO_PROCESSING_VERSION.tar.xz|https://freedesktop.org/software/pulseaudio/webrtc-audio-processing/webrtc-audio-processing-$WEBRTC_AUDIO_PROCESSING_VERSION.tar.xz|ae9302824b2038d394f10213cab05312c564a038434269f11dbf68f511f9f9fe"
	"abseil-cpp-$ABSEIL_CPP_VERSION.tar.gz|https://github.com/abseil/abseil-cpp/releases/download/$ABSEIL_CPP_VERSION/abseil-cpp-$ABSEIL_CPP_VERSION.tar.gz|f50e5ac311a81382da7fa75b97310e4b9006474f9560ac46f54a9967f07d4ae3"
	"$ABSEIL_CPP_WRAP_PATCH|https://wrapdb.mesonbuild.com/v2/abseil-cpp_20240722.0-3/get_patch|12dd8df1488a314c53e3751abd2750cf233b830651d168b6a9f15e7d0cf71f7b"
)

# The per-ABI steps, in build order: FFmpeg links Opus, x264 and libvpx, and
# QtAndroidExtras is built with qtbase's qmake.
if test "$QT_VERSION_MAJOR" = 5
then
	LIBRARY_STEPS='openssl opus x264 libvpx ffmpeg miniupnpc zxing-cpp webrtc-audio-processing qtbase qtandroidextras'
	ALL_STEPS="fetch sdk $LIBRARY_STEPS config"
else
	LIBRARY_STEPS='openssl opus x264 libvpx ffmpeg miniupnpc zxing-cpp webrtc-audio-processing qtbase'
	ALL_STEPS="fetch sdk host-qt $LIBRARY_STEPS config"
fi
OPTIONAL_STEPS='emulator'

# For the emulator step. An x86_64 image, because that is what runs at native
# speed under KVM, on the same Android version the APK targets. The virtual
# device goes where the emulator looks by default, ~/.android/avd.
EMULATOR_SYSTEM_IMAGE=system-images/android-36/google_apis/x86_64
EMULATOR_AVD_NAME=pica-pica
EMULATOR_DEVICE=pixel_7

# Qt modules pica-client's configure asks pkg-config for, see QT_MODULES in
# configure.ac. Qt does not generate .pc files for Android, so the config step
# writes them.
QT_PKGCONFIG_MODULES='Core Gui Widgets Sql Network'

# --- settings ---------------------------------------------------------------

JOBS=${JOBS:-$(nproc)}

android_dir=$(cd "$(dirname "$0")" && pwd)
distfiles_dir=$android_dir/distfiles

if test "$QT_VERSION_MAJOR" = 5
then
	ANDROID_ABIS=${ANDROID_ABIS:-armeabi-v7a arm64-v8a}
	ANDROID_API=${ANDROID_API:-27}
	build_dir=$android_dir/build-qt5
	prefix_dir=$android_dir/prefix-qt5
else
	ANDROID_ABIS=${ANDROID_ABIS:-arm64-v8a x86_64}
	ANDROID_API=${ANDROID_API:-28}
	build_dir=$android_dir/build
	prefix_dir=$android_dir/prefix
fi
sdk_root=${ANDROID_SDK_ROOT:-$android_dir/sdk}
# Gradle's own home: the Gradle distribution Qt's wrapper downloads, and the
# Android Gradle plugin and everything it needs, which Qt's offline build and
# "make apk" read. Kept here rather than in ~/.gradle like the rest.
GRADLE_USER_HOME=${GRADLE_USER_HOME:-$android_dir/gradle-home}
export GRADLE_USER_HOME
ndk_root=$sdk_root/ndk/$ANDROID_NDK_VERSION
toolchain_dir=$ndk_root/toolchains/llvm/prebuilt/linux-x86_64
host_qt_prefix=$prefix_dir/host/qt

force=0

function die {
	echo "ERROR: $*" >&2
	exit 1
}

function note {
	echo "*** $*"
}

function on_error {
	echo "ERROR: $0 failed at line $1 (exit code $2), build aborted" >&2
}

trap 'on_error $LINENO $?' ERR

function usage {
	sed -n '/^# Usage:/,/^# -f/p' "$0" | sed 's/^# \{0,1\}//'
}

# --- host tools -------------------------------------------------------------

# command | Ubuntu package | Gentoo package
HOST_TOOLS=(
	"curl|curl|net-misc/curl"
	"unzip|unzip|app-arch/unzip"
	"xz|xz-utils|app-arch/xz-utils"
	"bzip2|bzip2|app-arch/bzip2"
	"make|make|dev-build/make"
	"cc|build-essential|sys-devel/gcc"
	"c++|build-essential|sys-devel/gcc"
	"perl|perl|dev-lang/perl"
	"cmake|cmake|dev-build/cmake"
	"ninja|ninja-build|app-alternatives/ninja"
	"meson|meson|dev-build/meson"
	"nasm|nasm|dev-lang/nasm"
	"pkg-config|pkgconf|dev-util/pkgconf"
	"javac|openjdk-21-jdk-headless|dev-java/openjdk:21"
	"sha256sum|coreutils|sys-apps/coreutils"
	"sha1sum|coreutils|sys-apps/coreutils"
)

# Nothing is installed from here: the list of what is missing is printed with
# the command that installs it, and the rest is left to whoever runs this.
function check_host_tools {
	local entry command ubuntu_package gentoo_package distro
	local missing_commands='' ubuntu_packages='' gentoo_packages=''

	for entry in "${HOST_TOOLS[@]}"
	do
		IFS='|' read -r command ubuntu_package gentoo_package <<< "$entry"
		command -v "$command" > /dev/null && continue
		missing_commands="$missing_commands $command"
		case " $ubuntu_packages " in *" $ubuntu_package "*) ;; *) ubuntu_packages="$ubuntu_packages $ubuntu_package" ;; esac
		case " $gentoo_packages " in *" $gentoo_package "*) ;; *) gentoo_packages="$gentoo_packages $gentoo_package" ;; esac
	done

	if test -n "$missing_commands"
	then
		distro=$( (. /etc/os-release && echo "${ID:-}") 2>/dev/null || true)
		{
			echo "ERROR: these programs are needed and not found:$missing_commands"
			case "$distro" in
				ubuntu|debian) echo "Install them with:  sudo apt-get install$ubuntu_packages" ;;
				gentoo)        echo "Install them with:  emerge --ask --noreplace$gentoo_packages" ;;
				*)             echo "Ubuntu packages:$ubuntu_packages"
				               echo "Gentoo packages:$gentoo_packages" ;;
			esac
		} >&2
		exit 1
	fi

	check_version cmake "$(cmake --version | sed -n 's/^cmake version //p')" 3.22 \
		"Qt $QT_VERSION needs CMake 3.22 or newer to build"
	check_version meson "$(meson --version)" 0.63 \
		"webrtc-audio-processing $WEBRTC_AUDIO_PROCESSING_VERSION needs meson 0.63 or newer"
}

# check_version NAME FOUND MINIMUM WHY
function check_version {
	test "$(printf '%s\n%s\n' "$3" "$2" | sort -V | head -n 1)" = "$3" \
		|| die "$1 $2 is too old: $4"
}

# Qt and Gradle both find the JDK through JAVA_HOME. Qt 6.12 wants 21 or newer.
function setup_java {
	local javac_path version

	if test -z "${JAVA_HOME:-}"
	then
		javac_path=$(readlink -f "$(command -v javac)")
		JAVA_HOME=$(dirname "$(dirname "$javac_path")")
	fi

	test -x "$JAVA_HOME/bin/javac" || die "JAVA_HOME=$JAVA_HOME has no bin/javac"

	version=$("$JAVA_HOME/bin/javac" -version 2>&1 | sed -n 's/^javac \([0-9]*\).*/\1/p')
	test -n "$version" && test "$version" -ge 21 \
		|| die "the JDK in $JAVA_HOME is version ${version:-unknown}, Qt $QT_VERSION for Android needs 21 or newer"

	export JAVA_HOME
}

# --- downloads --------------------------------------------------------------

# fetch FILE: download FILE, as listed in SOURCES, into distfiles/ unless it
# is there already, and check it against its SHA-256 either way
function fetch {
	local wanted=$1
	local entry file url sha256

	for entry in "${SOURCES[@]}"
	do
		IFS='|' read -r file url sha256 <<< "$entry"
		test "$file" = "$wanted" || continue

		mkdir -p "$distfiles_dir"

		if ! test -f "$distfiles_dir/$file"
		then
			note "downloading $url"
			curl -fL --retry 3 -o "$distfiles_dir/$file.part" "$url"
			mv "$distfiles_dir/$file.part" "$distfiles_dir/$file"
		fi

		echo "$sha256  $distfiles_dir/$file" | sha256sum --check --quiet \
			|| die "$distfiles_dir/$file does not match its SHA-256 - remove it to download it again"
		return
	done

	die "internal error: $wanted is not listed in SOURCES"
}

function fetch_all {
	local entry file

	for entry in "${SOURCES[@]}"
	do
		file=${entry%%|*}
		fetch "$file"
	done
}

# unpack FILE DIR: unpack FILE from distfiles/ into a fresh DIR, stripping
# the archive's own top directory, whatever it is called
function unpack {
	rm -rf "$2"
	mkdir -p "$2"
	tar -xf "$distfiles_dir/$1" -C "$2" --strip-components=1
}

# --- Android SDK ------------------------------------------------------------

# Since command line tools 24, sdkmanager is a deprecated wrapper around the
# Android CLI, "android sdk". Called directly because only the CLI takes
# --no-metrics: without it, it reports to Google every command it runs, with
# its flags and the names of some environment variables. Note that on its
# first run the CLI downloads its own binary into ~/.android/bin, outside the
# SDK and unversioned.
function android_cli {
	"$sdk_root/cmdline-tools/latest/bin/android" --no-metrics --sdk="$sdk_root" "$@"
}

function setup_sdk {
	local unpack_dir missing=''

	if ! test -x "$sdk_root/cmdline-tools/latest/bin/android"
	then
		mkdir -p "$distfiles_dir"
		if ! test -f "$distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP"
		then
			note "downloading the Android SDK command line tools"
			curl -fL --retry 3 -o "$distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP.part" \
				"https://dl.google.com/android/repository/$ANDROID_CMDLINE_TOOLS_ZIP"
			mv "$distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP.part" "$distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP"
		fi
		echo "$ANDROID_CMDLINE_TOOLS_SHA1  $distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP" | sha1sum --check --quiet \
			|| die "$distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP does not match its SHA-1 - remove it to download it again"

		# The tools find the SDK they belong to from where they are installed,
		# which has to be <sdk>/cmdline-tools/<something>/
		note "installing the SDK command line tools into $sdk_root"
		unpack_dir=$build_dir/cmdline-tools
		rm -rf "$unpack_dir"
		mkdir -p "$unpack_dir" "$sdk_root/cmdline-tools"
		unzip -q "$distfiles_dir/$ANDROID_CMDLINE_TOOLS_ZIP" -d "$unpack_dir"
		rm -rf "$sdk_root/cmdline-tools/latest"
		mv "$unpack_dir/cmdline-tools" "$sdk_root/cmdline-tools/latest"
		rm -rf "$unpack_dir"
	fi

	# The CLI only asks for what is not there: it checks for updates of
	# everything named, which takes time and is not wanted - the versions are
	# pinned. There is no license prompt any more; installing a package is
	# taken as accepting the Android SDK terms
	# (https://developer.android.com/studio/terms), and the CLI writes
	# <sdk>/licenses/ itself.
	test -d "$ndk_root"                                            || missing="$missing ndk/$ANDROID_NDK_VERSION"
	test -d "$sdk_root/platforms/$ANDROID_PLATFORM"                || missing="$missing platforms/$ANDROID_PLATFORM"
	test -d "$sdk_root/build-tools/$ANDROID_BUILD_TOOLS_VERSION"   || missing="$missing build-tools/$ANDROID_BUILD_TOOLS_VERSION"
	test -d "$sdk_root/platform-tools"                             || missing="$missing platform-tools"

	if test -z "$missing"
	then
		note "the SDK packages are installed already, skipping"
		return
	fi

	note "installing SDK packages:$missing"
	note "this accepts the Android SDK terms, https://developer.android.com/studio/terms"
	# shellcheck disable=SC2086
	android_cli sdk install $missing < /dev/null
}

# The emulator, a system image and a virtual device using them. avdmanager is
# still the plain command line tool rather than a front for the Android CLI,
# and takes the system image in the old ';' notation.
function setup_emulator {
	local missing='' image_dir=$sdk_root/${EMULATOR_SYSTEM_IMAGE}

	test -x "$sdk_root/cmdline-tools/latest/bin/android" || die "no SDK command line tools in $sdk_root - run the sdk step first"

	test -x "$sdk_root/emulator/emulator" || missing="$missing emulator"
	test -d "$image_dir"                  || missing="$missing $EMULATOR_SYSTEM_IMAGE"

	if test -n "$missing"
	then
		note "installing SDK packages:$missing"
		note "this accepts the Android SDK terms, https://developer.android.com/studio/terms"
		# shellcheck disable=SC2086
		android_cli sdk install $missing < /dev/null
	else
		note "the emulator and its system image are installed already, skipping"
	fi

	if env ANDROID_SDK_ROOT="$sdk_root" "$sdk_root/cmdline-tools/latest/bin/avdmanager" list avd -c \
		| grep -qx "$EMULATOR_AVD_NAME"
	then
		note "the virtual device $EMULATOR_AVD_NAME exists already, skipping"
	else
		note "creating the virtual device $EMULATOR_AVD_NAME"
		# "no" answers its question whether to create a custom hardware profile
		echo no | env ANDROID_SDK_ROOT="$sdk_root" "$sdk_root/cmdline-tools/latest/bin/avdmanager" \
			create avd -n "$EMULATOR_AVD_NAME" -d "$EMULATOR_DEVICE" \
			-k "$(echo "$EMULATOR_SYSTEM_IMAGE" | tr / ';')"
	fi

	# Without KVM the emulator still starts, but an x86_64 Android on a
	# software CPU is too slow to be of use
	if ! test -r /dev/kvm || ! test -w /dev/kvm
	then
		note "WARNING: /dev/kvm is missing or not accessible to $(id -un) - the emulator needs KVM"
		note "(enable KVM in the kernel and add yourself to the kvm group)"
	fi

	note "start it with:  $sdk_root/emulator/emulator -avd $EMULATOR_AVD_NAME -no-metrics"
}

function require_ndk {
	test -x "$toolchain_dir/bin/clang" || die "no NDK $ANDROID_NDK_VERSION in $ndk_root - run the sdk step first"
}

# --- per ABI settings -------------------------------------------------------

# Sets the variables the build functions below use for one ABI.
function setup_abi {
	abi=$1

	case "$abi" in
		arm64-v8a)
			triple=aarch64-linux-android
			openssl_target=android-arm64
			ffmpeg_arch=aarch64
			libvpx_target=arm64-android-gcc
			meson_cpu_family=aarch64
			;;
		x86_64)
			triple=x86_64-linux-android
			openssl_target=android-x86_64
			ffmpeg_arch=x86_64
			libvpx_target=x86_64-android-gcc
			meson_cpu_family=x86_64
			;;
		armeabi-v7a)
			# The NDK's compilers are named armv7a-, its directories arm-.
			# NEON is a given: every armeabi-v7a device Android 8 runs on
			# has it, and the NDK has enabled it by default since r21.
			triple=armv7a-linux-androideabi
			openssl_target=android-arm
			ffmpeg_arch=arm
			libvpx_target=armv7-android-gcc
			meson_cpu_family=arm
			;;
		*)
			die "unsupported ABI $abi - arm64-v8a, x86_64 and armeabi-v7a are"
			;;
	esac

	CC=$toolchain_dir/bin/$triple$ANDROID_API-clang
	CXX=$toolchain_dir/bin/$triple$ANDROID_API-clang++
	AR=$toolchain_dir/bin/llvm-ar
	NM=$toolchain_dir/bin/llvm-nm
	RANLIB=$toolchain_dir/bin/llvm-ranlib
	STRIP=$toolchain_dir/bin/llvm-strip
	STRINGS=$toolchain_dir/bin/llvm-strings

	abi_prefix=$prefix_dir/$abi
	abi_build_dir=$build_dir/$abi
	pkg_config=$abi_prefix/bin/pkg-config
}

# The libraries find each other through pkg-config, and it must not see the
# host system's .pc files: on a Gentoo or Ubuntu with FFmpeg's or Opus'
# development files installed those would be picked up, and the host
# libraries linked into an Android build. --static, because every library
# here but Qt and webrtc-audio-processing is static, so their own
# dependencies have to be named on the link line too.
function write_pkg_config_wrapper {
	local host_pkg_config

	host_pkg_config=$(command -v pkg-config)
	mkdir -p "$abi_prefix/bin" "$abi_prefix/lib/pkgconfig"

	cat > "$pkg_config" <<EOF
#!/bin/sh
# Generated by android/build-dependencies.sh: pkg-config that sees the
# $abi libraries in $abi_prefix and nothing else.
PKG_CONFIG_LIBDIR='$abi_prefix/lib/pkgconfig'
export PKG_CONFIG_LIBDIR
unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR
exec '$host_pkg_config' --static "\$@"
EOF
	chmod +x "$pkg_config"
}

# --- steps ------------------------------------------------------------------

# is_built PREFIX NAME VERSION: whether the stamp an earlier run left is there
# and -f does not ask for a rebuild anyway
function is_built {
	test "$force" = 0 && has_stamp "$@"
}

# has_stamp PREFIX NAME VERSION: whether NAME VERSION is built, -f or not -
# for what a step needs built before it
function has_stamp {
	test -f "$1/.installed/$2-$3"
}

function mark_built {
	mkdir -p "$1/.installed"
	rm -f "$1/.installed/$2"-*
	touch "$1/.installed/$2-$3"
}

# The host Qt is only ever used to build with - its moc, uic, rcc and
# androiddeployqt - and as what Qt for Android is configured against, so
# whatever the host system has that Qt could link to is switched off: no
# X11, no OpenGL, no D-Bus. That also keeps the list of development packages
# the host needs down to a compiler.
function build_host_qt {
	local src=$build_dir/host/qtbase
	local obj=$build_dir/host/qtbase-build

	if is_built "$prefix_dir/host" qtbase "$QT_VERSION"
	then
		note "host Qt $QT_VERSION is already built, skipping"
		return
	fi

	fetch "qtbase-everywhere-src-$QT_VERSION.tar.xz"
	note "building host Qt $QT_VERSION"
	unpack "qtbase-everywhere-src-$QT_VERSION.tar.xz" "$src"
	rm -rf "$obj" "$host_qt_prefix"
	mkdir -p "$obj"

	(
		cd "$obj"
		"$src/configure" -prefix "$host_qt_prefix" -release \
			-nomake examples -nomake tests \
			-no-opengl -no-feature-xcb -no-feature-dbus -no-feature-glib \
			-no-feature-icu -no-feature-fontconfig -no-feature-libudev \
			-openssl no \
			-no-feature-system-zlib -no-feature-system-pcre2 \
			-no-feature-system-freetype -no-feature-system-harfbuzz \
			-no-feature-system-png -no-feature-system-jpeg \
			-no-feature-system-sqlite
		cmake --build . --parallel "$JOBS"
		cmake --install .
	)

	rm -rf "$src" "$obj"
	mark_built "$prefix_dir/host" qtbase "$QT_VERSION"
}

function build_openssl {
	local src=$abi_build_dir/openssl

	fetch "openssl-$OPENSSL_VERSION.tar.gz"
	unpack "openssl-$OPENSSL_VERSION.tar.gz" "$src"

	# OpenSSL's android-* targets find the NDK through ANDROID_NDK_ROOT and
	# pick <triple><api>-clang from PATH by themselves. -fPIC because the
	# static libraries end up inside a shared library, which OpenSSL does not
	# expect of a no-shared build.
	#
	# What an earlier version installed goes first: a header the new one no
	# longer has would otherwise stay in include/openssl and be found.
	(
		cd "$src"
		env PATH="$toolchain_dir/bin:$PATH" ANDROID_NDK_ROOT="$ndk_root" \
			./Configure "$openssl_target" -D__ANDROID_API__="$ANDROID_API" \
			--prefix="$abi_prefix" --libdir=lib \
			no-shared no-tests no-docs -fPIC
		env PATH="$toolchain_dir/bin:$PATH" ANDROID_NDK_ROOT="$ndk_root" make -j"$JOBS"
		rm -rf "$abi_prefix/include/openssl" "$abi_prefix/lib/cmake/OpenSSL" \
			"$abi_prefix/lib/engines-"* "$abi_prefix/lib/ossl-modules" \
			"$abi_prefix/bin/openssl" "$abi_prefix/bin/c_rehash"
		rm -f "$abi_prefix/lib/libssl.a" "$abi_prefix/lib/libcrypto.a" \
			"$abi_prefix/lib/pkgconfig/libssl.pc" "$abi_prefix/lib/pkgconfig/libcrypto.pc" \
			"$abi_prefix/lib/pkgconfig/openssl.pc"
		env PATH="$toolchain_dir/bin:$PATH" ANDROID_NDK_ROOT="$ndk_root" make install_sw
	)
}

function build_opus {
	local src=$abi_build_dir/opus

	fetch "opus-$OPUS_VERSION.tar.gz"
	unpack "opus-$OPUS_VERSION.tar.gz" "$src"

	(
		cd "$src"
		./configure --host="$triple" --prefix="$abi_prefix" \
			--disable-shared --enable-static --with-pic \
			--disable-doc --disable-extra-programs \
			CC="$CC" AR="$AR" RANLIB="$RANLIB" STRIP="$STRIP"
		make -j"$JOBS"
		make install
	)
}

function build_x264 {
	local src=$abi_build_dir/x264

	fetch "x264-$X264_VERSION.tar.bz2"
	unpack "x264-$X264_VERSION.tar.bz2" "$src"

	# x264 assembles its aarch64 code with the compiler and its x86 code with
	# nasm, and picks the right one by itself. PKGCONFIG because it would
	# otherwise run the host's pkg-config.
	(
		cd "$src"
		env CC="$CC" AR="$AR" RANLIB="$RANLIB" STRIP="$STRIP" STRINGS="$STRINGS" PKGCONFIG="$pkg_config" \
			./configure --host="$triple" --prefix="$abi_prefix" \
			--enable-static --enable-pic --disable-cli --disable-opencl
		make -j"$JOBS"
		make install
	)
}

function build_libvpx {
	local src=$abi_build_dir/libvpx
	local as_args=() as_env=()

	fetch "libvpx-$LIBVPX_VERSION.tar.gz"
	unpack "libvpx-$LIBVPX_VERSION.tar.gz" "$src"

	# On ARM the compiler is the assembler (the NDK has had no GNU as since
	# r24); on x86_64 it is nasm. Only VP9 is built: it is the one libvpx
	# codec pica-client uses, and realtime-only drops the encoder's two pass
	# and "good"/"best" quality machinery a call never asks for.
	if test "$abi" = x86_64
	then
		as_args=(--as=nasm)
	else
		as_env=(AS="$CC")
	fi

	(
		cd "$src"
		env CC="$CC" CXX="$CXX" AR="$AR" LD="$CC" NM="$NM" STRIP="$STRIP" "${as_env[@]}" \
			./configure --target="$libvpx_target" --prefix="$abi_prefix" \
			--enable-pic --enable-static --disable-shared \
			--disable-examples --disable-tools --disable-docs --disable-unit-tests \
			--disable-install-bins --disable-install-srcs \
			--disable-vp8 --enable-vp9 --enable-realtime-only \
			"${as_args[@]}"
		make -j"$JOBS"
		make install
	)
}

# check_ffmpeg_config BUILD_DIR SYMBOL...: FFmpeg's configure quietly leaves
# out whatever it finds no prerequisite for, rather than failing. These are
# the things pica-client on Android cannot do without. The codecs and devices
# are components, which FFmpeg 5.1 moved out of config.h into
# config_components.h.
function check_ffmpeg_config {
	local dir=$1 symbol
	shift

	for symbol in "$@"
	do
		grep -q "^#define $symbol 1$" "$dir/config_components.h" \
			|| die "FFmpeg was configured without $symbol - see $dir/ffbuild/config.log"
	done
}

function build_ffmpeg {
	local src=$abi_build_dir/ffmpeg
	local asm_args=()

	fetch "ffmpeg-$FFMPEG_VERSION.tar.xz"
	unpack "ffmpeg-$FFMPEG_VERSION.tar.xz" "$src"

	test "$abi" = x86_64 && asm_args=(--x86asmexe=nasm)

	# --disable-autodetect so that nothing is linked in because configure
	# happened to find it; what is wanted is enabled by name:
	#   - mediacodec and jni: the hardware encoders and decoders
	#     (h264/hevc/vp9_mediacodec)
	#   - libx264, libvpx, libopus: the software codecs pica-client asks for by
	#     name, see kVideoEncoders in videodevice.cpp
	#   - android_camera: NDK Camera2 behind libavdevice, which lets
	#     VideoDevice keep its capture path; the only input device built
	# No network: pica-client does its own.
	(
		cd "$src"
		./configure --prefix="$abi_prefix" \
			--enable-cross-compile --target-os=android --arch="$ffmpeg_arch" \
			--cc="$CC" --cxx="$CXX" --ar="$AR" --nm="$NM" \
			--ranlib="$RANLIB" --strip="$STRIP" --pkg-config="$pkg_config" \
			--enable-pic --disable-shared --enable-static \
			--disable-programs --disable-doc --disable-network \
			--disable-autodetect \
			--enable-gpl \
			--enable-jni --enable-mediacodec \
			--enable-libx264 --enable-libvpx --enable-libopus \
			--disable-indevs --enable-indev=android_camera --disable-outdevs \
			"${asm_args[@]}"
		check_ffmpeg_config . \
			CONFIG_H264_MEDIACODEC_ENCODER CONFIG_HEVC_MEDIACODEC_ENCODER \
			CONFIG_H264_MEDIACODEC_DECODER CONFIG_HEVC_MEDIACODEC_DECODER \
			CONFIG_VP9_MEDIACODEC_DECODER \
			CONFIG_LIBX264_ENCODER CONFIG_LIBVPX_VP9_ENCODER \
			CONFIG_LIBOPUS_ENCODER CONFIG_LIBOPUS_DECODER \
			CONFIG_ANDROID_CAMERA_INDEV
		make -j"$JOBS"
		make install
	)
}

# miniupnpc's Makefile works out the target from "$CC -dumpmachine" and has
# no static-only install target that does not want the shared library and
# the programs built first, so the static library is built alone and
# installed by hand. pica-pica's configure looks for it with AC_CHECK_LIB,
# not pkg-config, so there is no .pc file to write.
function build_miniupnpc {
	local src=$abi_build_dir/miniupnpc

	fetch "miniupnpc-$MINIUPNPC_VERSION.tar.gz"
	unpack "miniupnpc-$MINIUPNPC_VERSION.tar.gz" "$src"

	(
		cd "$src"
		# -fPIC by hand: the Makefile adds it with +=, which a CFLAGS given
		# on the make command line overrides
		make CC="$CC" AR="$AR" CFLAGS='-O2 -fPIC' build/libminiupnpc.a
		install -d "$abi_prefix/include/miniupnpc" "$abi_prefix/lib"
		install -m 644 include/*.h "$abi_prefix/include/miniupnpc/"
		install -m 644 build/libminiupnpc.a "$abi_prefix/lib/"
	)
}

# ZXing-C++ draws the QR code of one's own Pica Pica ID and reads a contact's
# from the camera. It builds with CMake only, through the NDK's own toolchain
# file. The default writer (ON, the classic MultiFormatWriter) is enough -
# configure accepts either - and keeps the bundled libzint out.
function build_zxing_cpp {
	local src=$abi_build_dir/zxing-cpp

	fetch "zxing-cpp-$ZXING_CPP_VERSION.tar.gz"
	unpack "zxing-cpp-$ZXING_CPP_VERSION.tar.gz" "$src"

	cmake -S "$src" -B "$src/build" -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE="$ndk_root/build/cmake/android.toolchain.cmake" \
		-DANDROID_ABI="$abi" -DANDROID_PLATFORM="android-$ANDROID_API" \
		-DANDROID_STL=c++_shared \
		-DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_INSTALL_PREFIX="$abi_prefix" -DCMAKE_INSTALL_LIBDIR=lib \
		-DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
		-DZXING_READERS=ON -DZXING_WRITERS=ON \
		-DZXING_EXAMPLES=OFF -DZXING_BLACKBOX_TESTS=OFF -DZXING_UNIT_TESTS=OFF
	cmake --build "$src/build" --parallel "$JOBS"
	cmake --install "$src/build"
}

# Built as a shared library, unlike the rest. Its abseil dependency comes
# from a meson subproject, and with abseil internal like that
# webrtc-audio-processing's meson.build expects the library to carry abseil
# inside itself: the .pc file it installs names no abseil. A static
# webrtc-audio-processing would leave abseil's objects out of it, and they are
# not installed on their own. As a shared library abseil is linked in, and it
# ships in the APK next to pica-client's own library. Meson builds Android
# shared libraries without a version suffix, which Android requires.
#
# Linked for 16 KB pages: Android 15 devices can run with them, Google Play
# refuses native libraries that are not aligned for them, and NDK r27 still
# aligns for 4 KB unless told otherwise. Qt does this for its own libraries;
# the static ones here are aligned by whatever links them.
function build_webrtc_audio_processing {
	local src=$abi_build_dir/webrtc-audio-processing
	local cross_file=$abi_build_dir/meson-cross.ini

	fetch "webrtc-audio-processing-$WEBRTC_AUDIO_PROCESSING_VERSION.tar.xz"
	fetch "abseil-cpp-$ABSEIL_CPP_VERSION.tar.gz"
	fetch "$ABSEIL_CPP_WRAP_PATCH"
	unpack "webrtc-audio-processing-$WEBRTC_AUDIO_PROCESSING_VERSION.tar.xz" "$src"

	# Meson takes a wrap's files from packagecache/ when they are there and
	# checks them against the hashes in the .wrap, same as a download
	mkdir -p "$src/subprojects/packagecache"
	cp "$distfiles_dir/abseil-cpp-$ABSEIL_CPP_VERSION.tar.gz" \
	   "$distfiles_dir/$ABSEIL_CPP_WRAP_PATCH" \
	   "$src/subprojects/packagecache/"

	cat > "$cross_file" <<EOF
[binaries]
c = '$CC'
cpp = '$CXX'
ar = '$AR'
strip = '$STRIP'
pkg-config = '$pkg_config'

[properties]
needs_exe_wrapper = true

[built-in options]
c_link_args = ['-Wl,-z,max-page-size=16384']
cpp_link_args = ['-Wl,-z,max-page-size=16384']

[host_machine]
system = 'android'
cpu_family = '$meson_cpu_family'
cpu = '$meson_cpu_family'
endian = 'little'
EOF

	(
		cd "$src"
		meson setup build --cross-file "$cross_file" \
			--prefix "$abi_prefix" --libdir lib --buildtype release \
			--default-library shared -Dabseil-cpp:default_library=static \
			--wrap-mode nodownload --force-fallback-for abseil-cpp \
			-Dgnustl=disabled
		meson compile -C build -j "$JOBS"
		meson install -C build
	)
}

function build_qtbase {
	local src=$abi_build_dir/qtbase
	local obj=$abi_build_dir/qtbase-build

	if test "$QT_VERSION_MAJOR" = 5
	then
		build_qt5base
		return
	fi

	has_stamp "$prefix_dir/host" qtbase "$QT_VERSION" || die "host Qt $QT_VERSION is not built - run the host-qt step first"

	fetch "qtbase-everywhere-src-$QT_VERSION.tar.xz"
	unpack "qtbase-everywhere-src-$QT_VERSION.tar.xz" "$src"
	rm -rf "$obj" "$abi_prefix/qt"
	mkdir -p "$obj"

	# Qt builds its Java parts with Gradle offline and only checks that the
	# Android Gradle plugin and what it needs are in the Gradle cache
	# (GRADLE_USER_HOME). Fill the cache first with Qt's own resolve action, for every
	# Gradle project in qtbase; once cached this needs no network.
	local project
	for project in src/android/jar src/network/android/jar src/plugins/networkinformation/android/jar
	do
		cmake -E env "ANDROID_SDK_ROOT=$sdk_root" cmake \
			-DACTION_RESOLVE_GRADLE=ON \
			"-DQT_ROOT_DIR=$src" \
			"-DGRADLE_PROJECT_DIR=$src/$project" \
			-DGRADLE_BUILD_VARIANT=Release \
			"-DQT_ANDROID_SDK_BUILD_TOOLS_REVISION=$ANDROID_BUILD_TOOLS_VERSION" \
			-P "$src/cmake/QtSetupAndroid.cmake"
	done

	# Qt's own TLS backend is left out: pica-client does TLS with OpenSSL
	# directly and never through QtNetwork. The Java side is compiled for 17,
	# which is what the Gradle template androiddeployqt packages with expects.
	(
		cd "$obj"
		"$src/configure" -prefix "$abi_prefix/qt" -release \
			-qt-host-path "$host_qt_prefix" \
			-android-sdk "$sdk_root" -android-ndk "$ndk_root" \
			-android-ndk-platform "android-$ANDROID_API" \
			-android-abis "$abi" \
			-android-javac-source 17 -android-javac-target 17 \
			-nomake examples -nomake tests \
			-openssl no
		cmake --build . --parallel "$JOBS"
		cmake --install .
	)

	rm -rf "$src" "$obj"
}

# Qt 5 builds its own host tools along with it - qmake, moc, uic, rcc and
# androiddeployqt end up in the same prefix, so there is no host Qt to build
# first. Its Java side is compiled for 8 rather than Qt 5's default 7, which
# today's JDKs refuse. ANDROID_API_VERSION names the SDK platform it is
# compiled against: left to itself Qt 5 wants android-31 or guesses the
# newest from the platforms' names, which it cannot do since they have a
# minor version in them. It is read when the Java code is built, so it has to
# be there for make, not only for configure.
function build_qt5base {
	local src=$abi_build_dir/qtbase
	local obj=$abi_build_dir/qtbase-build

	fetch "qtbase-everywhere-opensource-src-$QT_VERSION.tar.xz"
	unpack "qtbase-everywhere-opensource-src-$QT_VERSION.tar.xz" "$src"
	rm -rf "$obj" "$abi_prefix/qt"
	mkdir -p "$obj"
	# QtAndroidExtras is installed into Qt's prefix, and went with it
	rm -f "$abi_prefix/.installed/qtandroidextras-"*

	# The test for <future> links with -lpthread, which Android has in its
	# libc. The NDK used to have an empty libpthread for such builds and no
	# longer does, so the test fails and Qt goes without the feature - and
	# without QThread::create(), which pica-client uses.
	sed -i 's|"unix:!vxworks:LIBS += -lpthread"|"unix:!vxworks:!android:LIBS += -lpthread"|' \
		"$src/src/corelib/configure.json"
	grep -q '"unix:!vxworks:!android:LIBS += -lpthread"' "$src/src/corelib/configure.json" \
		|| die "Qt $QT_VERSION's <future> test is not what build-dependencies.sh expects to change"

	(
		cd "$obj"
		export ANDROID_API_VERSION=$ANDROID_PLATFORM
		"$src/configure" -xplatform android-clang -prefix "$abi_prefix/qt" \
			-opensource -confirm-license -release \
			-android-sdk "$sdk_root" -android-ndk "$ndk_root" \
			-android-ndk-host linux-x86_64 \
			-android-ndk-platform "android-$ANDROID_API" \
			-android-abis "$abi" \
			-android-javac-source 8 -android-javac-target 8 \
			-nomake examples -nomake tests \
			-no-openssl
		make -j"$JOBS"
		make install
	)

	rm -rf "$src" "$obj"
	update_qt5_gradle_template "$abi_prefix/qt"
}

# update_qt5_gradle_template QT: set the Gradle project androiddeployqt makes
# from QT's templates to QT5_GRADLE_VERSION and
# QT5_ANDROID_GRADLE_PLUGIN_VERSION. It is done here rather than with a
# build.gradle in the app's package directory because androiddeployqt only
# puts a package file over a template one that is older. The build.gradle is
# Qt 6.12's, but for Qt 5's Java sources and its loader, which needs the
# native libraries extracted, and the namespace, which plugin 8 and later want
# and Qt 5 does not pass on: it is read from the manifest androiddeployqt
# writes.
function update_qt5_gradle_template {
	local qt=$1

	sed -i "s|^distributionUrl=.*|distributionUrl=https\\\\://services.gradle.org/distributions/gradle-$QT5_GRADLE_VERSION-bin.zip|" \
		"$qt/src/3rdparty/gradle/gradle/wrapper/gradle-wrapper.properties"

	cat > "$qt/src/android/templates/build.gradle" <<EOF
// Written by pica-pica's android/build-dependencies.sh in place of Qt 5's own,
// for Gradle $QT5_GRADLE_VERSION and the Android Gradle plugin $QT5_ANDROID_GRADLE_PLUGIN_VERSION
buildscript {
    repositories {
        google()
        mavenCentral()
    }

    dependencies {
        classpath 'com.android.tools.build:gradle:$QT5_ANDROID_GRADLE_PLUGIN_VERSION'
    }
}

repositories {
    google()
    mavenCentral()
}

apply plugin: 'com.android.application'

dependencies {
    implementation fileTree(dir: 'libs', include: ['*.jar', '*.aar'])
}

android {
    namespace = new groovy.xml.XmlSlurper().parse(file('AndroidManifest.xml')).@package.text()
    compileSdkVersion androidCompileSdkVersion
    buildToolsVersion androidBuildToolsVersion
    ndkVersion = androidNdkVersion

    buildFeatures.aidl true

    sourceSets {
        main {
            manifest.srcFile 'AndroidManifest.xml'
            java.srcDirs = [qt5AndroidDir + '/src', 'src', 'java']
            aidl.srcDirs = [qt5AndroidDir + '/src', 'src', 'aidl']
            res.srcDirs = [qt5AndroidDir + '/res', 'res']
            resources.srcDirs = ['resources']
            assets.srcDirs = ['assets']
            jniLibs.srcDirs = ['libs']
       }
    }

    compileOptions {
        sourceCompatibility JavaVersion.VERSION_17
        targetCompatibility JavaVersion.VERSION_17
    }

    lint {
        abortOnError = false
    }

    aaptOptions {
        noCompress 'rcc'
    }

    packagingOptions {
        jniLibs {
            useLegacyPackaging = true
        }
    }

    defaultConfig {
        minSdkVersion qtMinSdkVersion
        targetSdkVersion qtTargetSdkVersion
        ndk.abiFilters = qtTargetAbiList.split(",")
    }
}
EOF
}

# QAndroidJniObject and QtAndroid, what Qt 6 has in QtCore as QJniObject and
# QNativeInterface::QAndroidApplication
function build_qtandroidextras {
	local src=$abi_build_dir/qtandroidextras

	has_stamp "$abi_prefix" qtbase "$QT_VERSION" || die "Qt $QT_VERSION for $abi is not built - run the qtbase step first"

	fetch "qtandroidextras-everywhere-opensource-src-$QT_VERSION.tar.xz"
	unpack "qtandroidextras-everywhere-opensource-src-$QT_VERSION.tar.xz" "$src"

	(
		cd "$src"
		export ANDROID_API_VERSION=$ANDROID_PLATFORM
		"$abi_prefix/qt/bin/qmake"
		make -j"$JOBS"
		make install
	)
}

# One .pc file per Qt module pica-client's configure asks for, saying what
# the Linux ones would. Where moc and uic are is the one thing that differs,
# as configure finds them through it: for Qt 6 libexecdir, which has to be the
# host Qt's, for Qt 5 host_bins, which is the Qt for Android's own bin/.
function write_qt_pkgconfig {
	local qt=$abi_prefix/qt qt_name=Qt$QT_VERSION_MAJOR modules=$QT_PKGCONFIG_MODULES
	local module requires lib cflags tool_dirs

	if test "$QT_VERSION_MAJOR" = 5
	then
		modules="$modules AndroidExtras"
		tool_dirs="host_bins=$qt/bin"
	else
		tool_dirs="bindir=$host_qt_prefix/bin
libexecdir=$host_qt_prefix/libexec"
	fi

	for module in $modules
	do
		lib=$qt/lib/lib$qt_name${module}_$abi.so
		test -f "$lib" || die "$lib not found - is Qt for $abi built?"

		case "$module" in
			Core)    requires='' ;;
			Widgets) requires="${qt_name}Gui" ;;
			*)       requires="${qt_name}Core" ;;
		esac

		cflags="-I\${includedir} -I\${includedir}/Qt$module -DQT_$(echo "$module" | tr '[:lower:]' '[:upper:]')_LIB"
		test "$module" = Core && cflags="$cflags -I\${prefix}/mkspecs/android-clang"

		cat > "$abi_prefix/lib/pkgconfig/$qt_name$module.pc" <<EOF
# Generated by android/build-dependencies.sh - Qt does not install .pc files
# for Android
prefix=$qt
libdir=\${prefix}/lib
includedir=\${prefix}/include
$tool_dirs

Name: $qt_name $module
Description: Qt $module module for Android $abi
Version: $QT_VERSION
Requires: $requires
Libs: -L\${libdir} -l$qt_name${module}_$abi
Cflags: $cflags
EOF
	done
}

function write_config_site {
	local qt_host_dir=$host_qt_prefix qt_settings=''

	# Qt 5's androiddeployqt is in the Qt for Android itself. The APK targets
	# Android 14 rather than the platform it is built against: from 15 on, an
	# app targeting it is drawn under the status and navigation bars, which
	# Qt 5 knows nothing about.
	if test "$QT_VERSION_MAJOR" = 5
	then
		qt_host_dir=$abi_prefix/qt
		qt_settings="with_qt=qt5
ANDROID_TARGET_SDK=34"
	fi

	mkdir -p "$abi_prefix/share"

	cat > "$abi_prefix/share/config.site" <<EOF
# Generated by android/build-dependencies.sh for $abi.
#
# Use:  CONFIG_SITE=$abi_prefix/share/config.site \\
#           <pica-pica>/configure --host=$triple ...

CC='$CC'
CXX='$CXX'
AR='$AR'
NM='$NM'
RANLIB='$RANLIB'
STRIP='$STRIP'
PKG_CONFIG='$pkg_config'
CPPFLAGS="-I$abi_prefix/include \${CPPFLAGS-}"
LDFLAGS="-L$abi_prefix/lib \${LDFLAGS-}"

# For the APK packaging
ANDROID_SDK_ROOT='$sdk_root'
ANDROID_NDK_ROOT='$ndk_root'
ANDROID_NDK_VERSION='$ANDROID_NDK_VERSION'
ANDROID_PLATFORM='$ANDROID_PLATFORM'
ANDROID_BUILD_TOOLS_VERSION='$ANDROID_BUILD_TOOLS_VERSION'
ANDROID_ABI='$abi'
ANDROID_API='$ANDROID_API'
ANDROID_TRIPLE='$triple'
QT_ANDROID_DIR='$abi_prefix/qt'
QT_HOST_DIR='$qt_host_dir'
JAVA_HOME='$JAVA_HOME'
GRADLE_USER_HOME='$GRADLE_USER_HOME'
$qt_settings
EOF
}

# run_library_step STEP: build one library for every ABI
# Everything in prefix/<abi> has to come from one NDK: libraries built by two
# of them and linked into one APK can disagree about libc++, which shows only
# as missing symbols when the app starts. The version stamps say nothing about
# the NDK, so an ABI built with another one is started over from scratch.
function check_abi_ndk {
	local marker=$abi_prefix/.ndk-version built_with

	built_with=$(cat "$marker" 2>/dev/null || true)

	if test -d "$abi_prefix" && test "$built_with" != "$ANDROID_NDK_VERSION"
	then
		note "$abi was built with NDK ${built_with:-unknown} rather than $ANDROID_NDK_VERSION, rebuilding all of it"
		rm -rf "${abi_prefix:?}"
	fi

	mkdir -p "$abi_prefix"
	echo "$ANDROID_NDK_VERSION" > "$marker"
}

function run_library_step {
	local step=$1 version build_function

	case "$step" in
		openssl)                 version=$OPENSSL_VERSION ;;
		opus)                    version=$OPUS_VERSION ;;
		x264)                    version=$X264_VERSION ;;
		libvpx)                  version=$LIBVPX_VERSION ;;
		ffmpeg)                  version=$FFMPEG_VERSION ;;
		miniupnpc)               version=$MINIUPNPC_VERSION ;;
		zxing-cpp)               version=$ZXING_CPP_VERSION ;;
		webrtc-audio-processing) version=$WEBRTC_AUDIO_PROCESSING_VERSION ;;
		qtbase|qtandroidextras)  version=$QT_VERSION ;;
	esac
	build_function=build_${step//-/_}

	require_ndk

	for abi in $ANDROID_ABIS
	do
		setup_abi "$abi"
		check_abi_ndk

		if is_built "$abi_prefix" "$step" "$version"
		then
			note "$step $version for $abi is already built, skipping"
			continue
		fi

		note "building $step $version for $abi"
		write_pkg_config_wrapper
		"$build_function"
		rm -rf "${abi_build_dir:?}/$step"
		mark_built "$abi_prefix" "$step" "$version"
	done
}

function run_config_step {
	require_ndk

	for abi in $ANDROID_ABIS
	do
		setup_abi "$abi"
		check_abi_ndk
		note "writing config.site and the Qt .pc files for $abi"
		write_pkg_config_wrapper
		write_qt_pkgconfig
		write_config_site
	done
}

# --- main -------------------------------------------------------------------

steps=()

while test $# -gt 0
do
	case "$1" in
		-f|--force) force=1 ;;
		-h|--help)  usage; exit 0 ;;
		-*)         die "unknown option $1 (try --help)" ;;
		*)
			case " $ALL_STEPS $OPTIONAL_STEPS " in
				*" $1 "*) steps+=("$1") ;;
				*)        die "unknown step $1 - the steps are: $ALL_STEPS $OPTIONAL_STEPS" ;;
			esac
			;;
	esac
	shift
done

# shellcheck disable=SC2206
test ${#steps[@]} -gt 0 || steps=($ALL_STEPS)

check_host_tools
setup_java

for step in "${steps[@]}"
do
	case "$step" in
		fetch)   fetch_all ;;
		sdk)     setup_sdk ;;
		host-qt) build_host_qt ;;
		config)  run_config_step ;;
		emulator) setup_emulator ;;
		*)       run_library_step "$step" ;;
	esac
done

note "done"
for abi in $ANDROID_ABIS
do
	if test -f "$prefix_dir/$abi/share/config.site"
	then
		echo "      $prefix_dir/$abi/share/config.site"
	fi
done
exit 0
