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
#ifndef ADDCONTACTBAR_H
#define ADDCONTACTBAR_H

#include <QWidget>
#include <QByteArray>

class QLabel;

// Asks whether to add a peer that is not in the contact list - one that got in
// touch first and so was stored as a temporary contact, see
// SkyNet::verify_peer_cert() - to it, or to the blacklist.
//
// Remembers no answer except "No". Whether it is shown is read from the
// peer's contact type whenever the contacts change, so that answering it in
// one window, or adding the peer from the contact list, takes it away from
// every window it is in.
class AddContactBar : public QWidget
{
	Q_OBJECT
public:
	AddContactBar(QByteArray peer_id, QWidget *parent);

signals:
	void contacts_update();

public slots:
	void refresh();

private slots:
	void yes();
	void no();
	void blacklist();

private:
	QByteArray peer_id_;
	bool dismissed;
	QLabel *lbQuestion;
};

#endif // ADDCONTACTBAR_H
