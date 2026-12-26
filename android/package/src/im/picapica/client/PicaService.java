/*
	(c) Copyright  2012 - 2026 Anton Sviridenko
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
package im.picapica.client;

import android.Manifest;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.net.ConnectivityManager;
import android.net.Network;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;

// Keeps pica-client running, and connected, in the background, for as long as
// an account is logged in - called from PicaSysTray in
// pica-client/picasystray.cpp, and from AudioVideoCallController for calls.
//
// Android freezes, and sooner or later kills, an app that is not in front,
// and cuts a sleeping phone's apps off the network (Doze). A foreground
// service is exempt from both, as long as a notification says it is running:
// the connection status notification is that notification.
//
// The service itself does nothing - the connection stays where it is, on
// SkyNet's thread. The one thing it does is notice the phone moving to
// another network, Wi-Fi to mobile data and the like: the node connection is
// gone then, but would only time out minutes later. SkyNet is told to connect
// again at once instead.
//
// During a call the service also holds the microphone and the camera types:
// without them Android hands an app in the background silence from the
// microphone and no camera frames. Those types can only be taken while the
// app is in front, which it is when "Call" or "Answer" is pressed.
public class PicaService extends Service
{
    private static final String TAG = "PicaService";
    private static final String ACTION_STOP = "im.picapica.client.STOP";

    // All of the below is only touched on the main thread, where Android
    // calls the service and where the static methods post their work
    private static final Handler mainThread = new Handler(Looper.getMainLooper());
    private static PicaService running;
    private static boolean started;
    private static boolean inCall;

    private ConnectivityManager.NetworkCallback networkCallback;

    // SkyNet::Reconnect(), registered by PicaSysTray
    private static native void networkChanged();

    // Does nothing if it is running already. Only an app in front may start a
    // foreground service, which it is when an account logs in; once started,
    // it keeps running in the background.
    public static void start(final Context context)
    {
        mainThread.post(() -> {
            if (started)
                return;

            try {
                context.startForegroundService(new Intent(context, PicaService.class));
                started = true;
            } catch (RuntimeException e) {
                // the status notification stays an ordinary one then
                Log.w(TAG, "could not start: " + e);
            }
        });
    }

    // Through onStartCommand() rather than stopService(): a service that is
    // stopped before it has called startForeground() crashes the app, and
    // this may come right after start()
    public static void stop(final Context context)
    {
        mainThread.post(() -> {
            if (!started)
                return;

            started = false;
            inCall = false;
            try {
                context.startService(new Intent(context, PicaService.class).setAction(ACTION_STOP));
            } catch (RuntimeException e) {
                Log.w(TAG, "could not stop: " + e);
            }
        });
    }

    public static void setCall(final boolean call)
    {
        mainThread.post(() -> {
            if (inCall == call)
                return;

            inCall = call;
            if (running != null)
                running.goForeground();
        });
    }

    @Override
    public void onCreate()
    {
        super.onCreate();
        running = this;
        watchNetwork();
    }

    @Override
    public void onDestroy()
    {
        if (networkCallback != null)
            getSystemService(ConnectivityManager.class).unregisterNetworkCallback(networkCallback);

        running = null;
        super.onDestroy();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId)
    {
        // A foreground service has to go foreground, even when it is only
        // started to be stopped
        goForeground();

        // Not started again by Android after the process was killed: with no
        // pica-client to keep connected it would only show a stale status.
        // stopSelf(startId) leaves it running if start() came after stop().
        if (intent == null || ACTION_STOP.equals(intent.getAction()))
            stopSelf(startId);

        return START_NOT_STICKY;
    }

    @Override
    public IBinder onBind(Intent intent)
    {
        return null;
    }

    private void goForeground()
    {
        if (Build.VERSION.SDK_INT < 34) {
            // Before Android 14 a service has all the types its manifest
            // entry lists
            startForeground(PicaNotifications.ID_STATUS, PicaNotifications.statusNotification(this));
            return;
        }

        int types = ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE;
        if (inCall) {
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED)
                types |= ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE;
            if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED)
                types |= ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA;
        }

        try {
            startForeground(PicaNotifications.ID_STATUS, PicaNotifications.statusNotification(this), types);
        } catch (RuntimeException e) {
            // The microphone and camera types refused, the app not being in
            // front: the call goes on, but goes silent in the background
            Log.w(TAG, "foreground types " + types + " refused: " + e);
            startForeground(PicaNotifications.ID_STATUS, PicaNotifications.statusNotification(this),
                            ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        }
    }

    // The default network is the one new connections go over. Its first
    // onAvailable() is the network the service started on; any other one
    // after it means the node connection was made over a network that is no
    // longer the one in use. Losing the network altogether is left alone: the
    // connection fails by itself then, and SkyNet tries again until a network
    // is back - whose onAvailable() saves it the rest of the wait.
    private void watchNetwork()
    {
        networkCallback = new ConnectivityManager.NetworkCallback() {
            private Network current;

            @Override
            public void onAvailable(Network network)
            {
                if (current != null && !current.equals(network))
                    networkChanged();

                current = network;
            }
        };

        try {
            getSystemService(ConnectivityManager.class).registerDefaultNetworkCallback(networkCallback,
                                                                                       mainThread);
        } catch (RuntimeException e) {
            Log.w(TAG, "cannot watch the network: " + e);
            networkCallback = null;
        }
    }
}
