# Android build

Cross-builds pica-client for Android with the same autotools build as every
other platform. Qt's CMake integration is not used: what it would generate for
an Android app — the toolchain setup, pkg-config files for Qt, the deployment
settings for `androiddeployqt` — is produced here and by configure instead.

## Scripts

| | |
|---|---|
| `build-dependencies.sh` | Downloads and builds everything pica-client links against, and the Android SDK and NDK. Run once; reruns build only what is missing. |
| `build_all.sh` | Runs `build-dependencies.sh` for every target (Qt 5: armeabi-v7a, arm64-v8a, x86_64; Qt 6: arm64-v8a, x86_64) and builds an APK of each, and with a keystore an Android App Bundle for Google Play. See [Building everything](#building-everything). |

## Host requirements

Gentoo or Ubuntu 24.04 LTS, x86_64. The script installs nothing on the host
system; it checks for what it needs first and prints the install command for
whatever is missing:

| | Ubuntu 24.04 | Gentoo |
|---|---|---|
| compiler, make | `build-essential` | `sys-devel/gcc`, `dev-build/make` |
| CMake ≥ 3.22 (Qt and ZXing-C++ only) | `cmake` | `dev-build/cmake` |
| meson ≥ 0.63, ninja | `meson`, `ninja-build` | `dev-build/meson`, `app-alternatives/ninja` |
| nasm (x86_64 assembly) | `nasm` | `dev-lang/nasm` |
| pkg-config | `pkgconf` | `dev-util/pkgconf` |
| JDK ≥ 21 | `openjdk-21-jdk-headless` | `dev-java/openjdk:21` or `dev-java/openjdk-bin` |
| perl (OpenSSL) | `perl` | `dev-lang/perl` |
| curl, unzip, xz, bzip2 | `curl unzip xz-utils bzip2` | `net-misc/curl app-arch/unzip app-arch/xz-utils app-arch/bzip2` |

CMake is used to build Qt, which has no other build system since Qt 6, and
ZXing-C++, which has none either. Nothing of pica-pica's is built with it.

About 15 GB of disk is needed, most of it the NDK and the Qt builds.

## Usage

```sh
android/build-dependencies.sh
```

Installing the SDK packages accepts the
[Android SDK terms](https://developer.android.com/studio/terms) — the command
line tools no longer ask. They are driven through the Android CLI with
`--no-metrics`, since it reports usage to Google by default. On its first run
the CLI downloads its own binary into `~/.android/bin`.

The first run takes a while: Qt is built three times, once for the host and
once per ABI.

Steps can be run on their own, e.g. while working on one library:

```sh
android/build-dependencies.sh ffmpeg config      # only what is not built yet
android/build-dependencies.sh -f ffmpeg          # rebuild FFmpeg regardless
ANDROID_ABIS=arm64-v8a android/build-dependencies.sh
```

`--help` lists the steps and the environment variables.

## What gets built

| | Version | Built as | Why |
|---|---|---|---|
| Android NDK | 30.0.16248370 | — | the one Qt 6.12 is built and tested with |
| SDK platform, build tools | android-37.0, 37.0.0 | — | what Qt 6.12 compiles its Java code against and packages with |
| Qt (qtbase) | 6.12.1 | shared, per ABI + host | Qt on Android exists only as shared libraries; 6.12 for the window surface fix, see the script |
| OpenSSL | 3.6.5 | static | |
| Opus | 1.5.2 | static | |
| x264 | 2024-05-13 snapshot | static | software H.264 fallback |
| libvpx | 1.16.0, VP9 only | static | software VP9; hardware VP9 encoding is rare on phones |
| FFmpeg | 8.1.3 | static | with MediaCodec encoders/decoders and the `android_camera` input device (NDK Camera2) |
| miniupnpc | 2.3.3 | static | |
| ZXing-C++ | 2.3.0 | static | showing and scanning Pica Pica IDs as QR codes |
| webrtc-audio-processing | 2.1 | **shared** | carries its abseil inside; see the comment on `build_webrtc_audio_processing` |

ABIs: arm64-v8a for phones, x86_64 for the emulator. Minimum API level 28
(Android 9).

There is no x265: HEVC goes through MediaCodec on Android, and the phones
that have no HEVC encoder are the ones least able to run x265 in real time.

Every source archive is checked against a SHA-256 pinned in the script; the
SDK command line tools against the SHA-1 Google publishes, and the SDK packages
by sdkmanager itself.

## Layout

```
android/
├── distfiles/              downloaded source archives
├── sdk/                    Android SDK: cmdline-tools, ndk, platforms, build-tools
├── gradle-home/            Gradle's cache: Gradle itself, the Android Gradle plugin
├── build/<abi>/            build trees, removed after each successful build
└── prefix/
    ├── host/qt/            host Qt: moc, uic, rcc, androiddeployqt
    └── <abi>/
        ├── include/, lib/  the libraries
        ├── qt/             Qt for Android
        ├── bin/pkg-config  pkg-config that sees only this ABI's libraries
        ├── share/config.site
        ├── .installed/     stamps: what is built, at which version
        └── .ndk-version    the NDK it was all built with; another one rebuilds the ABI
```

## Building the APK

One build directory per ABI, configured with that ABI's `config.site`. It
sets the NDK compilers, the pkg-config wrapper, include and library paths,
and the SDK, NDK and Qt locations the packaging needs:

```sh
mkdir build-android-arm64 && cd build-android-arm64
CONFIG_SITE=$PWD/../android/prefix/arm64-v8a/share/config.site \
    ../configure --host=aarch64-linux-android
make
make apk            # pica-client-<version>-arm64-v8a.apk, debug-signed
make apk-release    # pica-client-<version>-arm64-v8a-release-unsigned.apk
```

For the emulator, the same with `x86_64` and `--host=x86_64-linux-android`.
automake builds out of tree only when the source tree itself is not
configured; `make distclean` there first if it is.

`make apk` signs with the debug key Gradle creates in
`~/.android/debug.keystore`; `adb install` takes the result as it is. The
release APK has to be signed with your own key:

```sh
android/sdk/build-tools/36.0.0/apksigner sign --ks <keystore> \
    --out pica-client-<version>-arm64-v8a.apk \
    pica-client-<version>-arm64-v8a-release-unsigned.apk
```

The first `make apk` has Gradle download itself and the Android Gradle
plugin into `~/.gradle`.

## Building everything

```sh
android/build_all.sh                          # debug-signed APKs
android/build_all.sh pica-upload.jks [ALIAS]  # signed APKs and the bundle
```

builds the dependencies of all five targets, configures a build directory
per target in `android/build-all/` and leaves the packages in
`android/build-all/packages/`: an APK per target and, given a keystore, an
Android App Bundle (`.aab`) of the two Qt 6 targets, which is what Google
Play takes for new apps. The keystore password is asked for once, or taken
from `PICA_KEYSTORE_PASSWORD`. `TARGETS="qt6-arm64-v8a qt6-x86_64"` builds
only those. When the source tree is configured in-tree, the files git tracks
are copied to `android/build-all/source/` and built from there.

For Google Play the keystore holds the upload key; Play App Signing re-signs
the app with a key Google keeps. The Qt 5 targets are for installing by hand:
they target API 34, below what Google Play accepts for new apps.

## Running it

In the emulator: `build-dependencies.sh emulator` installs the emulator, an
Android 16 (API 36) x86_64 system image, and creates a virtual device called
`pica-pica` in `~/.android/avd`. It is not part of a plain run. The emulator
needs KVM: `/dev/kvm`, and being in the `kvm` group. Then, with the x86_64
APK:

```sh
SDK=android/sdk
$SDK/emulator/emulator -avd pica-pica -no-metrics &
$SDK/platform-tools/adb install -r pica-client-<version>-x86_64.apk
$SDK/platform-tools/adb shell am start -n im.picapica.client/.PicaActivity
$SDK/platform-tools/adb logcat --pid=$($SDK/platform-tools/adb shell pidof im.picapica.client)
```

`-no-metrics`, because the emulator reports usage to Google by default.
`qDebug()` and `qWarning()` output ends up in logcat.

On a phone: enable USB debugging in its developer options, connect it, and
use the same `adb` commands with the arm64-v8a APK.

### How it fits together

- On an Android host, configure skips ALSA, PulseAudio and VAAPI and does not
  build pica-node. The client is linked as `libpica-client_<abi>.so`, the
  shared library Qt's Java side loads and calls `main()` in, aligned for
  16 KB pages.
- Qt installs no `.pc` files for Android, so the `config` step of
  `build-dependencies.sh` writes `Qt6Core.pc` and the rest. The configure
  checks that find Qt on Linux therefore find it here too. Their `libexecdir`
  points at the host Qt, which is where configure looks for `moc` and `uic`.
- `android/deployment-settings.json` is generated by configure from
  `deployment-settings.json.in`. It is what Qt's CMake integration would
  otherwise generate for androiddeployqt.
- `make apk` puts together `android-package/` — `package/AndroidManifest.xml`,
  the launcher icon, and the data files the desktop build installs into
  `share/pica-client`, as APK assets — and runs androiddeployqt on it. That
  copies in the Qt libraries and plugins the client links,
  webrtc-audio-processing and `libc++_shared.so`, and builds the APK with
  Gradle in `android-build/`.

The application ID is `im.picapica.client`.
