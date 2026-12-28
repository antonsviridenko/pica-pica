#!/bin/bash

# Build script that cross-builds Pica Pica Messenger
# for Windows on a GNU/Linux or Mac host using MXE build environment

# make sure that MXE dependencies are installed on a host system first
# see https://mxe.cc for details

# The MXE tree (clone, patches, libraries) is set up only once and reused on
# every subsequent run, because building the MXE libraries takes hours.
# Pica Pica itself and the installers are always rebuilt from scratch.
#
# One run makes three installers: Qt 5 ones for 32 and 64 bit Windows, and a
# Qt 6 one for 64 bit Windows 10 version 1809 or newer, the oldest Qt 6.12 runs
# on. Qt 6 is not built for 32 bit, which upstream does not support.

# Environment variables understood by this script:
#   MXE_COMMIT                  build against another MXE commit than the pinned one
#   MXE_ALLOW_COMMIT_MISMATCH=1 only warn instead of failing when the existing MXE
#                               clone is checked out at a different commit
#   MXE_FORCE_REAPPLY_PATCHES=1 restore the MXE files touched by our patches from
#                               git and apply the patches again, in case a patch was
#                               changed after it had been applied

set -o errexit
set -o errtrace
set -o nounset
set -o pipefail

MXE_REPO_URL='https://github.com/mxe/mxe.git'
MXE_COMMIT=${MXE_COMMIT:-e1eebe11b5a6abeef2442386b06ab2376711ed60}
MXE_TARGETS='i686-w64-mingw32.shared x86_64-w64-mingw32.shared'
MXE_PACKAGES='cc qtbase ffmpeg openssl miniupnpc libevent sqlite webrtc-audio-processing zxing-cpp nsis'
# built in addition to the above, for these targets only
MXE_QT6_TARGETS='x86_64-w64-mingw32.shared'
MXE_QT6_PACKAGES='qt6-qtbase'
MXE_PATCHES='mxe_remove_ruby_requirement.patch mxe_use_all_cores.patch mxe_qtbase_strip_excess_deps.patch mxe_qt6-qtbase_strip_excess_deps.patch mxe_ffmpeg_strip_excess_deps.patch'

windows_dir=$(cd "$(dirname "$0")" && pwd)
mxe_dir=$windows_dir/mxe

function die {
	echo "ERROR: $*" >&2
	exit 1
}

function on_error {
	echo "ERROR: $0 failed at line $1 (exit code $2), build aborted" >&2
}

trap 'on_error $LINENO $?' ERR

# step 1: clone the MXE repository unless it is already there
function clone_mxe {
	if test -d "$mxe_dir/.git"
	then
		echo "*** MXE is already cloned in $mxe_dir, skipping clone"
		return
	fi

	test -e "$mxe_dir" && die "$mxe_dir exists but is not a git repository, remove it and run this script again"

	echo "*** cloning MXE from $MXE_REPO_URL"
	git clone "$MXE_REPO_URL" "$mxe_dir"
}

# step 2: make sure the MXE clone is checked out at the commit we build against
function checkout_mxe_commit {
	local head

	head=$(git -C "$mxe_dir" rev-parse HEAD)

	if test "$head" = "$MXE_COMMIT"
	then
		echo "*** MXE is already checked out at $MXE_COMMIT, skipping checkout"
		return
	fi

	if test "${MXE_ALLOW_COMMIT_MISMATCH:-0}" = '1'
	then
		echo "*** WARNING: MXE is checked out at $head instead of $MXE_COMMIT, continuing anyway" >&2
		return
	fi

	if ! git -C "$mxe_dir" cat-file -e "$MXE_COMMIT^{commit}" 2>/dev/null
	then
		echo "*** commit $MXE_COMMIT is not present in the local MXE clone, fetching"
		git -C "$mxe_dir" fetch origin "$MXE_COMMIT" || git -C "$mxe_dir" fetch origin
		git -C "$mxe_dir" cat-file -e "$MXE_COMMIT^{commit}" 2>/dev/null \
			|| die "commit $MXE_COMMIT does not exist in $MXE_REPO_URL, fix MXE_COMMIT in $0"
	fi

	if test -n "$(git -C "$mxe_dir" status --porcelain --untracked-files=no)"
	then
		die "$mxe_dir is checked out at $head instead of $MXE_COMMIT and has local modifications.
Checking out $MXE_COMMIT would discard them, so it is not done automatically. Either
  - check out $MXE_COMMIT in $mxe_dir manually, or
  - set MXE_COMMIT to the commit you want to build against, or
  - run with MXE_ALLOW_COMMIT_MISMATCH=1 to keep the current checkout, or
  - remove $mxe_dir to get a fresh clone (this rebuilds all MXE libraries)"
	fi

	echo "*** checking out MXE commit $MXE_COMMIT"
	git -C "$mxe_dir" checkout --detach "$MXE_COMMIT"
}

# files a patch touches, as paths relative to the MXE tree
function patch_target_files {
	awk '/^\+\+\+ /{sub(/^\+\+\+ /, ""); sub(/\t.*$/, ""); sub(/^b\//, ""); print}' "$1"
}

# step 3: apply our MXE patches, but only those that are not applied yet
function apply_mxe_patches {
	local patch_name patch_file

	for patch_name in $MXE_PATCHES
	do
		patch_file=$windows_dir/$patch_name

		test -f "$patch_file" || die "patch $patch_file not found"

		if patch -p1 -d "$mxe_dir" --dry-run --reverse --silent < "$patch_file" > /dev/null 2>&1
		then
			echo "*** $patch_name is already applied, skipping"
			continue
		fi

		if patch -p1 -d "$mxe_dir" --dry-run --forward --silent < "$patch_file" > /dev/null 2>&1
		then
			echo "*** applying $patch_name"
			patch -p1 -d "$mxe_dir" --forward < "$patch_file"
			continue
		fi

		if test "${MXE_FORCE_REAPPLY_PATCHES:-0}" = '1'
		then
			echo "*** restoring $(patch_target_files "$patch_file" | tr '\n' ' ')from git and applying $patch_name again"
			# shellcheck disable=SC2046
			git -C "$mxe_dir" checkout -- $(patch_target_files "$patch_file")
			patch -p1 -d "$mxe_dir" --forward < "$patch_file"
			continue
		fi

		die "$patch_name neither applies to nor is already applied in $mxe_dir.
This usually means the patch was changed after it had been applied. Run
  patch -p1 -d $mxe_dir --dry-run --forward < $patch_file
to see the details, then either resolve it by hand or run this script with
MXE_FORCE_REAPPLY_PATCHES=1 to restore the patched MXE files from git and
apply the patch again (the affected libraries will be rebuilt by MXE)."
	done
}

# MXE packages from $MXE_PACKAGES and $MXE_QT6_PACKAGES that are not built yet,
# as 'package (target)'
function missing_mxe_packages {
	local target package

	for target in $MXE_TARGETS
	do
		for package in $MXE_PACKAGES
		do
			test -f "$mxe_dir/usr/$target/installed/$package" || echo "$package ($target)"
		done
	done

	for target in $MXE_QT6_TARGETS
	do
		for package in $MXE_QT6_PACKAGES
		do
			test -f "$mxe_dir/usr/$target/installed/$package" || echo "$package ($target)"
		done
	done
}

# step 4: build the libraries provided by MXE, unless they are all built already
function build_mxe_packages {
	local missing

	make -C "$mxe_dir" MXE_TARGETS="$MXE_TARGETS" check-requirements

	missing=$(missing_mxe_packages)

	if test -z "$missing"
	then
		echo "*** all MXE packages are already built, skipping MXE build"
		return
	fi

	echo "*** MXE packages that are not built yet:"
	echo "$missing" | sed 's,^,      ,'

	# TODO: libva for windows, enable vaapi in ffmpeg configuration
	# make itself does nothing for the packages that are built already
	make -C "$mxe_dir" MXE_TARGETS="$MXE_TARGETS" $MXE_PACKAGES
	make -C "$mxe_dir" MXE_TARGETS="$MXE_QT6_TARGETS" $MXE_QT6_PACKAGES

	missing=$(missing_mxe_packages)
	test -z "$missing" || die "MXE build finished but these packages are still missing:
$(echo "$missing" | sed 's,^,      ,')"
}

# makensis for the given architecture.
#
# makensis is a program for the host system, but MXE installs it into the
# target prefix - usr/<target>/bin - because the installer stubs it carries are
# built for that target: the copy from the x86_64-w64-mingw32.shared tree emits
# 64 bit installers, the one from the i686-w64-mingw32.shared tree 32 bit ones,
# and a 64 bit installer does not run on a 32 bit Windows. So the copy
# belonging to the architecture being packaged is used when it is there, any
# other MXE built copy after that, then usr/bin/makensis for an nsis built into
# the MXE tree by hand, and finally whatever the host system has.
#
# usr/<target>/bin is deliberately not added to PATH: it is full of Windows
# executables, and configure --host=<target> looks for host programs with the
# .exe suffix as well, so a Windows uic.exe or sqlite3.exe in there could be
# picked up as if it were a host tool.
function find_makensis {
	local wanted_arch=$1
	local other_arch candidate

	for candidate in "$mxe_dir/usr/$wanted_arch/bin/makensis" \
	                 $(for other_arch in $MXE_TARGETS; do echo "$mxe_dir/usr/$other_arch/bin/makensis"; done) \
	                 "$mxe_dir/usr/bin/makensis"
	do
		if test -x "$candidate"
		then
			echo "$candidate"
			return
		fi
	done

	command -v makensis || die "makensis not found: no nsis in $mxe_dir/usr/*/bin, none on the host system"
}

# directory, inside the MXE tree, an installer is put together in
# arguments: MXE target, Qt version
function installer_dir_name {
	case $2 in
		qt5) echo "build_installer_$1" ;;
		*) echo "build_installer_$1_$2" ;;
	esac
}

# step 5: build Pica Pica itself and the installer, always from scratch
# arguments: MXE target, Qt version - qt5 or qt6
function build_for_arch {

arch=$1
qt=$2

PREFIX=$PWD/usr/$arch
installer_dir=$(installer_dir_name $arch $qt)

echo "*** building Pica Pica for $arch with $qt"

configure_args=()
makensis_args=()

if test $qt = 'qt6'
then
	#moc and uic run on the host, and Qt 6 has them in the libexec directory of
	#MXE's native Qt. Named explicitly, because the directory configure learns
	#from pkg-config is the one of the Windows Qt, and a moc found in PATH
	#instead would be of some other Qt version.
	qt_host_tools=$PWD/usr/$(ext/config.guess)/qt6/libexec

	for tool in moc uic
	do
		test -x "$qt_host_tools/$tool" || die "$qt_host_tools/$tool not found, it should have been built by the qt6-qtbase MXE package"
	done

	configure_args+=("MOC=$qt_host_tools/moc" "UIC=$qt_host_tools/uic")
	makensis_args+=(-DPICA_QT6)
fi

test -x ../../configure || die "../../configure not found, run ./autogen.sh in the Pica Pica source tree first"

rm -rf build_pica-pica
mkdir -p build_pica-pica
cd build_pica-pica
#the ${...+...} form is for bash older than 4.4, macOS has one: there an empty
#array counts as an unset variable, which nounset turns into an error
../../../configure --host=$arch --prefix=$PREFIX --with-qt=$qt --enable-d3d12va --enable-qrcode ${configure_args[@]+"${configure_args[@]}"}
make -j$(nproc)
make install
make clean
cd ..

#copy exe & DLLs
rm -rf $installer_dir
mkdir -p $installer_dir
cp $PREFIX/bin/pica-client.exe $installer_dir/
cp $PREFIX/bin/pica-node.exe $installer_dir/

#run copydlldeps.sh from destination dir, otherwise it recursively walks all MXE tree and copies excess DLLs

cd $installer_dir
#the styles directory is what keeps the program from looking like Windows 95:
#Qt's themed look on Windows lives in a plugin, qwindowsvistastyle in Qt 5 and
#qmodernwindowsstyle in Qt 6, and without it QApplication falls back to the built-in Windows style
../tools/copydlldeps.sh --infile ./pica-client.exe --destdir ./ --recursivesrcdir $PREFIX --copy --enforcedir $PREFIX/$qt/plugins/platforms/ --enforcedir $PREFIX/$qt/plugins/sqldrivers/ --enforcedir $PREFIX/$qt/plugins/imageformats/ --enforcedir $PREFIX/$qt/plugins/styles/  --objdump ../usr/bin/$arch-objdump

../tools/copydlldeps.sh --infile ./pica-node.exe --destdir ./ --recursivesrcdir $PREFIX --copy  --objdump ../usr/bin/$arch-objdump

cd ..

#strip everything that was copied, including the Qt plugin subdirectories.
#find is used instead of globs because a glob for a plugin directory that
#copydlldeps.sh did not create would abort the whole script now that it runs
#with errexit - makensis reports a missing plugin later anyway.
find $installer_dir -type f \( -name '*.dll' -o -name '*.exe' \) -print0 \
	| xargs -0 -r usr/bin/$arch-strip

#build installer
cd $installer_dir

for dll in *.dll
do
	echo "File $dll" >> dll_list.nsh
done

cp ../../../COPYING ./
cp ../../../README ./
cp ../../../windows/picapica.ico ./

mkdir -p share

cp $PREFIX/share/pica-client/dhparam4096.pem share/
cp $PREFIX/share/pica-client/picapica-icon-fly.png share/
cp $PREFIX/share/pica-client/picapica-icon-sit.png share/
cp $PREFIX/share/pica-client/picapica-snd-newmessage.wav share/

makensis_bin=$(find_makensis $arch)
echo "*** building the installer with $makensis_bin"

if test $arch = 'i686-w64-mingw32.shared'
then
	cp ../build_pica-pica/windows/installer32.nsi ./
	"$makensis_bin" ${makensis_args[@]+"${makensis_args[@]}"} installer32.nsi
elif test $arch = 'x86_64-w64-mingw32.shared'
then
	cp ../build_pica-pica/windows/installer64.nsi ./
	"$makensis_bin" ${makensis_args[@]+"${makensis_args[@]}"} installer64.nsi
else
	die "unsupported architecture $arch"
fi

cd ..
}


clone_mxe
checkout_mxe_commit
apply_mxe_patches
build_mxe_packages

cd "$mxe_dir"

export PATH=$PWD/usr/bin/:$PATH

# resolve makensis for every architecture now, so that a missing nsis is
# reported before the hour the Pica Pica builds take, not after them
for arch in $MXE_TARGETS
do
	find_makensis $arch > /dev/null
done

for arch in $MXE_TARGETS
do
	build_for_arch $arch qt5
done

for arch in $MXE_QT6_TARGETS
do
	build_for_arch $arch qt6
done

echo "*** done, installers are in:"
for arch in $MXE_TARGETS
do
	echo "      $mxe_dir/$(installer_dir_name $arch qt5)"
done
for arch in $MXE_QT6_TARGETS
do
	echo "      $mxe_dir/$(installer_dir_name $arch qt6)"
done
