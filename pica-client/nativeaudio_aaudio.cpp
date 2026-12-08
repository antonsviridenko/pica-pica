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
#include "nativeaudio.h"

#ifdef Q_OS_ANDROID

#include <QCoreApplication>
#include <QDebug>
#include <QObject>

#include <aaudio/AAudio.h>

#include "androidcompat.h"

// Device lists, the audio mode and call routing are AudioManager's, and the
// NDK has no API for any of them - see PicaAudio.java.
static const char kAudioClass[] = "im/picapica/client/PicaAudio";

static const qint64 kNanosPerMs = 1000000;

static QJniObject androidContext()
{
	return AndroidCompat::context();
}

static QString resultString(aaudio_result_t result)
{
	return QString("%1 (%2)").arg(QLatin1String(AAudio_convertResultToText(result))).arg(result);
}

static bool hasRecordPermission()
{
	return QJniObject::callStaticMethod<jboolean>(kAudioClass, "hasRecordPermission",
	                                              "(Landroid/content/Context;)Z",
	                                              androidContext().object());
}

static bool echoCancelerAvailable()
{
	return QJniObject::callStaticMethod<jboolean>(kAudioClass, "echoCancelerAvailable", "()Z");
}

static void callStream(const char *method)
{
	QJniObject::callStaticMethod<void>(kAudioClass, method, "(Landroid/content/Context;)V",
	                                   androidContext().object());
}

static void routeCall(const QString &device)
{
	QJniObject::callStaticMethod<void>(kAudioClass, "routeCall",
	                                   "(Landroid/content/Context;Ljava/lang/String;)V",
	                                   androidContext().object(),
	                                   QJniObject::fromString(device).object<jstring>());
}

// AAUDIO_UNSPECIFIED for "default", and for a device that is not connected
// right now: a call is better on the default device than not at all.
static int32_t findDeviceId(const QString &device, bool isCapture)
{
	if (device.isEmpty() || device == QLatin1String("default"))
		return AAUDIO_UNSPECIFIED;

	int32_t id = QJniObject::callStaticMethod<jint>(kAudioClass, "findDeviceId",
	                                                "(Landroid/content/Context;Ljava/lang/String;Z)I",
	                                                androidContext().object(),
	                                                QJniObject::fromString(device).object<jstring>(),
	                                                (jboolean)isCapture);
	if (id == AAUDIO_UNSPECIFIED)
		qWarning() << "AAudio:" << device << "is not connected, using the default device";

	return id;
}

class AAudioBackend : public NativeAudioBackend
{
public:
	AAudioBackend()
		: m_stream(nullptr), m_isCapture(false), m_sampleRate(48000), m_channels(1),
		  m_mode(NativeAudioPlain), m_callStream(false), m_platformAec(false),
		  m_aecAvailable(false)
	{
	}

	~AAudioBackend() override
	{
		close();
	}

	QString apiName() const override { return QStringLiteral("aaudio"); }

	bool openCapture(const QString &device, int sampleRate, int channels,
	                 NativeAudioMode mode, QString *error) override
	{
		return open(device, sampleRate, channels, true, mode, error);
	}

	bool openPlayback(const QString &device, int sampleRate, int channels,
	                  NativeAudioMode mode, QString *error) override
	{
		return open(device, sampleRate, channels, false, mode, error);
	}

	int read(qint16 *buf, int maxSamples, int timeoutMs) override;
	int write(const qint16 *buf, int nsamples, int timeoutMs) override;
	void close() override;

	bool hasPlatformEchoCancellation() const override { return m_platformAec && m_aecAvailable; }

	QString formatDescription() const override;

private:
	bool open(const QString &device, int sampleRate, int channels, bool isCapture,
	          NativeAudioMode mode, QString *error);
	bool openStream(QString *error);
	void closeStream();
	bool reopen();

	AAudioStream *m_stream;

	bool m_isCapture;
	int m_sampleRate;
	int m_channels;
	NativeAudioMode m_mode;
	QString m_device;

	// Whether PicaAudio has counted this one among the open call streams,
	// and so has to be told when it closes.
	bool m_callStream;

	// What we asked for, and whether the device has an echo canceller to
	// give us - the second is not implied by the first, see
	// hasPlatformEchoCancellation().
	bool m_platformAec;
	bool m_aecAvailable;
};

bool AAudioBackend::open(const QString &device, int sampleRate, int channels, bool isCapture,
                         NativeAudioMode mode, QString *error)
{
	close();

	m_isCapture = isCapture;
	m_sampleRate = sampleRate;
	m_channels = channels;
	m_mode = mode;
	m_device = device;

	// Without the permission AAudio opens the stream all the same and
	// delivers silence, which would look like a dead microphone. The
	// permission is asked for where the user starts something that records,
	// see AudioVideoCallController::initiate_call().
	if (isCapture && !hasRecordPermission())
	{
		if (error)
			*error = QObject::tr("Microphone access is not allowed. It can be allowed in the app's settings in Android.");
		return false;
	}

	if (mode != NativeAudioPlain)
	{
		callStream("beginCallStream");
		m_callStream = true;

		// Where a call is heard is not a property of the stream: in
		// communication mode the system routes every voice stream, the
		// microphone included, to the one communication device.
		if (!isCapture)
			routeCall(device);
	}

	if (!openStream(error))
	{
		close();
		return false;
	}

	qDebug().noquote() << formatDescription();
	return true;
}

bool AAudioBackend::openStream(QString *error)
{
	AAudioStreamBuilder *builder = nullptr;
	aaudio_result_t result = AAudio_createStreamBuilder(&builder);
	if (result != AAUDIO_OK)
	{
		if (error)
			*error = QString("Could not create an AAudio stream builder: %1").arg(resultString(result));
		return false;
	}

	AAudioStreamBuilder_setDirection(builder, m_isCapture ? AAUDIO_DIRECTION_INPUT : AAUDIO_DIRECTION_OUTPUT);
	AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);

	// Exact values: AAudio either opens the stream in this format,
	// converting from the device's own if need be, or fails the open. Unlike
	// WASAPI there is no silently ignored conversion request to guard
	// against, so no converter on our side.
	AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
	AAudioStreamBuilder_setSampleRate(builder, m_sampleRate);
	AAudioStreamBuilder_setChannelCount(builder, m_channels);

	// Not LOW_LATENCY. That takes the MMAP path where the device has one,
	// and the MMAP path runs no effects - the echo canceller among them. 20
	// ms call packets have no use for a few milliseconds less either.
	AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_NONE);

	// A call's playback device is chosen by routing the call, see open().
	// Pinning the stream to a device on top of that would only fight it.
	if (m_isCapture || m_mode == NativeAudioPlain)
		AAudioStreamBuilder_setDeviceId(builder, findDeviceId(m_device, m_isCapture));

	m_platformAec = false;

	// Input presets, usages and content types came with Android 9 (API 28).
	// On 8.1, the oldest the Qt 5 build runs on, a stream is opened without
	// them: capture as the plain microphone, so no platform echo
	// cancellation and pica-client's own does the job, see m_platformAec;
	// playback as media, which the call's audio mode still routes.
	if (__builtin_available(android 28, *))
	{
		if (m_isCapture)
		{
			// VOICE_COMMUNICATION is the preset that brings the platform's echo
			// cancellation, noise suppression and gain control along.
			// VOICE_RECOGNITION is the one every device has that is documented
			// to have none of them - UNPROCESSED would be the purer choice, but
			// devices are free not to support it.
			switch (m_mode)
			{
			case NativeAudioVoiceCall:
				AAudioStreamBuilder_setInputPreset(builder, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION);
				m_platformAec = true;
				break;
			case NativeAudioVoiceCallRaw:
				AAudioStreamBuilder_setInputPreset(builder, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION);
				break;
			case NativeAudioPlain:
				AAudioStreamBuilder_setInputPreset(builder, AAUDIO_INPUT_PRESET_GENERIC);
				break;
			}
		}
		else
		{
			// Both call modes are calls as far as playback goes, so both get the
			// voice usage that puts them on the call's device and volume. Only
			// the capture side differs, as on the other platforms.
			if (m_mode == NativeAudioPlain)
			{
				AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_MEDIA);
				AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_SONIFICATION);
			}
			else
			{
				AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_VOICE_COMMUNICATION);
				AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_SPEECH);
			}
		}
	}

	result = AAudioStreamBuilder_openStream(builder, &m_stream);
	AAudioStreamBuilder_delete(builder);

	if (result != AAUDIO_OK)
	{
		m_stream = nullptr;
		if (error)
			*error = QString("Could not open the AAudio %1 stream at %2 Hz, %3 ch: %4")
			         .arg(m_isCapture ? "input" : "output")
			         .arg(m_sampleRate).arg(m_channels).arg(resultString(result));
		return false;
	}

	// The documentation promises the exact values or a failed open; a
	// mismatch would turn into audio at the wrong speed, so it is checked
	// rather than taken on trust.
	if (AAudioStream_getFormat(m_stream) != AAUDIO_FORMAT_PCM_I16 ||
	    AAudioStream_getSampleRate(m_stream) != m_sampleRate ||
	    AAudioStream_getChannelCount(m_stream) != m_channels)
	{
		if (error)
			*error = QString("AAudio opened the stream as %1 Hz, %2 ch, format %3 instead of %4 Hz, %5 ch, 16 bit")
			         .arg(AAudioStream_getSampleRate(m_stream))
			         .arg(AAudioStream_getChannelCount(m_stream))
			         .arg(AAudioStream_getFormat(m_stream))
			         .arg(m_sampleRate).arg(m_channels);
		closeStream();
		return false;
	}

	if (m_platformAec)
	{
		m_aecAvailable = echoCancelerAvailable();
		if (!m_aecAvailable)
			qWarning() << "AAudio: this device has no echo canceller - the call will have none";
	}

	result = AAudioStream_requestStart(m_stream);
	if (result != AAUDIO_OK)
	{
		if (error)
			*error = QString("Could not start the AAudio stream: %1").arg(resultString(result));
		closeStream();
		return false;
	}

	return true;
}

QString AAudioBackend::formatDescription() const
{
	if (!m_stream)
		return QString();

	QString aec;
	if (m_platformAec)
		aec = m_aecAvailable ? ", platform AEC" : ", platform AEC requested, device has none";

	return QString("AAudio %1 %2 Hz %3 ch s16, device %4, burst %5 fr, buffer %6/%7 fr%8")
	       .arg(m_isCapture ? "in" : "out")
	       .arg(AAudioStream_getSampleRate(m_stream))
	       .arg(AAudioStream_getChannelCount(m_stream))
	       .arg(AAudioStream_getDeviceId(m_stream))
	       .arg(AAudioStream_getFramesPerBurst(m_stream))
	       .arg(AAudioStream_getBufferSizeInFrames(m_stream))
	       .arg(AAudioStream_getBufferCapacityInFrames(m_stream))
	       .arg(aec);
}

// A stream is disconnected for good when its device goes away - a headset
// unplugged, Bluetooth switched off - and AAudio does not move it to another
// device by itself. Opening it again picks up whatever the device is now.
bool AAudioBackend::reopen()
{
	qWarning() << "AAudio:" << (m_isCapture ? "input" : "output") << "stream disconnected, reopening";

	closeStream();

	if (m_callStream && !m_isCapture)
		routeCall(m_device);

	QString err;
	if (!openStream(&err))
	{
		qWarning() << "AAudio:" << err;
		return false;
	}

	qDebug().noquote() << formatDescription();
	return true;
}

int AAudioBackend::read(qint16 *buf, int maxSamples, int timeoutMs)
{
	if (!m_stream || !m_isCapture)
		return -1;

	const int32_t maxFrames = maxSamples / m_channels;
	if (maxFrames <= 0)
		return 0;

	// AAudioStream_read() with a timeout waits for all the frames it was
	// asked for, not for the first of them, and the caller's buffer is
	// several packets long. So: whatever is there already; if nothing is,
	// wait for one burst, which is the unit the device delivers in; then
	// whatever else has arrived meanwhile.
	aaudio_result_t got = AAudioStream_read(m_stream, buf, maxFrames, 0);

	if (got == 0)
	{
		int32_t wait = AAudioStream_getFramesPerBurst(m_stream);
		if (wait <= 0 || wait > maxFrames)
			wait = maxFrames;

		got = AAudioStream_read(m_stream, buf, wait, (int64_t)timeoutMs * kNanosPerMs);

		if (got > 0 && got < maxFrames)
		{
			aaudio_result_t more = AAudioStream_read(m_stream, buf + got * m_channels, maxFrames - got, 0);
			if (more > 0)
				got += more;
		}
	}

	if (got == AAUDIO_ERROR_DISCONNECTED)
		return reopen() ? 0 : -1;

	if (got < 0)
	{
		qWarning() << "AAudio: read failed:" << resultString(got);
		return -1;
	}

	return got * m_channels;
}

int AAudioBackend::write(const qint16 *buf, int nsamples, int timeoutMs)
{
	if (!m_stream || m_isCapture)
		return -1;

	const int32_t frames = nsamples / m_channels;
	if (frames <= 0)
		return 0;

	// Unlike read(), waiting for all of it is what the caller wants here.
	aaudio_result_t done = AAudioStream_write(m_stream, buf, frames, (int64_t)timeoutMs * kNanosPerMs);

	if (done == AAUDIO_ERROR_DISCONNECTED)
	{
		// Played to a device that is no longer there, so it may as well
		// count as played rather than being repeated on the new one.
		return reopen() ? nsamples : -1;
	}

	if (done < 0)
	{
		qWarning() << "AAudio: write failed:" << resultString(done);
		return -1;
	}

	return done * m_channels;
}

void AAudioBackend::closeStream()
{
	if (!m_stream)
		return;

	// For an output stream a stop is a drain: it takes effect once what is
	// buffered has been played, so the end of a tone is not cut off. Bounded,
	// because a stream that has stopped advancing must not hold up the call
	// teardown.
	if (AAudioStream_requestStop(m_stream) == AAUDIO_OK)
	{
		aaudio_stream_state_t state = AAudioStream_getState(m_stream);
		aaudio_stream_state_t next = state;

		while (state == AAUDIO_STREAM_STATE_STOPPING || state == AAUDIO_STREAM_STATE_STARTED)
		{
			if (AAudioStream_waitForStateChange(m_stream, state, &next, 300 * kNanosPerMs) != AAUDIO_OK)
				break;
			if (next == state)
				break;
			state = next;
		}
	}

	AAudioStream_close(m_stream);
	m_stream = nullptr;
}

void AAudioBackend::close()
{
	closeStream();

	if (m_callStream)
	{
		callStream("endCallStream");
		m_callStream = false;
	}

	m_platformAec = false;
	m_aecAvailable = false;
}

NativeAudioBackend *pica_create_aaudio_backend()
{
	return new AAudioBackend();
}

// The name a device goes by in the settings dialog. PicaAudio hands over the
// type rather than a name, because the product name of anything built in is
// the phone's model, which is no help in telling the earpiece from the
// speaker.
static QString deviceName(const QString &type, const QString &product, const QString &address)
{
	if (type == QLatin1String("earpiece"))
		return QObject::tr("Earpiece");
	if (type == QLatin1String("speaker"))
		return QObject::tr("Speaker");
	if (type == QLatin1String("builtin-mic"))
	{
		// Phones with more than one tell them apart by the address:
		// "bottom", "back" and so on.
		const QString name = QObject::tr("Built-in microphone");
		return address.isEmpty() ? name : QString("%1 (%2)").arg(name, address);
	}
	if (type == QLatin1String("wired-headset"))
		return QObject::tr("Wired headset");
	if (type == QLatin1String("wired-headphones"))
		return QObject::tr("Wired headphones");

	QString name;
	if (type == QLatin1String("bluetooth-sco"))
		name = QObject::tr("Bluetooth, calls");
	else if (type == QLatin1String("bluetooth-a2dp"))
		name = QObject::tr("Bluetooth");
	else if (type.startsWith(QLatin1String("ble-")))
		name = QObject::tr("Bluetooth LE");
	else if (type.startsWith(QLatin1String("usb-")))
		name = QObject::tr("USB");
	else if (type == QLatin1String("hearing-aid"))
		name = QObject::tr("Hearing aid");
	else if (type == QLatin1String("hdmi"))
		name = QStringLiteral("HDMI");
	else if (type == QLatin1String("dock"))
		name = QObject::tr("Dock");
	else
		name = QObject::tr("Line");

	return product.isEmpty() ? name : QString("%1 (%2)").arg(product, name);
}

QList<MediaDeviceInfo> pica_enumerate_aaudio(enum MediaDeviceStreamDirection dir)
{
	QList<MediaDeviceInfo> result;
	int index = 0;

	// Unlike on the desktop, "default" is not one particular device: for a
	// call it is wherever Android routes calls, which is the earpiece unless
	// a headset is connected, and for a ringtone wherever media plays.
	{
		MediaDeviceInfo d;
		d.device = QStringLiteral("default");
		d.humanReadable = (dir == PLAYBACK)
		                  ? QObject::tr("System default output")
		                  : QObject::tr("System default input");
		d.index = index++;
		result << d;
	}

	QJniObject list = QJniObject::callStaticObjectMethod(kAudioClass, "listDevices",
	                                                     "(Landroid/content/Context;Z)[Ljava/lang/String;",
	                                                     androidContext().object(),
	                                                     (jboolean)(dir == CAPTURE));
	if (!list.isValid())
		return result;

	QJniEnvironment env;
	jobjectArray array = list.object<jobjectArray>();
	const jsize n = env->GetArrayLength(array);

	auto element = [&](jsize i) {
		QJniObject s = QJniObject::fromLocalRef(env->GetObjectArrayElement(array, i));
		return s.toString();
	};

	for (jsize i = 0; i + 3 < n; i += 4)
	{
		MediaDeviceInfo d;
		d.device = element(i);
		d.humanReadable = deviceName(element(i + 1), element(i + 2), element(i + 3));
		d.index = index++;
		result << d;
	}

	return result;
}

#endif // Q_OS_ANDROID
