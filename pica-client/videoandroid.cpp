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

#include "mediadevice.h"
#include "videodevice.h"

#include <QCoreApplication>
#include <QDebug>
#include <QJniObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QString>
#include <algorithm>
#include <cstring>
#include <memory>

#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImage.h>

// The largest picture offered for a call. A phone's camera lists sizes up to
// its sensor's - 4000x3000 and more - but every frame is copied out of the
// camera, turned upright and converted on the CPU before an encoder sees it,
// and past 1080p that costs more than the picture gains in a call.
static const int kMaxLongSide = 1920;
static const int kMaxShortSide = 1080;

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

QList<MediaDeviceInfo> pica_enumerate_android_cameras()
{
	const CameraList cameras;
	QList<MediaDeviceInfo> front;
	QList<MediaDeviceInfo> others;

	for (int i = 0; i < cameras.count(); i++)
	{
		const CameraList::Metadata m = cameras.characteristics(cameras.id(i));

		if (!m)
			continue;

		MediaDeviceInfo d;

		d.device = QString::fromLatin1(cameras.id(i));

		switch (lensFacing(m.get()))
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

	// Front cameras first: with nothing configured a call takes the first
	// camera found, and the camera service lists the back one first.
	QList<MediaDeviceInfo> result = front + others;

	for (int i = 0; i < result.size(); i++)
		result[i].index = i;

	return result;
}

QList<VideoCaptureFormat> pica_android_capture_formats(const QString &device)
{
	QList<VideoCaptureFormat> result;
	const CameraList cameras;
	const int index = cameras.indexOf(device);
	const CameraList::Metadata m = index >= 0 ? cameras.characteristics(cameras.id(index))
	                                          : CameraList::Metadata();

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

	// How fast each size can go at all. A rate the size cannot reach is not
	// refused, the camera just delivers fewer frames - see VideoPixelFormat.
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

		const QPair<int, int> size(e.data.i32[i + 1], e.data.i32[i + 2]);

		if (qMax(size.first, size.second) > kMaxLongSide ||
		    qMin(size.first, size.second) > kMaxShortSide ||
		    seen.contains(size))
			continue;

		seen << size;

		const int64_t duration = minFrameDuration.value(size, 0);
		QList<int> sizeRates;

		for (int r = 0; r < rates.size(); r++)
		{
			// Half a frame per second of slack: 33333333 ns is 30fps,
			// not 29.99.
			if (duration <= 0 || rates.at(r) <= 1e9 / duration + 0.5)
				sizeRates << rates.at(r);
		}

		VideoCaptureFormat entry;

		entry.width = size.first;
		entry.height = size.second;
		// Uncompressed only: the demuxer has no other format to give.
		pica_merge_capture_rates(entry, QString(), sizeRates);
		pica_finish_capture_format(entry);
		result << entry;
	}

	// Largest picture first, as the other platforms report them.
	std::sort(result.begin(), result.end(), [](const VideoCaptureFormat &a, const VideoCaptureFormat &b) {
		const qint64 areaA = (qint64)a.width * a.height;
		const qint64 areaB = (qint64)b.width * b.height;

		return areaA != areaB ? areaA > areaB : a.width > b.width;
	});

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
	const QJniObject context = QNativeInterface::QAndroidApplication::context();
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
