/*
	(c) Copyright  2012 - 2027 Anton Sviridenko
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
#ifndef SOUND_H
#define SOUND_H

#include <QObject>
#include <QString>
#include <QVector>
#include <QAtomicInt>
#include <QThread>

// Plays a sound file through the audio system and device the settings select,
// the way TonePlayer plays tones: playFile() blocks the thread it runs on until
// the sound is over, so an instance is meant to live on a QThread of its own.
//
// The static functions play the new message sound on such a thread without
// making the caller wait. They are to be called from the GUI thread.
class Sound : public QObject
{
	Q_OBJECT
public:
	explicit Sound(QObject *parent = nullptr);
	~Sound() override;

	// Starts the new message sound chosen in the settings and returns at once.
	// Does nothing while muted, or while the previous one is still playing -
	// several messages arriving together make one sound.
	static void playNotification();
	static void mute(bool yes);

	// Stops the thread playNotification() plays on. To be called before the
	// application object is gone.
	static void shutdown();

	// Ends a running playFile() early. Safe to call from any thread.
	void stop();

	// Platform playback device name, see TonePlayer::setDeviceName().
	Q_INVOKABLE void setDeviceName(const QString &deviceName);

signals:
	// Emitted at the end of every playFile(), after errorOccurred() if it failed.
	void finishedPlaying();
	void errorOccurred(const QString &err);

public slots:
	// Blocking. Returns false if the file could not be read as a WAV file.
	bool playFile(const QString &sndfile);

private:
	// Reads the file into m_pcm, converted to the format it is played in.
	bool loadFile(const QString &sndfile, QString *error);

	// See TonePlayer for the two ways of getting samples to the speaker.
	void playFFmpeg(const QString &driver);
	void playNative(const QString &api);

	// Either stop(), or the thread is being told to finish.
	bool stopRequested() const;
	void fail(const QString &err);

	QVector<qint16> m_pcm;
	QAtomicInt m_abort;
	QString m_deviceName;

	static bool is_muted;
	static Sound *notificationPlayer;
	static QThread *notificationThread;
	static QAtomicInt notificationPlaying;
};

#endif // SOUND_H
