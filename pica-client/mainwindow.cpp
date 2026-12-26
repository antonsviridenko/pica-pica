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
#include "mainwindow.h"
#include "globals.h"
#include "skynet.h"
#include "picaactioncenter.h"
#include "accounts.h"
#include "ui_mainwindow.h"
#include <QVBoxLayout>
#include <QMessageBox>
#include <QGraphicsOpacityEffect>
#include <QToolButton>


MainWindow::MainWindow(QWidget *parent) :
	QMainWindow(parent),
	ui(new Ui::MainWindow),
	self_aware_cached(false)
{
	ui->setupUi(this);

	QVBoxLayout *layout;

	layout = new QVBoxLayout;
	contact_list = new ContactListWidget;
	status = new QComboBox;
	notifications = new QListWidget();
	bt_showhide_notifications = new QPushButton();
	hide_notifications();

	status->setMinimumHeight(36);
	notifications->setMinimumHeight(48);

	createContactToolBar();

	layout->addWidget(contact_list, 8);
	layout->addWidget(contact_tools);
	layout->addWidget(bt_showhide_notifications, 0, Qt::AlignRight);
	layout->addWidget(notifications, 1, Qt::AlignBottom);
	layout->addWidget(status, 0, Qt::AlignBottom);

	centralWidget()->setLayout(layout);
	setWindowIcon(picapica_ico_sit);

	createMenus();


	//for (int i=0;i<255;i++)
	//    contact_list->addItem(QString("test %1").arg(i));

	status->addItem(picapica_ico_fly, QString(tr("Connected")));
	status->addItem(picapica_ico_sit, QString(tr("Disconnected")));

	connect(skynet, SIGNAL(BecameSelfAware()), this, SLOT(set_online()));
	connect(skynet, SIGNAL(LostSelfAwareness()), this, SLOT(set_offline()));
	connect(status, SIGNAL(currentIndexChanged(int)), this, SLOT(status_changed(int)));
	connect(bt_showhide_notifications, SIGNAL(clicked()), this, SLOT(showhide_click()));
	connect(skynet, SIGNAL(ContactsUpdated()), contact_list, SLOT(Reload()));
	connect(contact_list, SIGNAL(contacts_update()), skynet, SIGNAL(ContactsUpdated()));
}

MainWindow::~MainWindow()
{
	delete ui;
}

void MainWindow::set_offline()
{
	self_aware_cached = false;
	SetStatus(false);
}

void MainWindow::set_online()
{
	self_aware_cached = true;
	SetStatus(true);
}

void MainWindow::status_changed(int index)
{
	if (status_change_disable_flag)
		return;

	if (index == 0 && !self_aware_cached)
	{
		skynet->Join(Accounts::GetCurrentAccount());
	}
	if (1 == index && self_aware_cached)
		skynet->Exit();
}

void MainWindow::SetStatus(bool connected)
{
	status_change_disable_flag = true;

	if (connected)
	{
		status->setCurrentIndex(0);
		setWindowTitle(tr("Pica Pica Messenger - ") +
		               Accounts::GetCurrentAccount().id.toBase64().left(8) + "...");
	}
	else
	{
		status->setCurrentIndex(1);
		setWindowTitle(tr("Pica Pica Messenger - Disconnected"));
	}

	status_change_disable_flag = false;
}


void MainWindow::createMenus()
{
	contactsMenu = menuBar()->addMenu(tr("&Contacts"));
	contactsMenu->addAction(contact_list->addcontactAct);
#ifdef HAVE_QRCODE
	contactsMenu->addAction(contact_list->scanqrAct);
#endif
	contactsMenu->addAction(contact_list->showblacklistAct);
	contactsMenu->addSeparator();
	contactsMenu->addAction(action_center->ExitAct());

	accountMenu = menuBar()->addMenu(tr("&Account"));
	accountMenu->addAction(action_center->ShowMyIDAct());

	nodesMenu = menuBar()->addMenu(tr("&Nodes"));
	nodesMenu->addAction(action_center->NodesAct());

	settingsMenu = menuBar()->addMenu(tr("&Settings"));
	settingsMenu->addAction(action_center->SettingsAct());

	helpMenu = menuBar()->addMenu(tr("&Help"));
	helpMenu->addAction(action_center->AboutAct());

}

void MainWindow::createContactToolBar()
{
	// Buttons for the contact list's actions on the selected contact, showing
	// the actions' emoji icon texts, big enough to be tapped with a finger
	QAction *acts[] = {contact_list->startchatAct, contact_list->startcallAct,
	                   contact_list->sendfileAct, contact_list->copyidAct,
	                   contact_list->viewcertAct, contact_list->delcontactAct,
	                   contact_list->movetoblacklistAct};

	contact_tools = new QToolBar;
	contact_tools->setToolButtonStyle(Qt::ToolButtonTextOnly);

	QFont emoji_font = contact_tools->font();
	emoji_font.setPixelSize(26);
	contact_tools->setFont(emoji_font);

	for (QAction *act : acts)
	{
		contact_tools->addAction(act);

		QToolButton *button = qobject_cast<QToolButton*>(contact_tools->widgetForAction(act));
		button->setFixedSize(48, 48);
		// A toolbar makes its buttons flat, with a frame only under the mouse
		button->setAutoRaise(false);

		// A disabled button draws its text grey, but colour emoji keep their
		// colours whatever the pen, so it is dimmed as a whole instead
		QGraphicsOpacityEffect *dimmed = new QGraphicsOpacityEffect;
		dimmed->setOpacity(0.3);
		dimmed->setEnabled(!act->isEnabled());
		button->setGraphicsEffect(dimmed);
		connect(act, &QAction::changed, dimmed, [act, dimmed]() {
			dimmed->setEnabled(!act->isEnabled());
		});
	}

	// The call button is green while there is a contact to call, in the call
	// window's colours. Native styles ignore a background-color unless the
	// border comes from the style sheet too; a disabled button matches none of
	// the rules and keeps the native look. A style sheet stops the toolbar's
	// font from reaching the button, so the button is given it directly.
	QWidget *call_button = contact_tools->widgetForAction(contact_list->startcallAct);
	call_button->setStyleSheet(
	    "QToolButton:enabled { background-color: #2e9e3e; border: 1px solid #237a30; border-radius: 4px; }"
	    "QToolButton:enabled:hover { background-color: #36b548; }"
	    "QToolButton:enabled:pressed { background-color: #237a30; }");
	call_button->setFont(emoji_font);
}

void MainWindow::show_notifications()
{
	notifications->show();
	bt_showhide_notifications->setText(tr("Hide Notifications"));
	status_notifications_hidden = false;
}

void MainWindow::hide_notifications()
{
	notifications->hide();
	bt_showhide_notifications->setText(tr("Show Notifications"));
	status_notifications_hidden = true;
}

void MainWindow::showhide_click()
{
	if (status_notifications_hidden)
		show_notifications();
	else
		hide_notifications();
}

void MainWindow::AddNotification(QString &text, bool is_critical)
{
	notifications->addItem(text);
	notifications->item(notifications->count() - 1) ->setForeground(QBrush(QColor(230, 10, 10, 196)));

	if (is_critical)
		show_notifications();
}



