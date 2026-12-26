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
#ifndef CONTACTLISTWIDGET_H
#define CONTACTLISTWIDGET_H

#include <QListWidget>
#include "contacts.h"
#include <QAction>

#include "chatwindow.h" //debug remove

class ContactListWidget : public QListWidget
{
	Q_OBJECT
public:
	explicit ContactListWidget(QWidget *parent = 0);
	~ContactListWidget();

	QAction *addcontactAct;
#ifdef HAVE_QRCODE
	QAction *scanqrAct;
#endif
	QAction *delcontactAct;
	QAction *startchatAct;
	QAction *startcallAct;
	QAction *viewcertAct;
	QAction *showidAct;
	QAction *copyidAct;
	QAction *sendfileAct;
	QAction *showblacklistAct;
	QAction *movetoblacklistAct;
	QAction *removefromblacklistAct;
protected:
	void contextMenuEvent(QContextMenuEvent *event);

private:
	void setContactsStorage(Contacts *ct, bool show_blacklisted = false);
	// Adds the contact with this Pica Pica ID, telling the user why not if it
	// cannot be done. What both "Add Contact..." and "Scan the QR Code" end in.
	void add_contact_id(const QByteArray &user_id);
	Contacts* storage;
	QList<Contacts::ContactRecord> contact_records;
	// The record behind each list item, by value: pointing into contact_records
	// instead would leave every entry dangling as soon as appending to the list
	// made it reallocate, which a Qt 6 QList does like a vector.
	QMap<QListWidgetItem*, Contacts::ContactRecord> wgitem_to_recs;
	// The record behind the current item, or one with an empty id if there is
	// none - no current item, or the "Blacklisted Contacts" separator.
	Contacts::ContactRecord currentRecord() const;

	//ChatWindow *cw_debug_remove;

signals:
	void contacts_update();

public slots:
	void Reload();

private slots:
	void add_contact();
#ifdef HAVE_QRCODE
	void scan_qr_code();
#endif
	void del_contact();
	void start_chat();
	void start_call();
	void view_cert();
	void show_id();
	void copy_id();
	void send_file();
	void show_blacklist(bool checked);
	void move_to_blacklist();
	void remove_from_blacklist();
	// Enables the actions on one contact - the ones on the main window's
	// toolbar - only while a contact is selected
	void update_contact_actions();

	//void debug_onmsginput(QString msg, ChatWindow *sender_window);//debug remove after debug
};

#endif // CONTACTLISTWIDGET_H
