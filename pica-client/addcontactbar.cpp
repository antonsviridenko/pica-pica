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
#include "addcontactbar.h"
#include "globals.h"
#include "contacts.h"
#include "accounts.h"
#include "skynet.h"
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>

AddContactBar::AddContactBar(QByteArray peer_id, QWidget *parent) :
	QWidget(parent), peer_id_(peer_id), dismissed(false)
{
	QVBoxLayout *layout = new QVBoxLayout(this);
	QHBoxLayout *hl = new QHBoxLayout();

	lbQuestion = new QLabel(this);
	// The name comes from the peer's certificate; keep it literal so it
	// cannot be interpreted as rich text.
	lbQuestion->setTextFormat(Qt::PlainText);
	lbQuestion->setWordWrap(true);

	QPushButton *btYes = new QPushButton(tr("Yes"), this);
	QPushButton *btNo = new QPushButton(tr("No"), this);
	QPushButton *btBlacklist = new QPushButton(tr("Add to blacklist"), this);

	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(lbQuestion);
	hl->addWidget(btYes);
	hl->addWidget(btNo);
	hl->addWidget(btBlacklist);
	layout->addLayout(hl);

	connect(btYes, SIGNAL(clicked()), this, SLOT(yes()));
	connect(btNo, SIGNAL(clicked()), this, SLOT(no()));
	connect(btBlacklist, SIGNAL(clicked()), this, SLOT(blacklist()));

	// The answer given here reaches the bars in other windows, and theirs
	// this one, the same way as every other change to the contacts
	connect(this, SIGNAL(contacts_update()), skynet, SIGNAL(ContactsUpdated()));
	connect(skynet, SIGNAL(ContactsUpdated()), this, SLOT(refresh()));

	refresh();
}

void AddContactBar::refresh()
{
	Contacts ct(config_dbname, Accounts::GetCurrentAccount().id);
	Contacts::ContactType type;
	QString name;

	if (dismissed || !ct.GetContactType(peer_id_, type) || type != Contacts::temporary)
	{
		hide();
		return;
	}

	// Anyone can put any name in a certificate, so the ID goes with it
	name = ct.GetContactName(peer_id_);

	if (name.isEmpty())
		name = peer_id_.toBase64();
	else
		name = QString("%1 (%2...)").arg(name, QString(peer_id_.toBase64().left(8)));

	lbQuestion->setText(tr("Do you want to add \"%1\" to your contact list?").arg(name));
	show();
}

void AddContactBar::yes()
{
	Contacts ct(config_dbname, Accounts::GetCurrentAccount().id);

	ct.Add(peer_id_, Contacts::regular);
	refresh();

	emit contacts_update();
}

void AddContactBar::no()
{
	dismissed = true;
	hide();
}

void AddContactBar::blacklist()
{
	Contacts ct(config_dbname, Accounts::GetCurrentAccount().id);

	ct.Add(peer_id_, Contacts::blacklisted);
	refresh();

	emit contacts_update();
}
