/*
	(c) Copyright  2012 - 2018 Anton Sviridenko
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
#include "picasystray.h"
#include "globals.h"
#include "picaactioncenter.h"
#include "accounts.h"

#ifdef PACKAGE_VERSION
#define VERSION_STRING "v" PACKAGE_VERSION
#else
#define VERSION_STRING ""
#endif

#ifdef Q_OS_ANDROID

// There is no system tray on Android. What the tray icon shows - whether the
// account is connected, and that there are unread messages - is shown as
// notifications instead, by android/package/src/im/picapica/client/
// PicaNotifications.java; its menu's items are all in the main window's menus
// as well. The class keeps its interface, so that the rest of pica-client
// need not know the difference.

#include <QCoreApplication>
#include <QGuiApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include "skynet.h"

static const char kNotificationsClass[] = "im/picapica/client/PicaNotifications";
// keeps the app running in the background while logged in, see
// android/package/src/im/picapica/client/PicaService.java
static const char kServiceClass[] = "im/picapica/client/PicaService";

static QJniObject androidContext()
{
	return QNativeInterface::QAndroidApplication::context();
}

static void postStatus();
static void showStatus(const QString &text, bool online);
static void stopService();
static bool serviceStarted = false;

// PicaService.networkChanged(), called on Android's main thread
static void JNICALL networkChanged(JNIEnv *, jclass)
{
	skynet->Reconnect();
}

PicaSysTray::PicaSysTray(QObject *parent) :
	QObject(parent), systray_(nullptr), systrayMenu_(nullptr), timer_id_(0)
{
	const JNINativeMethod serviceMethods[] = {
		{ "networkChanged", "()V", reinterpret_cast<void *>(networkChanged) }
	};
	QJniEnvironment env;
	if (!env.registerNativeMethods(kServiceClass, serviceMethods, 1))
		qWarning("PicaService.networkChanged() not registered");

	QJniObject::callStaticMethod<void>(kNotificationsClass, "createChannels",
	                                   "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)V",
	                                   androidContext().object(),
	                                   QJniObject::fromString(tr("Connection status")).object<jstring>(),
	                                   QJniObject::fromString(tr("Messages")).object<jstring>());

	// Whatever a previous run left behind - it may have been killed rather
	// than quit, with a status notification still claiming it is connected
	QJniObject::callStaticMethod<void>(kNotificationsClass, "cancelAll",
	                                   "(Landroid/content/Context;)V", androidContext().object());

	connect(qApp, &QCoreApplication::aboutToQuit, this, []() {
		stopService();
		QJniObject::callStaticMethod<void>(kNotificationsClass, "cancelAll",
		                                   "(Landroid/content/Context;)V", androidContext().object());
	});

	// A tap on the new message notification brings the app to the front with
	// an intent saying so, and does what activating the tray icon does on the
	// desktop: opens the chat with the unread messages. Coming back to the
	// app any other way just shows it as it was left.
	connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
		if (state != Qt::ApplicationActive)
			return;

		postStatus();

		QJniObject intent = androidContext().callObjectMethod("getIntent", "()Landroid/content/Intent;");
		if (!intent.isValid())
			return;

		QJniObject extra = QJniObject::fromString(QStringLiteral("im.picapica.client.SHOW_MESSAGES"));
		if (!intent.callMethod<jboolean>("getBooleanExtra", "(Ljava/lang/String;Z)Z", extra.object<jstring>(), jboolean(false)))
			return;

		intent.callObjectMethod("removeExtra", "(Ljava/lang/String;)V", extra.object<jstring>());
		emit doubleclicked();
	});

	connect(skynet, SIGNAL(BecameSelfAware()), this, SLOT(skynet_became_self_aware()));
	connect(skynet, SIGNAL(LostSelfAwareness()), this, SLOT(skynet_lost_self_awareness()));

	// Running in the background from the login on, for as long as the client
	// tries to stay online: until it is taken offline or quits. Logging in
	// happens with the app in front, the only time Android lets it start the
	// service.
	connect(skynet, &SkyNet::Joining, this, []() {
		// only the first attempt: the ones to reconnect would turn
		// "Disconnected" into "Connecting" every few seconds
		if (serviceStarted)
			return;

		serviceStarted = true;
		showStatus(tr("Connecting"), false);
		QJniObject::callStaticMethod<void>(kServiceClass, "start", "(Landroid/content/Context;)V",
		                                   androidContext().object());
	});

	connect(skynet, &SkyNet::Exited, this, []() {
		stopService();
	});
}

void PicaSysTray::systray_activated(QSystemTrayIcon::ActivationReason)
{
}

// The status last shown, posted again whenever the app comes back to the
// front: a notification posted before the user allowed them is dropped, and
// the question is asked on top of the app, which becomes active again once it
// is answered.
static QString statusText;
static bool statusOnline = false;

static void postStatus()
{
	if (statusText.isEmpty())
		return;

	QJniObject::callStaticMethod<void>(kNotificationsClass, "showStatus",
	                                   "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Z)V",
	                                   androidContext().object(),
	                                   QJniObject::fromString(Accounts::GetCurrentAccount().name).object<jstring>(),
	                                   QJniObject::fromString(statusText).object<jstring>(),
	                                   jboolean(statusOnline));
}

static void showStatus(const QString &text, bool online)
{
	// Asked for the first time an account logs in rather than at start: the
	// first thing a fresh install shows is the settings dialog, and the
	// question means more once there is a connection to tell about.
	// Android asks the user only once; after that this does nothing.
	static bool permissionRequested = false;
	if (!permissionRequested)
	{
		permissionRequested = true;
		QNativeInterface::QAndroidApplication::runOnAndroidMainThread([]() {
			QJniObject::callStaticMethod<void>(kNotificationsClass, "requestPermission",
			                                   "(Landroid/app/Activity;)V", androidContext().object());
		});
	}

	statusText = text;
	statusOnline = online;
	postStatus();
}

// Offline on purpose: no status to show, and nothing to keep running for
static void stopService()
{
	serviceStarted = false;
	statusText.clear();

	QJniObject::callStaticMethod<void>(kServiceClass, "stop", "(Landroid/content/Context;)V",
	                                   androidContext().object());
	// the status shown as an ordinary notification, if the service could
	// not be started
	QJniObject::callStaticMethod<void>(kNotificationsClass, "cancelStatus",
	                                   "(Landroid/content/Context;)V", androidContext().object());
}

void PicaSysTray::skynet_became_self_aware()
{
	showStatus(tr("Connected"), true);
}

void PicaSysTray::skynet_lost_self_awareness()
{
	showStatus(tr("Disconnected"), false);
}

void PicaSysTray::StartBlinking()
{
	QJniObject::callStaticMethod<void>(kNotificationsClass, "showMessages",
	                                   "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)V",
	                                   androidContext().object(),
	                                   QJniObject::fromString(QStringLiteral("Pica Pica")).object<jstring>(),
	                                   QJniObject::fromString(tr("New message")).object<jstring>());
}

void PicaSysTray::StopBlinking()
{
	QJniObject::callStaticMethod<void>(kNotificationsClass, "cancelMessages",
	                                   "(Landroid/content/Context;)V", androidContext().object());
}

void PicaSysTray::timerEvent(QTimerEvent *)
{
}

#else // Q_OS_ANDROID

PicaSysTray::PicaSysTray(QObject *parent) :
	QObject(parent), emptyicon_(32, 32)
{
	systrayMenu_ = new QMenu();

	//Unity cannot into doubleclick on tray icon...  :(
	QAction *activate = new QAction(tr("&Activate"), this);
	connect(activate, SIGNAL(triggered()), this, SIGNAL(doubleclicked()));


	systrayMenu_->addAction(action_center->AboutAct());
	systrayMenu_->addAction(action_center->MuteSoundsAct());
	systrayMenu_->addAction(activate);
	systrayMenu_->addSeparator();
	systrayMenu_->addAction(action_center->ExitAct());

	systray_ = new QSystemTrayIcon(picapica_ico_sit);
	systray_->setContextMenu(systrayMenu_);
	systray_->setToolTip("Pica Pica Messenger " VERSION_STRING);
	systray_->show();

	connect(systray_, SIGNAL(activated(QSystemTrayIcon::ActivationReason)), this, SLOT(systray_activated(QSystemTrayIcon::ActivationReason)));
	connect(skynet, SIGNAL(BecameSelfAware()), this, SLOT(skynet_became_self_aware()));
	connect(skynet, SIGNAL(LostSelfAwareness()), this, SLOT(skynet_lost_self_awareness()));

	emptyicon_.fill(Qt::transparent);

}

void PicaSysTray::systray_activated(QSystemTrayIcon::ActivationReason r)
{
	if (r == QSystemTrayIcon::DoubleClick)
	{
		emit doubleclicked();
	}
}

void PicaSysTray::skynet_became_self_aware()
{
	systray_->setIcon(picapica_ico_fly);
	systray_->setToolTip(Accounts::GetCurrentAccount().name + " - Pica Pica Messenger " VERSION_STRING);
}

void PicaSysTray::skynet_lost_self_awareness()
{
	systray_->setIcon(picapica_ico_sit);
}

void PicaSysTray::StartBlinking()
{
	blink_ = systray_->icon();
	timer_id_ = startTimer(300);
}

void PicaSysTray::StopBlinking()
{
	killTimer(timer_id_);
	systray_->setIcon(blink_);
}

void PicaSysTray::timerEvent(QTimerEvent *event)
{
	static int blinker;

	blinker++ % 2 ? systray_->setIcon(blink_)
	:
	systray_->setIcon(QIcon(emptyicon_));

}

#endif // Q_OS_ANDROID
