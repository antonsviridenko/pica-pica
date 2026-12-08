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

import android.content.Context;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import android.util.Range;
import android.util.Size;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

// The cameras the NDK's camera API leaves out, through Java's - called from
// pica-client/videoandroid.cpp.
//
// The NDK API only knows cameras with a camera HAL 3 driver; one still on the
// old HAL 1, as on many phones made for Android 8 and before, is not in its
// list at all. The Java API reaches those through the camera service's
// LEGACY mode. VideoDevice captures through FFmpeg, and FFmpeg's
// android_camera demuxer is NDK only, so the pictures are handed over the way
// FFmpeg can take them from anything: written, one I420 frame after another,
// into a socket it reads as rawvideo.
//
// The same camera ids as the NDK's: "0", "1".
public class PicaCamera
{
    private static final String TAG = "PicaCamera";

    // How long start() waits for the camera to open and its session to be
    // set up, which takes a few hundred milliseconds when all is well
    private static final long START_TIMEOUT_MS = 5000;

    // The captures running. Nothing else would hold on to them: the image
    // reader is only weakly referenced while the camera fills it, and could
    // be collected mid-call.
    private static final Set<PicaCamera> running = new HashSet<>();

    private final int fd;
    private final int width;
    private final int height;
    private final HandlerThread thread;
    private final Handler handler;
    private ImageReader reader;
    private CameraDevice camera;
    private CameraCaptureSession session;
    private volatile boolean stopped;

    // Writes one picture to fd as I420, see videoandroid.cpp. False once
    // writing failed: the reading end has been closed.
    private static native boolean writeFrame(int fd, int width, int height,
                                             ByteBuffer y, int yRowStride,
                                             ByteBuffer u, ByteBuffer v,
                                             int uvRowStride, int uvPixelStride);

    private static CameraManager manager(Context context)
    {
        return context.getSystemService(CameraManager.class);
    }

    private static CameraCharacteristics characteristics(Context context, String id)
    {
        try {
            return manager(context).getCameraCharacteristics(id);
        } catch (Exception e) {
            Log.w(TAG, "no characteristics for camera " + id + ": " + e);
            return null;
        }
    }

    public static String[] ids(Context context)
    {
        try {
            return manager(context).getCameraIdList();
        } catch (Exception e) {
            Log.w(TAG, "no camera list: " + e);
            return new String[0];
        }
    }

    // CameraCharacteristics.LENS_FACING: 0 front, 1 back, 2 external - or -1
    // for a camera that is gone or does not say
    public static int facing(Context context, String id)
    {
        CameraCharacteristics c = characteristics(context, id);
        Integer facing = c != null ? c.get(CameraCharacteristics.LENS_FACING) : null;
        return facing != null ? facing : -1;
    }

    // Degrees, or -1
    public static int sensorOrientation(Context context, String id)
    {
        CameraCharacteristics c = characteristics(context, id);
        Integer orientation = c != null ? c.get(CameraCharacteristics.SENSOR_ORIENTATION) : null;
        return orientation != null ? orientation : -1;
    }

    // Three numbers per size the camera delivers YUV_420_888 pictures in:
    // width, height and the fastest it can deliver them at in frames per
    // second, 0 where it does not say
    public static int[] sizes(Context context, String id)
    {
        CameraCharacteristics c = characteristics(context, id);
        StreamConfigurationMap map = c != null ? c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) : null;
        Size[] sizes = map != null ? map.getOutputSizes(ImageFormat.YUV_420_888) : null;

        if (sizes == null)
            return new int[0];

        int[] result = new int[sizes.length * 3];

        for (int i = 0; i < sizes.length; i++) {
            long duration = map.getOutputMinFrameDuration(ImageFormat.YUV_420_888, sizes[i]);
            result[i * 3] = sizes[i].getWidth();
            result[i * 3 + 1] = sizes[i].getHeight();
            result[i * 3 + 2] = duration > 0 ? (int) Math.round(1e9 / duration) : 0;
        }

        return result;
    }

    // The tops of the frame rate ranges auto exposure can be held to: the
    // rates there are to ask for, as for the NDK's cameras
    public static int[] rates(Context context, String id)
    {
        CameraCharacteristics c = characteristics(context, id);
        Range<Integer>[] ranges = c != null ? c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) : null;

        if (ranges == null)
            return new int[0];

        // A loop rather than a stream over Range::getUpper, which D8 cannot
        // convert ("Unexpected type adjustment from java.lang.Comparable")
        Set<Integer> tops = new HashSet<>();

        for (Range<Integer> r : ranges) {
            if (r.getUpper() > 0)
                tops.add(r.getUpper());
        }

        int[] result = new int[tops.size()];
        int i = 0;

        for (int top : tops)
            result[i++] = top;

        return result;
    }

    // Starts capturing from camera id at width x height, auto exposure held
    // to the range whose top is fps where there is one, and writing every
    // picture to fd. fd is this object's from then on, also when it returns
    // null: closed by stop(), which happens by itself once writing to it
    // fails. Null if the camera could not be started.
    public static PicaCamera start(Context context, String id, int width, int height, int fps, int fd)
    {
        PicaCamera capture = new PicaCamera(fd, width, height);

        if (!capture.open(context, id, fps)) {
            capture.stop();
            return null;
        }

        // Not if it has stopped since, by itself: stop() would have taken it
        // out before it was in
        synchronized (running) {
            if (!capture.stopped)
                running.add(capture);
        }

        return capture;
    }

    private PicaCamera(int fd, int width, int height)
    {
        this.fd = fd;
        this.width = width;
        this.height = height;
        thread = new HandlerThread("PicaCamera");
        thread.start();
        handler = new Handler(thread.getLooper());
    }

    private boolean open(Context context, String id, int fps)
    {
        final CountDownLatch done = new CountDownLatch(1);
        final boolean[] ok = { false };
        final Range<Integer> range = fpsRange(context, id, fps);

        reader = ImageReader.newInstance(width, height, ImageFormat.YUV_420_888, 3);
        reader.setOnImageAvailableListener(r -> deliver(r), handler);

        try {
            manager(context).openCamera(id, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice device)
                {
                    // start() may have given up on it already
                    if (!adopt(device)) {
                        done.countDown();
                        return;
                    }
                    try {
                        device.createCaptureSession(Arrays.asList(reader.getSurface()),
                                                    new CameraCaptureSession.StateCallback() {
                            @Override
                            public void onConfigured(CameraCaptureSession s)
                            {
                                if (!adopt(s)) {
                                    done.countDown();
                                    return;
                                }
                                try {
                                    CaptureRequest.Builder request =
                                            device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
                                    request.addTarget(reader.getSurface());
                                    if (range != null)
                                        request.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, range);
                                    s.setRepeatingRequest(request.build(), null, handler);
                                    ok[0] = true;
                                } catch (Exception e) {
                                    Log.w(TAG, "could not start capturing: " + e);
                                }
                                done.countDown();
                            }

                            @Override
                            public void onConfigureFailed(CameraCaptureSession s)
                            {
                                Log.w(TAG, "capture session not configured");
                                done.countDown();
                            }
                        }, handler);
                    } catch (CameraAccessException e) {
                        Log.w(TAG, "no capture session: " + e);
                        done.countDown();
                    }
                }

                @Override
                public void onDisconnected(CameraDevice device)
                {
                    adopt(device);
                    done.countDown();
                    stop();
                }

                @Override
                public void onError(CameraDevice device, int error)
                {
                    Log.w(TAG, "camera " + id + " error " + error);
                    adopt(device);
                    done.countDown();
                    stop();
                }
            }, handler);
        } catch (Exception e) {
            // SecurityException among them, without the camera permission
            Log.w(TAG, "could not open camera " + id + ": " + e);
            return false;
        }

        try {
            if (!done.await(START_TIMEOUT_MS, TimeUnit.MILLISECONDS))
                Log.w(TAG, "camera " + id + " took too long to start");
        } catch (InterruptedException e) {
            return false;
        }

        return ok[0];
    }

    // The auto exposure range for fps: the narrowest whose top it is, so
    // that the rate is held as close to it as the camera allows
    private static Range<Integer> fpsRange(Context context, String id, int fps)
    {
        CameraCharacteristics c = characteristics(context, id);
        Range<Integer>[] ranges = c != null ? c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) : null;
        Range<Integer> best = null;

        if (ranges == null || fps <= 0)
            return null;

        for (Range<Integer> r : ranges) {
            if (r.getUpper() == fps && (best == null || r.getLower() > best.getLower()))
                best = r;
        }

        return best;
    }

    // What the camera hands over, kept for stop() to close - or closed at
    // once if stop() has been and gone. False then.
    private synchronized boolean adopt(CameraDevice device)
    {
        if (stopped) {
            device.close();
            return false;
        }
        camera = device;
        return true;
    }

    private synchronized boolean adopt(CameraCaptureSession s)
    {
        if (stopped) {
            s.close();
            return false;
        }
        session = s;
        return true;
    }

    private void deliver(ImageReader r)
    {
        if (stopped)
            return;

        Image image = r.acquireLatestImage();

        if (image == null)
            return;

        boolean written;

        try {
            Image.Plane[] planes = image.getPlanes();
            written = writeFrame(fd, width, height,
                                 planes[0].getBuffer(), planes[0].getRowStride(),
                                 planes[1].getBuffer(), planes[2].getBuffer(),
                                 planes[1].getRowStride(), planes[1].getPixelStride());
        } finally {
            image.close();
        }

        if (!written)
            stop();
    }

    // Idempotent; on the camera thread or any other
    public synchronized void stop()
    {
        if (stopped)
            return;

        stopped = true;

        if (session != null)
            session.close();
        if (camera != null)
            camera.close();
        if (reader != null)
            reader.close();

        try {
            ParcelFileDescriptor.adoptFd(fd).close();
        } catch (IOException e) {
            Log.w(TAG, "closing the frame socket: " + e);
        }

        thread.quitSafely();

        synchronized (running) {
            running.remove(this);
        }
    }
}
