/*
	(c) Copyright  2012 - 2026 Anton Sviridenko
	https://picapica.im

	This program is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, version 3.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/
#ifndef CALLSETTINGS_H
#define CALLSETTINGS_H

#include <QString>
#include <QSize>

class QWidget;

// The parameters an audio/video call is started with: what the settings
// dialog's "Call Settings" and "Video Devices" tabs write, and what
// AudioVideoCallController reads when a call begins. Both sides go through
// this one place so they cannot drift apart, and so that "never configured"
// means the same thing to each of them.
//
// Codec names are FFmpeg names throughout. That is also how the 0x74 and 0x75
// protocol messages name them (see doc/protocol-specification.txt), so what is
// stored here goes both onto the wire and into
// avcodec_find_encoder_by_name() with no translation table in between.

// One entry of the codec lists the settings dialog offers.
struct CallCodecInfo
{
	// The FFmpeg name, which is what gets stored and what goes on the wire.
	const char *name;
	// What the settings dialog shows for it.
	const char *displayName;
};

// Video codecs offered by the "Video Codec" setting, in the order they are
// listed. Every one of them is a codec the 0x75 message can name and that the
// receiving side hands to avcodec_find_decoder_by_name(), so no peer needs to
// know in advance which one we picked.
extern const CallCodecInfo kCallVideoCodecs[];
extern const int kCallVideoCodecCount;

// Audio codecs offered by the "Audio Codec" setting - the three the protocol
// names for the 0x74 message.
extern const CallCodecInfo kCallAudioCodecs[];
extern const int kCallAudioCodecCount;

// What a call uses when nothing has ever been configured: the values that were
// compiled in before any of this became a setting, so an install that has
// never opened the settings dialog behaves exactly as it did.
const int kDefaultVideoBitrateKbps = 600;
const int kDefaultAudioBitrateKbps = 32;
const int kDefaultCaptureWidth = 640;
const int kDefaultCaptureHeight = 480;
const int kDefaultCaptureFrameRate = 15;

// The hardware paths video may be encoded or decoded through, as flags to
// combine - one per checkbox on the "Video Devices" tab, and named after the
// FFmpeg component behind each. Which of them a build offers depends on the
// platform: VAAPI where there is libva, MediaCodec on Android, the rest on
// Windows only, and Direct3D 12 only with an FFmpeg new enough to have it
// (HAVE_D3D12VA).
//
// Each is a request rather than a guarantee. A path FFmpeg was built without,
// one with no usable device, or one that will not open for the stream at hand
// is passed over for the next one enabled, and with none left the work is
// done in software - see VideoDevice for the order they are tried in.
enum VideoAcceleration
{
	// Encoding and decoding.
	VideoAccelerationVaapi           = 0x01,
	VideoAccelerationD3d12va         = 0x02,
	// Encoding only: FFmpeg has no Media Foundation decoders.
	VideoAccelerationMediaFoundation = 0x04,
	// Decoding only: FFmpeg has no Direct3D 11 or DXVA2 encoders.
	VideoAccelerationD3d11va         = 0x08,
	VideoAccelerationDxva2           = 0x10,
	// Encoding and decoding, through FFmpeg's *_mediacodec encoders and
	// decoders - separate codecs rather than a hwaccel of the usual ones.
	VideoAccelerationMediaCodec      = 0x20
};

// Where the largest video we want to receive comes from - the recommended
// resolution sent to the peer in 0x70/0x71, which the peer steps its camera
// down to (see VideoDevice::limitCaptureSize()). One per radio button of
// "Maximum incoming video resolution" on the "Call Settings" tab.
enum IncomingVideoLimit
{
	// The resolution of the screen the call window is on, in physical pixels.
	IncomingVideoLimitScreen,
	// CallSettings::incomingVideoLimitSize.
	IncomingVideoLimitCustom
};

// The sizes the custom limit can be set to, largest first. The settings
// dialog lists them after "No limit", which is stored as 0x0.
extern const QSize kIncomingVideoLimitSizes[];
extern const int kIncomingVideoLimitSizeCount;

// "Call quality" on the "Presets" tab: what decides the codecs, bitrates,
// picture size, frame rate and hardware encoder a call is made with. All but
// CallQualityCustom work these out when the call starts, from what the camera
// offers, what the peer asked for in its 0x70/0x71 and which hardware encoders
// may be used - enabled on the "Video Devices" tab and, as far as is known,
// working on this machine, see HardwareEncoderProbe and callquality.h.
enum CallQualityPreset
{
	// The largest picture and frame rate there is, at the bitrate it needs.
	CallQualityMax,
	// Starts in the middle and follows the peer's 0x79 reception reports:
	// bitrate and picture size go down on loss or a growing delay, and back
	// up to what CallQualityMax would use while the connection keeps up.
	CallQualityAdaptive,
	// Small picture, low frame rate and bitrate, the hardware encoder that
	// costs the CPU least.
	CallQualityEconomy,
	// The codec, bitrate, picture size, frame rate and acceleration settings
	// of the "Call Settings" and "Video Devices" tabs, as they are.
	CallQualityCustom
};

// What the probe on the "Presets" tab found out about one hardware encoder,
// kept as "call.<encoder>_probe_success" - "call.h264_vaapi_probe_success".
// The record is written as failed before the probe runs and only turned into
// a success once the encoder has opened and encoded a frame, so a driver that
// takes the program down with it leaves a failure behind and is not probed
// again by itself - only when the user asks for it.
enum HardwareEncoderProbe
{
	HardwareEncoderNotProbed,
	HardwareEncoderFailed,
	HardwareEncoderWorks
};

struct CallSettings
{
	// Everything below except the incoming video limit and the decoding
	// acceleration only applies as it stands to CallQualityCustom; the other
	// presets put values of their own in place of it at the start of a call.
	CallQualityPreset qualityPreset;

	// FFmpeg codec names, e.g. "h264" and "opus".
	QString videoCodec;
	QString audioCodec;

	// As the user enters them, in kbit/s.
	int videoBitrateKbps;
	int audioBitrateKbps;

	// What the camera is asked for. Not necessarily what it delivers - see
	// VideoDevice::Capture(), which loosens these a step at a time rather than
	// failing when a camera will not honour them.
	int captureWidth;
	int captureHeight;
	int captureFrameRate;

	// VideoAcceleration flags for the two directions, out of the checkboxes
	// this build offers. Rendering straight from GPU memory is not among them:
	// it belongs to the window drawing the frames rather than to the decoder.
	int videoEncodingAcceleration;
	int videoDecodingAcceleration;

	// The largest video we want to receive. incomingVideoLimitSize only means
	// something for IncomingVideoLimitCustom, and is 0x0 for no limit.
	IncomingVideoLimit incomingVideoLimit;
	QSize incomingVideoLimitSize;
	// A screen resolution taller than it is wide goes to the peer with its
	// width and height swapped, for a screen the user can turn round to show
	// landscape video at full size.
	bool incomingVideoLandscape;

	// How the call window's microphone and camera buttons start out, for calls
	// made and answered alike. Not tied to a preset.
	bool startMicrophoneMuted;
	bool startCameraOff;

	// Whether the call window shows what the camera is sending, small, in a
	// corner of the peer's video. Not tied to a preset either.
	bool showSelfPreview;

	// Reads the stored settings, filling in the defaults above for anything
	// that was never set. Must be called from a thread that may touch the
	// settings database - not from a capture or playback loop, see
	// AudioDevice::SetLinuxDriverName() for why.
	static CallSettings load();

	// The probe record of one hardware encoder, by FFmpeg encoder name. The
	// same threading rule as load().
	static HardwareEncoderProbe loadHardwareEncoderProbe(const QString &encoder);
	static void storeHardwareEncoderProbe(const QString &encoder, bool works);
};

// The rate a given audio codec is captured and encoded at, and announced at in
// the 0x74 message.
//
// It is a property of the codec rather than a setting: G.722 is defined at
// 16kHz and nowhere else, and A-law is a telephony codec whose whole point is
// 8kHz. Opus would take any of them and uses 16kHz for the reason spelled out
// in callsettings.cpp.
int callAudioSampleRate(const QString &codec);

// Whether the codec's bitrate is the caller's to choose. Opus is; G.722 and
// A-law each pack a fixed number of bits per sample, so their bitrate follows
// from the sample rate and nothing can be asked of the encoder.
bool callAudioBitrateAdjustable(const QString &codec);

// The bitrate a fixed rate codec ends up at, in kbit/s, for showing in the
// settings dialog. Meaningless for a codec callAudioBitrateAdjustable() is
// true for, which returns the configured value instead.
int callAudioFixedBitrateKbps(const QString &codec);

// Whether a codec name received in a 0x74/0x75 message is one we will hand to
// the FFmpeg decoder. Restricting this to the codecs the client itself sends
// keeps a peer from selecting an arbitrary (possibly buggy) decoder out of the
// whole FFmpeg build.
bool callAudioCodecAccepted(const QString &codec);
bool callVideoCodecAccepted(const QString &codec);

// The resolution of the screen `widget` is shown on, in physical pixels rather
// than the device independent ones Qt lays windows out in - with display
// scaling the two differ, and it is the physical ones a video frame fills.
// The primary screen for a widget that is not on one yet. Invalid if there
// is no screen at all.
QSize callScreenResolution(const QWidget *widget);

// The recommended resolution to send in 0x70/0x71 for a call shown in
// `window`: the largest video we want to receive, 0x0 for no limit.
QSize callRecommendedResolution(const CallSettings &cs, const QWidget *window);

#endif // CALLSETTINGS_H
