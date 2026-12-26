/*
	(c) Copyright  2026 Anton Sviridenko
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
#include "peerwindow.h"
#include "addcontactbar.h"
#include "globals.h"
#include "contacts.h"
#include "accounts.h"
#include "skynet.h"
#include "msguirouter.h"
#include <QLabel>
#include <QCloseEvent>

PeerWindow::PeerWindow(QByteArray peer_id, QString title_format, QString title_arg, QWidget *parent) :
	QWidget(parent), peer_id_(peer_id), title_format_(title_format), title_arg_(title_arg),
	lbPeerName(0), lbConnStatus(0), addctbar(0)
{
	setWindowIcon(picapica_ico_sit);

	QWidget::setAttribute(Qt::WA_DeleteOnClose);
	QWidget::setAttribute(Qt::WA_QuitOnClose, false);

	connect(skynet, SIGNAL(ContactsUpdated()), this, SLOT(refresh_peer()));
	connect(skynet, SIGNAL(ConnectionStatusUpdated(QByteArray,QString)),
	        this, SLOT(connection_status_updated(QByteArray,QString)));

	refresh_peer();
}

QString PeerWindow::displayName(QString name, QByteArray id)
{
	if (name.isEmpty())
		return id.toBase64();

	return QString("%1 (%2...)").arg(name, QString(id.toBase64().left(8)));
}

void PeerWindow::refresh_peer()
{
	Contacts ct(config_dbname, Accounts::GetCurrentAccount().id);
	QString id = peer_id_.toBase64();
	QString peer;

	contact_name_ = ct.GetContactName(peer_id_);
	peer = contact_name_.isEmpty() ? id : contact_name_ + " - " + id;

	// Both in one arg(), so that a % in the peer's name or in title_arg is
	// not taken for a placeholder
	if (title_arg_.isNull())
		setWindowTitle(title_format_.arg(peer));
	else
		setWindowTitle(title_format_.arg(peer, title_arg_));

	if (lbPeerName)
		lbPeerName->setText(peerDisplayName());
}

void PeerWindow::request_attention()
{
	showNormal();
	activateWindow();
	raise();
}

QString PeerWindow::peerName() const
{
	if (contact_name_.isEmpty())
		return peer_id_.toBase64();

	return contact_name_;
}

QString PeerWindow::peerDisplayName() const
{
	return displayName(contact_name_, peer_id_);
}

QLabel *PeerWindow::peerNameLabel()
{
	if (!lbPeerName)
	{
		lbPeerName = new QLabel(peerDisplayName(), this);
		lbPeerName->setTextFormat(Qt::PlainText);
	}

	return lbPeerName;
}

QLabel *PeerWindow::connectionStatusLabel()
{
	if (!lbConnStatus)
	{
		lbConnStatus = new QLabel(msguirouter->connection_status(peer_id_), this);

		QFont f = lbConnStatus->font();
		f.setBold(true);
		f.setStyleHint(QFont::Monospace);
		lbConnStatus->setFont(f);
	}

	return lbConnStatus;
}

AddContactBar *PeerWindow::addContactBar()
{
	if (!addctbar)
		addctbar = new AddContactBar(peer_id_, this);

	return addctbar;
}

void PeerWindow::connection_status_updated(QByteArray peer_id, QString status)
{
	if (peer_id == peer_id_ && lbConnStatus)
		lbConnStatus->setText(status);
}

void PeerWindow::closeEvent(QCloseEvent *e)
{
	emit peerwindow_closed(this);

	e->accept();
}
