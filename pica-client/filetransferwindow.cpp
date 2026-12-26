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
#include "filetransferwindow.h"
#include "addcontactbar.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QCloseEvent>
#include <stdlib.h>

FileTransferWindow::FileTransferWindow(QByteArray peer_id, QString filename, quint64 size,
                                       TransferDirection drct, QWidget *parent) :
	PeerWindow(peer_id,
	           drct == RECEIVING ? tr("Receiving file %2 from %1") : tr("Sending file %2 to %1"),
	           filename, parent),
	dir_(drct),
	filename_(filename),
	filesize_(size),
	status_(WAITINGFORACCEPT),
	paused_by_me_(false),
	paused_by_peer_(false)
{
	QVBoxLayout *layout = new QVBoxLayout(this);
	QHBoxLayout *peerlayout = new QHBoxLayout();
	QHBoxLayout *btlayout = new QHBoxLayout();

	lbFilename = new QLabel(this);
	// The file name comes from the peer, so keep it literal rather than
	// letting Qt render it as rich text.
	lbFilename->setTextFormat(Qt::PlainText);
	lbProgressStatus = new QLabel(this);
	lbTransferSpeed = new QLabel(this);
	lbRemainingTime = new QLabel(this);
	lbTransferStatus = new QLabel(this);

	pgbar = new QProgressBar(this);
	leftbutton = new QPushButton(this);
	rightbutton = new QPushButton(this);

	peerlayout->addWidget(new QLabel(drct == RECEIVING ? tr("Sender:") : tr("Receiver:"), this));
	peerlayout->addWidget(peerNameLabel(), 1);

	layout->addWidget(lbFilename);
	layout->addLayout(peerlayout);
	layout->addWidget(addContactBar());
	layout->addWidget(lbProgressStatus);
	layout->addWidget(lbTransferSpeed);
	layout->addWidget(lbRemainingTime);
	layout->addWidget(pgbar);
	layout->addWidget(lbTransferStatus);
	layout->addLayout(btlayout);

	btlayout->addWidget(leftbutton);
	btlayout->addWidget(rightbutton);

	lbFilename->setText(filename_);

	pgbar->setMinimum(0);
	pgbar->setMaximum(100);

	progress_ = 0;
	prevprogress_ = 0;

	timer = new QTimer(this);
	connect(timer, SIGNAL(timeout()), this, SLOT(timeout()));
	timer->start(1000);

	setTransferStatus(WAITINGFORACCEPT);
	update(0);

	connect(leftbutton, SIGNAL(clicked()), this, SLOT(leftbuttonclick()));
	connect(rightbutton, SIGNAL(clicked()), this, SLOT(rightbuttonclick()));
}

void FileTransferWindow::update(quint64 progress)
{
	progress_ = progress;
	// A peer can offer an empty file, even though this client never sends one
	percents = filesize_ ? (double)progress / filesize_ * 100.0 : 0.0;

	lbProgressStatus->setText(bytestoHumanBase2(progress) + " / "
	                          + bytestoHumanBase2(filesize_) + QString(" %1 %").arg((int)percents));

	pgbar->setValue(percents);

	if (filesize_ > 0 && progress == filesize_)
	{
		setTransferStatus(FINISHED);
	}
}

bool FileTransferWindow::isTerminal(TransferStatus st)
{
	switch(st)
	{
	case DENIED:
	case CANCELLED:
	case FINISHED:
	case PEERDISCONNECTED:
	case IOERROR:
		return true;

	default:
		return false;
	}
}

// A file the peer offers that has been neither accepted nor denied yet
bool FileTransferWindow::isOffer() const
{
	return dir_ == RECEIVING && status_ == WAITINGFORACCEPT;
}

FileTransferWindow::TransferStatus FileTransferWindow::runningStatus() const
{
	return dir_ == SENDING ? SENDINGFILE : RECEIVINGFILE;
}

void FileTransferWindow::setTransferStatus(TransferStatus st)
{
	// Whatever arrives after the end - progress or a late notice from the
	// peer - does not bring the transfer back
	if (isTerminal(status_) && st != status_)
		return;

	status_ = st;

	switch(st)
	{
	case WAITINGFORACCEPT:
		if (dir_ == SENDING)
			lbTransferStatus->setText(tr("Waiting for peer to accept the file"));
		else
			lbTransferStatus->setText(tr("Waiting for acceptance"));
		break;

	case DENIED:
		if (dir_ == SENDING)
			lbTransferStatus->setText(tr("Denied by peer"));
		else
			lbTransferStatus->setText(tr("Denied"));
		break;

	case SENDINGFILE:
		lbTransferStatus->setText(tr("Sending file"));
		break;

	case RECEIVINGFILE:
		lbTransferStatus->setText(tr("Receiving file"));
		break;

	case PAUSED:
		if (paused_by_me_)
			lbTransferStatus->setText(tr("Paused"));
		else
			lbTransferStatus->setText(tr("Paused by peer"));
		break;

	case CANCELLED:
		lbTransferStatus->setText(tr("Cancelled"));
		break;

	case FINISHED:
		lbTransferStatus->setText(tr("Finished"));
		break;

	case PEERDISCONNECTED:
		lbTransferStatus->setText(tr("Peer disconnected"));
		break;

	case IOERROR:
		lbTransferStatus->setText(tr("I/O error"));
		break;
	}

	if (isTerminal(st))
	{
		timer->stop();
		lbTransferSpeed->clear();
		lbRemainingTime->clear();
	}

	updateButtons();
}

void FileTransferWindow::updateButtons()
{
	bool terminal = isTerminal(status_);

	if (isOffer())
	{
		leftbutton->setText(tr("Accept"));
		rightbutton->setText(tr("Deny"));
		leftbutton->setEnabled(true);
	}
	else
	{
		leftbutton->setText(paused_by_me_ ? tr("Resume") : tr("Pause"));
		rightbutton->setText(tr("Cancel"));
		// Nothing to pause before the peer has accepted the file, and no
		// pausing while the peer has the transfer paused
		leftbutton->setEnabled(!terminal && status_ != WAITINGFORACCEPT
		                       && (paused_by_me_ || !paused_by_peer_));
	}

	if (terminal)
		leftbutton->setEnabled(false);

	rightbutton->setEnabled(!terminal);
}

void FileTransferWindow::pausedByPeer()
{
	paused_by_peer_ = true;
	setTransferStatus(PAUSED);
}

void FileTransferWindow::resumedByPeer()
{
	paused_by_peer_ = false;
	setTransferStatus(paused_by_me_ ? PAUSED : runningStatus());
}

void FileTransferWindow::cancelledByPeer()
{
	setTransferStatus(CANCELLED);
}

void FileTransferWindow::ioError()
{
	setTransferStatus(IOERROR);
}

void FileTransferWindow::peerDisconnected()
{
	setTransferStatus(PEERDISCONNECTED);
}

void FileTransferWindow::deny()
{
	emit deniedFile(peer_id_);
	setTransferStatus(DENIED);
}

// Asks first. Returns whether the transfer was cancelled.
bool FileTransferWindow::cancel()
{
	if (QMessageBox::No == QMessageBox::question(this, tr("Cancel File Transfer"),
	        tr("Are you sure you want to cancel the file transfer?"),
	        QMessageBox::Yes | QMessageBox::No, QMessageBox::No))
		return false;

	// The question runs its own event loop, during which the transfer may
	// have ended anyway
	if (isTerminal(status_))
		return true;

	emit cancelledFile(peer_id_, this);
	setTransferStatus(CANCELLED);

	return true;
}

void FileTransferWindow::leftbuttonclick()
{
	if (isTerminal(status_))
		return;

	if (isOffer())
	{
		// Stays an offer until FileTransferController has a file to save
		// it to and sets RECEIVINGFILE - choosing none leaves it to be
		// accepted or denied again
		emit acceptedFile(peer_id_);
		return;
	}

	if (paused_by_me_)
	{
		paused_by_me_ = false;
		emit resumedFile(peer_id_, this);
		setTransferStatus(paused_by_peer_ ? PAUSED : runningStatus());
	}
	else
	{
		paused_by_me_ = true;
		emit pausedFile(peer_id_, this);
		setTransferStatus(PAUSED);
	}
}

void FileTransferWindow::rightbuttonclick()
{
	if (isTerminal(status_))
		return;

	if (isOffer())
		deny();
	else
		cancel();
}

// A window closed in the middle of things would leave the peer waiting for an
// answer to its offer, or a transfer going on with nothing left to control it,
// so closing it says no to the offer and cancels a transfer.
void FileTransferWindow::closeEvent(QCloseEvent *e)
{
	if (isOffer())
	{
		deny();
	}
	else if (!isTerminal(status_) && !cancel())
	{
		e->ignore();
		return;
	}

	PeerWindow::closeEvent(e);
}

QString FileTransferWindow::bytestoHumanBase2(quint64 bytes)
{
	const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
	int i = 0;
	double size = bytes;

	while (size > 1024)
	{
		size /= 1024;
		i++;
	}

	return QString("%1 %2").arg(size, 6, 'f', i ? 2 : 0).arg(units[i]);
}

QString FileTransferWindow::bytestoHumanBase10(quint64 bytes)
{
	const char* units[] = {"B", "kB", "MB", "GB", "TB", "PB"};
	int i = 0;
	double size = bytes;

	while (size > 1000)
	{
		size /= 1000;
		i++;
	}

	return QString("%1 %2").arg(size, 6, 'f', i ? 2 : 0).arg(units[i]);
}

QString FileTransferWindow::timeLeft(quint64 seconds)
{
	if (seconds < 60)
	{
		return QString(tr("%1 seconds")).arg(seconds);
	}

	int minutes = seconds / 60;
	int hours = minutes / 60;
	double days = (double)hours / 24.0;

	if (days > 1.0 )
		return QString(tr("%1 days")).arg(days, 6, 'f', 1);

	if (hours > 0)
		return QString("%1h:%2m").arg(hours).arg(minutes % 60);

	return QString("%1:%2").arg(minutes).arg((double)(seconds % 60), 2, 'f', 0, '0');
}

void FileTransferWindow::timeout()
{
	if (progress_ >= filesize_)
		return;

	quint64 bps = progress_ - prevprogress_;
	prevprogress_ = progress_;

	if (bps != 0)
	{
		quint64 secondsleft = (filesize_ - progress_) / bps;

		lbRemainingTime->setText(timeLeft(secondsleft));
	}
	else
		lbRemainingTime->setText(QString());

	lbTransferSpeed->setText(bytestoHumanBase10(bps) + tr("/s"));
}
