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
import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.audiofx.AcousticEchoCanceler;
import android.os.Build;
import android.util.Log;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

// What the AAudio backend in pica-client/nativeaudio_aaudio.cpp needs and the
// NDK has no API for - all of it AudioManager's:
//
//  - the lists of devices for the settings dialog
//  - the audio mode. The platform's echo cancellation and the earpiece are
//    tuned for MODE_IN_COMMUNICATION, which an app sets for the length of a
//    call; a stream merely opened for voice does not change it
//  - where a call is heard: earpiece, speaker or headset. In communication
//    mode that is the "communication device", chosen here rather than on the
//    stream, and it takes the microphone along with it - a Bluetooth headset
//    is picked up from its own microphone
//  - audio focus, so that music playing when a call starts pauses
//
// Devices are named "<type>" or "<type>/<address>" rather than by
// AudioDeviceInfo ids, which are handed out afresh every time a device
// connects and so would not survive in the settings.
public class PicaAudio
{
    private static final String TAG = "pica-client";

    // Open call streams, both directions. The mode is set with the first and
    // put back with the last.
    private static int callStreams = 0;
    private static int savedMode = AudioManager.MODE_NORMAL;
    private static AudioFocusRequest focusRequest = null;
    private static boolean legacySpeaker = false;
    private static boolean legacySco = false;

    public static boolean hasRecordPermission(Context context)
    {
        return context.checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                == PackageManager.PERMISSION_GRANTED;
    }

    // Whether the device has an echo canceller at all. Opening a stream for
    // voice communication asks for it, but nothing guarantees there is one -
    // the emulator has none, for instance.
    public static boolean echoCancelerAvailable()
    {
        return AcousticEchoCanceler.isAvailable();
    }

    // The types worth offering, by the name they go by in device keys; null
    // for the rest - the telephony uplink, buses of a car head unit, internal
    // echo references and so on, which are no use to choose.
    private static String typeName(int type)
    {
        switch (type)
        {
        case AudioDeviceInfo.TYPE_BUILTIN_EARPIECE: return "earpiece";
        case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER: return "speaker";
        case AudioDeviceInfo.TYPE_BUILTIN_MIC: return "builtin-mic";
        case AudioDeviceInfo.TYPE_WIRED_HEADSET: return "wired-headset";
        case AudioDeviceInfo.TYPE_WIRED_HEADPHONES: return "wired-headphones";
        case AudioDeviceInfo.TYPE_LINE_ANALOG: return "line-analog";
        case AudioDeviceInfo.TYPE_LINE_DIGITAL: return "line-digital";
        case AudioDeviceInfo.TYPE_BLUETOOTH_SCO: return "bluetooth-sco";
        case AudioDeviceInfo.TYPE_BLUETOOTH_A2DP: return "bluetooth-a2dp";
        case AudioDeviceInfo.TYPE_BLE_HEADSET: return "ble-headset";
        case AudioDeviceInfo.TYPE_BLE_SPEAKER: return "ble-speaker";
        case AudioDeviceInfo.TYPE_HEARING_AID: return "hearing-aid";
        case AudioDeviceInfo.TYPE_HDMI: return "hdmi";
        case AudioDeviceInfo.TYPE_DOCK: return "dock";
        case AudioDeviceInfo.TYPE_USB_DEVICE: return "usb-device";
        case AudioDeviceInfo.TYPE_USB_HEADSET: return "usb-headset";
        case AudioDeviceInfo.TYPE_USB_ACCESSORY: return "usb-accessory";
        default: return null;
        }
    }

    // A device's address, which tells two of a type apart - two Bluetooth
    // headsets, say. Android 8.1, which the Qt 5 build runs on, has no
    // getAddress(); devices are told apart by type alone there.
    private static String address(AudioDeviceInfo device)
    {
        if (Build.VERSION.SDK_INT < 28)
            return "";

        String address = device.getAddress();
        return address != null ? address : "";
    }

    private static String deviceKey(AudioDeviceInfo device)
    {
        String type = typeName(device.getType());
        if (type == null)
            return null;

        String address = address(device);
        return address.isEmpty() ? type : type + "/" + address;
    }

    private static AudioManager audioManager(Context context)
    {
        return context.getSystemService(AudioManager.class);
    }

    // Four strings per device: key, type name, product name, address. The
    // human readable name is made up on the C++ side, where the translations
    // are.
    public static String[] listDevices(Context context, boolean input)
    {
        AudioDeviceInfo[] devices = audioManager(context).getDevices(
                input ? AudioManager.GET_DEVICES_INPUTS : AudioManager.GET_DEVICES_OUTPUTS);
        List<String> result = new ArrayList<String>();
        Set<String> seen = new HashSet<String>();

        for (AudioDeviceInfo device : devices)
        {
            String key = deviceKey(device);
            if (key == null || !seen.add(key))
                continue;

            CharSequence product = device.getProductName();
            result.add(key);
            result.add(typeName(device.getType()));
            result.add(product != null ? product.toString() : "");
            result.add(address(device));
        }

        return result.toArray(new String[0]);
    }

    // The AudioDeviceInfo id AAudio wants for a device key, or 0 - which is
    // AAUDIO_UNSPECIFIED - when no such device is connected right now.
    public static int findDeviceId(Context context, String key, boolean input)
    {
        AudioDeviceInfo[] devices = audioManager(context).getDevices(
                input ? AudioManager.GET_DEVICES_INPUTS : AudioManager.GET_DEVICES_OUTPUTS);

        for (AudioDeviceInfo device : devices)
            if (key.equals(deviceKey(device)))
                return device.getId();

        return 0;
    }

    public static synchronized void beginCallStream(Context context)
    {
        if (callStreams++ > 0)
            return;

        AudioManager manager = audioManager(context);

        AudioAttributes attributes = new AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                .build();
        focusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)
                .setAudioAttributes(attributes)
                .build();
        if (manager.requestAudioFocus(focusRequest) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED)
            Log.w(TAG, "audio focus for the call was not granted");

        savedMode = manager.getMode();
        manager.setMode(AudioManager.MODE_IN_COMMUNICATION);
    }

    public static synchronized void endCallStream(Context context)
    {
        if (callStreams == 0 || --callStreams > 0)
            return;

        AudioManager manager = audioManager(context);

        clearRoute(manager);
        manager.setMode(savedMode == AudioManager.MODE_IN_COMMUNICATION
                        ? AudioManager.MODE_NORMAL : savedMode);

        if (focusRequest != null)
        {
            manager.abandonAudioFocusRequest(focusRequest);
            focusRequest = null;
        }
    }

    // Sends the call to the device named by key, or wherever the system
    // routes calls by itself for "default" - the earpiece, unless a headset
    // is connected. A device that is not connected right now counts as
    // "default": better a call on the earpiece than no call.
    public static synchronized void routeCall(Context context, String key)
    {
        if (callStreams == 0)
            return;

        AudioManager manager = audioManager(context);
        clearRoute(manager);

        if (key == null || key.isEmpty() || key.equals("default"))
            return;

        if (Build.VERSION.SDK_INT >= 31)
        {
            AudioDeviceInfo match = null;
            List<AudioDeviceInfo> devices = manager.getAvailableCommunicationDevices();

            for (AudioDeviceInfo device : devices)
                if (key.equals(deviceKey(device)))
                    match = device;

            // A Bluetooth headset is two devices, A2DP for music and SCO (or
            // LE audio) for calls, and only the latter is a communication
            // device. Whichever of them was chosen, the same headset is meant.
            int slash = key.indexOf('/');
            String address = slash >= 0 ? key.substring(slash + 1) : "";
            if (match == null && !address.isEmpty())
                for (AudioDeviceInfo device : devices)
                    if (address.equals(device.getAddress()))
                        match = device;

            if (match == null)
                Log.w(TAG, "call device " + key + " is not available, using the default");
            else if (!manager.setCommunicationDevice(match))
                Log.w(TAG, "could not route the call to " + key);
            return;
        }

        if (key.equals("speaker"))
        {
            manager.setSpeakerphoneOn(true);
            legacySpeaker = true;
        }
        else if (key.startsWith("bluetooth-"))
        {
            manager.startBluetoothSco();
            manager.setBluetoothScoOn(true);
            legacySco = true;
        }
    }

    private static void clearRoute(AudioManager manager)
    {
        if (Build.VERSION.SDK_INT >= 31)
        {
            manager.clearCommunicationDevice();
            return;
        }

        if (legacySpeaker)
        {
            manager.setSpeakerphoneOn(false);
            legacySpeaker = false;
        }
        if (legacySco)
        {
            manager.setBluetoothScoOn(false);
            manager.stopBluetoothSco();
            legacySco = false;
        }
    }
}
