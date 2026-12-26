#!/bin/bash
#
# Builds pica-client for Android for every target there is, from scratch or
# from wherever an earlier run stopped:
#
#   qt5-armeabi-v7a  qt5-arm64-v8a  qt5-x86_64   Qt 5.15, Android 8.1 and up
#   qt6-arm64-v8a    qt6-x86_64                  Qt 6.12, Android 9 and up
#
# First the dependencies of each, with build-dependencies.sh, then one build
# directory per target, configured with its config.site, and an APK from
# each. Given a keystore, the APKs are release ones signed with its key, and
# an Android App Bundle - what Google Play takes - is made of the two Qt 6
# targets together and signed with it too. Without one the APKs are
# debug-signed, for testing, and there is no bundle.
#
# The build directories are in build-all/, the results in
# build-all/packages/:
#
#   pica-client-<version>-<abi>[-qt5].apk         signed with the keystore
#   pica-client-<version>-<abi>[-qt5]-debug.apk   without one
#   pica-client-<version>.aab                     the bundle, arm64-v8a and
#                                                 x86_64, Qt 6
#
# For Google Play the keystore holds the upload key: Play App Signing, which
# new apps have to use, signs what reaches the phones with a key of Google's.
# Make one with
#
#   keytool -genkeypair -v -keystore pica-upload.jks -alias upload \
#       -keyalg RSA -keysize 4096 -validity 10000
#
# automake builds out of tree only from a source tree that is not configured
# itself. When this one is, the files git tracks are copied to
# build-all/source/ and built from there - so files not added to git yet are
# not built.
#
# Usage: build_all.sh [KEYSTORE [ALIAS]]
#
# ALIAS is the key in KEYSTORE to sign with, by default its only one.
#
# Environment variables understood by this script:
#   TARGETS                      the targets to build, default all five above.
#                                The bundle is made when both Qt 6 ones are
#                                among them.
#   PICA_KEYSTORE_PASSWORD       KEYSTORE's password; asked for when not set
#   PICA_KEY_PASSWORD            the key's password, if it is not the
#                                keystore's (a PKCS12 keystore, keytool's
#                                default, has one password for both)
#   JOBS                         parallel jobs, default $(nproc)
# and those of build-dependencies.sh, which are passed on to it.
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

ALL_TARGETS='qt5-armeabi-v7a qt5-arm64-v8a qt5-x86_64 qt6-arm64-v8a qt6-x86_64'
# The bundle's ABIs: the first one is androiddeployqt's main ABI, the build
# directory whose package directory and deployment settings the bundle is
# made from.
BUNDLE_TARGETS='qt6-arm64-v8a qt6-x86_64'

TARGETS=${TARGETS:-$ALL_TARGETS}
JOBS=${JOBS:-$(nproc)}
export JOBS

android_dir=$(cd "$(dirname "$0")" && pwd)
top_srcdir=$(dirname "$android_dir")
work_dir=$android_dir/build-all
packages_dir=$work_dir/packages

keystore=''
key_alias=''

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
	sed -n '/^# Usage:/,/^# ALIAS/p' "$0" | sed 's/^# \{0,1\}//'
}

# java_tool NAME: the JDK's NAME, from JAVA_HOME if it is set, PATH otherwise
function java_tool {
	if test -n "${JAVA_HOME:-}" && test -x "$JAVA_HOME/bin/$1"
	then
		echo "$JAVA_HOME/bin/$1"
	else
		command -v "$1" || die "$1 not found - set JAVA_HOME to a JDK"
	fi
}

# --- targets ----------------------------------------------------------------

# Sets the variables for one target: its Qt, ABI, configure host, the
# config.site build-dependencies.sh writes for it and its build directory.
function setup_target {
	target=$1
	qt_major=${target%%-*}
	qt_major=${qt_major#qt}
	abi=${target#*-}

	case "$qt_major" in
		5) prefix_dir=$android_dir/prefix-qt5 apk_suffix=-qt5 ;;
		6) prefix_dir=$android_dir/prefix     apk_suffix='' ;;
		*) die "unknown target $target - the targets are: $ALL_TARGETS" ;;
	esac

	case "$abi" in
		arm64-v8a)   host=aarch64-linux-android ;;
		x86_64)      host=x86_64-linux-android ;;
		armeabi-v7a) host=armv7a-linux-androideabi ;;
		*)           die "unknown target $target - the targets are: $ALL_TARGETS" ;;
	esac

	config_site=$prefix_dir/$abi/share/config.site
	target_dir=$work_dir/$target
}

function check_targets {
	local target
	for target in $TARGETS
	do
		case " $ALL_TARGETS " in
			*" $target "*) ;;
			*) die "unknown target $target - the targets are: $ALL_TARGETS" ;;
		esac
	done
}

# Whether the bundle is to be made: with a keystore and every one of its
# targets built
function want_bundle {
	local target
	test -n "$keystore" || return 1
	for target in $BUNDLE_TARGETS
	do
		case " $TARGETS " in
			*" $target "*) ;;
			*) return 1 ;;
		esac
	done
}

# --- signing ----------------------------------------------------------------

# Asks for the keystore password unless it is in the environment, and finds
# the key, before anything is built: a wrong password is better found out now
# than after the hours a first build takes. keytool reads the password from
# the environment so that it is not on any command line.
function setup_signing {
	local keytool aliases

	test -f "$keystore" || die "keystore $keystore not found"
	keystore=$(cd "$(dirname "$keystore")" && pwd)/$(basename "$keystore")

	if test -z "${PICA_KEYSTORE_PASSWORD:-}"
	then
		test -r /dev/tty || die "no terminal to ask for the keystore password on - set PICA_KEYSTORE_PASSWORD"
		read -r -s -p "Password of $keystore: " PICA_KEYSTORE_PASSWORD < /dev/tty
		echo
	fi
	PICA_KEY_PASSWORD=${PICA_KEY_PASSWORD:-$PICA_KEYSTORE_PASSWORD}
	export PICA_KEYSTORE_PASSWORD PICA_KEY_PASSWORD

	# In English, for the "Alias name:" lines to be found
	keytool=$(java_tool keytool)
	aliases=$("$keytool" -J-Duser.language=en -list -v -keystore "$keystore" \
		-storepass:env PICA_KEYSTORE_PASSWORD | sed -n 's/^Alias name: //p')

	if test -z "$key_alias"
	then
		test "$(echo "$aliases" | wc -l)" = 1 && test -n "$aliases" \
			|| die "$keystore has more than one key, name the one to sign with: $(echo $aliases)"
		key_alias=$aliases
	else
		echo "$aliases" | grep -qxF "$key_alias" \
			|| die "$keystore has no key $key_alias, it has: $(echo $aliases)"
	fi

	note "signing with key $key_alias of $keystore"
}

# --- source -----------------------------------------------------------------

# Sets srcdir to the source tree to configure the targets from: this one when
# it is not configured itself, otherwise a copy of what git tracks of it.
# Only files that differ are copied, with their times, so that make in the
# build directories rebuilds only what changed; and configure.ac and the
# Makefile.am files changing has automake's rules regenerate configure there,
# as in any tree.
function setup_source {
	local file

	if ! test -f "$top_srcdir/config.status"
	then
		srcdir=$top_srcdir
	else
		git -C "$top_srcdir" rev-parse --git-dir > /dev/null 2>&1 \
			|| die "$top_srcdir is configured in-tree and is no git checkout to copy from - run make distclean there"

		srcdir=$work_dir/source
		note "$top_srcdir is configured in-tree, building from a copy of it in $srcdir"
		mkdir -p "$srcdir"

		git -C "$top_srcdir" ls-files -z | while IFS= read -r -d '' file
		do
			# tracked, but deleted in the working tree
			test -e "$top_srcdir/$file" || continue
			cmp -s "$top_srcdir/$file" "$srcdir/$file" && continue
			mkdir -p "$srcdir/$(dirname "$file")"
			cp -p "$top_srcdir/$file" "$srcdir/$file"
		done
	fi

	if ! test -x "$srcdir/configure"
	then
		note "generating configure in $srcdir"
		(cd "$srcdir" && autoreconf -i -f)
	fi
}

# --- building ---------------------------------------------------------------

function build_dependencies {
	local major abis target

	for major in 5 6
	do
		abis=''
		for target in $TARGETS
		do
			setup_target "$target"
			if test "$qt_major" = "$major"
			then
				abis="$abis $abi"
			fi
		done
		test -n "$abis" || continue

		note "building the Qt $major dependencies for$abis"
		env QT_VERSION_MAJOR="$major" ANDROID_ABIS="${abis# }" "$android_dir/build-dependencies.sh"
	done
}

# Configures the target's build directory unless it is already, with the
# config.site it has now - build-dependencies.sh rewrites it on every run,
# so it is compared with the copy kept from the last configure rather than by
# its time - and builds it and its APK.
function build_target {
	local version apk

	setup_target "$1"
	test -f "$config_site" || die "$config_site not found - build-dependencies.sh did not write it"
	mkdir -p "$target_dir"

	if ! test -f "$target_dir/Makefile" || ! cmp -s "$config_site" "$target_dir/config.site.configured"
	then
		note "configuring $target"
		rm -f "$target_dir/config.site.configured"
		(cd "$target_dir" && CONFIG_SITE=$config_site "$srcdir/configure" --host="$host")
		cp "$config_site" "$target_dir/config.site.configured"
	fi

	note "building $target"
	make -C "$target_dir" -j"$JOBS"

	version=$(sed -n 's/^PACKAGE_VERSION = //p' "$target_dir/Makefile")
	mkdir -p "$packages_dir"

	if test -n "$keystore"
	then
		make -C "$target_dir" apk-release
		apk=$packages_dir/pica-client-$version-$abi$apk_suffix.apk
		sign_apk "$target_dir/pica-client-$version-$abi-release-unsigned.apk" "$apk"
	else
		make -C "$target_dir" apk
		apk=$packages_dir/pica-client-$version-$abi$apk_suffix-debug.apk
		cp "$target_dir/pica-client-$version-$abi.apk" "$apk"
	fi
	note "$apk"
}

# sign_apk UNSIGNED SIGNED: with apksigner from the build tools in config.site.
# Without the v4 signature, a .idsig file next to the APK that only
# "adb install --incremental" uses.
function sign_apk {
	(
		# shellcheck disable=SC1090
		. "$config_site"
		export JAVA_HOME
		apksigner=$ANDROID_SDK_ROOT/build-tools/$ANDROID_BUILD_TOOLS_VERSION/apksigner
		"$apksigner" sign --ks "$keystore" --ks-key-alias "$key_alias" \
			--ks-pass env:PICA_KEYSTORE_PASSWORD --key-pass env:PICA_KEY_PASSWORD \
			--v4-signing-enabled false --out "$2" "$1"
		"$apksigner" verify "$2"
	)
}

# --- the bundle -------------------------------------------------------------

# json_value FILE KEY: the text between the braces or quotes of KEY's line in
# deployment settings configure wrote from deployment-settings.json.in, which
# has one key per line
function json_value {
	sed -n "s/^ *\"$2\": [{\"] *\\(.*[^ ]\\) *[}\"],\$/\\1/p" "$1"
}

# androiddeployqt packages several ABIs at once when its deployment settings
# list them all: "architectures" and "qt" with an entry per ABI, and
# "android-extra-libs" with the libraries of every ABI, of which it takes for
# each ABI the ones built for it. The settings are made from those of the
# first target's build directory, which also has the package directory, by
# putting the other targets' entries next to its own; and androiddeployqt
# finds each ABI's pica-client library where it looks for it, in
# libs/<abi>/ of the Gradle project it makes.
#
# The directories within each Qt are given too, at their default values:
# androiddeployqt 6.12.1 (readInputFileDirectory()) sets the defaults of the
# ones not given for the first ABI only, and finds none of the other ABIs'
# Qt libraries without them.
function build_bundle {
	local main_target main_dir target version settings architectures qt extra_libs value
	local build_dir=$work_dir/bundle/android-build aab

	main_target=${BUNDLE_TARGETS%% *}
	setup_target "$main_target"
	main_dir=$target_dir
	settings=$main_dir/android/deployment-settings.json
	version=$(sed -n 's/^PACKAGE_VERSION = //p' "$main_dir/Makefile")

	note "making the bundle of $BUNDLE_TARGETS"

	architectures='' qt='' extra_libs=''
	for target in $BUNDLE_TARGETS
	do
		setup_target "$target"
		value=$(json_value "$target_dir/android/deployment-settings.json" architectures)
		test -n "$value" || die "no \"architectures\" in $target_dir/android/deployment-settings.json"
		architectures="$architectures${architectures:+, }$value"
		value=$(json_value "$target_dir/android/deployment-settings.json" qt)
		test -n "$value" || die "no \"qt\" in $target_dir/android/deployment-settings.json"
		qt="$qt${qt:+, }$value"
		value=$(json_value "$target_dir/android/deployment-settings.json" android-extra-libs)
		if test -n "$value"
		then
			extra_libs="$extra_libs${extra_libs:+,}$value"
		fi

		mkdir -p "$build_dir/libs/$abi"
		cp "$target_dir/android-build/libs/$abi/libpica-client_$abi.so" "$build_dir/libs/$abi/"
	done

	awk -v architectures="$architectures" -v qt="$qt" -v extra_libs="$extra_libs" '
		/^ *"architectures":/      { print "   \"architectures\": { " architectures " },"; next }
		/^ *"qt":/                 { print "   \"qt\": { " qt " },"
		                             print "   \"qtDataDirectory\": \".\","
		                             print "   \"qtLibsDirectory\": \"lib\","
		                             print "   \"qtLibExecsDirectory\": \"libexec\","
		                             print "   \"qtPluginsDirectory\": \"plugins\","
		                             print "   \"qtQmlDirectory\": \"qml\","
		                             next }
		/^ *"android-extra-libs":/ { print "   \"android-extra-libs\": \"" extra_libs "\","; next }
		{ print }' "$settings" > "$work_dir/bundle/deployment-settings.json"

	# Gradle updates an existing bundle in place, like an APK, see
	# ANDROIDDEPLOYQT_RUN in Makefile.am
	rm -f "$build_dir"/build/outputs/bundle/*/*.aab "$build_dir"/build/outputs/apk/*/*.apk

	setup_target "$main_target"
	aab=$packages_dir/pica-client-$version.aab
	(
		# shellcheck disable=SC1090
		. "$config_site"
		export JAVA_HOME
		export GRADLE_USER_HOME=${GRADLE_USER_HOME:-$HOME/.gradle}
		"$QT_HOST_DIR/bin/androiddeployqt" \
			--input "$work_dir/bundle/deployment-settings.json" --output "$build_dir" \
			--android-platform "$ANDROID_PLATFORM" --jdk "$JAVA_HOME" \
			--gradle --release --aab

		# apksigner does not sign bundles; jarsigner does, and is what
		# androiddeployqt's own --sign would run, with the passwords on its
		# command line
		jarsigner=$(java_tool jarsigner)
		"$jarsigner" -keystore "$keystore" \
			-storepass:env PICA_KEYSTORE_PASSWORD -keypass:env PICA_KEY_PASSWORD \
			-signedjar "$aab" "$build_dir/build/outputs/bundle/release/android-build-release.aab" \
			"$key_alias"
		"$jarsigner" -verify "$aab"
	)
	note "$aab"
}

# --- main -------------------------------------------------------------------

while test $# -gt 0
do
	case "$1" in
		-h|--help) usage; exit 0 ;;
		-*)        die "unknown option $1 (try --help)" ;;
		*)
			if test -z "$keystore"
			then
				keystore=$1
			elif test -z "$key_alias"
			then
				key_alias=$1
			else
				die "too many arguments (try --help)"
			fi
			;;
	esac
	shift
done

check_targets
test -z "$keystore" || setup_signing

build_dependencies
setup_source

for target in $TARGETS
do
	build_target "$target"
done

if want_bundle
then
	build_bundle
elif test -n "$keystore"
then
	note "not making the bundle: it needs $BUNDLE_TARGETS, TARGETS is $TARGETS"
fi

note "done, the packages are in $packages_dir"
exit 0
