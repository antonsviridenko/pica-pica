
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
#ifndef CALLWINDOW_H
#define CALLWINDOW_H

#include "peerwindow.h"
#include <QPushButton>
#include <QLabel>
#include <QTimer>
#include <QImage>
#include <QSize>
#include <QPoint>
#include <QMargins>
#include "videoscaler.h"
#ifdef HAVE_VAAPI
#include "vaapi.h"
#endif

class QEvent;
class QKeyEvent;
class QResizeEvent;

class CallWindow : public PeerWindow
{
	Q_OBJECT
public:
	// mic_muted and camera_on are what the microphone and camera buttons
	// start out showing - the call settings' choice, which the caller then
	// applies to the devices itself. show_preview is the settings' choice of
	// whether to show our own video, see lbPreview.
	CallWindow(QByteArray peer_id, bool incoming, bool mic_muted, bool camera_on, bool show_preview);
signals:
	void start_call_pressed();
	void accept_call_pressed();
	void hang_call_pressed();

	// The microphone and camera buttons, with the state they were switched
	// to. Both can be pressed before the call is answered.
	void microphone_mute_pressed(bool muted);
	void camera_pressed(bool enabled);

	// The area the remote video has to be drawn in, whenever it changes. The
	// decoder produces frames at this size directly rather than the window
	// resizing them after the fact - see VideoScaler for why that is worth
	// routing across threads for.
	void video_area_changed(QSize area);

	// The same for the preview of our own video, for the camera to produce
	// frames for it at. An empty size while there is no preview to show, for
	// the camera to produce none.
	void preview_area_changed(QSize area);
#ifdef HAVE_VAAPI
	// Drawing frames straight out of GPU memory did not work on this system.
	// The call controller answers by having them decoded into system memory
	// instead, which the label below can show.
	void video_rendering_failed();
#endif
private:
	bool is_incoming;
	QPushButton *pbAccept;
	QPushButton *pbCall;
	QPushButton *pbHang;
	QPushButton *pbMic;
	QPushButton *pbCamera;
	QPushButton *pbFullScreen;
	bool micMuted;
	bool cameraOn;
	// Everything above the video - who the call is with and how it is going.
	// Hidden as one in full screen, which leaves the rows in it to show and
	// hide themselves as they always do.
	QWidget *infoPanel;
	// The two rows of buttons under the video. In full screen they are taken
	// out of the layout and laid over the bottom of the video instead, shown
	// only for a while after the pointer moves near them - see
	// showControls().
	QWidget *controlBar;
	QTimer *controlsHideTimer;
	// Whether the window is laid out for full screen, which follows the
	// window state rather than the button: the window manager, Escape or
	// Android's Back key can take the window out of full screen as well.
	bool fullScreenLayout;
	QMargins normalMargins;
	QLabel *lbTimer;
	// How the call's media is being carried, and under which ciphersuite.
	// Hidden until that is known.
	QLabel *lbTransport;
	// Displays the remote side's video. Stays hidden until the first frame
	// arrives, so an audio-only call keeps the compact window it had before.
	QLabel *lbVideo;
#ifdef HAVE_VAAPI
	// Used instead of lbVideo when frames arrive still living in GPU memory;
	// only one of the two is ever visible. Which of the two renderers this is
	// depends on the session - see VaapiRenderWidget::create().
	VaapiRenderWidget *videoGpu;
#endif
	// What the camera is sending, small, over the bottom right corner of the
	// peer's video. Not in the layout: placed by placePreview(), and shown
	// only while there is a call, a camera that is on, the peer's video to put
	// it over and a frame to show - and the settings ask for it at all.
	QLabel *lbPreview;
	bool previewEnabled;
	QImage lastLocalFrame;
	VideoScaler previewScaler;
	// What preview_area_changed() last said, so that it is only said again
	// when it changes.
	QSize reportedPreviewArea;
	// Between call_started() and call_ended().
	bool callActive;

	QTimer *callTimer;
	int callElapsedSeconds;

	// The last frame received, kept so that the picture can follow a resize
	// instead of staying as it was until the next frame arrives.
	QImage lastRemoteFrame;

	// Resizes a frame that does not already match the video area. Normally
	// does nothing: the decoder is told what size to produce, and only the
	// frames in flight across a resize arrive at another size.
	VideoScaler videoScaler;

	// Whether the video area has been given room yet, see showRemoteFrame().
	bool videoAreaOpened;

	// Draws lastRemoteFrame at the size the video area is now.
	void updateRemoteFrame();

	// Tells the decoder what size to produce frames at, if that has changed.
	void reportVideoArea();

	// Enlarges the window to fit the first frame's own resolution, once. An
	// audio call keeps the compact window it had before, so when video does
	// turn up there is no room for it; without this it would appear in
	// whatever few pixels the layout could spare.
	void openVideoArea(QSize frame);

	// The video widget the peer's frames are drawn in, or null while neither
	// is showing.
	QWidget *remoteVideoWidget() const;

	// The area the preview is fitted into - a quarter of the window's width
	// and a quarter of its height - or an empty size while there is to be no
	// preview. Told to the camera by reportPreviewArea().
	QSize previewArea() const;
	void reportPreviewArea();

	// Puts lbPreview where it goes, at the size of the picture in it, or hides
	// it if there is nothing to show.
	void placePreview();

	// Watches lbVideo for its own resizes, which is where the video area's
	// size is really decided. Doing this from the window's resizeEvent()
	// instead would read the label's geometry before the layout has had a
	// chance to update it, and would miss the resizes the layout causes by
	// itself - lbTransport appearing shortens the video area without the
	// window changing size at all.
	//
	// In full screen it also watches the video and the buttons for the
	// pointer, to bring the buttons up.
	bool eventFilter(QObject *watched, QEvent *event) override;

	void changeEvent(QEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;
	void keyPressEvent(QKeyEvent *event) override;

	void updateMicButton();
	void updateCameraButton();
	void updateFullScreenButton();

	// Rearranges the window for full screen or back, see fullScreenLayout.
	void setFullScreenLayout(bool on);
	void leaveFullScreen();

	// The buttons over the video in full screen: where they go, how they are
	// drawn - see there - and bringing them up for a while.
	void placeControls();
	void styleControlsOverlay();
	void showControls();

	// Whether a point, in the window's coordinates, is close enough to the
	// buttons in full screen for the pointer there to bring them up.
	bool nearControls(QPoint pos) const;

public slots:
	void call_started();
	void call_ended();
	// No camera to turn on or off - the call carries no video from here.
	void setCameraAvailable(bool available);
	// direct_udp tells whether the media is being carried over a direct
	// mediac2c connection or over the c2c connection the call was set up on.
	void setMediaTransport(bool direct_udp, QString ciphersuitename);
	void showRemoteFrame(QImage frame);
#ifdef HAVE_VAAPI
	void showRemoteHwFrame(AVFramePtr frame);
#endif
	// One frame of what the camera is sending, for the preview.
	void showLocalFrame(QImage frame);
private slots:
	void call();
	void accept();
	void hang();
	void toggle_microphone();
	void toggle_camera();
	void toggle_fullscreen();
	void hide_controls();
	void update_call_timer();
#ifdef HAVE_VAAPI
	void gpu_rendering_failed(QString message);
#endif
};

#endif

