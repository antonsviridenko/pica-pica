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
#ifndef FILETRANSFERWINDOW_H
#define FILETRANSFERWINDOW_H

#include "peerwindow.h"
#include <QProgressBar>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QByteArray>

class QCloseEvent;

class FileTransferWindow : public PeerWindow
{
	Q_OBJECT
public:
	enum TransferDirection
	{
		SENDING,
		RECEIVING
	};

	enum TransferStatus
	{
		WAITINGFORACCEPT,
		DENIED,
		SENDINGFILE,
		RECEIVINGFILE,
		PAUSED,
		CANCELLED,
		PEERDISCONNECTED,
		IOERROR,
		FINISHED
	};

	explicit FileTransferWindow(QByteArray peer_id, QString filename, quint64 size,
	                            TransferDirection drct, QWidget *parent = 0);

	TransferDirection getTransferDirection()
	{
		return dir_;
	};


private:
	QLabel *lbFilename;
	QLabel *lbProgressStatus;
	QLabel *lbTransferSpeed;
	QLabel *lbRemainingTime;
	QLabel *lbTransferStatus;
	QProgressBar *pgbar;
	QPushButton *leftbutton;
	QPushButton *rightbutton;

	TransferDirection dir_;
	QString filename_;
	quint64 filesize_;

	// What the buttons do follows from these, never from what they say
	TransferStatus status_;
	// Each side lifts only its own pause, and the transfer goes on once
	// neither has one
	bool paused_by_me_;
	bool paused_by_peer_;

	double percents;
	quint64 progress_;
	quint64 prevprogress_;

	static QString bytestoHumanBase2(quint64 bytes);
	static QString bytestoHumanBase10(quint64 bytes);
	static QString timeLeft(quint64 seconds);
	static bool isTerminal(TransferStatus st);

	bool isOffer() const;
	TransferStatus runningStatus() const;
	void updateButtons();
	void deny();
	bool cancel();

	void closeEvent(QCloseEvent *e) override;

	QTimer *timer;
signals:
	void pausedFile(QByteArray peer_id, FileTransferWindow *sender);
	void resumedFile(QByteArray peer_id, FileTransferWindow *sender);
	void cancelledFile(QByteArray peer_id, FileTransferWindow *sender);
	void acceptedFile(QByteArray peer_id);
	void deniedFile(QByteArray peer_id);

public slots:
	void update(quint64 progress);
	void setTransferStatus(enum TransferStatus st);
	void pausedByPeer();
	void resumedByPeer();
	void cancelledByPeer();
	void ioError();
	void peerDisconnected();

private slots:
	void timeout();
	void leftbuttonclick();
	void rightbuttonclick();

};

#endif // FILETRANSFERWINDOW_H
