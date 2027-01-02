/*
	(c) Copyright  2012 - 2027 Anton Sviridenko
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
#include "sound.h"
#include "audiodevice.h"
#include "nativeaudio.h"
#include "settings.h"
#include "globals.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>

// FFmpeg headers
extern "C" {
#include <libavformat/avformat.h>
#include <libavdevice/avdevice.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libswresample/swresample.h>
}

// See toneplayer.cpp for the rationale - FFmpeg 5.1 (libavutil 57.24.100)
// replaced the channels/channel_layout fields with the AVChannelLayout
// ch_layout API; the legacy branch keeps us building on FFmpeg 4.x.
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 24, 100)
#  define SND_HAVE_CH_LAYOUT 1
#else
#  define SND_HAVE_CH_LAYOUT 0
#endif

// What every file is converted to for playing, same as TonePlayer's tones.
static const int kSampleRate = 48000;
static const int kChannels = 1;

// The sound is decoded into memory as a whole, and nobody wants a notification
// that goes on for minutes: a longer file is cut off here.
static const int kMaxDurationSec = 30;

// PulseAudio output, see playFFmpeg(): how much sound the server is asked to
// buffer, and the silence written after the sound to push it out of there.
static const int kPulseBufferMs = 200;
static const int kPulseTailMs = 2 * kPulseBufferMs;

bool Sound::is_muted = false;
Sound *Sound::notificationPlayer = nullptr;
QThread *Sound::notificationThread = nullptr;
QAtomicInt Sound::notificationPlaying(0);

Sound::Sound(QObject *parent)
	: QObject(parent), m_abort(0), m_deviceName("default")
{
}

Sound::~Sound()
{
	stop();
}

void Sound::mute(bool yes)
{
	is_muted = yes;

	if (yes && notificationPlayer)
		notificationPlayer->stop();
}

void Sound::playNotification()
{
	if (is_muted)
		return;

	if (!notificationPlaying.testAndSetOrdered(0, 1))
		return;

	if (!notificationPlayer)
	{
		notificationThread = new QThread();
		notificationPlayer = new Sound();
		notificationPlayer->moveToThread(notificationThread);
		notificationThread->start();
	}

	// Read here, the settings database belonging to the GUI thread.
	Settings st(config_dbname);
	const QString dev = st.loadValue("audio.notification_device", "default").toString();
	const QString defaultFile = snd_newmessage;
	QString customFile;

	if (st.loadValue("sounds.notification", "default").toString() == QLatin1String("custom"))
		customFile = st.loadValue("sounds.notification_file", "").toString();

	Sound *player = notificationPlayer;

	QMetaObject::invokeMethod(player, [player, dev, customFile, defaultFile]() {
		player->setDeviceName(dev);

		// The custom file may have been moved or deleted since it was chosen.
		if (customFile.isEmpty() || !player->playFile(customFile))
			player->playFile(defaultFile);

		notificationPlaying.storeRelease(0);
	}, Qt::QueuedConnection);
}

void Sound::shutdown()
{
	if (!notificationPlayer)
		return;

	// The interruption request also covers a sound that is queued but has not
	// started, which would clear what stop() sets.
	notificationThread->requestInterruption();
	notificationThread->quit();
	notificationThread->wait();

	delete notificationPlayer;
	notificationPlayer = nullptr;
	delete notificationThread;
	notificationThread = nullptr;
	notificationPlaying.storeRelease(0);
}

void Sound::stop()
{
	m_abort.storeRelaxed(1);
}

bool Sound::stopRequested() const
{
	return m_abort.loadRelaxed() || QThread::currentThread()->isInterruptionRequested();
}

void Sound::setDeviceName(const QString &deviceName)
{
	m_deviceName = deviceName;
}

void Sound::fail(const QString &err)
{
	qWarning() << err;
	emit errorOccurred(err);
}

bool Sound::playFile(const QString &sndfile)
{
	m_abort.storeRelaxed(0);

	QString err;
	const bool loaded = loadFile(sndfile, &err);

	if (!loaded)
	{
		fail(tr("Could not play \"%1\": %2").arg(sndfile, err));
	}
	else if (!stopRequested())
	{
		const QString driver = AudioDevice::PlatformDriverName(PLAYBACK);

		if (AudioDevice::IsPlatformDriver(driver))
			playNative(AudioDevice::PlatformApiName(driver));
		else
			playFFmpeg(driver);
	}

	m_pcm.clear();
	emit finishedPlaying();

	return loaded;
}

static QString ff_errstr(int err)
{
	char buf[256] = {0};
	av_strerror(err, buf, sizeof(buf));
	return QString::fromLocal8Bit(buf);
}

// The file is read through QFile rather than by FFmpeg itself: on Android the
// file dialog returns content:// URIs, which only Qt can open.
static int readQFile(void *opaque, uint8_t *buf, int size)
{
	const qint64 n = static_cast<QFile *>(opaque)->read(reinterpret_cast<char *>(buf), size);

	if (n < 0)
		return AVERROR(EIO);

	return n == 0 ? AVERROR_EOF : (int)n;
}

static int64_t seekQFile(void *opaque, int64_t offset, int whence)
{
	QFile *f = static_cast<QFile *>(opaque);

	switch (whence & ~AVSEEK_FORCE)
	{
	case AVSEEK_SIZE:
		return f->size();
	case SEEK_SET:
		break;
	case SEEK_CUR:
		offset += f->pos();
		break;
	case SEEK_END:
		offset += f->size();
		break;
	default:
		return AVERROR(EINVAL);
	}

	return f->seek(offset) ? offset : AVERROR(EIO);
}

static SwrContext *makeResampler(const AVFrame *frame)
{
	SwrContext *swr = nullptr;
	const AVSampleFormat inFmt = (AVSampleFormat)frame->format;

#if SND_HAVE_CH_LAYOUT
	AVChannelLayout in, out;
	memset(&in, 0, sizeof(in));
	memset(&out, 0, sizeof(out));

	// A WAV file need not say which speakers its channels are for
	if (frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
		av_channel_layout_default(&in, frame->ch_layout.nb_channels);
	else if (av_channel_layout_copy(&in, &frame->ch_layout) < 0)
		return nullptr;

	av_channel_layout_default(&out, kChannels);
	swr_alloc_set_opts2(&swr, &out, AV_SAMPLE_FMT_S16, kSampleRate, &in, inFmt, frame->sample_rate, 0, nullptr);
	av_channel_layout_uninit(&in);
	av_channel_layout_uninit(&out);
#else
	const int64_t in = frame->channel_layout ? (int64_t)frame->channel_layout
	                                         : av_get_default_channel_layout(frame->channels);
	swr = swr_alloc_set_opts(nullptr, av_get_default_channel_layout(kChannels), AV_SAMPLE_FMT_S16, kSampleRate,
	                         in, inFmt, frame->sample_rate, 0, nullptr);
#endif

	if (swr && swr_init(swr) < 0)
		swr_free(&swr);

	return swr;
}

// Converts a frame, or with a null one what the resampler still holds, and
// appends it to pcm.
static bool appendConverted(SwrContext *swr, const AVFrame *frame, QVector<qint16> *pcm)
{
	const int room = swr_get_out_samples(swr, frame ? frame->nb_samples : 0);
	if (room <= 0)
		return room == 0;

	const int before = pcm->size();
	pcm->resize(before + room * kChannels);

	uint8_t *out[1] = { reinterpret_cast<uint8_t *>(pcm->data() + before) };
	const int got = swr_convert(swr, out, room,
	                            frame ? (const uint8_t **)frame->extended_data : nullptr,
	                            frame ? frame->nb_samples : 0);

	pcm->resize(before + qMax(got, 0) * kChannels);
	return got >= 0;
}

bool Sound::loadFile(const QString &sndfile, QString *error)
{
#if LIBAVFORMAT_VERSION_MAJOR < 58
	av_register_all();
	avcodec_register_all();
#endif

	m_pcm.clear();

	QFile file(sndfile);
	if (!file.open(QIODevice::ReadOnly))
	{
		*error = file.errorString();
		return false;
	}

	// Only WAV, rather than letting FFmpeg guess the format
	auto wav = av_find_input_format("wav");
	const int ioBufferSize = 16384;
	unsigned char *ioBuffer = (unsigned char *)av_malloc(ioBufferSize);
	AVIOContext *io = ioBuffer ? avio_alloc_context(ioBuffer, ioBufferSize, 0, &file, readQFile, nullptr, seekQFile)
	                           : nullptr;
	AVFormatContext *ic = avformat_alloc_context();
	AVCodecContext *dec = nullptr;
	SwrContext *swr = nullptr;
	AVFrame *frame = av_frame_alloc();
	AVPacket *pkt = av_packet_alloc();
	int ret = 0;

	if (!wav || !io || !ic || !frame || !pkt)
	{
		if (!io)
			av_free(ioBuffer);
		ret = AVERROR(ENOMEM);
	}

	if (ret >= 0)
	{
		ic->pb = io;
		// Frees ic and sets it to null on failure, but leaves io alone
		ret = avformat_open_input(&ic, nullptr, wav, nullptr);
	}

	if (ret >= 0)
		ret = avformat_find_stream_info(ic, nullptr);

	int stream = -1;
	if (ret >= 0)
		ret = stream = av_find_best_stream(ic, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);

	if (ret >= 0)
	{
		const AVCodec *codec = avcodec_find_decoder(ic->streams[stream]->codecpar->codec_id);
		dec = codec ? avcodec_alloc_context3(codec) : nullptr;

		if (!dec)
			ret = AVERROR_DECODER_NOT_FOUND;
		else if ((ret = avcodec_parameters_to_context(dec, ic->streams[stream]->codecpar)) >= 0)
			ret = avcodec_open2(dec, codec, nullptr);
	}

	const int maxSamples = kMaxDurationSec * kSampleRate * kChannels;
	bool eof = false;

	while (ret >= 0 && !eof && m_pcm.size() < maxSamples && !stopRequested())
	{
		if (av_read_frame(ic, pkt) < 0)
		{
			// The end, or a file cut short, which plays as far as it goes
			avcodec_send_packet(dec, nullptr);
			eof = true;
		}
		else
		{
			// A packet that does not decode is skipped
			if (pkt->stream_index == stream)
				avcodec_send_packet(dec, pkt);
			av_packet_unref(pkt);
		}

		while (ret >= 0 && avcodec_receive_frame(dec, frame) >= 0)
		{
			if (!swr && !(swr = makeResampler(frame)))
				ret = AVERROR(EINVAL);
			else if (!appendConverted(swr, frame, &m_pcm))
				ret = AVERROR(EINVAL);

			av_frame_unref(frame);
		}
	}

	if (ret >= 0 && swr)
		appendConverted(swr, nullptr, &m_pcm);

	if (m_pcm.size() > maxSamples)
		m_pcm.resize(maxSamples);

	if (ret < 0)
		*error = ff_errstr(ret);
	else if (m_pcm.isEmpty() && !stopRequested())
	{
		*error = tr("there is no sound in it");
		ret = AVERROR_INVALIDDATA;
	}

	swr_free(&swr);
	avcodec_free_context(&dec);
	avformat_close_input(&ic);
	if (io)
	{
		av_freep(&io->buffer);
		avio_context_free(&io);
	}
	av_frame_free(&frame);
	av_packet_free(&pkt);

	return ret >= 0;
}

void Sound::playNative(const QString &api)
{
	NativeAudioBackend *backend = NativeAudioBackend::create(api);
	if (!backend)
	{
		fail(QString("No '%1' audio backend in this build").arg(api));
		return;
	}

	QString err;
	if (!backend->openPlayback(m_deviceName, kSampleRate, kChannels, NativeAudioPlain, &err))
	{
		fail(err);
		delete backend;
		return;
	}

	// 20 ms a time, so stop() is acted on promptly
	const int block = kSampleRate / 50 * kChannels;
	// How many writes in a row may be refused before the device is given up on
	const int maxStalls = 10;
	int pos = 0;
	int stalls = 0;
	bool failed = false;

	QElapsedTimer clock;
	clock.start();

	while (pos < m_pcm.size() && !stopRequested())
	{
		const int written = backend->write(m_pcm.constData() + pos, qMin(block, (int)m_pcm.size() - pos), 200);

		if (written < 0 || (written == 0 && ++stalls >= maxStalls))
		{
			fail(tr("Writing to the audio device failed"));
			failed = true;
			break;
		}

		if (written > 0)
			stalls = 0;
		pos += written;
	}

	// The CoreAudio backend buffers seconds of sound, which is all of a short
	// one, and close() throws away what has not been played yet. So the sound
	// is given the time it takes, with some margin for the device's latency.
	const qint64 durationMs = (qint64)m_pcm.size() * 1000 / (kSampleRate * kChannels) + 200;

	while (!failed && !stopRequested() && clock.elapsed() < durationMs)
		QThread::msleep(10);

	backend->close();
	delete backend;
}

void Sound::playFFmpeg(const QString &driver)
{
	avdevice_register_all();

	const QByteArray deviceUtf8 = m_deviceName.toUtf8();
	AVFormatContext *oc = nullptr;

	int ret = avformat_alloc_output_context2(&oc, nullptr, driver.toUtf8().constData(), deviceUtf8.constData());
	if (ret < 0 || !oc)
	{
		fail(QString("Could not allocate '%1' output context: %2").arg(driver, ff_errstr(ret)));
		return;
	}

	AVStream *st = avformat_new_stream(oc, nullptr);
	AVPacket *pkt = av_packet_alloc();
	if (!st || !pkt)
	{
		fail("Could not create stream");
		av_packet_free(&pkt);
		avformat_free_context(oc);
		return;
	}

	// The samples are already what a PCM encoder would make of them, so they go
	// into packets as they are
	st->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
	st->codecpar->codec_id = AV_NE(AV_CODEC_ID_PCM_S16BE, AV_CODEC_ID_PCM_S16LE);
	st->codecpar->format = AV_SAMPLE_FMT_S16;
	st->codecpar->sample_rate = kSampleRate;
	st->codecpar->bits_per_coded_sample = 16;
	st->codecpar->block_align = kChannels * sizeof(qint16);
	st->codecpar->bit_rate = kSampleRate * kChannels * 16;
#if SND_HAVE_CH_LAYOUT
	av_channel_layout_default(&st->codecpar->ch_layout, kChannels);
#else
	st->codecpar->channels = kChannels;
	st->codecpar->channel_layout = av_get_default_channel_layout(kChannels);
#endif
	st->time_base = AVRational{1, kSampleRate};

	if (!(oc->oformat->flags & AVFMT_NOFILE) &&
	    (ret = avio_open(&oc->pb, deviceUtf8.constData(), AVIO_FLAG_WRITE)) < 0)
	{
		fail(QString("Could not open '%1' device '%2': %3").arg(driver, m_deviceName, ff_errstr(ret)));
		av_packet_free(&pkt);
		avformat_free_context(oc);
		return;
	}

	const bool pulse = (driver == QLatin1String("pulse"));
	AVDictionary *opts = nullptr;

	if (pulse)
	{
		// FFmpeg takes the output's name for the title of the stream here, the
		// device is an option. Left out, it is the server's default one.
		if (m_deviceName != QLatin1String("default"))
			av_dict_set(&opts, "device", deviceUtf8.constData(), 0);
		av_dict_set_int(&opts, "buffer_duration", kPulseBufferMs, 0);

		// Closing the stream throws away what the server has not played yet,
		// and a sound shorter than the buffer is not even started. Silence
		// after the sound makes up for both.
		m_pcm.resize(m_pcm.size() + kPulseTailMs * kSampleRate / 1000 * kChannels);
	}

	QElapsedTimer clock;
	clock.start();

	ret = avformat_write_header(oc, &opts);
	av_dict_free(&opts);

	if (ret < 0)
	{
		fail(QString("Could not open '%1' device '%2': %3").arg(driver, m_deviceName, ff_errstr(ret)));
	}
	else
	{
		const int block = 1024 * kChannels;

		for (int pos = 0; pos < m_pcm.size() && !stopRequested(); pos += block)
		{
			const int n = qMin(block, (int)m_pcm.size() - pos);

			pkt->data = reinterpret_cast<uint8_t *>(m_pcm.data() + pos);
			pkt->size = n * sizeof(qint16);
			pkt->stream_index = st->index;
			// The header may have changed the stream's time base
			pkt->pts = pkt->dts = av_rescale_q(pos / kChannels, AVRational{1, kSampleRate}, st->time_base);
			pkt->duration = av_rescale_q(n / kChannels, AVRational{1, kSampleRate}, st->time_base);

			ret = av_write_frame(oc, pkt);
			if (ret < 0)
			{
				fail(QString("Error writing packet to device: %1").arg(ff_errstr(ret)));
				break;
			}
		}

		// A server may buffer more than it was asked to, so the silence is
		// given the time to get through as well.
		const qint64 durationMs = (qint64)m_pcm.size() * 1000 / (kSampleRate * kChannels);

		while (pulse && ret >= 0 && !stopRequested() && clock.elapsed() < durationMs)
			QThread::msleep(10);

		// With ALSA this waits until the device has played what it was given
		av_write_trailer(oc);
	}

	if (!(oc->oformat->flags & AVFMT_NOFILE))
		avio_closep(&oc->pb);
	av_packet_free(&pkt);
	avformat_free_context(oc);
}
