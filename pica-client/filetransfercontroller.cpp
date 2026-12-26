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
#include "filetransfercontroller.h"
#include "globals.h"
#include "skynet.h"
#include "mainwindow.h"
#include "msguirouter.h"
#include <QFileDialog>
#include <QFileInfo>

FileTransferController::FileTransferController(QObject *parent) :
	QObject(parent)
{
	connect(skynet, SIGNAL(IncomingFileRequestReceived(QByteArray, quint64, QString)),
	        this, SLOT(file_request(QByteArray, quint64, QString)));

	connect(skynet, SIGNAL(FileProgress(QByteArray, quint64, quint64)),
	        this, SLOT(file_progress(QByteArray, quint64, quint64)));

	connect(skynet, SIGNAL(OutgoingFileRequestAccepted(QByteArray)), this, SLOT(file_accepted_by_peer(QByteArray)));

	connect(skynet, SIGNAL(OutgoingFileRequestDenied(QByteArray)), this, SLOT(file_denied_by_peer(QByteArray)));

	connect(skynet, SIGNAL(c2cClosed(QByteArray)), this, SLOT(file_peer_disconnected(QByteArray)));

	// Connected once here rather than per transfer: connecting again for
	// every transfer ran the slots once more each time, and a second run of
	// a slot that removes the window found nothing in the map.
	connect(skynet, SIGNAL(OutgoingFilePaused(QByteArray)), this, SLOT(file_paused_outgoing(QByteArray)));
	connect(skynet, SIGNAL(OutgoingFileResumed(QByteArray)), this, SLOT(file_resumed_outgoing(QByteArray)));
	connect(skynet, SIGNAL(OutgoingFileCancelled(QByteArray)), this, SLOT(file_cancelled_outgoing(QByteArray)));
	connect(skynet, SIGNAL(OutgoingFileIoError(QByteArray)), this, SLOT(file_ioerror_outgoing(QByteArray)));
	connect(skynet, SIGNAL(OutgoingFileFinished(QByteArray)), this, SLOT(file_finished_outgoing(QByteArray)));

	connect(skynet, SIGNAL(IncomingFilePaused(QByteArray)), this, SLOT(file_paused_incoming(QByteArray)));
	connect(skynet, SIGNAL(IncomingFileResumed(QByteArray)), this, SLOT(file_resumed_incoming(QByteArray)));
	connect(skynet, SIGNAL(IncomingFileCancelled(QByteArray)), this, SLOT(file_cancelled_incoming(QByteArray)));
	connect(skynet, SIGNAL(IncomingFileIoError(QByteArray)), this, SLOT(file_ioerror_incoming(QByteArray)));
	connect(skynet, SIGNAL(IncomingFileFinished(QByteArray)), this, SLOT(file_finished_incoming(QByteArray)));
}

void FileTransferController::file_peer_disconnected(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd;

	if ((ftd = ftdialogs_in.take(peer_id)))
		ftd->peerDisconnected();

	if ((ftd = ftdialogs_out.take(peer_id)))
		ftd->peerDisconnected();
}

void FileTransferController::file_finished_incoming(QByteArray peer_id)
{
	ftdialogs_in.remove(peer_id);
}

void FileTransferController::file_finished_outgoing(QByteArray peer_id)
{
	if (ftdialogs_out.remove(peer_id))
		qDebug() << "outgoing file transfer finished, removing window pointer\n";
}

void FileTransferController::file_progress(QByteArray peer_id, quint64 bytes_sent, quint64 bytes_received)
{
	QPointer<FileTransferWindow> ftd;

	if (bytes_received > 0)
	{
		if ((ftd = ftdialogs_in.value(peer_id)))
			ftd->update(bytes_received);
	}
	else if (bytes_sent > 0)
	{
		if ((ftd = ftdialogs_out.value(peer_id)))
			ftd->update(bytes_sent);
	}
}

void FileTransferController::file_request(QByteArray peer_id, quint64 file_size, QString filename)
{
	FileTransferWindow *ftd = new FileTransferWindow(peer_id, filename, file_size, FileTransferWindow::RECEIVING);

	ftdialogs_in[peer_id] = ftd;
	fnames[peer_id] = filename;

	connect(ftd, SIGNAL(acceptedFile(QByteArray)), this, SLOT(file_accepted_by_me(QByteArray)));
	connect(ftd, SIGNAL(deniedFile(QByteArray)), this, SLOT(file_denied_by_me(QByteArray)));

	ftd->show();
}

void FileTransferController::file_accepted_by_peer(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_out.value(peer_id);

	if (ftd)
		ftd->setTransferStatus(FileTransferWindow::SENDINGFILE);
}

void FileTransferController::file_denied_by_peer(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_out.take(peer_id);

	if (ftd)
		ftd->setTransferStatus(FileTransferWindow::DENIED);
}

void FileTransferController::file_paused_incoming(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_in.value(peer_id);

	if (ftd)
		ftd->pausedByPeer();
}

void FileTransferController::file_resumed_incoming(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_in.value(peer_id);

	if (ftd)
		ftd->resumedByPeer();
}

void FileTransferController::file_cancelled_incoming(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_in.take(peer_id);

	if (ftd)
		ftd->cancelledByPeer();
}

void FileTransferController::file_ioerror_incoming(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_in.take(peer_id);

	if (ftd)
		ftd->ioError();
}

void FileTransferController::file_paused_outgoing(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_out.value(peer_id);

	if (ftd)
		ftd->pausedByPeer();
}

void FileTransferController::file_resumed_outgoing(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_out.value(peer_id);

	if (ftd)
		ftd->resumedByPeer();
}

void FileTransferController::file_cancelled_outgoing(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_out.take(peer_id);

	if (ftd)
		ftd->cancelledByPeer();
}

void FileTransferController::file_ioerror_outgoing(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_out.take(peer_id);

	if (ftd)
		ftd->ioError();
}

void FileTransferController::file_accepted_by_me(QByteArray peer_id)
{
	QPointer<FileTransferWindow> ftd = ftdialogs_in.value(peer_id);

	if (!ftd)
		return;

	QString filePathToSave = QFileDialog::getSaveFileName(ftd, tr("Save received file to"),
	                         fnames[peer_id], tr("Any file (* *.*)"));

	// No file chosen. Accepting with no file to write to would fail and deny
	// the file; the window still has the offer to accept or deny instead.
	if (filePathToSave.isEmpty())
		return;

	skynet->AcceptFile(peer_id, filePathToSave);

	// The save dialog runs its own event loop, during which the peer may
	// have gone away and taken the transfer window with it.
	if (!ftd)
		return;

	connect(ftd, SIGNAL(cancelledFile(QByteArray, FileTransferWindow*)), this, SLOT(file_cancelled_by_me(QByteArray, FileTransferWindow*)));
	connect(ftd, SIGNAL(pausedFile(QByteArray, FileTransferWindow*)), this, SLOT(file_paused_by_me(QByteArray, FileTransferWindow*)));
	connect(ftd, SIGNAL(resumedFile(QByteArray, FileTransferWindow*)), this, SLOT(file_resumed_by_me(QByteArray, FileTransferWindow*)));

	ftd->setTransferStatus(FileTransferWindow::RECEIVINGFILE);
}

void FileTransferController::file_denied_by_me(QByteArray peer_id)
{
	skynet->DenyFile(peer_id);

	ftdialogs_in.remove(peer_id);
}

void FileTransferController::file_cancelled_by_me(QByteArray peer_id, FileTransferWindow *from)
{
	bool sending = true;

	if (from->getTransferDirection() == FileTransferWindow::RECEIVING)
	{
		ftdialogs_in.remove(peer_id);

		sending = false;
	}
	else
	{
		ftdialogs_out.remove(peer_id);
	}

	skynet->CancelFile(peer_id, sending);
}

void FileTransferController::file_paused_by_me(QByteArray peer_id, FileTransferWindow *from)
{
	bool sending = true;

	if (from->getTransferDirection() == FileTransferWindow::RECEIVING)
		sending = false;

	skynet->PauseFile(peer_id, sending);
}

void FileTransferController::file_resumed_by_me(QByteArray peer_id, FileTransferWindow *from)
{
	bool sending = true;

	if (from->getTransferDirection() == FileTransferWindow::RECEIVING)
		sending = false;

	skynet->ResumeFile(peer_id, sending);
}

void FileTransferController::send_file(QByteArray peer_id)
{

	if (ftdialogs_out.value(peer_id))
	{
		msguirouter->notification(tr("There is already a file transfer in progress. Wait until it is finished."), true);
		return;
	}

	QString filepath = QFileDialog::getOpenFileName(0, tr("Select file to send"), QString(), tr("Any file (* *.*)"));

	if (filepath.isNull())
		return;

	QFileInfo fi(filepath);

	if (!fi.exists())
	{
		msguirouter->notification(tr("File \"%1\" does not exist.").arg(filepath), true);
		return;
	}

	if (fi.size() == 0)
	{
		msguirouter->notification(tr("Cannot send empty file."), true);
		return;
	}

	skynet->SendFile(peer_id, filepath);

	FileTransferWindow *ftd = new FileTransferWindow(peer_id, fi.fileName(), fi.size(), FileTransferWindow::SENDING);

	ftdialogs_out[peer_id] = ftd;

	connect(ftd, SIGNAL(cancelledFile(QByteArray, FileTransferWindow*)), this, SLOT(file_cancelled_by_me(QByteArray, FileTransferWindow*)));
	connect(ftd, SIGNAL(pausedFile(QByteArray, FileTransferWindow*)), this, SLOT(file_paused_by_me(QByteArray, FileTransferWindow*)));
	connect(ftd, SIGNAL(resumedFile(QByteArray, FileTransferWindow*)), this, SLOT(file_resumed_by_me(QByteArray, FileTransferWindow*)));

	ftd->show();
}
