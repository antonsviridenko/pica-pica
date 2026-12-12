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
#include "androidwindows.h"

#include <QAbstractButton>
#include <QApplication>
#include <QInputMethod>
#include <QEvent>
#include <QKeyEvent>
#include <QList>
#include <QMessageBox>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QWidget>
#include <QWindow>

namespace {

class WindowAdapter : public QObject
{
public:
	explicit WindowAdapter(QObject *parent)
		: QObject(parent)
	{
		connect(qApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *window) {
			focusWindowChanged(window);
		});
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		// A tap on a button does not take the focus, as on Android itself.
		// Moving the focus off a text field hides the keyboard, and the
		// window, resized to the space above the keyboard, grows back to
		// full height before the finger is lifted: the layout moves the
		// button away from under it - OK in a dialog drops to the bottom of
		// the screen - and the release outside the button is no click. The
		// focus change used to commit what the keyboard was still composing,
		// so the press does that instead.
		if (QAbstractButton *button = qobject_cast<QAbstractButton *>(watched))
		{
			if (event->type() == QEvent::Polish && (button->focusPolicy() & Qt::ClickFocus))
				button->setFocusPolicy(Qt::TabFocus);
			else if (event->type() == QEvent::MouseButtonPress)
				QGuiApplication::inputMethod()->commit();
		}

		if ((event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
		    && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Back
		    && watched->isWidgetType() && static_cast<QWidget *>(watched)->isWindow())
		{
			// Reaching the window itself, the Back key was not taken by any
			// widget in it
			QWidget *window = static_cast<QWidget *>(watched);

			if (closesOnBack(window))
			{
				if (event->type() == QEvent::KeyRelease)
					closeLater(window);

				event->accept();
				return true;
			}
		}

		if ((event->type() == QEvent::Show || event->type() == QEvent::Hide) && watched->isWidgetType())
		{
			QWidget *widget = static_cast<QWidget *>(watched);
			const Qt::WindowType type = widget->windowType();

			if (widget->isWindow() && (type == Qt::Window || type == Qt::Dialog))
			{
				if (event->type() == QEvent::Show)
				{
					if (!qobject_cast<QMessageBox *>(widget))
						fitToScreen(widget);

					shown_.removeAll(widget);
					shown_.append(widget);
				}
				else
				{
					shown_.removeAll(widget);
				}

				activateTopWindowLater();
			}
		}

		return QObject::eventFilter(watched, event);
	}

private:
	// Every window pica-client has was laid out for a desktop, where a
	// dialog opens at the size its contents would like. Qt on Android does
	// the same for dialogs - it maximizes only plain top-level windows - and
	// on a phone that size is usually wider than the screen: the right side
	// of the dialog, and its buttons with it, end up off screen with no way
	// to get to them.
	//
	// So every top-level window is maximized instead, filling the screen
	// below the status bar. That is most of what they need: their layouts can
	// shrink to the width of a phone, the long texts in them being word
	// wrapped labels. Message boxes are left alone, better off sized to their
	// text the way Android's own alerts are.
	//
	// Done once the window is shown, and every time it is: anything earlier,
	// the Polish event included, is undone by QWidgetPrivate::setVisible(),
	// which puts back the window state it found before polishing once it has
	// adjusted the size. The Android plugin only applies the maximized
	// geometry as a window becomes visible, so a window maximized after that
	// is given it here. The state matters as well: the Android screen resizes
	// the windows that have it when its available area changes, on rotation
	// say.
	static void fitToScreen(QWidget *widget)
	{
		if (!widget->screen())
			return;

		const QRect available = widget->screen()->availableGeometry();

		// A minimum size set for a desktop - the certificate viewer's 640
		// pixels, say - can be more than a phone has, and would push the
		// window past the screen edge
		widget->setMinimumSize(widget->minimumSize().boundedTo(available.size()));

		widget->setWindowState(widget->windowState() | Qt::WindowMaximized);
		widget->setGeometry(available);
	}

	// The window Qt takes for the active one gets the key presses - the Back
	// key among them - and the input method. Qt's Android plugin gets it
	// wrong when one window replaces another - logging in shows the main
	// window and hides the accounts window right after:
	//
	//  - the new window asks to be activated while Qt does not count it as
	//    visible yet, so the old one keeps the focus, and hiding the old one
	//    moves the focus nowhere;
	//
	//  - every touch makes the Java side report the window touched as
	//    focused, queued separately from the touch itself. The report from
	//    the tap on "Log In" can arrive after that tap has already hidden the
	//    window, and hands the focus back to it.
	//
	// Either way the focus ends up on a window that is no longer there,
	// and keys go to it rather than to the main window.
	//
	// On a phone the window on top covers the ones under it, so it is the
	// one that should be active. It is activated once the showing and hiding
	// have settled, and again whenever the focus lands anywhere else among
	// the windows here. Focus on a popup - a menu, a combo box list - is left
	// alone.
	void focusWindowChanged(QWindow *window)
	{
		if (!window || window->type() == Qt::Popup || window->type() == Qt::ToolTip)
			return;

		shown_.removeAll(nullptr);

		if (shown_.isEmpty())
			return;

		if (!window->isVisible() || window != shown_.last()->windowHandle())
			activateTopWindowLater();
	}

	// Qt's Android plugin answers a Back key nothing took by moving the whole
	// app to the background - also from a chat window or a dialog, where on
	// Android Back goes back to the window under it. So Back closes the
	// window instead, as its close button would on a desktop - a dialog is
	// cancelled - unless it is the window at the bottom, the main window or
	// the accounts window: leaving the app from there is what Back should
	// do.
	//
	// The call window is not closed either: that hangs up, and Back is too
	// easily pressed by mistake to end a call with. The app goes to the
	// background with the call going on, as from the main window.
	bool closesOnBack(QWidget *window)
	{
		shown_.removeAll(nullptr);

		const Qt::WindowType type = window->windowType();

		return (type == Qt::Window || type == Qt::Dialog)
		       && shown_.contains(window) && shown_.first() != window
		       && !window->inherits("CallWindow");
	}

	// After the key event: closing a window - deleting it, for a chat window
	// - from inside its own key event delivery is asking for trouble
	void closeLater(QWidget *window)
	{
		QPointer<QWidget> guarded(window);

		QTimer::singleShot(0, this, [guarded]() {
			if (guarded)
				guarded->close();
		});
	}

	void activateTopWindowLater()
	{
		QTimer::singleShot(0, this, [this]() {
			shown_.removeAll(nullptr);

			if (shown_.isEmpty())
				return;

			QWidget *top = shown_.last();

			if (top->isVisible() && !top->isActiveWindow())
				top->activateWindow();
		});
	}

	// The top-level windows shown and not hidden since, the most recent last
	QList<QPointer<QWidget>> shown_;
};

} // namespace

void adaptWindowsToAndroid()
{
	qApp->installEventFilter(new WindowAdapter(qApp));
}
