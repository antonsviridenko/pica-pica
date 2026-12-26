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
#include "contactlistwidget.h"
#include "globals.h"
#include "dialogs/viewcertdialog.h"
#include "dialogs/showpicaiddialog.h"
#include "dialogs/filetransferdialog.h"
#include "msguirouter.h"
#include "filetransfercontroller.h"
#include "audiovideocallcontroller.h"
#ifdef HAVE_QRCODE
#include "dialogs/qrscandialog.h"
#endif
#include <QMenu>
#include <QMessageBox>
#include <QContextMenuEvent>
#include <QInputDialog>
#include <QLabel>
#include <QTimer>
#include <QClipboard>
#include <QGuiApplication>

ContactListWidget::ContactListWidget(QWidget *parent) :
	QListWidget(parent)
{

	addcontactAct = new QAction(tr("&Add Contact..."), this);
	addcontactAct->setStatusTip(tr("add new contact"));
	connect(addcontactAct, SIGNAL(triggered()), this, SLOT(add_contact()));

#ifdef HAVE_QRCODE
	scanqrAct = new QAction(tr("Scan the &QR Code..."), this);
	scanqrAct->setStatusTip(tr("add new contact by scanning their Pica Pica ID with the camera"));
	connect(scanqrAct, SIGNAL(triggered()), this, SLOT(scan_qr_code()));
#endif


	delcontactAct = new QAction(tr("&Delete Contact"), this);
	connect(delcontactAct, SIGNAL(triggered()), this, SLOT(del_contact()));

	startchatAct = new QAction(tr("Start &Chat"), this);
	connect(startchatAct, SIGNAL(triggered()), this, SLOT(start_chat()));

	startcallAct = new QAction(tr("Start Ca&ll 📞"), this);
	connect(startcallAct, SIGNAL(triggered()), this, SLOT(start_call()));

	viewcertAct = new QAction(tr("&View Certificate"), this);
	connect(viewcertAct, SIGNAL(triggered()), this, SLOT(view_cert()));

	showidAct = new QAction(tr("Show Pica Pica &ID"), this);
	connect(showidAct, SIGNAL(triggered()), this, SLOT(show_id()));

	// The text names the contact, see contextMenuEvent(); the tool tip is
	// what the toolbar button shows
	copyidAct = new QAction(this);
	copyidAct->setToolTip(tr("Copy Contact's ID"));
	connect(copyidAct, SIGNAL(triggered()), this, SLOT(copy_id()));

	sendfileAct = new QAction(tr("Send &File"), this);
	connect(sendfileAct, SIGNAL(triggered()), this, SLOT(send_file()));

	showblacklistAct = new QAction(tr("Show &Blacklisted Contacts"), this);
	showblacklistAct->setCheckable(true);
	connect(showblacklistAct, SIGNAL(triggered(bool)), this, SLOT(show_blacklist(bool)));

	movetoblacklistAct = new QAction(tr("&Move to Blacklist"), this);
	connect(movetoblacklistAct, SIGNAL(triggered()), this, SLOT(move_to_blacklist()));

	removefromblacklistAct = new QAction(tr("&Remove From Blacklist"), this);
	connect(removefromblacklistAct, SIGNAL(triggered()), this, SLOT(remove_from_blacklist()));

	// What the buttons of the main window's contact toolbar show instead of
	// the text
	startchatAct->setIconText("💬");
	startcallAct->setIconText("📞");
	sendfileAct->setIconText("📤");
	copyidAct->setIconText("📋");
	viewcertAct->setIconText("📜");
	delcontactAct->setIconText("➖");
	movetoblacklistAct->setIconText("⛔");

	connect(this, SIGNAL(itemDoubleClicked(QListWidgetItem*)), this, SLOT(start_chat()));
	connect(this, SIGNAL(itemSelectionChanged()), this, SLOT(update_contact_actions()));
	connect(this, SIGNAL(currentItemChanged(QListWidgetItem*, QListWidgetItem*)), this, SLOT(update_contact_actions()));

	setContactsStorage(new Contacts(config_dbname, Accounts::GetCurrentAccount().id));
	update_contact_actions();
}

ContactListWidget::~ContactListWidget()
{
	delete storage;
}


void ContactListWidget::contextMenuEvent(QContextMenuEvent *event)
{
	QMenu menu(this);

	if (this->itemAt(event->pos()) && wgitem_to_recs.contains(this->itemAt(event->pos())))
		menu.addAction(delcontactAct);

	menu.addAction(addcontactAct);
#ifdef HAVE_QRCODE
	menu.addAction(scanqrAct);
#endif

	if (this->itemAt(event->pos()) && wgitem_to_recs.contains(this->itemAt(event->pos())))
	{
		menu.addAction(startchatAct);
		menu.addAction(startcallAct);
		menu.addAction(viewcertAct);
		menu.addAction(showidAct);

		// The name is empty until the contact's certificate arrives; a lone &
		// in it would turn into a mnemonic
		QString name = wgitem_to_recs.value(this->itemAt(event->pos())).name;
		copyidAct->setText(name.isEmpty() ? tr("C&opy This Contact's ID 📋")
		                   : tr("C&opy %1's ID 📋").arg(name.replace('&', "&&")));
		menu.addAction(copyidAct);

		menu.addAction(sendfileAct);

		if (wgitem_to_recs.value(this->itemAt(event->pos())).type == Contacts::blacklisted)
		{
			menu.addAction(removefromblacklistAct);
		}
		else
		{
			menu.addAction(movetoblacklistAct);
		}
	}
	menu.exec(event->globalPos());
}

void ContactListWidget::setContactsStorage(Contacts *ct, bool show_blacklisted)
{
	clear();
	wgitem_to_recs.clear();
	// this->addItems(ct->GetContacts());
	storage = ct;
	contact_records = ct->GetContacts();

	for (int i = 0; i < contact_records.size(); i++)
	{
		addItem(QString("(%1...) %2").arg(contact_records[i].id.toBase64().left(8).constData()).arg(contact_records[i].name));
		wgitem_to_recs[this->item(i)] = contact_records[i];
		this->item(i)->setStatusTip(contact_records[i].id.toBase64());
		this->item(i)->setToolTip(contact_records[i].id.toBase64().constData());
	}

	if (show_blacklisted)
	{
		QList<Contacts::ContactRecord> bl = ct->GetContacts(Contacts::blacklisted);
		int offset = contact_records.size();

		if(!bl.empty())
		{
			addItem(QString("--Blacklisted Contacts--"));
			offset++;
			contact_records.append(bl);
		}

		for (int i = 0; i < bl.size(); i++)
		{
			addItem(QString("(%1...) %2").arg(bl[i].id.toBase64().left(8).constData()).arg(bl[i].name));
			wgitem_to_recs[this->item(i + offset)] = contact_records[i + offset - 1];
			this->item(i + offset)->setStatusTip(bl[i].id.toBase64());
			this->item(i + offset)->setToolTip(bl[i].id.toBase64().constData());
		}
	}
}

void ContactListWidget::add_contact()
{
	QInputDialog d(this);

	d.setWindowTitle(tr("Add New Contact"));
	d.setLabelText(tr("<b>It is very important to make sure this ID actually belongs to the person you want to talk to.</b>"
	                  "<br><br>To check it, make a video call once the contact is added and read your IDs aloud to each other. "
	                  "Each of you compares what you hear with the ID on your own screen."
	                  "<br><br>Pica Pica ID: "));
	// Unwrapped, the warning runs off a phone screen
	if (QLabel *label = d.findChild<QLabel*>())
		label->setWordWrap(true);

	if (d.exec() != QDialog::Accepted)
		return;

	QString input = d.textValue();

	if (!input.isEmpty())
	{
		QByteArray user_id = QByteArray::fromBase64(input.toLatin1()).left(PICA_ID_SIZE);

		if (user_id.size() != PICA_ID_SIZE)
		{
			QMessageBox mbx;
			mbx.setIcon(QMessageBox::Warning);
			mbx.setText(tr("Invalid user ID"));
			mbx.exec();
			return;
		}

		add_contact_id(user_id);
	}
}

#ifdef HAVE_QRCODE
void ContactListWidget::scan_qr_code()
{
	QrScanDialog d(this);

	if (d.exec() != QDialog::Accepted || d.scannedId().isEmpty())
		return;

	// The same warning "Add Contact..." gives, and for the same reason: a code
	// can be shown by anyone, so it is worth a look at who is holding it.
	QMessageBox mbx;
	mbx.setIcon(QMessageBox::Question);
	mbx.setTextFormat(Qt::RichText);
	mbx.setText(tr("<b>It is very important to make sure this ID actually belongs to the person you want to talk to.</b>"
	               "<br><br>Add contact with Pica Pica ID<br><tt>%1</tt>?")
	            .arg(QString::fromLatin1(d.scannedId().toBase64())));
	mbx.addButton(QMessageBox::Yes);
	mbx.addButton(QMessageBox::No);
	mbx.setDefaultButton(QMessageBox::Yes);

	if (mbx.exec() == QMessageBox::Yes)
		add_contact_id(d.scannedId());
}
#endif

void ContactListWidget::add_contact_id(const QByteArray &user_id)
{
	for(int i = 0; i < contact_records.size(); i++)
		if (contact_records[i].id == user_id)
		{
			QMessageBox mbx;
			mbx.setIcon(QMessageBox::Warning);
			mbx.setText(tr("User \"(%1) %2\" already exists").arg(user_id.toBase64().constData()).arg(contact_records[i].name));
			mbx.exec();
			return;
		}

	Contacts::ContactRecord r;

	r.id = user_id;
	r.name = "";

	storage->Add(user_id);

	if (!storage->isOK())
	{
		QMessageBox mbx;
		mbx.setIcon(QMessageBox::Warning);
		mbx.setText(storage->GetLastError());
		mbx.exec();
		return;
	}

	addItem(QString("(%1) ").arg(user_id.toBase64().constData()));
	contact_records.append(r);
	wgitem_to_recs[this->item(this->count() - 1)] = r;

	emit contacts_update();
}

Contacts::ContactRecord ContactListWidget::currentRecord() const
{
	return wgitem_to_recs.value(currentItem());
}

void ContactListWidget::update_contact_actions()
{
	// The actions work on the current item, but only a selected one counts:
	// Ctrl+click can unselect it while it stays current
	const bool contact_selected = currentItem() && currentItem()->isSelected()
	                              && wgitem_to_recs.contains(currentItem());

	delcontactAct->setEnabled(contact_selected);
	startchatAct->setEnabled(contact_selected);
	startcallAct->setEnabled(contact_selected);
	sendfileAct->setEnabled(contact_selected);
	copyidAct->setEnabled(contact_selected);
	viewcertAct->setEnabled(contact_selected);
	// "Show Blacklisted Contacts" lists the blacklisted ones too
	movetoblacklistAct->setEnabled(contact_selected
	                               && currentRecord().type != Contacts::blacklisted);
}

void ContactListWidget::del_contact()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (rec.id.isEmpty())
		return;

	QMessageBox mbx;
	mbx.setText(QString(tr("Are you sure you want to remove user \"%1\" from your contact list?")).arg(currentItem()->text()));
	mbx.setIcon(QMessageBox::Question);
	mbx.addButton(QMessageBox::Yes);
	mbx.addButton(QMessageBox::No);
	mbx.setDefaultButton(QMessageBox::No);

	if (QMessageBox::Yes == mbx.exec())
	{
		QByteArray rm_id;
		QListWidgetItem *rm_ptr;

		storage->Delete(rm_id = rec.id);
		delete (rm_ptr = takeItem(currentRow()));

		for(int i = 0; i < contact_records.size(); i++)
		{
			if (contact_records[i].id == rm_id)
			{
				contact_records.removeAt(i);
				break;
			}
		}

		wgitem_to_recs.remove(rm_ptr);

		emit contacts_update();
	}

}

void ContactListWidget::start_chat()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (!rec.id.isEmpty())
		msguirouter->start_chat(rec.id);
}

void ContactListWidget::start_call()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (!rec.id.isEmpty())
		avctrl->start_call(rec.id);
}

void ContactListWidget::view_cert()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (rec.id.isEmpty())
		return;

	QString cert_pem = storage->GetContactCert(rec.id);

	if (!storage->isOK())
	{
		QMessageBox mbx;
		mbx.setText(storage->GetLastError());
		mbx.exec();
	}

	if (!cert_pem.isEmpty())
	{
		ViewCertDialog vcd;
		vcd.SetCert(cert_pem);
		vcd.exec();
	}
	else
	{
		QMessageBox mbx;
		mbx.setText(tr("Certificate is not stored for this contact yet"));
		mbx.exec();
	}
}

void ContactListWidget::show_id()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (rec.id.isEmpty())
		return;

	ShowPicaIdDialog d(rec.name, rec.id, tr("Contact's ID"));
	d.exec();
}

void ContactListWidget::copy_id()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (!rec.id.isEmpty())
		QGuiApplication::clipboard()->setText(rec.id.toBase64());
}

void ContactListWidget::Reload()
{
	setContactsStorage(storage, showblacklistAct->isChecked());
}

void ContactListWidget::show_blacklist(bool checked)
{
	setContactsStorage(storage, checked);
}

void ContactListWidget::move_to_blacklist()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (rec.id.isEmpty())
		return;

	QMessageBox mbx;
	mbx.setText(tr("Are you sure you want to move user \"%1\" to the blacklist?").arg(currentItem()->text()));
	mbx.setIcon(QMessageBox::Question);
	mbx.addButton(QMessageBox::Yes);
	mbx.addButton(QMessageBox::No);
	mbx.setDefaultButton(QMessageBox::No);

	if (QMessageBox::Yes != mbx.exec())
		return;

	storage->SetContactType(rec.id, Contacts::blacklisted);
	setContactsStorage(storage, showblacklistAct->isChecked());

	emit contacts_update();
}

void ContactListWidget::remove_from_blacklist()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (rec.id.isEmpty())
		return;

	storage->SetContactType(rec.id, Contacts::regular);
	setContactsStorage(storage, showblacklistAct->isChecked());

	emit contacts_update();
}

void ContactListWidget::send_file()
{
	const Contacts::ContactRecord rec = currentRecord();

	if (!rec.id.isEmpty())
		ftctrl->send_file(rec.id);
}
