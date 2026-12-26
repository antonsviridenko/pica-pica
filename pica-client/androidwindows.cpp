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
#include <QtMath>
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

		QInputMethod *inputMethod = QGuiApplication::inputMethod();

		connect(inputMethod, &QInputMethod::visibleChanged, this, [this]() {
			fitAllToScreenLater();
		});
		connect(inputMethod, &QInputMethod::keyboardRectangleChanged, this, [this]() {
			fitAllToScreenLater();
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
		    && watched->isWidgetType())
		{
			QWidget *widget = static_cast<QWidget *>(watched);

			// A press goes to the focus widget first, then up to the window
			if (event->type() == QEvent::KeyPress && !widget->isWindow())
				backClosing_ = nullptr;

			if (event->type() == QEvent::KeyPress && widget->isWindow())
			{
				// Reaching the window itself, the Back key was not taken by
				// any widget in it
				if (closesOnBack(widget))
				{
					backClosing_ = widget;
					event->accept();
					return true;
				}
			}
			else if (event->type() == QEvent::KeyRelease && backClosing_
			         && widget->window() == backClosing_)
			{
				// The release of a Back key whose press closes the window is
				// taken before any widget in it sees it. A text field does
				// not take a Back press, but asks for the keyboard on any key
				// release: Qt's plugin shows it a moment later, after the
				// window has gone, over the window under it.
				QWidget *window = backClosing_;

				backClosing_ = nullptr;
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

		if (event->type() == QEvent::Resize && !fitting_ && watched->isWidgetType())
		{
			QWidget *widget = static_cast<QWidget *>(watched);

			if (widget->isWindow() && widget->isVisible() && shown_.contains(widget)
			    && !qobject_cast<QMessageBox *>(widget))
				fitToScreenLater(widget);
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
	//
	// While the on-screen keyboard is up, the window is fitted to the part of
	// the screen above it instead, so that the field being typed into, and
	// the buttons under it, are not behind the keyboard. Qt 5 has Android
	// resize the app for that: the available area itself shrinks, and the
	// windows maximized to it shrink along. Qt 6 draws edge to edge - Android
	// 15 enforces it - and its available area stays the whole screen, with
	// the keyboard over its bottom. A maximized window there always fills the
	// whole screen - the plugin sizes the Android view of a maximized window
	// to the screen whatever its geometry - so the window above the keyboard
	// is not maximized, given the geometry instead.
	static void fitToScreen(QWidget *widget)
	{
		// The call window's video in full screen is meant to cover the
		// status bar as well
		if (!widget->screen() || widget->isFullScreen())
			return;

		const QRect available = widget->screen()->availableGeometry();
		const QRect target = fittedGeometry(widget);

		// A minimum size set for a desktop - the certificate viewer's 640
		// pixels, say - can be more than a phone has, and would push the
		// window past the screen edge
		widget->setMinimumSize(widget->minimumSize().boundedTo(target.size()));

		Qt::WindowStates state = widget->windowState();

		if (target == available)
			state |= Qt::WindowMaximized;
		else
			state &= ~Qt::WindowMaximized;

		widget->setWindowState(state);

		// The QWindow too: the QWidget drops the maximized state on a resize
		// without passing that on, so it can say the window is not maximized
		// while the QWindow, which the plugin goes by, still has it - and
		// setWindowState() above, seeing no change, passes nothing on either
		if (QWindow *window = widget->windowHandle())
			window->setWindowStates(state);

		widget->setGeometry(target);

		// Growing the window back to the whole screen is such a resize, too
		if (widget->windowState() != state)
			widget->setWindowState(state);
	}

	// The geometry fitToScreen() gives the window: the screen's available
	// area, less what the on-screen keyboard covers of it
	static QRect fittedGeometry(QWidget *widget)
	{
		QScreen *screen = widget->screen();
		QRect available = screen->availableGeometry();
		QInputMethod *inputMethod = QGuiApplication::inputMethod();

		if (inputMethod->isVisible())
		{
			// In the device pixels of the screen, Qt's Android plugin not
			// scaling it
			const int keyboardTop = qFloor(inputMethod->keyboardRectangle().top()
			                               / screen->devicePixelRatio());

			if (keyboardTop > available.top() && keyboardTop <= available.bottom())
				available.setBottom(keyboardTop - 1);
		}

		return available;
	}

	static bool isFitted(QWidget *widget)
	{
		const QRect target = fittedGeometry(widget);
		const bool maximize = target == widget->screen()->availableGeometry();
		const QWindow *window = widget->windowHandle();

		return widget->geometry() == target
		       && bool(widget->windowState() & Qt::WindowMaximized) == maximize
		       && (!window || bool(window->windowStates() & Qt::WindowMaximized) == maximize);
	}

	// A shown window resized by its own code - a dialog calling adjustSize()
	// as rows of it appear or go, like the passphrase fields of the new
	// account dialog, or the call window growing for the video - stops being
	// maximized: QWidget drops the state on any resize it did not make
	// itself. The window shrinks to its size hint at the bottom of the
	// screen, and on Qt 6 it stops taking taps too: the plugin draws it at
	// the new geometry, but the Android view behind it, which gets the
	// touches, keeps the full screen one, so every tap lands somewhere else
	// in the window - mostly outside of it. Such a window is fitted to the
	// screen again, once the code resizing it is done.
	void fitToScreenLater(QWidget *widget)
	{
		QPointer<QWidget> guarded(widget);

		QTimer::singleShot(0, this, [this, guarded]() {
			if (guarded)
				fitIfNeeded(guarded);
		});
	}

	// The keyboard coming up, going away or changing its height: every
	// window is fitted to the screen again. Once for all the reports of one
	// change.
	void fitAllToScreenLater()
	{
		if (fitAllPending_)
			return;

		fitAllPending_ = true;

		QTimer::singleShot(0, this, [this]() {
			fitAllPending_ = false;
			shown_.removeAll(nullptr);

			const QList<QPointer<QWidget>> shown = shown_;

			for (const QPointer<QWidget> &widget : shown)
			{
				if (widget)
					fitIfNeeded(widget);
			}
		});
	}

	void fitIfNeeded(QWidget *widget)
	{
		if (!widget->isVisible() || !widget->screen() || qobject_cast<QMessageBox *>(widget)
		    || isFitted(widget))
			return;

		// The window's own Resize events from fitting it are no reason to
		// fit it again
		fitting_ = true;
		fitToScreen(widget);
		fitting_ = false;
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
	// The call window is not closed: that hangs up, and Back is too easily
	// pressed by mistake to end a call with. It is hidden instead, the call
	// going on, and the window under it comes up. Calling the contact - any
	// contact - from the contact list shows it again while the call lasts:
	// AudioVideoCallController::start_call() does not start a second call.
	// In full screen Back only leaves full screen, as it does in a video
	// player.
	bool closesOnBack(QWidget *window)
	{
		shown_.removeAll(nullptr);

		const Qt::WindowType type = window->windowType();

		return (type == Qt::Window || type == Qt::Dialog)
		       && shown_.contains(window) && shown_.first() != window;
	}

	static bool hidesOnBack(QWidget *window)
	{
		return window->inherits("CallWindow");
	}

	// After the key event: closing a window - deleting it, for a chat window
	// - from inside its own key event delivery is asking for trouble
	void closeLater(QWidget *window)
	{
		QPointer<QWidget> guarded(window);

		QTimer::singleShot(0, this, [guarded]() {
			if (!guarded)
				return;

			if (hidesOnBack(guarded) && guarded->isFullScreen())
				guarded->setWindowState(guarded->windowState() & ~Qt::WindowFullScreen);
			else if (hidesOnBack(guarded))
				guarded->hide();
			else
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

	// Set while fitIfNeeded() fits a window
	bool fitting_ = false;

	// fitAllToScreenLater() has a fit of all windows queued
	bool fitAllPending_ = false;

	// The window a Back key press went to unhandled, closed on its release
	QPointer<QWidget> backClosing_;
};

} // namespace

void adaptWindowsToAndroid()
{
	qApp->installEventFilter(new WindowAdapter(qApp));
}
