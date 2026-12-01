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
#ifndef QRSCANDIALOG_H
#define QRSCANDIALOG_H

// "Scan the QR Code": adds a contact by pointing the camera at the QR code
// another Pica Pica client shows in its "Show My Pica Pica ID" dialog - on a
// monitor, or on a phone's screen. Only built with HAVE_QRCODE.

#include <QDialog>
#include <QWidget>
#include <QImage>
#include <QThread>
#include <QByteArray>
#include <QString>

class QComboBox;
class QLabel;
class QPushButton;
class VideoDevice;
class QrCodeReader;

// The camera picture with the guide drawn over it: the area outside a centred
// square dimmed and the square's corners marked, for the user to bring the code
// into. Only a guide - the whole picture is searched for a code, wherever in it
// the code may be.
//
// The picture is shown mirrored, the way a camera facing the user is expected to
// look: moving the code to the left moves it to the left on the screen too.
class QrViewfinder : public QWidget
{
	Q_OBJECT
public:
	explicit QrViewfinder(QWidget *parent = nullptr);

	// The newest camera frame; a null image goes back to showing message().
	void setFrame(const QImage &frame);

	// Shown while there is no picture: the camera starting, or why it did not.
	void setMessage(const QString &message);

protected:
	void paintEvent(QPaintEvent *event) override;

private:
	QImage m_frame;
	QString m_message;
};

class QrScanDialog : public QDialog
{
	Q_OBJECT
public:
	explicit QrScanDialog(QWidget *parent = nullptr);
	~QrScanDialog();

	// The Pica Pica ID that was read, once the dialog has been accepted.
	QByteArray scannedId() const { return m_scannedId; }

private slots:
	void cameraChanged(int index);
	void cameraStarted(QString codec, int width, int height, double frameRate);
	void cameraFrame(QImage frame);
	void cameraError(QString message);
	void cameraBusy();
	void frameRead(QString text);

private:
	void startCamera();
	void stopCamera();

	QComboBox *m_cameras;
	QrViewfinder *m_viewfinder;
	QLabel *m_status;
	QPushButton *m_cancel;

	VideoDevice *m_camera;
	QThread m_cameraThread;
	QrCodeReader *m_reader;
	QThread m_readerThread;

	// Each start of the camera is a session of its own - see MediaCallSession.
	// Reusing one would let a preview that is still on its way out after
	// Close() carry on as soon as the next start reopened the same session.
	int m_sessionNumber;
	QByteArray m_sessionId;
	bool m_cameraRunning;

	// A frame is with m_reader; the ones arriving meanwhile are only shown.
	bool m_readerBusy;

	QByteArray m_scannedId;
};

#endif // QRSCANDIALOG_H
