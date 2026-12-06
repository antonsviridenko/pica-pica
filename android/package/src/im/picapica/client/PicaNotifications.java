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
import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Build;

// What the system tray icon does on the desktop, as Android notifications -
// called from PicaSysTray in pica-client/picasystray.cpp:
//
//  - the connection status, shown while an account is logged in, with the
//    flying magpie when connected and the sitting one when not
//  - new messages, shown while there are unread ones, where the tray icon
//    blinks
//
// Tapping either brings the app to the front. Tapping the one for new
// messages also opens the chat they are in, as activating the tray icon does
// on the desktop: the intent carries EXTRA_SHOW_MESSAGES for PicaSysTray to
// find.
public class PicaNotifications
{
    public static final String EXTRA_SHOW_MESSAGES = "im.picapica.client.SHOW_MESSAGES";

    private static final String CHANNEL_STATUS = "status";
    private static final String CHANNEL_MESSAGES = "messages";
    // also PicaService's, whose notification the status is while it runs
    static final int ID_STATUS = 1;
    private static final int ID_MESSAGES = 2;
    private static final int REQUEST_NOTIFICATION_PERMISSION = 0x7069;

    // The channels are what the user sees and switches off in the system
    // settings. Creating one that exists already only updates its name.
    public static void createChannels(Context context, String statusName, String messagesName)
    {
        NotificationManager manager = context.getSystemService(NotificationManager.class);

        NotificationChannel status = new NotificationChannel(CHANNEL_STATUS, statusName,
                                                             NotificationManager.IMPORTANCE_LOW);
        status.setShowBadge(false);
        manager.createNotificationChannel(status);

        manager.createNotificationChannel(new NotificationChannel(CHANNEL_MESSAGES, messagesName,
                                                                  NotificationManager.IMPORTANCE_HIGH));
    }

    // Android 13 and newer show no notifications until the user allows them,
    // and only an activity can ask
    public static void requestPermission(Activity activity)
    {
        if (Build.VERSION.SDK_INT < 33)
            return;

        if (activity.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED)
            activity.requestPermissions(new String[] { Manifest.permission.POST_NOTIFICATIONS },
                                        REQUEST_NOTIFICATION_PERMISSION);
    }

    // The status last shown, for PicaService to start with
    private static String statusTitle = "";
    private static String statusText = "";
    private static boolean statusOnline;

    // Posted with PicaService's id: while the service runs, this updates its
    // notification
    public static void showStatus(Context context, String title, String text, boolean online)
    {
        synchronized (PicaNotifications.class) {
            statusTitle = title;
            statusText = text;
            statusOnline = online;
        }

        notify(context, ID_STATUS, statusNotification(context));
    }

    public static void cancelStatus(Context context)
    {
        context.getSystemService(NotificationManager.class).cancel(ID_STATUS);
    }

    static synchronized Notification statusNotification(Context context)
    {
        return new Notification.Builder(context, CHANNEL_STATUS)
                .setSmallIcon(drawable(context, statusOnline ? "notification_online" : "notification_offline"))
                .setContentTitle(statusTitle)
                .setContentText(statusText)
                .setContentIntent(openApp(context, false))
                .setOngoing(true)
                .setShowWhen(false)
                .build();
    }

    public static void showMessages(Context context, String title, String text)
    {
        Notification notification = new Notification.Builder(context, CHANNEL_MESSAGES)
                .setSmallIcon(drawable(context, "notification_online"))
                .setContentTitle(title)
                .setContentText(text)
                .setContentIntent(openApp(context, true))
                .setAutoCancel(true)
                .setCategory(Notification.CATEGORY_MESSAGE)
                .build();

        notify(context, ID_MESSAGES, notification);
    }

    public static void cancelMessages(Context context)
    {
        context.getSystemService(NotificationManager.class).cancel(ID_MESSAGES);
    }

    public static void cancelAll(Context context)
    {
        context.getSystemService(NotificationManager.class).cancelAll();
    }

    private static void notify(Context context, int id, Notification notification)
    {
        // Without the permission notify() does nothing, and logs it
        context.getSystemService(NotificationManager.class).notify(id, notification);
    }

    // Looked up by name rather than through R, which only exists once Gradle
    // has processed the resources "make apk" copies in
    private static int drawable(Context context, String name)
    {
        return context.getResources().getIdentifier(name, "drawable", context.getPackageName());
    }

    // Brings the running activity to the front rather than starting another
    // one: PicaActivity is singleTop
    private static PendingIntent openApp(Context context, boolean showMessages)
    {
        Intent intent = new Intent(context, PicaActivity.class);
        intent.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        if (showMessages)
            intent.putExtra(EXTRA_SHOW_MESSAGES, true);

        return PendingIntent.getActivity(context, showMessages ? 1 : 0, intent,
                                         PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }
}
