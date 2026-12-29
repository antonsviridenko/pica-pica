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
#include "skynet.h"
#include "globals.h"
#include <QMutex>
#include <QMetaType>
#include <QCoreApplication>
//#include "dialogs/viewcertdialog.h"
#include "contacts.h"
#include "openssllib.h"
//#include <QMessageBox> //debug
//#include "dialogs/forgedcertdialog.h"
#include <QDebug>
#include "history.h"
#include "dhparam.h"
#include "askpassword.h"
#include "settings.h"
#include "directc2csettings.h"
#include <time.h>
#ifdef Q_OS_ANDROID
#include <QFile>
#include <QFileInfo>
#include <fcntl.h>
#endif

SkyNet::SkyNet()
	: nodes(nullptr), QObject(0), active_filetransfers(0)
{
	self_aware = false;
	call_waiting_c2c_connect = false;

	qRegisterMetaType<Accounts::AccountRecord>("Accounts::AccountRecord");

	PICA_client_callbacks cbs =
	{
		newmsg_cb,
		msgok_cb,
		c2c_established_cb,
		c2c_failed,
		accept_cb,
		notfound_cb,
		c2c_closed_cb,
		nodelist_cb,
		peer_cert_verify_cb,
		accept_file_cb,
		accepted_file_cb,
		denied_file_cb,
		file_progress,
		file_control,
		file_finished,
		c2n_established_cb,
		c2n_failed_cb,
		c2n_closed_cb,
		listener_error_cb,
		multilogin_cb,
		direct_c2c_established_cb,
		incoming_call_cb,
		call_picked_up_cb,
		call_rejected_cb,
		call_hangup_cb,
		call_audio_params_cb,
		call_video_params_cb,
		call_audio_packet_cb,
		call_video_packet_cb,
		call_media_transport_cb

	};

	cbs.call_reception_report_cb = call_reception_report_cb;

	// emitted from this object's thread, delivered on the GUI thread
	qRegisterMetaType<CallReceptionReport>("CallReceptionReport");

	PICA_client_init(&cbs);

	this->active_nodelink = NULL;
	this->acc = NULL;
	this->listener = NULL;
	this->direct_listener = NULL;
	listener_setup_pending = false;
	listener_failed = false;
	join_deferred = false;

	qRegisterMetaType<quintptr>("quintptr");

	connect(this, SIGNAL(PeerCertificateReceived(QByteArray, QString, bool*)), this, SLOT(verify_peer_cert(QByteArray, QString, bool*)), Qt::DirectConnection);
	connect(this, SIGNAL(MultiloginMessageReceived(quint64,QString,quint16)), this, SLOT(multilogin_event(quint64,QString,quint16)), Qt::QueuedConnection);

	file_transfer_timer_id = 0;
	call_timer_id = 0;
	nodelink_reconnect_timer_id = 0;
	call_active = false;

}

SkyNet::~SkyNet()
{
	if (direct_listener)
	{
		// the UPnP mapping is deleted rather than left to expire
		QMetaObject::invokeMethod(direct_listener, "release", Qt::BlockingQueuedConnection);
		direct_listener_thread.quit();
		direct_listener_thread.wait();
		delete direct_listener;
	}

	delete nodes;
}

// Name of the QSqlDatabase connection opened for this SkyNet instance's own
// (network) thread - separate from the GUI thread's default connection,
// since a QSqlDatabase connection can only be used by the thread that
// created it.
static const QString network_sql_connection_name = QStringLiteral("network_thread_connection");

void SkyNet::init()
{
	QSqlDatabase netdb = QSqlDatabase::addDatabase("QSQLITE", network_sql_connection_name);
	netdb.setDatabaseName(config_dbname);
	netdb.open();

	nodes = new Nodes(config_dbname, network_sql_connection_name);

	direct_listener = new DirectListener();
	direct_listener->moveToThread(&direct_listener_thread);
	connect(direct_listener, SIGNAL(ready(quintptr,QString,int)),
	        this, SLOT(listener_ready(quintptr,QString,int)), Qt::QueuedConnection);
	connect(direct_listener, SIGNAL(upnpChanged(QString,int)),
	        this, SLOT(listener_upnp_changed(QString,int)), Qt::QueuedConnection);
	connect(direct_listener, SIGNAL(statusMsg(QString,bool)),
	        this, SLOT(listener_status_msg(QString,bool)), Qt::QueuedConnection);
	direct_listener_thread.start();

	event_loop_timer_id = startTimer(100);
	c2c_reconnect_timer_id = startTimer(1000);
}

void SkyNet::moveBackToMainThread()
{
	moveToThread(QCoreApplication::instance()->thread());
}

void SkyNet::active_filetransfers_up(QByteArray peer, bool sending)
{
	QSet<QByteArray> &counted = sending ? counted_ft_out : counted_ft_in;

	// Idempotent: a transfer already counted (e.g. a second RESUME) must not
	// be counted twice.
	if (counted.contains(peer))
		return;

	counted.insert(peer);
	active_filetransfers++;

	if (active_filetransfers > 0 && file_transfer_timer_id == 0)
	{
		file_transfer_timer_id = startTimer(0);
	}
}

void SkyNet::active_filetransfers_down(QByteArray peer, bool sending)
{
	QSet<QByteArray> &counted = sending ? counted_ft_out : counted_ft_in;

	// Idempotent: only a transfer that was actually counted can be removed. A
	// cancel/ioerror for one that was never accepted (WAITACCEPT) or already
	// paused is a no-op, rather than wrapping the unsigned counter past zero.
	if (!counted.contains(peer))
		return;

	counted.remove(peer);
	active_filetransfers--;

	if (active_filetransfers == 0 && file_transfer_timer_id != 0)
	{
		killTimer(file_transfer_timer_id);
		file_transfer_timer_id = 0;
	}
}

void SkyNet::call_active_set(bool active, QByteArray peer)
{
	if (active)
	{
		call_active_peer = peer;
	}
	else
	{
		// A c2c connection to some other contact going down says nothing
		// about the call in progress.
		if (!peer.isEmpty() && !call_active_peer.isEmpty() && peer != call_active_peer)
			return;

		call_active_peer.clear();
	}

	if (active == call_active)
		return;

	call_active = active;

	// Same trick as active_filetransfers_up(): a zero interval timer is not
	// a busy loop here, because PICA_event_loop() spends its time blocked
	// inside select(). Without it the network thread only enters select()
	// once per event_loop_timer_id tick, and an incoming media packet waits
	// for the rest of that interval before it is read.
	if (active && call_timer_id == 0)
	{
		call_timer_id = startTimer(0);
	}
	else if (!active && call_timer_id != 0)
	{
		killTimer(call_timer_id);
		call_timer_id = 0;
	}
}

void SkyNet::active_filetransfers_reset()
{
	counted_ft_in.clear();
	counted_ft_out.clear();
	active_filetransfers = 0;

	if (file_transfer_timer_id != 0)
	{
		killTimer(file_transfer_timer_id);
		file_transfer_timer_id = 0;
	}
}

void SkyNet::nodelink_activated(PICA_c2n *c2n)
{
	for (int i = 0; i < connecting_nodes.size(); i++)
	{
		if (connecting_nodes[i].first == c2n)
		{
			node_status_changed(connecting_nodes[i].second, true);
			connecting_nodes.removeAt(i);
			break;
		}
	}

	if (self_aware)
	{
		connected_nodes_to_close.append(c2n);
	}
	else
	{
		self_aware = true;
		active_nodelink = c2n;

		nodes->MakeClean();

		emit BecameSelfAware();

		//load undelivered messages from history
		if (msgqueues.isEmpty())
		{
			History h(config_dbname, Accounts::GetCurrentAccount().id, network_sql_connection_name);

			msgqueues = h.GetUndeliveredMessages();
		}

		//load file transfers to be completed
		// sndfilequeues = ...
		c2c_reconnect_timeouts.clear();
		reconnect_c2c();
	}
}

void SkyNet::nodelink_closed(PICA_c2n *c2n, int error)
{
	if (self_aware && c2n == active_nodelink)
	{
		active_nodelink = NULL;
		self_aware = false;
		emit LostSelfAwareness();
		start_nodelink_reconnect_timer();
	}
	else
	{
		for (int i = 0; i < connecting_nodes.size(); i++)
		{
			if (connecting_nodes[i].first == c2n)
			{
				connecting_nodes.removeAt(i);
				break;
			}
		}
	}
}

void SkyNet::nodelink_failed(PICA_c2n *c2n, int error)
{
	for (int i = 0; i < connecting_nodes.size(); i++)
	{
		if (connecting_nodes[i].first == c2n)
		{
			switch(error)
			{
			case PICA_ERRPROTONEW:

				emit StatusMsg(QString("Node %1:%2 has a newer protocol version. Please check if an update for pica-client is available")
				               .arg(connecting_nodes[i].second.address)
				               .arg(connecting_nodes[i].second.port),
				               true);
				break;

			case PICA_ERRPROTOOLD:

				emit StatusMsg(QString("Node %1:%2 has an older protocol version. Disconnected.")
				               .arg(connecting_nodes[i].second.address)
				               .arg(connecting_nodes[i].second.port),
				               true);
				break;
			}

			node_status_changed(connecting_nodes[i].second, false);
			connecting_nodes.removeAt(i);
			break;
		}
	}
	if (connecting_nodes.empty())
	{
		self_aware = false;
		emit LostSelfAwareness();
		start_nodelink_reconnect_timer();
	}
}

void SkyNet::start_nodelink_reconnect_timer()
{
	if (nodelink_reconnect_timer_id == 0)
		nodelink_reconnect_timer_id = startTimer(10000);
}

void SkyNet::stop_nodelink_reconnect_timer()
{
	if (nodelink_reconnect_timer_id != 0)
	{
		killTimer(nodelink_reconnect_timer_id);
		nodelink_reconnect_timer_id = 0;
	}
}

void SkyNet::multilogin_event(quint64 timestamp, QString node_addr, quint16 node_port)
{
	emit StatusMsg(QString("%3 Detected a new login to your account at node %1:%2")
				.arg(node_addr).arg(node_port).arg(QDateTime::fromSecsSinceEpoch(timestamp).toString("yyyy-MM-dd hh:mm:ss")),
				true);

	if (active_nodelink->multilogin_policy == PICA_MULTILOGIN_REPLACE)
	{
		emit StatusMsg(QString("Multilogin policy is set to \"replace\". Going offline..."), true);
		SkyNet::Exit();
	}
}

void SkyNet::node_status_changed(Nodes::NodeRecord nr, bool alive)
{
	nodes->UpdateStatus(nr, alive);
}

// Asked on the network thread each time a peer tries to reach us, rather than
// kept in memory, so that a change to the blacklist counts from the next try.
// Nothing already going on - a call, a transfer - is affected by it.
bool SkyNet::is_blacklisted(QByteArray peer_id)
{
	Contacts cnt(config_dbname, Accounts::GetCurrentAccount().id, network_sql_connection_name);
	Contacts::ContactType type;

	return cnt.GetContactType(peer_id, type) && type == Contacts::blacklisted;
}

void SkyNet::verify_peer_cert(QByteArray peer_id, QString cert_pem, bool *verified)
{
//    ViewCertDialog vcd;
//    vcd.SetCert(cert_pem);
//    vcd.exec();
	Contacts cnt(config_dbname, Accounts::GetCurrentAccount().id, network_sql_connection_name);
	QString stored_cert;


	if (!cnt.Exists(peer_id) && cnt.isOK())
	{
		cnt.Add(peer_id, Contacts::temporary);
	}
	if ((stored_cert = cnt.GetContactCert(peer_id)).isEmpty())
	{
		cnt.SetContactCert(peer_id, cert_pem);

		QString name = OpenSSLLib::NameFromCertString(cert_pem);

		cnt.SetContactName(peer_id, name);

		emit ContactsUpdated();
	}
	else
	{
		//compare certificates
		QString strip_pem[4] =
		{
			"-----BEGIN CERTIFICATE-----",
			"-----END CERTIFICATE-----",
			"-----BEGIN X509 CERTIFICATE-----",
			"-----END X509 CERTIFICATE-----"
		};
		QString stripped_stored_cert = stored_cert;
		QString stripped_received_cert = cert_pem;

		for (int i = 0; i < 4; i++)
		{
			stripped_stored_cert.replace(strip_pem[i], "");
			stripped_received_cert.replace(strip_pem[i], "");
		}

		QByteArray stored_DER, received_DER;

		stored_DER = QByteArray::fromBase64(stripped_stored_cert.toLatin1().constData());
		received_DER = QByteArray::fromBase64(stripped_received_cert.toLatin1().constData());

		if (stored_DER.size() != received_DER.size() ||
		        memcmp(stored_DER.constData(), received_DER.constData(), stored_DER.size()) != 0)
		{
			//put scary message here
			*verified = false;
			emit CertificateForged(peer_id, cert_pem, stored_cert);
		}


	}
}

void SkyNet::update_c2c_reconnect_timeout(QByteArray peer_id)
{
	if (c2c_reconnect_timeouts.contains(QByteArray((const char*)peer_id, PICA_ID_SIZE)))
		c2c_reconnect_timeouts[QByteArray((const char*)peer_id, PICA_ID_SIZE)] *= 2;
	else
		c2c_reconnect_timeouts[QByteArray((const char*)peer_id, PICA_ID_SIZE)] = 1;

	if (c2c_reconnect_timeouts[QByteArray((const char*)peer_id, PICA_ID_SIZE)] >= 64)
		c2c_reconnect_timeouts[QByteArray((const char*)peer_id, PICA_ID_SIZE)] = 64;
}

void SkyNet::reset_c2c_reconnect_timeout(QByteArray peer_id)
{
	c2c_reconnect_timeouts.remove(peer_id);
}

void SkyNet::reconnect_c2c()
{
	if (msgqueues.empty() && sndfilequeues.empty())
		return;

	if (self_aware)
	{
		time_t t = time(NULL);

		QList<QByteArray> c2c_peer_ids = msgqueues.keys();

		foreach (const QByteArray &peer_id, sndfilequeues.keys())
			if (!msgqueues.contains(peer_id))
				c2c_peer_ids.append(peer_id);

		c2c_peer_ids = filter_existing_chans(c2c_peer_ids);

		for (int i = 0; i < c2c_peer_ids.size(); i++)
		{
			int ret;

			struct PICA_c2c *chan = NULL;

			if (c2c_reconnect_timeouts.contains(c2c_peer_ids[i]))
			{
				if (t % c2c_reconnect_timeouts[c2c_peer_ids[i]] != 0)
					continue;
			}

			ret = PICA_new_c2c(active_nodelink, (const unsigned char*)c2c_peer_ids[i].constData(), NULL, &chan);

			qDebug() << "restoring c2c to " << c2c_peer_ids[i].toBase64() << " ret =" << ret << " in timer event\n";

		}
	}
}

void SkyNet::timerEvent(QTimerEvent *e)
{
	if (e->timerId() == file_transfer_timer_id || e->timerId() == event_loop_timer_id
	        || e->timerId() == call_timer_id)
	{
		if (connecting_nodes.size() > 0 || self_aware)
		{
			int ret;
			QVector<struct PICA_c2n *> nodelinks;

			nodelinks.reserve(connecting_nodes.size() + 1);

			for (int i = 0; i < connecting_nodes.size(); i++)
				nodelinks.append(connecting_nodes[i].first);

			if (self_aware)
				nodelinks.append(active_nodelink);

			nodelinks.append(NULL);

			// A shorter select() timeout while a call is in progress: the
			// audio and video threads hand their packets over with a queued
			// invokeMethod(), and Qt cannot deliver those to this thread
			// while it sits inside select(). The timeout is therefore the
			// worst case delay added to every outgoing media packet.
			ret = PICA_event_loop(nodelinks.data(), call_active ? 5 : 25);

			while(!connected_nodes_to_close.empty())
			{
				PICA_close_c2n(connected_nodes_to_close.takeFirst());
			}

			if (ret != PICA_OK)
				emit StatusMsg("event loop error!", true);//show some error message
		}

		return;
	}

	if (self_aware && e->timerId() == c2c_reconnect_timer_id)
		reconnect_c2c();

	if (!self_aware && e->timerId() == nodelink_reconnect_timer_id)
	{
		stop_nodelink_reconnect_timer();
		Join(skynet_account);
	}
}

bool SkyNet::open_account()
{
	int ret;

	AskPassword::clear();
	do
	{
		ret = PICA_open_acc(skynet_account.cert_file.toUtf8().constData(),
		                    skynet_account.pkey_file.toUtf8().constData(),
		                    DHParam::GetDHParamFilename().toUtf8().constData(),
		                    AskPassword::ask_password_cb,
		                    &acc);

		if (ret == PICA_ERRINVPKEYPASSPHRASE)
			AskPassword::setInvalidPassword();
	}
	while (ret == PICA_ERRINVPKEYPASSPHRASE);

	qDebug() << "PICA_open_acc() returned " << ret;

	if (ret == PICA_ERRNODHPARAMFILE)
		emit StatusMsg(tr("Unable to open the Diffie-Hellman parameters file \"%1\". Please check that Pica Pica Messenger is installed correctly.")
		               .arg(DHParam::GetDHParamFilename()), true);

	if (ret != PICA_OK)
		return false;

	return true;
}

void SkyNet::Join(const Accounts::AccountRecord &accrec)
{
	QMetaObject::invokeMethod(this, "do_Join", Qt::AutoConnection,
	                           Q_ARG(Accounts::AccountRecord, accrec));
}

void SkyNet::do_Join(const Accounts::AccountRecord &accrec)
{
	PICA_directc2c_config directc2c_cfg = PICA_DIRECTC2C_CFG_DISABLED;
	int multilogin = PICA_MULTILOGIN_PROHIBIT;
	Settings st(config_dbname, network_sql_connection_name);

	skynet_account = accrec;

	QList<Nodes::NodeRecord> noderecords = nodes->GetNodes();

	if (!acc)
	{
		if (!open_account())
			return;
	}

	if (noderecords.count() == 0)
	{
		emit StatusMsg(QString(tr("No known Pica Pica nodes")), true);
		return;
	}

	DirectC2CSettings dcs;

	dcs.load(st);

	multilogin = st.loadValue("multiple_logins.state", PICA_MULTILOGIN_PROHIBIT).toInt();

	// joined from listener_ready(), once the listener is there
	if (sync_listener(dcs, true))
	{
		join_deferred = true;
		return;
	}

	join_deferred = false;
	directc2c_cfg = effective_directc2c_config(dcs.state);

	emit Joining();

	if (!connecting_nodes.empty())
	{
		for (int i = 0; i < connecting_nodes.size(); i++)
			PICA_close_c2n(connecting_nodes[i].first);

		connecting_nodes.clear();
	}

	for (int i = 0; i < noderecords.size(); i++)
	{
		int ret;
		struct PICA_c2n *c2n = NULL;

		ret = PICA_new_c2n(acc, noderecords[i].address.toUtf8().constData(), noderecords[i].port,
		                   directc2c_cfg, multilogin, listener, &c2n);

		if (ret == PICA_OK)
		{
			connecting_nodes.append(QPair<struct PICA_c2n *, Nodes::NodeRecord>(c2n, noderecords[i]));
		}
		else
		{
			node_status_changed(noderecords[i], false);
		}
	}
}

void SkyNet::Exit()
{
	QMetaObject::invokeMethod(this, "do_Exit", Qt::AutoConnection);
}

void SkyNet::ApplyDirectC2CSettings()
{
	QMetaObject::invokeMethod(this, "do_ApplyDirectC2CSettings", Qt::AutoConnection);
}

void SkyNet::do_ApplyDirectC2CSettings()
{
	Settings st(config_dbname, network_sql_connection_name);
	DirectC2CSettings dcs;

	dcs.load(st);

	// the user may have just fixed what made it fail
	listener_failed = false;

	// Offline, do_Join() sets the listener up when it is time to.
	sync_listener(dcs, online());

	set_nodelinks_directc2c(dcs.state);
}

bool SkyNet::online() const
{
	return self_aware || !connecting_nodes.isEmpty();
}

bool SkyNet::sync_listener(const DirectC2CSettings &dcs, bool start)
{
	bool wanted = dcs.state == PICA_DIRECTC2C_CFG_ALLOWINCOMING;

	if (listener && (!wanted || !dcs.sameListener(listener_cfg)))
		drop_listener();

	// One being set up for settings that have changed since is dealt with
	// in listener_ready().
	if (listener_setup_pending)
		return true;

	if (!wanted || listener || listener_failed || !start)
		return false;

	start_listener_setup(dcs);

	return true;
}

void SkyNet::start_listener_setup(const DirectC2CSettings &dcs)
{
	listener_cfg = dcs;
	listener_setup_pending = true;

	QMetaObject::invokeMethod(direct_listener, "setup", Qt::QueuedConnection,
	                          Q_ARG(quintptr, (quintptr)acc),
	                          Q_ARG(int, dcs.addrConfig),
	                          Q_ARG(bool, dcs.upnp),
	                          Q_ARG(int, dcs.localPort),
	                          Q_ARG(QString, DirectC2CSettings::formatAddrs(dcs.addrs)));
}

void SkyNet::drop_listener()
{
	struct PICA_listener *l = listener;

	listener = NULL;

	// no node connection may refer to it once it is closed
	set_nodelinks_directc2c(listener_cfg.state);

	PICA_close_listener(l);

	// deletes the UPnP port mapping
	QMetaObject::invokeMethod(direct_listener, "release", Qt::QueuedConnection);

	emit StatusMsg(tr("Stopped listening for incoming direct connections"), false);
}

PICA_directc2c_config SkyNet::effective_directc2c_config(int state) const
{
	if (state == PICA_DIRECTC2C_CFG_ALLOWINCOMING && !listener)
		return PICA_DIRECTC2C_CFG_CONNECTONLY;

	return (PICA_directc2c_config)state;
}

void SkyNet::set_nodelinks_directc2c(int state)
{
	PICA_directc2c_config cfg = effective_directc2c_config(state);

	if (active_nodelink)
		PICA_c2n_set_directc2c(active_nodelink, cfg, listener);

	for (int i = 0; i < connecting_nodes.size(); i++)
		PICA_c2n_set_directc2c(connecting_nodes[i].first, cfg, listener);
}

void SkyNet::listener_ready(quintptr l, QString upnp_addr, int upnp_port)
{
	Settings st(config_dbname, network_sql_connection_name);
	DirectC2CSettings dcs;

	listener_setup_pending = false;

	dcs.load(st);

	if (dcs.state != PICA_DIRECTC2C_CFG_ALLOWINCOMING || !dcs.sameListener(listener_cfg))
	{
		// the settings changed while it was being set up
		if (l)
		{
			PICA_close_listener((struct PICA_listener *)l);
			QMetaObject::invokeMethod(direct_listener, "release", Qt::QueuedConnection);
		}

		if (sync_listener(dcs, join_deferred || online()))
			return;
	}
	else if (l)
	{
		listener = (struct PICA_listener *)l;

		// also when there is no mapping: a change reported for the mapping
		// of a listener closed before may have arrived in between
		PICA_listener_set_upnp_addr(listener, upnp_addr.isEmpty() ? NULL : upnp_addr.toLatin1().constData(),
		                            upnp_port);
	}
	else
	{
		// connect-only until the settings are changed or the client is
		// restarted, rather than failing again on every reconnection
		listener_failed = true;
	}

	if (join_deferred)
		do_Join(skynet_account);
	else
		set_nodelinks_directc2c(dcs.state);
}

void SkyNet::listener_upnp_changed(QString upnp_addr, int upnp_port)
{
	if (!listener)
		return;

	if (upnp_addr.isEmpty())
		PICA_listener_set_upnp_addr(listener, NULL, 0);
	else
		PICA_listener_set_upnp_addr(listener, upnp_addr.toLatin1().constData(), upnp_port);
}

void SkyNet::listener_status_msg(QString msg, bool is_critical)
{
	emit StatusMsg(msg, is_critical);
}

void SkyNet::Reconnect()
{
	QMetaObject::invokeMethod(this, "do_Reconnect", Qt::AutoConnection);
}

void SkyNet::do_Reconnect()
{
	if (self_aware)
	{
		// what the event loop does when the connection breaks, see
		// nodelink_closed(), but without the wait
		PICA_close_c2n(active_nodelink);
		active_nodelink = NULL;
		self_aware = false;

		active_filetransfers_reset();
		call_active_set(false, QByteArray());

		emit LostSelfAwareness();
	}
	else if (connecting_nodes.isEmpty() && nodelink_reconnect_timer_id == 0)
	{
		// offline on purpose, or still waiting for the listener
		return;
	}

	// do_Join() closes the connections still connecting over the old network
	stop_nodelink_reconnect_timer();
	do_Join(skynet_account);
}

void SkyNet::do_Exit()
{
	join_deferred = false;
	// a reconnection still due would bring the client back online
	stop_nodelink_reconnect_timer();

	if (self_aware && active_nodelink)
	{
		PICA_close_c2n(active_nodelink);
		active_nodelink = NULL;
	}

	self_aware = false;

	active_filetransfers_reset();
	call_active_set(false, QByteArray());

	msgqueues.clear();

	for (int i = 0; i < connecting_nodes.size(); i++)
		PICA_close_c2n(connecting_nodes[i].first);

	connecting_nodes.clear();

	emit LostSelfAwareness();
	emit Exited();
}

void SkyNet::SendFile(QByteArray to, QString filepath)
{
	QMetaObject::invokeMethod(this, "do_SendFile", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(QString, filepath));
}

#ifdef Q_OS_ANDROID
// The Android file pickers return content:// URIs rather than paths, and the
// C core can only fopen() paths. Qt opens these through the ContentResolver
// and the core gets a duplicate of the descriptor.
//
// The QFile is kept open until the transfer is over: MediaProvider takes the
// size of the document for its index when the descriptor it handed out is
// closed. Closed right away, a received file is listed as empty - and
// QFileInfo::size() on it, which reads that index, says 0 as well.
int SkyNet::open_content_file(QByteArray peer_id, bool sending, const QString &uri)
{
	QFile *file = new QFile(uri);
	int fd = -1;

	close_content_file(peer_id, sending);

	if (!file->open(sending ? QIODevice::ReadOnly : QIODevice::WriteOnly | QIODevice::Truncate)
	        || (fd = fcntl(file->handle(), F_DUPFD_CLOEXEC, 0)) < 0)
	{
		qWarning() << "cannot open" << uri << ":" << file->errorString();
		delete file;
		return -1;
	}

	(sending ? content_files_out : content_files_in)[peer_id] = file;

	return fd;
}
#endif

void SkyNet::close_content_file(QByteArray peer_id, bool sending)
{
#ifdef Q_OS_ANDROID
	delete (sending ? content_files_out : content_files_in).take(peer_id);
#else
	Q_UNUSED(peer_id);
	Q_UNUSED(sending);
#endif
}

int SkyNet::start_sending_file(QByteArray to, struct PICA_c2c *chan, const QString &filepath)
{
#ifdef Q_OS_ANDROID
	if (filepath.startsWith("content:"))
	{
		// The document's display name - the URI itself ends in an id
		QString name = QFileInfo(filepath).fileName();
		int fd, ret;

		if (name.isEmpty() || name == filepath)
			name = filepath.section('/', -1);

		if ((fd = open_content_file(to, true, filepath)) < 0)
			return PICA_ERRFILEOPEN;

		if ((ret = PICA_send_file_fd(chan, fd, name.toUtf8().constData())) != PICA_OK)
			close_content_file(to, true);

		return ret;
	}
#endif

	return PICA_send_file(chan, filepath.toUtf8().data());
}

void SkyNet::do_SendFile(QByteArray to, QString filepath)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;



	if ( (iptr = find_active_chan(to)) )
	{
		ret = start_sending_file(to, iptr, filepath);

		qDebug() << "sending file" << filepath << "returned" << ret;

		if (ret != PICA_OK)
			emit_OutgoingFileIoError(to);


		return;
	}

	if (sndfilequeues.contains(to))
	{
		//sending multiple files is not supported yet
	}
	else
	{
		struct PICA_c2c *chan = NULL;

		ret = PICA_new_c2c(active_nodelink, (const unsigned char*)to.constData(), NULL, &chan);

		QList<QString> l;
		l.append(filepath);
		sndfilequeues[to] = l;
	}



	if (ret != PICA_OK)
	{
		//report error
	}
}

void SkyNet::AcceptFile(QByteArray from, QString filepath)
{
	QMetaObject::invokeMethod(this, "do_AcceptFile", Qt::AutoConnection,
	                           Q_ARG(QByteArray, from), Q_ARG(QString, filepath));
}

void SkyNet::do_AcceptFile(QByteArray from, QString filepath)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;


	if ( (iptr = find_active_chan(from)) )
	{
#ifdef Q_OS_ANDROID
		if (filepath.startsWith("content:"))
		{
			int fd = open_content_file(from, false, filepath);

			ret = fd < 0 ? PICA_ERRFILEOPEN : PICA_accept_file_fd(iptr, fd);
		}
		else
#endif
			ret = PICA_accept_file(iptr, filepath.toUtf8().data(), filepath.toUtf8().size());

		qDebug() << "accepting file to" << filepath << "returned" << ret;

		if (ret != PICA_OK)
		{
			// Tell the sender, which otherwise waits for an answer forever
			PICA_deny_file(iptr);
			close_content_file(from, false);
			emit_IncomingFileIoError(from);
		}
		else
			active_filetransfers_up(from, false);
	}

}

void SkyNet::DenyFile(QByteArray from)
{
	QMetaObject::invokeMethod(this, "do_DenyFile", Qt::AutoConnection,
	                           Q_ARG(QByteArray, from));
}

void SkyNet::do_DenyFile(QByteArray from)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;


	if ( (iptr = find_active_chan(from)) )
	{
		ret = PICA_deny_file(iptr);

		qDebug() << "PICA_deny_file() returned " << ret << "\n";
		if (ret != PICA_OK)
		{
			//show error somewhere somehow
		}
	}

}

void SkyNet::PauseFile(QByteArray peer_id, bool pause_sending)
{
	QMetaObject::invokeMethod(this, "do_PauseFile", Qt::AutoConnection,
	                           Q_ARG(QByteArray, peer_id), Q_ARG(bool, pause_sending));
}

void SkyNet::do_PauseFile(QByteArray peer_id, bool pause_sending)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;


	if ( (iptr = find_active_chan(peer_id)) )
	{
		qDebug() << "calling PICA_pause_file(" << iptr << "," << pause_sending << ")\n";
		ret = PICA_pause_file(iptr, (int)pause_sending );

		if (ret != PICA_OK)
		{
			qDebug() << "PICA_pause_file() returned " << ret << "\n";
		}
	}

}

void SkyNet::ResumeFile(QByteArray peer_id, bool resume_sending)
{
	QMetaObject::invokeMethod(this, "do_ResumeFile", Qt::AutoConnection,
	                           Q_ARG(QByteArray, peer_id), Q_ARG(bool, resume_sending));
}

void SkyNet::do_ResumeFile(QByteArray peer_id, bool resume_sending)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;


	if ( (iptr = find_active_chan(peer_id)) )
	{
		ret = PICA_resume_file(iptr, (int)resume_sending );

		if (ret != PICA_OK)
		{
			//show error somewhere somehow
		}
	}

}

void SkyNet::CancelFile(QByteArray peer_id, bool cancel_sending)
{
	QMetaObject::invokeMethod(this, "do_CancelFile", Qt::AutoConnection,
	                           Q_ARG(QByteArray, peer_id), Q_ARG(bool, cancel_sending));
}

void SkyNet::do_CancelFile(QByteArray peer_id, bool cancel_sending)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;


	if ( (iptr = find_active_chan(peer_id)) )
	{
		ret = PICA_cancel_file(iptr, (int)cancel_sending );
		close_content_file(peer_id, cancel_sending);

		if (ret != PICA_OK)
		{
			//show error somewhere somehow
		}
	}

}

void SkyNet::SendMessage(QByteArray to, QString msg)
{
	QMetaObject::invokeMethod(this, "do_SendMessage", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(QString, msg));
}

void SkyNet::do_SendMessage(QByteArray to, QString msg)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;



	if ( (iptr = find_active_chan(to)) )
	{
		//write_mutex.lock();//<<
		ret = PICA_send_msg(iptr, msg.toUtf8().data(), msg.toUtf8().size());
		//write_mutex.unlock();//>>

		if (ret != PICA_OK)
			emit UnableToDeliver(to, msg);


		return;
	}

	if (msgqueues.contains(to))
	{
		msgqueues[to].append(msg);
	}
	else
	{
		struct PICA_c2c *chan = NULL;

		ret = PICA_new_c2c(active_nodelink, (const unsigned char*)to.constData(), NULL, &chan);

		QList<QString> l;
		l.append(msg);
		msgqueues[to] = l;
	}




	if (ret != PICA_OK)
		emit UnableToDeliver(to, msg);

}

// One dimension of the recommended resolution, as the 0x70/0x71 field holds
// it: anything that does not fit means no limit rather than a wrapped one.
static uint16_t recommended_dimension(int value)
{
	return (value > 0 && value <= 0xFFFF) ? (uint16_t)value : 0;
}

void SkyNet::AcceptCall(QByteArray from, QSize recommended_resolution)
{
	QMetaObject::invokeMethod(this, "do_AcceptCall", Qt::AutoConnection,
	                           Q_ARG(QByteArray, from), Q_ARG(QSize, recommended_resolution));
}

void SkyNet::do_AcceptCall(QByteArray from, QSize recommended_resolution)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(from)))
	{
		ret = PICA_pickup_call(iptr, recommended_dimension(recommended_resolution.width()),
		                       recommended_dimension(recommended_resolution.height()));

		if (ret != PICA_OK)
			emit CallFailed(from, QString(tr("Failed to pick up the call: %1")).arg(ret));
		else
			call_active_set(true, from);

		return;
	}

	/* the connection the call came in on is gone */
	emit CallFailed(from, QString(tr("Failed to pick up the call: not connected")));
}

void SkyNet::RejectCall(QByteArray from)
{
	QMetaObject::invokeMethod(this, "do_RejectCall", Qt::AutoConnection,
	                           Q_ARG(QByteArray, from));
}

void SkyNet::do_RejectCall(QByteArray from)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(from)))
	{
		ret = PICA_reject_call(iptr);

		/* the caller gave up first - nothing left to reject */
		if (ret != PICA_OK && ret != PICA_ERRCALLNOTINPROGRESS)
			emit CallFailed(from, QString(tr("Failed to reject the call: %1")).arg(ret));

		call_active_set(false, from);

		return;
	}

}

void SkyNet::HangupCall(QByteArray with)
{
	QMetaObject::invokeMethod(this, "do_HangupCall", Qt::AutoConnection,
	                           Q_ARG(QByteArray, with));
}

void SkyNet::do_HangupCall(QByteArray with)
{
	int ret = PICA_OK;
	struct PICA_c2c *iptr;

	/* hung up while still connecting to the peer - do not start the call
	   once the connection is there */
	if (is_call_waiting_for(with))
		call_waiting_c2c_connect = false;

	if ((iptr = find_active_chan(with)))
	{
		ret = PICA_hangup_call(iptr);

		/* the other side ended the call first - nothing left to hang up */
		if (ret != PICA_OK && ret != PICA_ERRCALLNOTINPROGRESS)
			emit CallFailed(with, QString(tr("Failed to hang up the call: %1")).arg(ret));

		call_active_set(false, with);

		return;
	}

}

void SkyNet::SendAudioParams(QByteArray to, QString codec, quint16 sample_rate)
{
	QMetaObject::invokeMethod(this, "do_SendAudioParams", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(QString, codec), Q_ARG(quint16, sample_rate));
}

void SkyNet::do_SendAudioParams(QByteArray to, QString codec, quint16 sample_rate)
{
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(to)))
	{
		PICA_set_call_audio_params(iptr, codec.toLatin1().constData(), sample_rate);
	}
}

void SkyNet::SendAudioPacket(QByteArray to, quint16 seq_num, quint32 timestamp, QByteArray data)
{
	QMetaObject::invokeMethod(this, "do_SendAudioPacket", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(quint16, seq_num), Q_ARG(quint32, timestamp), Q_ARG(QByteArray, data));
}

void SkyNet::do_SendAudioPacket(QByteArray to, quint16 seq_num, quint32 timestamp, QByteArray data)
{
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(to)))
	{
		PICA_send_audio_packet(iptr, seq_num, timestamp, data.constData(), data.size());
	}
}

void SkyNet::SendVideoParams(QByteArray to, QString codec, quint16 width, quint16 height)
{
	QMetaObject::invokeMethod(this, "do_SendVideoParams", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(QString, codec), Q_ARG(quint16, width), Q_ARG(quint16, height));
}

void SkyNet::do_SendVideoParams(QByteArray to, QString codec, quint16 width, quint16 height)
{
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(to)))
	{
		PICA_set_call_video_params(iptr, codec.toLatin1().constData(), width, height);
	}
}

void SkyNet::SendVideoPacket(QByteArray to, quint16 seq_num, quint32 timestamp, QByteArray data)
{
	QMetaObject::invokeMethod(this, "do_SendVideoPacket", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(quint16, seq_num), Q_ARG(quint32, timestamp), Q_ARG(QByteArray, data));
}

void SkyNet::do_SendVideoPacket(QByteArray to, quint16 seq_num, quint32 timestamp, QByteArray data)
{
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(to)))
	{
		PICA_send_video_packet(iptr, seq_num, timestamp, data.constData(), data.size());
	}
}

void SkyNet::StartCall(QByteArray to, QSize recommended_resolution)
{
	QMetaObject::invokeMethod(this, "do_StartCall", Qt::AutoConnection,
	                           Q_ARG(QByteArray, to), Q_ARG(QSize, recommended_resolution));
}

void SkyNet::do_StartCall(QByteArray to, QSize recommended_resolution)
{
	if (!self_aware)
	{
		emit CallFailed(to, QString(tr("Pica Pica client is not online")));
		return;
	}

	int ret = PICA_OK;
	struct PICA_c2c *iptr;

	if ((iptr = find_active_chan(to)))
	{
		ret = PICA_start_call(iptr, recommended_dimension(recommended_resolution.width()),
		                      recommended_dimension(recommended_resolution.height()));

		if (ret != PICA_OK)
			emit CallFailed(to, QString(tr("Failed to initiate the call: %1")).arg(ret));

		return;
	}

	call_waiting_c2c_connect = true;
	call_waiting_to = to;
	call_waiting_resolution = recommended_resolution;

	struct PICA_c2c *chan = NULL;

	ret = PICA_new_c2c(active_nodelink, (const unsigned char*)to.constData(), NULL, &chan);

	if (ret != PICA_OK)
	{
		call_waiting_c2c_connect = false;
		emit CallFailed(to, QString(tr("Failed to create the C2C connection for the call: %1")).arg(ret));
	}
}

bool SkyNet::is_call_waiting_for(const QByteArray &peer_id)
{
	if (call_waiting_c2c_connect && call_waiting_to == peer_id)
		return true;

	return false;
}

void SkyNet::continue_start_call()
{
	int ret = PICA_ERRCALLNOTINPROGRESS;
	struct PICA_c2c *iptr;

	/* The wait is over whichever way this goes. Left set, it would start a
	   call again every time a connection to this peer is established. */
	call_waiting_c2c_connect = false;

	if ((iptr = find_active_chan(call_waiting_to)))
	{
		ret = PICA_start_call(iptr, recommended_dimension(call_waiting_resolution.width()),
		                      recommended_dimension(call_waiting_resolution.height()));
	}

	if (ret != PICA_OK)
		emit CallFailed(call_waiting_to, QString(tr("Failed to initiate the call: %1")).arg(ret));
}

void SkyNet::flush_queues(QByteArray to)
{
	struct PICA_c2c *chan;
	int ret;

	if (self_aware && (msgqueues.contains(to) || sndfilequeues.contains(to)))
	{
		qDebug() << "flushing " << to << " message queue\n";

		if ((chan = find_active_chan(to)))
		{
			/////// messages
			while( !msgqueues[to].empty() )
			{
				ret = PICA_send_msg(chan, msgqueues[to].first().toUtf8().data(), msgqueues[to].first().toUtf8().size());

				if (ret != PICA_OK)
				{
					emit UnableToDeliver(to, msgqueues[to].first());
					break;
				}

				msgqueues[to].removeFirst();

			}

			if (msgqueues[to].empty())
				msgqueues.remove(to);


			///////// files
			while (!sndfilequeues[to].empty())
			{
				ret = start_sending_file(to, chan, sndfilequeues[to].first());

				if (ret != PICA_OK)
				{
					emit_OutgoingFileIoError(to);
					sndfilequeues[to].removeFirst();
					break;
				}

				sndfilequeues[to].removeFirst();
			}

			if (sndfilequeues[to].empty())
				sndfilequeues.remove(to);
		}
	}
}

struct PICA_c2c * SkyNet::find_active_chan(QByteArray peer_id)
{
	if (!active_nodelink)
		return NULL;

	struct PICA_c2c *iptr = active_nodelink->chan_list_head;

	while(iptr)
	{
		if (iptr->state == PICA_C2C_STATE_ACTIVE && QByteArray((const char*)iptr->peer_id, PICA_ID_SIZE) == peer_id)
			break;

		iptr = iptr->next;
	}

	return iptr;
}

QList<QByteArray> SkyNet::filter_existing_chans(QList<QByteArray> peer_ids)
{
	QList<QByteArray> ret = peer_ids;

	if (!active_nodelink)
		return ret;

	struct PICA_c2c *iptr = active_nodelink->chan_list_head;

	while(iptr)
	{
		if (peer_ids.contains(QByteArray((const char*)iptr->peer_id, PICA_ID_SIZE)))
			ret.removeOne(QByteArray((const char*)iptr->peer_id, PICA_ID_SIZE));

		iptr = iptr->next;
	}

	return ret;
}

void SkyNet::emit_Delivered(QByteArray to)
{
	emit Delivered(to);
}

void SkyNet::emit_MessageReceived(QByteArray from, QString msg)
{
	emit MessageReceived(from, msg);
}

void SkyNet::emit_UnableToDeliver(QByteArray to, QString msg)
{
	emit UnableToDeliver(to, msg);
}

void SkyNet::emit_PeerCertificateReceived(QByteArray peer_id, QString cert_pem, bool *verified)
{
	emit PeerCertificateReceived(peer_id, cert_pem, verified);
}

void SkyNet::emit_IncomingFileRequestReceived(QByteArray peer_id, quint64 file_size, QString filename)
{
	emit IncomingFileRequestReceived(peer_id, file_size, filename);
}

void SkyNet::emit_OutgoingFileRequestAccepted(QByteArray peer_id)
{
	emit OutgoingFileRequestAccepted(peer_id);
}

void SkyNet::emit_OutgoingFileRequestDenied(QByteArray peer_id)
{
	emit OutgoingFileRequestDenied(peer_id);
}

void SkyNet::emit_FileProgress(QByteArray peer_id, quint64 bytes_sent, quint64 bytes_received)
{
	emit FileProgress(peer_id, bytes_sent, bytes_received);
}

void SkyNet::emit_IncomingFilePaused(QByteArray peer_id)
{
	emit IncomingFilePaused(peer_id);
}

void SkyNet::emit_IncomingFileCancelled(QByteArray peer_id)
{
	emit IncomingFileCancelled(peer_id);
}

void SkyNet::emit_IncomingFileIoError(QByteArray peer_id)
{
	emit IncomingFileIoError(peer_id);
}

void SkyNet::emit_IncomingFileResumed(QByteArray peer_id)
{
	emit IncomingFileResumed(peer_id);
}

void SkyNet::emit_OutgoingFilePaused(QByteArray peer_id)
{
	emit OutgoingFilePaused(peer_id);
}

void SkyNet::emit_OutgoingFileCancelled(QByteArray peer_id)
{
	emit OutgoingFileCancelled(peer_id);
}

void SkyNet::emit_OutgoingFileIoError(QByteArray peer_id)
{
	emit OutgoingFileIoError(peer_id);
}

void SkyNet::emit_OutgoingFileResumed(QByteArray peer_id)
{
	emit OutgoingFileResumed(peer_id);
}

void SkyNet::emit_OutgoingFileFinished(QByteArray peer_id)
{
	emit OutgoingFileFinished(peer_id);
}

void SkyNet::emit_IncomingFileFinished(QByteArray peer_id)
{
	emit IncomingFileFinished(peer_id);
}

void SkyNet::emit_c2cClosed(QByteArray peer_id)
{
	emit c2cClosed(peer_id);
}

void SkyNet::emit_MultiloginMessageReceived(quint64 timestamp, QString node_addr, quint16 node_port)
{
	emit MultiloginMessageReceived(timestamp, node_addr, node_port);
}

void SkyNet::emit_ConnectionStatusUpdated(QByteArray peer_id, QString status)
{
	emit ConnectionStatusUpdated(peer_id, status);
}

void SkyNet::emit_CallFailed(QByteArray peer_id, QString reason)
{
	emit CallFailed(peer_id, reason);
}

void SkyNet::emit_IncomingCall(QByteArray from, QSize recommended_resolution)
{
	emit IncomingCall(from, recommended_resolution);
}

void SkyNet::emit_CallAccepted(QByteArray by, QSize recommended_resolution)
{
	emit CallAccepted(by, recommended_resolution);
}

void SkyNet::emit_CallRejected(QByteArray by)
{
	emit CallRejected(by);
}

void SkyNet::emit_CallHungup(QByteArray by)
{
	emit CallHungup(by);
}

void SkyNet::emit_IncomingAudioParams(QByteArray peer_id, QString codec, quint16 sample_rate)
{
	emit IncomingAudioParams(peer_id, codec, sample_rate);
}

void SkyNet::emit_IncomingAudioPacket(QByteArray peer_id, quint16 seq_num, quint32 timestamp, QByteArray data)
{
	emit IncomingAudioPacket(peer_id, seq_num, timestamp, data);
}

void SkyNet::emit_IncomingVideoParams(QByteArray peer_id, QString codec, quint16 width, quint16 height)
{
	emit IncomingVideoParams(peer_id, codec, width, height);
}

void SkyNet::emit_IncomingVideoPacket(QByteArray peer_id, quint16 seq_num, quint32 timestamp, QByteArray data)
{
	emit IncomingVideoPacket(peer_id, seq_num, timestamp, data);
}

void SkyNet::emit_CallMediaTransportChanged(QByteArray peer_id, bool direct_udp, QString ciphersuitename, quint32 max_payload)
{
	emit CallMediaTransportChanged(peer_id, direct_udp, ciphersuitename, max_payload);
}

void SkyNet::emit_CallReceptionReported(QByteArray peer_id, CallReceptionReport report)
{
	emit CallReceptionReported(peer_id, report);
}

//callbacks

void SkyNet::newmsg_cb(const unsigned char *peer_id, const char *msgbuf, unsigned int nb, int type)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	// Dropped. The core acknowledges the message whatever happens here, so
	// for the sender it is delivered and is not sent again.
	if (skynet->is_blacklisted(peer))
		return;

	QString msg = QString::fromUtf8(msgbuf, nb);

	skynet->emit_MessageReceived(peer, msg);
}

void SkyNet::msgok_cb(const unsigned char *peer_id)
{
	skynet->emit_Delivered(QByteArray((const char*)peer_id, PICA_ID_SIZE));
}

void SkyNet::c2c_established_cb(const unsigned char *peer_id, const char *ciphersuitename)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);
	skynet->reset_c2c_reconnect_timeout(peer);
	skynet->emit_ConnectionStatusUpdated(peer, QString("🔐: %1 c2c").arg(ciphersuitename));
	skynet->flush_queues(peer);

	if (skynet->is_call_waiting_for(peer))
	{
		skynet->continue_start_call();
	}
}

void SkyNet::c2c_failed(const unsigned char *peer_id)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	skynet->update_c2c_reconnect_timeout(peer);
	qDebug() << "c2c failed (" << peer.toBase64() << ")\n";
	skynet->emit_ConnectionStatusUpdated(peer, QString(tr("Failed to connect")));

	if (skynet->is_call_waiting_for(peer))
	{
		skynet->emit_CallFailed(peer, QString(tr("Failed to establish the C2C connection to %1")).arg(QString(peer.toBase64())));
		skynet->call_waiting_c2c_connect = false;
	}
}

// Only the connections a node relays to us come through here - a direct one
// does not - so what a blacklisted peer tries over a connection is refused
// again in newmsg_cb(), accept_file_cb() and incoming_call_cb().
int SkyNet::accept_cb(const unsigned char *caller_id)
{
	return !skynet->is_blacklisted(QByteArray((const char*)caller_id, PICA_ID_SIZE));
}

void SkyNet::notfound_cb(const unsigned char *callee_id)
{
	QByteArray peer((const char*)callee_id, PICA_ID_SIZE);

	skynet->update_c2c_reconnect_timeout(peer);
	qDebug() << "not found (" << peer.toBase64() << ")\n";

	if (skynet->is_call_waiting_for(peer))
	{
		skynet->emit_CallFailed(peer, QString(tr("Requested peer was not found online in the Pica Pica network")));
		skynet->call_waiting_c2c_connect = false;
	}
}

void SkyNet::c2c_closed_cb(const unsigned char *peer_id, int reason)
{
	qDebug() << "c2c closed (" << QByteArray((const char*)peer_id, PICA_ID_SIZE).toBase64()
	         << ", error_code =" << reason << ")\n";

	skynet->close_content_file(QByteArray((const char*)peer_id, PICA_ID_SIZE), false);
	skynet->close_content_file(QByteArray((const char*)peer_id, PICA_ID_SIZE), true);
	skynet->emit_c2cClosed(QByteArray((const char*)peer_id, PICA_ID_SIZE));
	skynet->emit_ConnectionStatusUpdated(QByteArray((const char*)peer_id, PICA_ID_SIZE), QString(tr("Disconnected")));
	/* a call carried by this connection cannot continue */
	skynet->call_active_set(false, QByteArray((const char*)peer_id, PICA_ID_SIZE));
}

void SkyNet::nodelist_cb(int type, void *addr_bin, const char *addr_str, unsigned int port)
{
	Nodes::NodeRecord nr = {addr_str, static_cast<quint16>(port)};
	skynet->nodes->Add(nr);
}

int SkyNet::peer_cert_verify_cb(const unsigned char *peer_id, const char *cert_pem, unsigned int nb)
{
	bool verified = true;

	skynet->emit_PeerCertificateReceived(QByteArray((const char*)peer_id, PICA_ID_SIZE), QString::fromLatin1(cert_pem, nb), &verified);

	if (!verified)
		return 0;

	return 1;
}

int SkyNet::accept_file_cb(const unsigned char *peer_id, uint64_t file_size, const char *filename, unsigned int filename_size)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	// the core denies the file
	if (skynet->is_blacklisted(peer))
		return 0;

	skynet->emit_IncomingFileRequestReceived(peer, file_size, QString::fromUtf8(filename, filename_size));

	return 2;//??? accept later code
}

void SkyNet::accepted_file_cb(const unsigned char *peer_id)
{
	qDebug() << "FILE: file was accepted by remote side\n";

	skynet->active_filetransfers_up(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
	skynet->emit_OutgoingFileRequestAccepted(QByteArray((const char *)peer_id, PICA_ID_SIZE));
}

void SkyNet::denied_file_cb(const unsigned char *peer_id)
{
	skynet->emit_OutgoingFileRequestDenied(QByteArray((const char *)peer_id, PICA_ID_SIZE));
}

void SkyNet::file_progress(const unsigned char *peer_id, uint64_t sent, uint64_t received)
{
	qDebug() << "FILE: file progress" << sent << " sent " << received << "received\n";
	skynet->emit_FileProgress(QByteArray((const char *)peer_id, PICA_ID_SIZE), sent, received);
}

void SkyNet::file_control(const unsigned char *peer_id, unsigned int sender_cmd, unsigned int receiver_cmd)
{
	qDebug() << "file_control callback: sender_cmd=" << sender_cmd << ", receiver_cmd=" << receiver_cmd << "\n";


	if (sender_cmd != PICA_PROTO_FILECONTROL_VOID && receiver_cmd == PICA_PROTO_FILECONTROL_VOID)
	{
		switch(sender_cmd)
		{
		case PICA_PROTO_FILECONTROL_PAUSE:
			skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), false);
			skynet->emit_IncomingFilePaused(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;

		case PICA_PROTO_FILECONTROL_RESUME:
			skynet->active_filetransfers_up(QByteArray((const char *)peer_id, PICA_ID_SIZE), false);
			skynet->emit_IncomingFileResumed(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;

		case PICA_PROTO_FILECONTROL_CANCEL:
			skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), false);
			skynet->close_content_file(QByteArray((const char *)peer_id, PICA_ID_SIZE), false);
			skynet->emit_IncomingFileCancelled(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;

		case PICA_PROTO_FILECONTROL_IOERROR:
			skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), false);
			skynet->close_content_file(QByteArray((const char *)peer_id, PICA_ID_SIZE), false);
			skynet->emit_IncomingFileIoError(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;
		}
	}
	else if (sender_cmd == PICA_PROTO_FILECONTROL_VOID && receiver_cmd != PICA_PROTO_FILECONTROL_VOID)
	{
		switch(receiver_cmd)
		{
		case PICA_PROTO_FILECONTROL_PAUSE:
			skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
			skynet->emit_OutgoingFilePaused(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;

		case PICA_PROTO_FILECONTROL_RESUME:
			skynet->active_filetransfers_up(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
			skynet->emit_OutgoingFileResumed(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;

		case PICA_PROTO_FILECONTROL_CANCEL:
			skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
			skynet->close_content_file(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
			skynet->emit_OutgoingFileCancelled(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;

		case PICA_PROTO_FILECONTROL_IOERROR:
			skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
			skynet->close_content_file(QByteArray((const char *)peer_id, PICA_ID_SIZE), true);
			skynet->emit_OutgoingFileIoError(QByteArray((const char *)peer_id, PICA_ID_SIZE));
			break;
		}
	}
}

void SkyNet::file_finished(const unsigned char *peer_id, int sending)
{
	qDebug() << "file_finished callback\n";

	skynet->active_filetransfers_down(QByteArray((const char *)peer_id, PICA_ID_SIZE), sending);
	// the core has closed its copy of the descriptor by now
	skynet->close_content_file(QByteArray((const char *)peer_id, PICA_ID_SIZE), sending);

	if (sending)
		skynet->emit_OutgoingFileFinished(QByteArray((const char *)peer_id, PICA_ID_SIZE));
	else
		skynet->emit_IncomingFileFinished(QByteArray((const char *)peer_id, PICA_ID_SIZE));
}

void SkyNet::c2n_established_cb(struct PICA_c2n *c2n)
{
	skynet->nodelink_activated(c2n);
}

void SkyNet::c2n_failed_cb(struct PICA_c2n *c2n, int error)
{
	skynet->nodelink_failed(c2n, error);
}

void SkyNet::c2n_closed_cb(struct PICA_c2n *c2n, int error)
{
	skynet->nodelink_closed(c2n, error);
}

void SkyNet::listener_error_cb(struct PICA_listener *lst, int errorcode)
{

}

void SkyNet::multilogin_cb(uint64_t timestamp, void *addr_bin, const char *addr_str, uint16_t port)
{
	skynet->emit_MultiloginMessageReceived(timestamp, QString(addr_str), port);
}

void SkyNet::direct_c2c_established_cb(const unsigned char *peer_id, const char *ciphersuitename)
{
	skynet->emit_ConnectionStatusUpdated(QByteArray((const char*)peer_id, PICA_ID_SIZE), QString("🔐: %1 direct c2c").arg(ciphersuitename));
}

void SkyNet::incoming_call_cb(const unsigned char *peer_id, uint16_t width, uint16_t height)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	if (skynet->is_blacklisted(peer))
	{
		// Rejected from inside procmsg_CALLREQ(), which is done with the
		// call once it has called this - the way the core denies a file
		// right after accept_file_cb() has refused it.
		//
		// Not knowing which connection the call came in on, every one to
		// the peer is tried; PICA_reject_call() leaves alone those that
		// are not ringing.
		for (struct PICA_c2c *chan = skynet->active_nodelink ? skynet->active_nodelink->chan_list_head : NULL;
		     chan; chan = chan->next)
		{
			if (memcmp(chan->peer_id, peer_id, PICA_ID_SIZE) == 0)
				PICA_reject_call(chan);
		}

		return;
	}

	skynet->emit_IncomingCall(peer, QSize(width, height));
}

void SkyNet::call_picked_up_cb(const unsigned char *peer_id, uint16_t width, uint16_t height)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	skynet->call_active_set(true, peer);
	skynet->emit_CallAccepted(peer, QSize(width, height));
}

void SkyNet::call_rejected_cb(const unsigned char *peer_id)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	skynet->call_active_set(false, peer);
	skynet->emit_CallRejected(peer);
}

void SkyNet::call_hangup_cb(const unsigned char *peer_id)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);

	skynet->call_active_set(false, peer);
	skynet->emit_CallHungup(peer);
}

void SkyNet::call_audio_params_cb(const unsigned char *peer_id, const char *codec, uint16_t sample_rate)
{
	skynet->emit_IncomingAudioParams(QByteArray((const char*)peer_id, PICA_ID_SIZE), QString::fromLatin1(codec), sample_rate);
}

void SkyNet::call_video_params_cb(const unsigned char *peer_id, const char *codec, uint16_t width, uint16_t height)
{
	skynet->emit_IncomingVideoParams(QByteArray((const char*)peer_id, PICA_ID_SIZE), QString::fromLatin1(codec), width, height);
}

void SkyNet::call_audio_packet_cb(const unsigned char *peer_id, uint16_t seq_num, uint32_t timestamp, uint16_t size, const char *pkt_data)
{
	skynet->emit_IncomingAudioPacket(QByteArray((const char*)peer_id, PICA_ID_SIZE), seq_num, timestamp, QByteArray(pkt_data, size));
}

void SkyNet::call_video_packet_cb(const unsigned char *peer_id, uint16_t seq_num, uint32_t timestamp, uint16_t size, const char *pkt_data)
{
	skynet->emit_IncomingVideoPacket(QByteArray((const char*)peer_id, PICA_ID_SIZE), seq_num, timestamp, QByteArray(pkt_data, size));
}

void SkyNet::call_media_transport_cb(const unsigned char *peer_id, int transport, const char *ciphersuitename, unsigned int max_payload)
{
	QByteArray peer((const char*)peer_id, PICA_ID_SIZE);
	bool direct_udp = (transport == PICA_CALL_TRANSPORT_MEDIAC2C);

	skynet->emit_ConnectionStatusUpdated(peer, direct_udp
	                                     ? QString("🔐: %1 media").arg(ciphersuitename)
	                                     : QString(tr("call media over the c2c connection")));

	skynet->emit_CallMediaTransportChanged(peer, direct_udp,
	                                       ciphersuitename ? QString::fromLatin1(ciphersuitename) : QString(),
	                                       max_payload);
}

void SkyNet::call_reception_report_cb(const unsigned char *peer_id, const struct PICA_call_reception_report *report)
{
	CallReceptionReport r;

	r.periodMs = report->period;
	r.audioReceived = report->audio_received;
	r.audioLost = report->audio_lost;
	r.videoReceived = report->video_received;
	r.videoLost = report->video_lost;
	r.audioOctets = report->audio_octets;
	r.videoOctets = report->video_octets;
	r.queuingDelayMs = report->queuing_delay == PICA_PROTO_CALL_RECEPTION_REPORT_DELAY_UNKNOWN
	                   ? -1 : report->queuing_delay;

	skynet->emit_CallReceptionReported(QByteArray((const char*)peer_id, PICA_ID_SIZE), r);
}
