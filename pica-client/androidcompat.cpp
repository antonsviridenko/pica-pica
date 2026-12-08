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
#include "androidcompat.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)

#include <QPermissions>

QJniObject AndroidCompat::context()
{
	return QNativeInterface::QAndroidApplication::context();
}

void AndroidCompat::runOnAndroidMainThread(const std::function<void()> &f)
{
	QNativeInterface::QAndroidApplication::runOnAndroidMainThread(f);
}

static QPermission qtPermission(AndroidCompat::Permission permission)
{
	if (permission == AndroidCompat::Permission::Camera)
		return QCameraPermission();

	return QMicrophonePermission();
}

AndroidCompat::PermissionStatus AndroidCompat::checkPermission(Permission permission)
{
	switch (qApp->checkPermission(qtPermission(permission)))
	{
	case Qt::PermissionStatus::Granted:
		return PermissionStatus::Granted;
	case Qt::PermissionStatus::Denied:
		return PermissionStatus::Denied;
	default:
		return PermissionStatus::Undetermined;
	}
}

void AndroidCompat::requestPermission(Permission permission, QObject *receiver, const std::function<void()> &answered)
{
	qApp->requestPermission(qtPermission(permission), receiver, [answered](const QPermission &) {
		answered();
	});
}

#else // Qt 5

#include <QSet>
#include <QtAndroid>

QJniObject AndroidCompat::context()
{
	return QtAndroid::androidContext();
}

void AndroidCompat::runOnAndroidMainThread(const std::function<void()> &f)
{
	QtAndroid::runOnAndroidThread(f);
}

static QString androidPermission(AndroidCompat::Permission permission)
{
	if (permission == AndroidCompat::Permission::Camera)
		return QStringLiteral("android.permission.CAMERA");

	return QStringLiteral("android.permission.RECORD_AUDIO");
}

// Qt 5 only tells granted from not granted. What Qt 6 calls undetermined is
// taken to be a permission not asked for yet in this run: once the user has
// answered, asking again gets nothing new - if they said no, the system
// itself says no again without asking them when they also ticked "don't ask
// again" - and pica-client is not to keep asking until they give in. A new
// run asks once more, as Android itself lets an app do.
static QSet<int> askedThisRun;

AndroidCompat::PermissionStatus AndroidCompat::checkPermission(Permission permission)
{
	if (QtAndroid::checkPermission(androidPermission(permission)) == QtAndroid::PermissionResult::Granted)
		return PermissionStatus::Granted;

	if (askedThisRun.contains(static_cast<int>(permission)))
		return PermissionStatus::Denied;

	return PermissionStatus::Undetermined;
}

void AndroidCompat::requestPermission(Permission permission, QObject *receiver, const std::function<void()> &answered)
{
	askedThisRun.insert(static_cast<int>(permission));

	// Qt 5 hands the answer over on Android's main thread. The QPointer is
	// made and looked at on the GUI thread only.
	QPointer<QObject> guard(receiver);

	QtAndroid::requestPermissions(QStringList(androidPermission(permission)),
	                              [guard, answered](const QtAndroid::PermissionResultMap &) {
		QMetaObject::invokeMethod(qApp, [guard, answered]() {
			if (guard)
				answered();
		}, Qt::QueuedConnection);
	});
}

#endif
