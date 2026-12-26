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
#ifndef PEERWINDOW_H
#define PEERWINDOW_H

#include <QWidget>
#include <QByteArray>
#include <QString>

class QLabel;
class QCloseEvent;
class AddContactBar;

// What every window about one peer has in common: the window title naming the
// peer, kept up to date when the contacts change, and the pieces of the UI
// that say who the peer is and how we are connected to them.
//
// Those pieces are created on first use and placed by the subclass in its own
// layout, so that each window has only the ones it wants and puts them where
// they fit it.
class PeerWindow : public QWidget
{
	Q_OBJECT
public:
	QByteArray getPeerId() const
	{
		return peer_id_;
	};

	// "name (ABCDEFGH...)", or the whole ID of a peer with no name. The name
	// comes from the peer's certificate and can be anything, so the ID goes
	// with it.
	static QString displayName(QString name, QByteArray id);

signals:
	void peerwindow_closed(PeerWindow *sender_window);

public slots:
	void refresh_peer();
	void request_attention();

protected:
	// title_format has a %1 for the peer's name and ID, and a %2 for
	// title_arg if one is given
	PeerWindow(QByteArray peer_id, QString title_format, QString title_arg = QString(),
	           QWidget *parent = 0);

	// The contact name, or the whole ID of a peer with no name
	QString peerName() const;
	QString peerDisplayName() const;

	QLabel *peerNameLabel();
	QLabel *connectionStatusLabel();
	AddContactBar *addContactBar();

	void closeEvent(QCloseEvent *e) override;

	QByteArray peer_id_;

private slots:
	void connection_status_updated(QByteArray peer_id, QString status);

private:
	QString title_format_;
	QString title_arg_;
	QString contact_name_;
	QLabel *lbPeerName;
	QLabel *lbConnStatus;
	AddContactBar *addctbar;
};

#endif // PEERWINDOW_H
