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

// What VideoDevice needs to know about Android's cameras and cannot get from
// FFmpeg: the android_camera demuxer captures, but takes a camera by its
// position in the camera service's list and says nothing about what a camera
// offers. The answers come from the same NDK Camera2 API the demuxer uses, so
// the two agree on what a camera is called and on the sizes it can deliver.
//
// A camera is named by its camera service id - "0", "1" - which, unlike the
// position in the list, stays the same when an external camera comes and
// goes.
//
// The NDK API only knows cameras with a camera HAL 3 driver. Those still on
// HAL 1, as on many phones made for Android 8 and before, are reached through
// the Java API instead, see android/package/src/im/picapica/client/
// PicaCamera.java; they go by the same ids, so a camera is the same device to
// the settings whichever way it is reached.

#include "mediadevice.h"
#include "videodevice.h"
#include "androidcompat.h"

#include <QCoreApplication>
#include <QDebug>
#include <QList>
#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImage.h>

static const char kCameraClass[] = "im/picapica/client/PicaCamera";

// The largest picture offered for a call. A phone's camera lists sizes up to
// its sensor's - 4000x3000 and more - but every frame is copied out of the
// camera, turned upright and converted on the CPU before an encoder sees it,
// and past 1080p that costs more than the picture gains in a call.
static const int kMaxLongSide = 1920;
static const int kMaxShortSide = 1080;

// The same for a camera on HAL 1, reached through the Java API. Android's
// LEGACY layer converts every frame of those on its own, and does not get
// far: on the low-end Android 8.1 phone it was tried on it delivered 4-5 fps
// at 1440x1080 and 7 at 1280x720, where 30 were asked for, and the 15 asked
// for at 640x480. HAL 1
// phones are the old and slow ones, so the cap is the size that still makes
// a call's frame rate there.
static const int kMaxLegacyLongSide = 640;
static const int kMaxLegacyShortSide = 480;

// And the frame rate: there, 640x480 asked for at 30 fps came at 11-13, asked
// for at 15 at a steady 15.
static const int kMaxLegacyRate = 15;

namespace {

// The camera service connection and its list of cameras, for as long as one
// question takes.
class CameraList
{
public:
	CameraList() : m_manager(ACameraManager_create()), m_ids(nullptr)
	{
		if (m_manager && ACameraManager_getCameraIdList(m_manager, &m_ids) != ACAMERA_OK)
			m_ids = nullptr;
	}

	~CameraList()
	{
		if (m_ids)
			ACameraManager_deleteCameraIdList(m_ids);
		if (m_manager)
			ACameraManager_delete(m_manager);
	}

	int count() const { return m_ids ? m_ids->numCameras : 0; }
	const char *id(int i) const { return m_ids->cameraIds[i]; }

	int indexOf(const QString &device) const
	{
		const QByteArray id = device.toLatin1();

		for (int i = 0; i < count(); i++)
			if (id == this->id(i))
				return i;

		return -1;
	}

	struct MetadataFree
	{
		void operator()(ACameraMetadata *m) const { ACameraMetadata_free(m); }
	};
	typedef std::unique_ptr<ACameraMetadata, MetadataFree> Metadata;

	// Null for a camera that has gone, or that the service will not describe.
	Metadata characteristics(const char *id) const
	{
		ACameraMetadata *m = nullptr;

		if (!m_manager || ACameraManager_getCameraCharacteristics(m_manager, id, &m) != ACAMERA_OK)
			return Metadata();

		return Metadata(m);
	}

private:
	ACameraManager *m_manager;
	ACameraIdList *m_ids;
};

}

// ACAMERA_LENS_FACING_EXTERNAL for a camera that does not say, which is the
// one kind that has no fixed place on the phone.
static int lensFacing(const ACameraMetadata *m)
{
	ACameraMetadata_const_entry e;

	if (ACameraMetadata_getConstEntry(m, ACAMERA_LENS_FACING, &e) != ACAMERA_OK || e.count < 1)
		return ACAMERA_LENS_FACING_EXTERNAL;

	return e.data.u8[0];
}

// --- through Java, see PicaCamera.java ---

static QJniObject javaId(const QString &device)
{
	return QJniObject::fromString(device);
}

// The cameras the Java API lists and the NDK one does not
static QStringList javaOnlyCameras(const CameraList &ndk)
{
	QStringList result;
	const QJniObject ids = QJniObject::callStaticObjectMethod(kCameraClass, "ids",
	                                                          "(Landroid/content/Context;)[Ljava/lang/String;",
	                                                          AndroidCompat::context().object());

	if (!ids.isValid())
		return result;

	QJniEnvironment env;
	jobjectArray array = ids.object<jobjectArray>();
	const jsize n = env->GetArrayLength(array);

	for (jsize i = 0; i < n; i++)
	{
		const QString id = QJniObject::fromLocalRef(env->GetObjectArrayElement(array, i)).toString();

		if (ndk.indexOf(id) < 0)
			result << id;
	}

	return result;
}

static int javaCameraInt(const char *method, const QString &device)
{
	return QJniObject::callStaticMethod<jint>(kCameraClass, method,
	                                          "(Landroid/content/Context;Ljava/lang/String;)I",
	                                          AndroidCompat::context().object(),
	                                          javaId(device).object<jstring>());
}

static QVector<int> javaCameraInts(const char *method, const QString &device)
{
	QVector<int> result;
	const QJniObject ints = QJniObject::callStaticObjectMethod(kCameraClass, method,
	                                                           "(Landroid/content/Context;Ljava/lang/String;)[I",
	                                                           AndroidCompat::context().object(),
	                                                           javaId(device).object<jstring>());

	if (!ints.isValid())
		return result;

	QJniEnvironment env;
	jintArray array = ints.object<jintArray>();

	result.resize(env->GetArrayLength(array));
	env->GetIntArrayRegion(array, 0, result.size(), reinterpret_cast<jint *>(result.data()));

	return result;
}

// --- either way ---

// Java's CameraCharacteristics.LENS_FACING has the NDK's values
static void addCamera(QList<MediaDeviceInfo> &front, QList<MediaDeviceInfo> &others,
                      const QString &device, int facing)
{
	MediaDeviceInfo d;

	d.device = device;

	switch (facing)
	{
	case ACAMERA_LENS_FACING_FRONT:
		d.humanReadable = QCoreApplication::translate("VideoDevice", "Front camera");
		front << d;
		break;
	case ACAMERA_LENS_FACING_BACK:
		d.humanReadable = QCoreApplication::translate("VideoDevice", "Back camera");
		others << d;
		break;
	default:
		d.humanReadable = QCoreApplication::translate("VideoDevice", "External camera");
		others << d;
		break;
	}
}

QList<MediaDeviceInfo> pica_enumerate_android_cameras()
{
	const CameraList cameras;
	QList<MediaDeviceInfo> front;
	QList<MediaDeviceInfo> others;

	for (int i = 0; i < cameras.count(); i++)
	{
		const CameraList::Metadata m = cameras.characteristics(cameras.id(i));

		if (m)
			addCamera(front, others, QString::fromLatin1(cameras.id(i)), lensFacing(m.get()));
	}

	const QStringList javaOnly = javaOnlyCameras(cameras);

	for (const QString &id : javaOnly)
	{
		const int facing = javaCameraInt("facing", id);

		if (facing >= 0)
			addCamera(front, others, id, facing);
	}

	// Front cameras first: with nothing configured a call takes the first
	// camera found, and the camera service lists the back one first.
	QList<MediaDeviceInfo> result = front + others;

	for (int i = 0; i < result.size(); i++)
		result[i].index = i;

	return result;
}

// One YUV_420_888 size a camera offers, maxRate the fastest it can go at -
// 0 where the camera does not say - and rates the ones there are to ask for.
// A rate the size cannot reach is left out rather than refused: the camera
// would just deliver fewer frames, see VideoPixelFormat.
static void addCaptureFormat(QList<VideoCaptureFormat> &result, QList<QPair<int, int> > &seen,
                             int width, int height, double maxRate, const QList<int> &rates,
                             int maxLongSide = kMaxLongSide, int maxShortSide = kMaxShortSide)
{
	const QPair<int, int> size(width, height);

	if (qMax(width, height) > maxLongSide || qMin(width, height) > maxShortSide || seen.contains(size))
		return;

	seen << size;

	QList<int> sizeRates;

	for (int r = 0; r < rates.size(); r++)
	{
		// Half a frame per second of slack: 33333333 ns is 30fps, not 29.99.
		if (maxRate <= 0 || rates.at(r) <= maxRate + 0.5)
			sizeRates << rates.at(r);
	}

	VideoCaptureFormat entry;

	entry.width = width;
	entry.height = height;
	// Uncompressed only: neither way has another format to give.
	pica_merge_capture_rates(entry, QString(), sizeRates);
	pica_finish_capture_format(entry);
	result << entry;
}

// Largest picture first, as the other platforms report them
static void sortCaptureFormats(QList<VideoCaptureFormat> &result)
{
	std::sort(result.begin(), result.end(), [](const VideoCaptureFormat &a, const VideoCaptureFormat &b) {
		const qint64 areaA = (qint64)a.width * a.height;
		const qint64 areaB = (qint64)b.width * b.height;

		return areaA != areaB ? areaA > areaB : a.width > b.width;
	});
}

static QList<VideoCaptureFormat> javaCaptureFormats(const QString &device)
{
	QList<VideoCaptureFormat> result;
	QList<QPair<int, int> > seen;
	const QVector<int> sizes = javaCameraInts("sizes", device);
	const QVector<int> rateArray = javaCameraInts("rates", device);
	QList<int> rates;

	for (int rate : rateArray)
		if (rate <= kMaxLegacyRate)
			rates << rate;

	// The slowest there is, for a camera with nothing as slow as the cap
	if (rates.isEmpty() && !rateArray.isEmpty())
		rates << *std::min_element(rateArray.begin(), rateArray.end());

	for (int i = 0; i + 2 < sizes.size(); i += 3)
		addCaptureFormat(result, seen, sizes.at(i), sizes.at(i + 1), sizes.at(i + 2), rates,
		                 kMaxLegacyLongSide, kMaxLegacyShortSide);

	sortCaptureFormats(result);

	return result;
}

QList<VideoCaptureFormat> pica_android_capture_formats(const QString &device)
{
	QList<VideoCaptureFormat> result;
	const CameraList cameras;
	const int index = cameras.indexOf(device);
	const CameraList::Metadata m = index >= 0 ? cameras.characteristics(cameras.id(index))
	                                          : CameraList::Metadata();

	if (index < 0)
		return javaCaptureFormats(device);

	if (!m)
		return result;

	// The frame rates there are to ask for. Auto exposure is held to one of
	// these ranges, and the demuxer picks the one whose top is the rate asked
	// for - so the tops are the rates, and a fixed range like 30-30 is simply
	// one more way of offering 30.
	QList<int> rates;
	ACameraMetadata_const_entry e;

	if (ACameraMetadata_getConstEntry(m.get(), ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == ACAMERA_OK)
	{
		for (uint32_t i = 0; i + 1 < e.count; i += 2)
		{
			const int top = e.data.i32[i + 1];

			if (top > 0 && !rates.contains(top))
				rates << top;
		}
	}

	// How fast each size can go at all
	QMap<QPair<int, int>, int64_t> minFrameDuration;

	if (ACameraMetadata_getConstEntry(m.get(), ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, &e) == ACAMERA_OK)
	{
		for (uint32_t i = 0; i + 3 < e.count; i += 4)
		{
			if (e.data.i64[i] == AIMAGE_FORMAT_YUV_420_888)
				minFrameDuration[qMakePair((int)e.data.i64[i + 1], (int)e.data.i64[i + 2])] = e.data.i64[i + 3];
		}
	}

	if (ACameraMetadata_getConstEntry(m.get(), ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) != ACAMERA_OK)
		return result;

	QList<QPair<int, int> > seen;

	for (uint32_t i = 0; i + 3 < e.count; i += 4)
	{
		// YUV_420_888 output streams only: what the demuxer asks for, and
		// what it matches the requested size against.
		if (e.data.i32[i] != AIMAGE_FORMAT_YUV_420_888 ||
		    e.data.i32[i + 3] != ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT)
			continue;

		const int width = e.data.i32[i + 1];
		const int height = e.data.i32[i + 2];
		const int64_t duration = minFrameDuration.value(qMakePair(width, height), 0);

		addCaptureFormat(result, seen, width, height, duration > 0 ? 1e9 / duration : 0, rates);
	}

	sortCaptureFormats(result);

	return result;
}

int pica_android_camera_index(const QString &device)
{
	return CameraList().indexOf(device);
}

bool pica_android_camera_orientation(const QString &device, int *sensorOrientation, bool *front)
{
	const CameraList cameras;
	const int index = cameras.indexOf(device);
	const CameraList::Metadata m = index >= 0 ? cameras.characteristics(cameras.id(index))
	                                          : CameraList::Metadata();
	ACameraMetadata_const_entry e;

	if (index < 0)
	{
		const int orientation = javaCameraInt("sensorOrientation", device);

		if (orientation < 0)
			return false;

		*sensorOrientation = orientation;
		*front = javaCameraInt("facing", device) == ACAMERA_LENS_FACING_FRONT;

		return true;
	}

	if (!m || ACameraMetadata_getConstEntry(m.get(), ACAMERA_SENSOR_ORIENTATION, &e) != ACAMERA_OK ||
	    e.count < 1)
		return false;

	*sensorOrientation = e.data.i32[0];
	*front = lensFacing(m.get()) == ACAMERA_LENS_FACING_FRONT;

	return true;
}

int pica_android_display_rotation()
{
	// Through Java, there being no NDK call for it. WindowManager rather than
	// the activity's own display, which needs API 30, and the service rather
	// than Activity.getWindowManager(), which the context Qt hands out need
	// not have.
	const QJniObject context = AndroidCompat::context();
	const QJniObject windowManager =
	    context.callObjectMethod("getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;",
	                             QJniObject::fromString(QStringLiteral("window")).object<jstring>());

	if (!windowManager.isValid())
		return 0;

	const QJniObject display = windowManager.callObjectMethod("getDefaultDisplay", "()Landroid/view/Display;");

	if (!display.isValid())
		return 0;

	// Surface.ROTATION_0 to ROTATION_270 are 0 to 3, in quarter turns.
	return (display.callMethod<jint>("getRotation") & 3) * 90;
}

// Starts capturing from a camera the NDK does not know, at width x height and
// framerate (0: the camera's choice), and returns the socket the pictures
// arrive on, one I420 frame after another - or -1. The socket is the caller's
// to read and close. Once it is closed, PicaCamera's next write fails and the
// camera stops: that is what stops it.
int pica_android_java_camera_start(const QString &device, int width, int height, int framerate)
{
	int sockets[2];

	// A socket rather than a pipe: writing to a pipe whose reader is gone
	// raises SIGPIPE, sending on a socket with MSG_NOSIGNAL fails with
	// EPIPE.
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0)
	{
		qWarning() << "No socket for the camera's pictures:" << strerror(errno);
		return -1;
	}

	// sockets[1] is PicaCamera's from here on, whatever start() returns
	const QJniObject capture =
	    QJniObject::callStaticObjectMethod(kCameraClass, "start",
	                                       "(Landroid/content/Context;Ljava/lang/String;IIII)Lim/picapica/client/PicaCamera;",
	                                       AndroidCompat::context().object(), javaId(device).object<jstring>(),
	                                       jint(width), jint(height), jint(framerate), jint(sockets[1]));

	if (!capture.isValid())
	{
		close(sockets[0]);
		return -1;
	}

	return sockets[0];
}

// PicaCamera.writeFrame(), called on PicaCamera's thread for every picture:
// the YUV_420_888 planes as Image hands them over, written to fd as I420.
// Chroma planes come interleaved on most devices (pixel stride 2) and with
// rows padded out (row stride beyond the width) on many, and the last row of
// a plane can stop short of the stride, so they are gathered row by row.
extern "C" JNIEXPORT jboolean JNICALL
Java_im_picapica_client_PicaCamera_writeFrame(JNIEnv *env, jclass, jint fd, jint width, jint height,
                                              jobject yBuffer, jint yRowStride,
                                              jobject uBuffer, jobject vBuffer,
                                              jint uvRowStride, jint uvPixelStride)
{
	const uint8_t *planes[3] = {
		static_cast<const uint8_t *>(env->GetDirectBufferAddress(yBuffer)),
		static_cast<const uint8_t *>(env->GetDirectBufferAddress(uBuffer)),
		static_cast<const uint8_t *>(env->GetDirectBufferAddress(vBuffer))
	};
	const jlong capacity[3] = {
		env->GetDirectBufferCapacity(yBuffer),
		env->GetDirectBufferCapacity(uBuffer),
		env->GetDirectBufferCapacity(vBuffer)
	};
	const int chromaWidth = (width + 1) / 2;
	const int chromaHeight = (height + 1) / 2;

	if (!planes[0] || !planes[1] || !planes[2] || width <= 0 || height <= 0 || uvPixelStride < 1)
		return JNI_FALSE;

	// Where the last pixel each plane is read for lies
	if ((jlong)(height - 1) * yRowStride + width > capacity[0] ||
	    (jlong)(chromaHeight - 1) * uvRowStride + (jlong)(chromaWidth - 1) * uvPixelStride + 1 > capacity[1] ||
	    (jlong)(chromaHeight - 1) * uvRowStride + (jlong)(chromaWidth - 1) * uvPixelStride + 1 > capacity[2])
	{
		qWarning() << "Camera picture planes smaller than" << width << "x" << height << "- not sent";
		return JNI_TRUE;
	}

	thread_local std::vector<uint8_t> frame;
	frame.resize((size_t)width * height + 2 * (size_t)chromaWidth * chromaHeight);

	uint8_t *out = frame.data();

	for (int row = 0; row < height; row++, out += width)
		memcpy(out, planes[0] + (size_t)row * yRowStride, width);

	for (int p = 1; p <= 2; p++)
	{
		for (int row = 0; row < chromaHeight; row++, out += chromaWidth)
		{
			const uint8_t *in = planes[p] + (size_t)row * uvRowStride;

			if (uvPixelStride == 1)
			{
				memcpy(out, in, chromaWidth);
				continue;
			}

			for (int col = 0; col < chromaWidth; col++)
				out[col] = in[(size_t)col * uvPixelStride];
		}
	}

	// A whole frame or none: rawvideo knows where a frame ends only by
	// counting bytes. Blocks while FFmpeg is behind, which the image reader
	// makes up for by handing over only the latest picture.
	size_t sent = 0;

	while (sent < frame.size())
	{
		const ssize_t n = send(fd, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);

		if (n < 0)
		{
			if (errno == EINTR)
				continue;

			// EPIPE once VideoDevice has closed its end: the capture is over
			return JNI_FALSE;
		}

		sent += n;
	}

	return JNI_TRUE;
}
