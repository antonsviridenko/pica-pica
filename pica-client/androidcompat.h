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
#ifndef ANDROIDCOMPAT_H
#define ANDROIDCOMPAT_H

// What pica-client needs from Android through Qt, for both Qt versions the
// Android build is made with: Qt 6 has it in QtCore, Qt 5 in QtAndroidExtras
// and under other names. Java is reached the Qt 6 way, QJniObject and
// QJniEnvironment, which are Qt 5's QAndroidJniObject and
// QAndroidJniEnvironment under those names; Qt 5's have the same methods, as
// far as pica-client uses them. What differs more goes through the functions
// below.

#include <QtGlobal>
#include <functional>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QJniEnvironment>
#include <QJniObject>
#else
#include <QAndroidJniEnvironment>
#include <QAndroidJniObject>
typedef QAndroidJniObject QJniObject;
typedef QAndroidJniEnvironment QJniEnvironment;
#endif

class QObject;

namespace AndroidCompat
{
	// The app's Context, the activity while there is one
	QJniObject context();

	// Runs f on Android's main (UI) thread, which some Android calls have to
	// be made on; Qt's own threads are not it
	void runOnAndroidMainThread(const std::function<void()> &f);

	// The run time permissions pica-client asks for
	enum class Permission { Microphone, Camera };

	// Undetermined: not granted, and the user can still be asked. Denied: not
	// granted, and asking again would get no further - the user said no, or
	// "don't ask again".
	enum class PermissionStatus { Undetermined, Granted, Denied };

	PermissionStatus checkPermission(Permission permission);

	// Asks the user, and calls answered on the GUI thread once they have
	// answered, whatever the answer - checkPermission() tells it. Not called
	// if receiver is gone by then.
	void requestPermission(Permission permission, QObject *receiver, const std::function<void()> &answered);
}

#endif // ANDROIDCOMPAT_H
