/*
	(c) Copyright  2012 - 2020 Anton Sviridenko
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

#include "callwindow.h"
#include "addcontactbar.h"
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QGraphicsOpacityEffect>
#include <QPainter>
#include <QPixmap>
#include <QIcon>
#include <QPolygonF>
#include <QGuiApplication>
#include <QScreen>
#include <QDebug>

// Smallest the video area is allowed to become. Low enough that the window
// stays freely resizable - the video area is the part that gives, so a floor
// here is a floor under the whole window - while still leaving something
// recognizable on screen.
static const QSize kMinVideoSize(160, 120);

// How long the buttons stay over the video in full screen after the pointer
// last moved near them.
static const int kControlsHideMs = 3000;

// How see-through the buttons over the video are.
static const qreal kControlsOpacity = 0.6;

// Room around the buttons over the video, so that they are not pressed
// against the edge of the screen - nor, on a phone, under its rounded corners.
static const int kControlsMargin = 16;

// Room between the preview of our own video and the edges of the peer's.
static const int kPreviewMargin = 8;

// Style sheet for the call control buttons, with the colours filled in. Many
// native styles ignore a background-color unless the border is set by the
// style sheet too, so the whole frame is given here. The disabled state matters
// for "Hang Up", which call_ended() leaves disabled in the window.
static QString callButtonStyle(const char *normal, const char *hover, const char *pressed)
{
	return QString(
	    "QPushButton { background-color: %1; color: white; font-weight: bold;"
	    " border: 1px solid %3; border-radius: 4px; padding: 4px 16px; }"
	    "QPushButton:hover { background-color: %2; }"
	    "QPushButton:pressed { background-color: %3; }"
	    "QPushButton:disabled { background-color: #a0a0a0; border-color: #909090; color: #e0e0e0; }").
	    arg(normal).arg(hover).arg(pressed);
}

// The colours of the microphone and camera buttons: green while the device is
// sending, red while it is not.
static QString onButtonStyle()
{
	return callButtonStyle("#2e9e3e", "#36b548", "#237a30");
}

static QString offButtonStyle()
{
	return callButtonStyle("#d03030", "#e04040", "#a52424");
}

// Four corner marks, pointing out to go full screen and in to leave it. Drawn
// rather than taken from a font: there is no emoji for it, and the symbols
// that come closest are missing from many fonts. Drawn large and left to
// QIcon to scale down, so that it stays sharp on a high DPI screen.
static QIcon fullScreenIcon(bool leave)
{
	const qreal size = 64;
	const qreal inset = 10;
	const qreal arm = 18;
	QPixmap pixmap((int)size, (int)size);

	pixmap.fill(Qt::transparent);

	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(QPen(Qt::white, 6, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));

	for (int corner = 0; corner < 4; corner++)
	{
		// Mirrors the top left corner into each of the others
		const bool right = corner & 1;
		const bool bottom = corner & 2;
		auto at = [&](qreal x, qreal y) {
			return QPointF(right ? size - x : x, bottom ? size - y : y);
		};
		// Where the two arms of the mark meet: at the corner of the icon, or
		// in towards its middle with the arms reaching back out
		const qreal tip = leave ? inset + arm : inset;
		const qreal end = leave ? inset : inset + arm;
		QPolygonF mark;

		mark << at(end, tip) << at(tip, tip) << at(tip, end);
		p.drawPolyline(mark);
	}

	return QIcon(pixmap);
}

CallWindow::CallWindow(QByteArray peer_id, bool incoming, bool mic_muted, bool camera_on, bool show_preview)
	: PeerWindow(peer_id, incoming ? tr("Call from %1") : tr("Call to %1")),
	  is_incoming(incoming), micMuted(mic_muted), cameraOn(camera_on), fullScreenLayout(false),
	  previewEnabled(show_preview), callActive(false), videoAreaOpened(false)
{
	QVBoxLayout *lv = new QVBoxLayout(this);
	infoPanel = new QWidget(this);
	QVBoxLayout *li = new QVBoxLayout(infoPanel);
	controlBar = new QWidget(this);
	QVBoxLayout *lc = new QVBoxLayout(controlBar);
	QHBoxLayout *lh = new QHBoxLayout();
	QHBoxLayout *lm = new QHBoxLayout();

	li->setContentsMargins(0, 0, 0, 0);
	lc->setContentsMargins(0, 0, 0, 0);
	// The buttons' height, and no more: with no video in the window there is
	// spare height that a container would otherwise take a share of, unlike
	// the layout this row used to be.
	controlBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

	pbAccept = new QPushButton(tr("Accept"), this);
	pbCall = new QPushButton(tr("Call"), this);
	pbHang = new QPushButton(tr("Hang Up"), this);
	pbAccept->setStyleSheet(onButtonStyle());
	pbCall->setStyleSheet(onButtonStyle());
	pbHang->setStyleSheet(offButtonStyle());

	pbMic = new QPushButton(QString("🎤"), this);
	pbCamera = new QPushButton(QString("🎥"), this);
	pbFullScreen = new QPushButton(this);
	pbFullScreen->setStyleSheet(callButtonStyle("#4a5560", "#5a6672", "#3a434c"));
	// Nothing to fill the screen with until the peer's video turns up, see
	// openVideoArea()
	pbFullScreen->setEnabled(false);
	updateMicButton();
	updateCameraButton();
	updateFullScreenButton();

	controlsHideTimer = new QTimer(this);
	controlsHideTimer->setSingleShot(true);
	controlsHideTimer->setInterval(kControlsHideMs);

	// The window title says who the call is with too, but a phone shows no
	// title, and a ringing window is where it matters most
	QLabel *lbPeer = peerNameLabel();
	lbPeer->setAlignment(Qt::AlignCenter);
	{
		QFont f = lbPeer->font();
		f.setBold(true);
		lbPeer->setFont(f);
	}
	connectionStatusLabel()->setAlignment(Qt::AlignCenter);
	lbTimer = new QLabel(this);
	lbTimer->setAlignment(Qt::AlignCenter);
	lbTimer->hide();
	lbTransport = new QLabel(this);
	lbTransport->setAlignment(Qt::AlignCenter);
	lbTransport->hide();
	lbVideo = new QLabel(this);
	lbVideo->setAlignment(Qt::AlignCenter);
	// A label holding a pixmap reports that pixmap's size as both its
	// preferred and its minimum size, which would make the video area's size
	// depend on the picture currently in it: the window could not be made
	// smaller than the last frame drawn, and the layout would be recomputed on
	// every frame. Ignored breaks that - the label is given whatever space the
	// stretch factors below say and never asks for any.
	lbVideo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
	// Small enough to let the window be resized freely; the size the video
	// area actually opens at is set once by openVideoArea().
	lbVideo->setMinimumSize(kMinVideoSize);
	lbVideo->hide();
#ifdef HAVE_VAAPI
	videoGpu = VaapiRenderWidget::create(this);
	videoGpu->widget()->setMinimumSize(kMinVideoSize);
	videoGpu->widget()->hide();
	connect(videoGpu->widget(), SIGNAL(renderingFailed(QString)), this, SLOT(gpu_rendering_failed(QString)));
#endif
	// After the video widgets, so that it comes above them in the stacking
	// order
	lbPreview = new QLabel(this);
	lbPreview->hide();
	callTimer = new QTimer(this);
	callElapsedSeconds = 0;

	// Only the video gets a stretch factor, so it takes all the height the
	// rows around it do not need. Left at the default of zero, every item
	// whose size policy allows it to grow gets an equal share of the spare
	// height instead - which for two QLabels and the video meant the video
	// got about a third of it and the timer and the transport line sat in
	// tall empty bands.
	//
	// Only one of the two video widgets is ever visible and a hidden widget is
	// given no space, so both can be stretched.
	li->addWidget(lbPeer, 0);
	li->addWidget(addContactBar(), 0);
	li->addWidget(connectionStatusLabel(), 0);
	li->addWidget(lbTimer, 0);
	li->addWidget(lbTransport, 0);
	lv->addWidget(infoPanel, 0);
	lv->addWidget(lbVideo, 1);
#ifdef HAVE_VAAPI
	lv->addWidget(videoGpu->widget(), 1);
#endif

	// Note that the second argument of addWidget() is a stretch factor and not
	// an alignment - passing Qt::AlignLeft here, as this did, compiles, since
	// Qt::Alignment converts to int, and quietly means a stretch of 1. A
	// spacer does what the alignment was meant to.
	lh->addWidget(pbAccept);
	lh->addWidget(pbCall);
	lh->addStretch(1);
	lh->addWidget(pbHang);

	// The microphone, camera and full screen buttons in a row of their own
	// under it, centred
	lm->addStretch(1);
	lm->addWidget(pbMic);
	lm->addWidget(pbCamera);
	lm->addWidget(pbFullScreen);
	lm->addStretch(1);

	lc->addLayout(lh);
	lc->addLayout(lm);
	lv->addWidget(controlBar, 0);
	setLayout(lv);

	lbVideo->installEventFilter(this);

	// For bringing the buttons up in full screen: moves over the video, and
	// over the buttons themselves while they are up. Hover events need no
	// tracking, the buttons' style sheets having a :hover state already
	// turns them on.
	lbVideo->setMouseTracking(true);
#ifdef HAVE_VAAPI
	videoGpu->widget()->setMouseTracking(true);
	videoGpu->widget()->installEventFilter(this);
#endif
	lbPreview->setMouseTracking(true);
	lbPreview->installEventFilter(this);
	controlBar->installEventFilter(this);
	for (QPushButton *pb : controlBar->findChildren<QPushButton *>())
		pb->installEventFilter(this);

	connect(pbCall, SIGNAL(clicked()), this, SLOT(call()));
	connect(pbHang, SIGNAL(clicked()), this, SLOT(hang()));
	connect(pbAccept, SIGNAL(clicked()), this, SLOT(accept()));
	connect(pbMic, SIGNAL(clicked()), this, SLOT(toggle_microphone()));
	connect(pbCamera, SIGNAL(clicked()), this, SLOT(toggle_camera()));
	connect(pbFullScreen, SIGNAL(clicked()), this, SLOT(toggle_fullscreen()));
	connect(controlsHideTimer, SIGNAL(timeout()), this, SLOT(hide_controls()));
	connect(callTimer, SIGNAL(timeout()), this, SLOT(update_call_timer()));

	if (is_incoming)
	{
		pbCall->hide();
	}
	else
	{
		pbAccept->hide();
	}
}

void CallWindow::call_started()
{
	pbCall->hide();
	pbAccept->hide();

	callElapsedSeconds = 0;
	lbTimer->setText("00:00");
	lbTimer->show();
	callTimer->start(1000);

	callActive = true;
	placePreview();
}

void CallWindow::call_ended()
{
	callTimer->stop();
	pbHang->setDisabled(true);
	pbMic->setDisabled(true);
	pbCamera->setDisabled(true);
	pbFullScreen->setDisabled(true);
	lbTransport->hide();

	// The camera is closed with the call
	callActive = false;
	lastLocalFrame = QImage();
	placePreview();

	// What is left to look at is the last frame and the status saying the
	// call is over, which full screen would hide.
	leaveFullScreen();
}

void CallWindow::setCameraAvailable(bool available)
{
	pbCamera->setEnabled(available);
	updateCameraButton();
}

void CallWindow::updateMicButton()
{
	pbMic->setStyleSheet(micMuted ? offButtonStyle() : onButtonStyle());
	pbMic->setToolTip(micMuted ? tr("Microphone is muted - press to unmute")
	                           : tr("Mute the microphone"));
	pbMic->setAccessibleName(micMuted ? tr("Unmute the microphone") : tr("Mute the microphone"));
}

void CallWindow::updateCameraButton()
{
	pbCamera->setStyleSheet(cameraOn ? onButtonStyle() : offButtonStyle());

	if (!pbCamera->isEnabled() && pbHang->isEnabled())
		pbCamera->setToolTip(tr("No camera found"));
	else
		pbCamera->setToolTip(cameraOn ? tr("Turn the camera off")
		                              : tr("Camera is off - press to turn it on"));

	pbCamera->setAccessibleName(cameraOn ? tr("Turn the camera off") : tr("Turn the camera on"));
}

void CallWindow::updateFullScreenButton()
{
	pbFullScreen->setIcon(fullScreenIcon(fullScreenLayout));
	pbFullScreen->setToolTip(fullScreenLayout ? tr("Leave full screen (Esc)") : tr("Full screen"));
	pbFullScreen->setAccessibleName(fullScreenLayout ? tr("Leave full screen") : tr("Full screen"));
}

void CallWindow::toggle_microphone()
{
	micMuted = !micMuted;
	updateMicButton();
	emit microphone_mute_pressed(micMuted);
}

void CallWindow::toggle_camera()
{
	cameraOn = !cameraOn;
	updateCameraButton();
	emit camera_pressed(cameraOn);

	// Turned off, the last picture it took is not what is being sent any more
	if (!cameraOn)
		lastLocalFrame = QImage();

	placePreview();
}

void CallWindow::toggle_fullscreen()
{
	// The window rearranges itself in changeEvent(), whichever way it enters
	// or leaves full screen. Toggling the one flag keeps a window that was
	// maximized before maximized after.
	setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void CallWindow::leaveFullScreen()
{
	if (windowState() & Qt::WindowFullScreen)
		setWindowState(windowState() & ~Qt::WindowFullScreen);
}

void CallWindow::setFullScreenLayout(bool on)
{
	if (on == fullScreenLayout)
		return;

	fullScreenLayout = on;

	QLayout *lv = layout();

	if (on)
	{
		normalMargins = lv->contentsMargins();
		lv->setContentsMargins(0, 0, 0, 0);
		infoPanel->hide();

		// Out of the layout, and over the bottom of the video instead
		lv->removeWidget(controlBar);
		controlBar->layout()->setContentsMargins(kControlsMargin, kControlsMargin,
		                                         kControlsMargin, kControlsMargin);
		styleControlsOverlay();

		// The bands either side of a picture that does not have the
		// screen's shape. The GPU renderers clear to black by themselves.
		lbVideo->setStyleSheet("QLabel { background-color: black; }");

		showControls();
	}
	else
	{
		controlsHideTimer->stop();
		controlBar->setGraphicsEffect(nullptr);
		controlBar->layout()->setContentsMargins(0, 0, 0, 0);
		static_cast<QBoxLayout *>(lv)->addWidget(controlBar, 0);
		controlBar->show();

		infoPanel->show();
		lv->setContentsMargins(normalMargins);
		lbVideo->setStyleSheet(QString());
	}

	updateFullScreenButton();
}

void CallWindow::styleControlsOverlay()
{
	if (!fullScreenLayout)
		return;

	// With the X11 VA-API renderer in the window, which draws into a native
	// window of its own, the buttons are a native window too: Qt makes the
	// siblings of a native widget native. A native window is not composed with what is
	// under it, so an opacity effect would have nothing to blend with - and
	// Qt does not support one on a native widget anyway. The buttons are
	// drawn as they are there, on the window's own background. Everywhere
	// else they are part of the window's picture and can be see-through.
	if (controlBar->internalWinId())
	{
		controlBar->setGraphicsEffect(nullptr);
	}
	else if (!controlBar->graphicsEffect())
	{
		QGraphicsOpacityEffect *effect = new QGraphicsOpacityEffect(controlBar);

		effect->setOpacity(kControlsOpacity);
		controlBar->setGraphicsEffect(effect);
	}
}

void CallWindow::placeControls()
{
	if (!fullScreenLayout)
		return;

	const int h = controlBar->sizeHint().height();

	controlBar->setGeometry(0, height() - h, width(), h);
}

void CallWindow::showControls()
{
	if (!fullScreenLayout)
		return;

	placeControls();
	controlBar->show();
	// Above the video widgets, which come later in the stacking order -
	// they were created after it, and the GPU one may have just been shown
	controlBar->raise();
	controlsHideTimer->start();

	// Up out of the buttons' way
	placePreview();
}

void CallWindow::hide_controls()
{
	if (!fullScreenLayout)
		return;

	// Not from under a finger or a mouse button that is holding one down
	for (QPushButton *pb : controlBar->findChildren<QPushButton *>())
	{
		if (pb->isDown())
		{
			controlsHideTimer->start();
			return;
		}
	}

	controlBar->hide();
	placePreview();
}

bool CallWindow::nearControls(QPoint pos) const
{
	// The bottom of the screen, a few rows of buttons high - but not so thin
	// a band on a tall screen that it takes aim to find
	const int band = qMax(controlBar->sizeHint().height() * 3, height() / 5);

	return pos.y() >= height() - band;
}

void CallWindow::changeEvent(QEvent *event)
{
	PeerWindow::changeEvent(event);

	if (event->type() == QEvent::WindowStateChange)
		setFullScreenLayout(windowState() & Qt::WindowFullScreen);
}

void CallWindow::resizeEvent(QResizeEvent *event)
{
	PeerWindow::resizeEvent(event);
	placeControls();
	placePreview();
}

void CallWindow::keyPressEvent(QKeyEvent *event)
{
	if (fullScreenLayout && event->key() == Qt::Key_Escape)
	{
		leaveFullScreen();
		return;
	}

	PeerWindow::keyPressEvent(event);
}

void CallWindow::setMediaTransport(bool direct_udp, QString ciphersuitename)
{
	if (direct_udp)
		lbTransport->setText(tr("🔐 media: direct UDP, %1").arg(ciphersuitename));
	else
		lbTransport->setText(tr("media: through the chat connection"));

	lbTransport->show();
}

void CallWindow::showRemoteFrame(QImage frame)
{
	if (frame.isNull())
		return;

	lastRemoteFrame = frame;

	if (lbVideo->isHidden())
	{
		openVideoArea(frame.size());
		lbVideo->show();
		reportVideoArea();
		// Something to put the preview over at last
		placePreview();
	}

	updateRemoteFrame();
}

void CallWindow::updateRemoteFrame()
{
	if (lastRemoteFrame.isNull() || lbVideo->isHidden())
		return;

	// Normally a no-op: the decoder was told the size of this area and the
	// frame already arrived at it, and scale() returns the frame untouched
	// when there is nothing to do. It earns its place across a resize, when
	// the frames already decoded at the old size have still to be drawn at
	// the new one.
	QImage scaled = videoScaler.scale(lastRemoteFrame, lbVideo->size());

	if (scaled.isNull())
		return;

	lbVideo->setPixmap(QPixmap::fromImage(scaled));
}

void CallWindow::reportVideoArea()
{
	// While the label is hidden there is nothing to size frames for, and its
	// geometry is meaningless anyway. isHidden() rather than isVisible(): what
	// matters is whether this label is the renderer in use, not whether the
	// window happens to be on screen right now. When the GPU widget has the
	// video area it scales frames itself, on the GPU, and wants them at their
	// own resolution - see showRemoteHwFrame().
	if (lbVideo->isHidden())
		return;

	emit video_area_changed(lbVideo->size());
}

void CallWindow::openVideoArea(QSize frame)
{
	if (videoAreaOpened || frame.isEmpty())
		return;

	videoAreaOpened = true;

	// Hang Up is disabled once the call is over, and a frame still in flight
	// then is no reason to offer full screen
	pbFullScreen->setEnabled(pbHang->isEnabled());

	// The window has been sized for a call with no video in it, so the video
	// area is about to appear into whatever the layout can spare - which is
	// its minimum. Grow the window by what the video needs on top of that.
	//
	// Only the first frame does this. After it the window's size is the user's
	// business, and a later frame must not undo a deliberate resize.
	QSize wanted = frame;
	QScreen *screen = QGuiApplication::primaryScreen();

	if (screen)
	{
		// Leave the rows above and below the video the height they have
		// now - a peer sending 1080p to a 1080 high screen should not open
		// a window taller than the desktop.
		QSize available = screen->availableGeometry().size() - QSize(0, height());

		wanted = VideoScaler::fitted(frame, available.expandedTo(kMinVideoSize));
	}

	resize(qMax(width(), wanted.width()),
	       height() + qMax(0, wanted.height() - lbVideo->height()));
}

QWidget *CallWindow::remoteVideoWidget() const
{
	if (!lbVideo->isHidden())
		return lbVideo;
#ifdef HAVE_VAAPI
	if (!videoGpu->widget()->isHidden())
		return videoGpu->widget();
#endif
	return nullptr;
}

QSize CallWindow::previewArea() const
{
	// With no video from the peer there is nothing to draw it over, and an
	// audio call keeps its compact window
	if (!previewEnabled || !callActive || !cameraOn || !remoteVideoWidget())
		return QSize();

	return QSize(width() / 4, height() / 4);
}

void CallWindow::reportPreviewArea()
{
	const QSize area = previewArea();

	if (area == reportedPreviewArea)
		return;

	reportedPreviewArea = area;
	emit preview_area_changed(area);
}

void CallWindow::placePreview()
{
	reportPreviewArea();

	QWidget *video = remoteVideoWidget();
	const QSize area = previewArea();

	if (area.isEmpty() || !video || lastLocalFrame.isNull())
	{
		lbPreview->hide();
		return;
	}

	// Normally a no-op, as for the peer's video: the camera was told the size
	// of this area. Not across a resize, nor for the frames that were on
	// their way when the camera turned round.
	QImage scaled = previewScaler.scale(lastLocalFrame, area);

	if (scaled.isNull())
		return;

	QRect corner = video->geometry();

	// In full screen the buttons come up over the bottom of the video, and the
	// preview moves up out of their way while they are there
	if (fullScreenLayout && !controlBar->isHidden())
		corner.setBottom(qMin(corner.bottom(), controlBar->geometry().top() - 1));

	lbPreview->setPixmap(QPixmap::fromImage(scaled));
	lbPreview->setGeometry(corner.right() + 1 - kPreviewMargin - scaled.width(),
	                       corner.bottom() + 1 - kPreviewMargin - scaled.height(),
	                       scaled.width(), scaled.height());

	if (lbPreview->isHidden())
	{
		lbPreview->show();
		lbPreview->raise();
	}
}

void CallWindow::showLocalFrame(QImage frame)
{
	// Frames that were on their way when the camera was turned off, the call
	// ended or the peer's video went away
	if (frame.isNull() || previewArea().isEmpty())
		return;

	lastLocalFrame = frame;
	placePreview();
}

#ifdef HAVE_VAAPI
void CallWindow::showRemoteHwFrame(AVFramePtr frame)
{
	if (!frame)
		return;

	// The widget has given up on drawing - ask again for frames the label can
	// show, and keep the video area with it.
	if (!videoGpu->isWorking())
	{
		emit video_rendering_failed();
		return;
	}

	// These frames hold a GPU surface rather than pixels, so the label cannot
	// show them - the GL widget takes over the video area instead.
	if (videoGpu->widget()->isHidden())
	{
		openVideoArea(QSize(frame->width, frame->height));
		lbVideo->hide();
		videoGpu->widget()->show();
		// In full screen already, the buttons have a new widget to go over,
		// and so has the preview
		styleControlsOverlay();
		if (fullScreenLayout && !controlBar->isHidden())
			controlBar->raise();
		placePreview();
		lbPreview->raise();

		// The widget scales the surface itself, on the GPU, so the decoder
		// has no reason to produce frames at any particular size - and it
		// is not producing these ones at all.
		emit video_area_changed(QSize());
	}

	videoGpu->setFrame(frame);
}

void CallWindow::gpu_rendering_failed(QString message)
{
	// Nothing will ever appear in the GL widget now, so hand the video area
	// back to the label and ask for frames it can actually show. Without this
	// the rest of the call would be spent looking at an empty black rectangle.
	qWarning() << message;

	videoGpu->widget()->hide();
	lbVideo->show();
	styleControlsOverlay();
	if (fullScreenLayout && !controlBar->isHidden())
		controlBar->raise();
	placePreview();
	lbPreview->raise();

	// Frames are about to start arriving in system memory, so the decoder
	// needs the size to produce them at. Sent explicitly rather than left to
	// the label's resize, which does not fire if showing it did not change its
	// geometry.
	reportVideoArea();

	emit video_rendering_failed();
}
#endif

void CallWindow::update_call_timer()
{
	int hours, minutes, seconds;
	QString text;

	callElapsedSeconds++;

	hours = callElapsedSeconds / 3600;
	minutes = (callElapsedSeconds % 3600) / 60;
	seconds = callElapsedSeconds % 60;

	if (hours > 0)
		text = QString("%1:%2:%3").
		    arg(hours, 2, 10, QChar('0')).
		    arg(minutes, 2, 10, QChar('0')).
		    arg(seconds, 2, 10, QChar('0'));
	else
		text = QString("%1:%2").
		    arg(minutes, 2, 10, QChar('0')).
		    arg(seconds, 2, 10, QChar('0'));

	lbTimer->setText(text);
}

void CallWindow::call()
{
	emit start_call_pressed();
}

void CallWindow::hang()
{
	emit hang_call_pressed();
}

void CallWindow::accept()
{
	emit accept_call_pressed();
}

bool CallWindow::eventFilter(QObject *watched, QEvent *event)
{
	if (watched == lbVideo && event->type() == QEvent::Resize)
	{
		reportVideoArea();
		updateRemoteFrame();
	}

	// The preview follows the video around: the layout moves and resizes it
	// without the window changing size, see above
	if ((event->type() == QEvent::Resize || event->type() == QEvent::Move) &&
	    watched->isWidgetType() && static_cast<QWidget *>(watched) == remoteVideoWidget())
		placePreview();

	if (fullScreenLayout && watched->isWidgetType())
	{
		QWidget *widget = static_cast<QWidget *>(watched);
		const QEvent::Type type = event->type();
		const bool pointer = type == QEvent::MouseMove || type == QEvent::MouseButtonPress;

		// A tap comes as a press too, Qt making mouse events of touches that
		// nothing takes as touches
		if (widget == controlBar || controlBar->isAncestorOf(widget))
		{
			// On the buttons: keep them up
			if (pointer || type == QEvent::HoverMove || type == QEvent::HoverEnter)
				showControls();
		}
		else if (pointer &&
		         nearControls(widget->mapTo(this, static_cast<QMouseEvent *>(event)->pos())))
		{
			showControls();
		}
	}

	return PeerWindow::eventFilter(watched, event);
}
