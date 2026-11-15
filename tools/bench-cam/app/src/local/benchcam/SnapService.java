package local.benchcam;

import android.Manifest;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CameraMetadata;
import android.hardware.camera2.CaptureFailure;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Log;
import android.util.Range;
import android.util.Size;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.Arrays;

/**
 * Takes one still picture per start request and writes it, with a JSON result, to the app's
 * external files directory, where the host fetches both over adb and deletes them.
 *
 * Request: am start-foreground-service -n local.benchcam/.SnapService -a snap --es id ID [...]
 * Result:  FILES/ID.json (always, when storage is writable) and FILES/ID.jpg (on success).
 *
 * The camera is opened for each request and closed afterwards; nothing runs between requests
 * except a short idle period that keeps the process warm for interval captures.
 */
public final class SnapService extends Service {
    private static final String TAG = "BenchCam";
    private static final String CHANNEL = "benchcam";
    private static final String VERSION = "1.0";
    private static final long IDLE_STOP_MS = 60_000;
    private static final long JOB_TIMEOUT_MS = 20_000;
    private static final long STALE_FILE_MS = 10 * 60_000;
    private static final int MIN_PREVIEW_FRAMES = 5;

    private HandlerThread thread;
    private Handler handler;
    private final ArrayDeque<Intent> queue = new ArrayDeque<Intent>();
    private Job current;

    private final Runnable idleStop = new Runnable() {
        @Override
        public void run() {
            if (current == null && queue.isEmpty()) {
                stopForeground(true);
                stopSelf();
            }
        }
    };

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        thread = new HandlerThread("benchcam");
        thread.start();
        handler = new Handler(thread.getLooper());
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(
                new NotificationChannel(CHANNEL, "Bench camera", NotificationManager.IMPORTANCE_LOW));
    }

    @Override
    public int onStartCommand(final Intent intent, int flags, int startId) {
        Notification notification = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.ic_menu_camera)
                .setContentTitle("Bench camera")
                .setContentText("Capturing on request over USB")
                .build();
        startForeground(1, notification);
        handler.post(new Runnable() {
            @Override
            public void run() {
                handler.removeCallbacks(idleStop);
                if (intent != null && intent.getStringExtra("id") != null) {
                    queue.add(intent);
                }
                pump();
            }
        });
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        thread.quitSafely();
        super.onDestroy();
    }

    private void pump() {
        if (current != null) {
            return;
        }
        Intent next = queue.poll();
        if (next == null) {
            handler.postDelayed(idleStop, IDLE_STOP_MS);
            return;
        }
        current = new Job(next);
        current.start();
    }

    private static int intExtra(Intent intent, String key, int fallback) {
        String value = intent.getStringExtra(key);
        if (value == null || value.isEmpty()) {
            return fallback;
        }
        try {
            return Integer.parseInt(value.trim());
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    private static float floatExtra(Intent intent, String key, float fallback) {
        String value = intent.getStringExtra(key);
        if (value == null || value.isEmpty()) {
            return fallback;
        }
        try {
            return Float.parseFloat(value.trim());
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    private static boolean contains(int[] values, int wanted) {
        if (values != null) {
            for (int value : values) {
                if (value == wanted) {
                    return true;
                }
            }
        }
        return false;
    }

    /** One request. Every method runs on the handler thread. */
    private final class Job {
        private final Intent intent;
        private final String id;
        private final String action;
        private final long started = SystemClock.elapsedRealtime();
        private final JSONObject out = new JSONObject();
        private final JSONArray notes = new JSONArray();

        private File dir;
        private PowerManager.WakeLock wake;
        private CameraCharacteristics chars;
        private CameraDevice device;
        private CameraCaptureSession session;
        private ImageReader jpeg;
        private ImageReader preview;
        private String stage = "init";
        private boolean finished;
        private boolean stillSent;
        private boolean imageSaved;
        private boolean resultSeen;
        private boolean manualExposure;
        private boolean fixedFocus;
        private int afMode = -1;
        private int frames;
        private long previewStarted;

        private final int wantWidth;
        private final int quality;
        private final int rotate;
        private final int ev;
        private final int iso;
        private final long exposureUs;
        private final float focusDiopters;
        private final int settleMs;

        private final Runnable timeout = new Runnable() {
            @Override
            public void run() {
                fail("timeout at stage " + stage);
            }
        };

        Job(Intent intent) {
            this.intent = intent;
            this.id = intent.getStringExtra("id").replaceAll("[^A-Za-z0-9_.-]", "_");
            this.action = intent.getAction() == null ? "snap" : intent.getAction();
            this.wantWidth = intExtra(intent, "width", 0);
            this.quality = Math.max(40, Math.min(100, intExtra(intent, "quality", 90)));
            this.rotate = intExtra(intent, "rotate", -1);
            this.ev = intExtra(intent, "ev", 0);
            this.iso = intExtra(intent, "iso", 0);
            this.exposureUs = intExtra(intent, "exposure_us", 0);
            this.focusDiopters = floatExtra(intent, "focus", -1f);
            this.settleMs = Math.max(200, Math.min(10_000, intExtra(intent, "settle_ms", 2500)));
        }

        void start() {
            PowerManager power = (PowerManager) getSystemService(Context.POWER_SERVICE);
            wake = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "benchcam:job");
            wake.acquire(JOB_TIMEOUT_MS + 5_000);
            handler.postDelayed(timeout, JOB_TIMEOUT_MS);

            dir = getExternalFilesDir(null);
            if (dir == null) {
                Log.e(TAG, id + ": external files directory unavailable (storage locked?)");
                finish(false, "storage unavailable");
                return;
            }
            removeStaleFiles();
            try {
                if ("caps".equals(action)) {
                    out.put("cameras", describeCameras());
                    finish(true, null);
                } else {
                    open();
                }
            } catch (CameraAccessException e) {
                fail("camera access: " + e.getMessage());
            } catch (SecurityException e) {
                fail("camera permission missing");
            } catch (JSONException e) {
                fail("json: " + e.getMessage());
            } catch (RuntimeException e) {
                Log.e(TAG, id + ": unexpected", e);
                fail("unexpected: " + e);
            }
        }

        private void removeStaleFiles() {
            File[] files = dir.listFiles();
            if (files == null) {
                return;
            }
            long now = System.currentTimeMillis();
            for (File file : files) {
                if (now - file.lastModified() > STALE_FILE_MS) {
                    file.delete();
                }
            }
        }

        private JSONArray describeCameras() throws CameraAccessException, JSONException {
            CameraManager manager = (CameraManager) getSystemService(Context.CAMERA_SERVICE);
            JSONArray cameras = new JSONArray();
            for (String cameraId : manager.getCameraIdList()) {
                CameraCharacteristics c = manager.getCameraCharacteristics(cameraId);
                JSONObject o = new JSONObject();
                o.put("id", cameraId);
                o.put("facing", c.get(CameraCharacteristics.LENS_FACING));
                o.put("hardware_level", c.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL));
                o.put("capabilities", Arrays.toString(
                        c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES)));
                o.put("sensor_orientation", c.get(CameraCharacteristics.SENSOR_ORIENTATION));
                o.put("min_focus_diopters",
                        c.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE));
                o.put("af_modes", Arrays.toString(
                        c.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES)));
                o.put("ae_compensation_range",
                        String.valueOf(c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)));
                o.put("ae_compensation_step",
                        String.valueOf(c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)));
                o.put("iso_range",
                        String.valueOf(c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)));
                o.put("exposure_ns_range", String.valueOf(
                        c.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE)));
                StreamConfigurationMap map =
                        c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
                if (map != null) {
                    o.put("jpeg_sizes", Arrays.toString(map.getOutputSizes(ImageFormat.JPEG)));
                }
                cameras.put(o);
            }
            return cameras;
        }

        private void open() throws CameraAccessException, JSONException {
            stage = "open";
            if (checkSelfPermission(Manifest.permission.CAMERA)
                    != PackageManager.PERMISSION_GRANTED) {
                fail("camera permission missing");
                return;
            }
            CameraManager manager = (CameraManager) getSystemService(Context.CAMERA_SERVICE);
            String cameraId = intent.getStringExtra("camera");
            if (cameraId == null || cameraId.isEmpty()) {
                for (String candidate : manager.getCameraIdList()) {
                    Integer facing = manager.getCameraCharacteristics(candidate)
                            .get(CameraCharacteristics.LENS_FACING);
                    if (facing != null && facing == CameraMetadata.LENS_FACING_BACK) {
                        cameraId = candidate;
                        break;
                    }
                }
            }
            if (cameraId == null) {
                fail("no rear camera");
                return;
            }
            out.put("camera", cameraId);
            chars = manager.getCameraCharacteristics(cameraId);
            StreamConfigurationMap map =
                    chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
            if (map == null) {
                fail("no stream configuration");
                return;
            }
            Size still = chooseStill(map.getOutputSizes(ImageFormat.JPEG));
            Size small = choosePreview(map.getOutputSizes(ImageFormat.YUV_420_888), still);
            if (still == null || small == null) {
                fail("no usable output size");
                return;
            }
            out.put("width", still.getWidth());
            out.put("height", still.getHeight());

            jpeg = ImageReader.newInstance(
                    still.getWidth(), still.getHeight(), ImageFormat.JPEG, 2);
            jpeg.setOnImageAvailableListener(new ImageReader.OnImageAvailableListener() {
                @Override
                public void onImageAvailable(ImageReader reader) {
                    save(reader);
                }
            }, handler);
            preview = ImageReader.newInstance(
                    small.getWidth(), small.getHeight(), ImageFormat.YUV_420_888, 2);
            preview.setOnImageAvailableListener(new ImageReader.OnImageAvailableListener() {
                @Override
                public void onImageAvailable(ImageReader reader) {
                    Image image = reader.acquireLatestImage();
                    if (image != null) {
                        image.close();
                    }
                }
            }, handler);

            manager.openCamera(cameraId, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    device = camera;
                    if (finished) {
                        camera.close();
                        return;
                    }
                    configure();
                }

                @Override
                public void onDisconnected(CameraDevice camera) {
                    device = camera;
                    fail("camera disconnected (in use by another app, or access revoked)");
                }

                @Override
                public void onError(CameraDevice camera, int error) {
                    device = camera;
                    fail("camera device error " + error + " at stage " + stage);
                }
            }, handler);
        }

        private Size chooseStill(Size[] sizes) {
            if (sizes == null || sizes.length == 0) {
                return null;
            }
            Size largest = sizes[0];
            Size fit = null;
            for (Size size : sizes) {
                if ((long) size.getWidth() * size.getHeight()
                        > (long) largest.getWidth() * largest.getHeight()) {
                    largest = size;
                }
                // 4:3 only, so that calibrated regions keep their meaning across sizes.
                if (wantWidth > 0 && size.getWidth() >= wantWidth
                        && size.getWidth() * 3 == size.getHeight() * 4
                        && (fit == null || size.getWidth() < fit.getWidth())) {
                    fit = size;
                }
            }
            return fit != null ? fit : largest;
        }

        private Size choosePreview(Size[] sizes, Size still) {
            if (sizes == null || sizes.length == 0 || still == null) {
                return null;
            }
            Size best = null;
            for (Size size : sizes) {
                if (size.getWidth() > 1280 || size.getHeight() > 960) {
                    continue;
                }
                boolean sameAspect =
                        size.getWidth() * still.getHeight() == size.getHeight() * still.getWidth();
                boolean bestSameAspect = best != null
                        && best.getWidth() * still.getHeight()
                                == best.getHeight() * still.getWidth();
                if (best == null
                        || (sameAspect && !bestSameAspect)
                        || (sameAspect == bestSameAspect && size.getWidth() > best.getWidth())) {
                    best = size;
                }
            }
            return best != null ? best : sizes[sizes.length - 1];
        }

        private void configure() {
            stage = "configure";
            try {
                device.createCaptureSession(
                        Arrays.asList(preview.getSurface(), jpeg.getSurface()),
                        new CameraCaptureSession.StateCallback() {
                            @Override
                            public void onConfigured(CameraCaptureSession configured) {
                                session = configured;
                                if (!finished) {
                                    startPreview();
                                }
                            }

                            @Override
                            public void onConfigureFailed(CameraCaptureSession failed) {
                                fail("capture session configuration failed");
                            }
                        },
                        handler);
            } catch (CameraAccessException e) {
                fail("camera access: " + e.getMessage());
            } catch (RuntimeException e) {
                fail("configure: " + e);
            }
        }

        /** Applies exposure and focus settings; records every fallback in notes. */
        private void apply(CaptureRequest.Builder builder, boolean record) {
            builder.set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO);
            builder.set(CaptureRequest.FLASH_MODE, CameraMetadata.FLASH_MODE_OFF);
            int[] capabilities = chars.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES);
            boolean manualSensor = contains(capabilities,
                    CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR);

            if (iso > 0 && exposureUs > 0) {
                if (manualSensor) {
                    manualExposure = true;
                    builder.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF);
                    builder.set(CaptureRequest.SENSOR_SENSITIVITY, iso);
                    builder.set(CaptureRequest.SENSOR_EXPOSURE_TIME, exposureUs * 1000L);
                } else if (record) {
                    notes.put("manual exposure unsupported; auto exposure used");
                }
            }
            if (!manualExposure) {
                builder.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON);
                if (ev != 0) {
                    Range<Integer> range =
                            chars.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE);
                    if (range != null && !(range.getLower() == 0 && range.getUpper() == 0)) {
                        builder.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION,
                                range.clamp(ev));
                    } else if (record) {
                        notes.put("exposure compensation unsupported");
                    }
                }
            }

            int[] afModes = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES);
            Float minFocus = chars.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE);
            boolean canFix = minFocus != null && minFocus > 0f
                    && contains(afModes, CameraMetadata.CONTROL_AF_MODE_OFF);
            if (focusDiopters >= 0f && canFix) {
                fixedFocus = true;
                afMode = CameraMetadata.CONTROL_AF_MODE_OFF;
                builder.set(CaptureRequest.LENS_FOCUS_DISTANCE, Math.min(focusDiopters, minFocus));
            } else {
                if (focusDiopters >= 0f && record) {
                    notes.put("fixed focus unsupported; autofocus used");
                }
                if (contains(afModes, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE)) {
                    afMode = CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE;
                } else if (contains(afModes, CameraMetadata.CONTROL_AF_MODE_AUTO)) {
                    afMode = CameraMetadata.CONTROL_AF_MODE_AUTO;
                } else {
                    afMode = CameraMetadata.CONTROL_AF_MODE_OFF;
                }
            }
            builder.set(CaptureRequest.CONTROL_AF_MODE, afMode);
        }

        private void startPreview() {
            stage = "settle";
            try {
                CaptureRequest.Builder builder =
                        device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
                builder.addTarget(preview.getSurface());
                apply(builder, true);
                previewStarted = SystemClock.elapsedRealtime();
                session.setRepeatingRequest(builder.build(),
                        new CameraCaptureSession.CaptureCallback() {
                            @Override
                            public void onCaptureCompleted(CameraCaptureSession s,
                                    CaptureRequest request, TotalCaptureResult result) {
                                onPreviewFrame(result);
                            }
                        }, handler);
                if (afMode == CameraMetadata.CONTROL_AF_MODE_AUTO) {
                    builder.set(CaptureRequest.CONTROL_AF_TRIGGER,
                            CameraMetadata.CONTROL_AF_TRIGGER_START);
                    session.capture(builder.build(), null, handler);
                }
            } catch (CameraAccessException e) {
                fail("camera access: " + e.getMessage());
            } catch (RuntimeException e) {
                fail("preview: " + e);
            }
        }

        private void onPreviewFrame(TotalCaptureResult result) {
            if (finished || stillSent) {
                return;
            }
            frames++;
            long waited = SystemClock.elapsedRealtime() - previewStarted;
            Integer ae = result.get(CaptureResult.CONTROL_AE_STATE);
            Integer af = result.get(CaptureResult.CONTROL_AF_STATE);
            boolean aeReady = manualExposure || ae == null
                    || ae == CameraMetadata.CONTROL_AE_STATE_CONVERGED
                    || ae == CameraMetadata.CONTROL_AE_STATE_FLASH_REQUIRED
                    || ae == CameraMetadata.CONTROL_AE_STATE_LOCKED;
            boolean afReady = fixedFocus || af == null
                    || afMode == CameraMetadata.CONTROL_AF_MODE_OFF
                    || af == CameraMetadata.CONTROL_AF_STATE_PASSIVE_FOCUSED
                    || af == CameraMetadata.CONTROL_AF_STATE_FOCUSED_LOCKED
                    || (afMode == CameraMetadata.CONTROL_AF_MODE_AUTO
                            && af == CameraMetadata.CONTROL_AF_STATE_NOT_FOCUSED_LOCKED);
            boolean settled = frames >= MIN_PREVIEW_FRAMES && aeReady && afReady;
            if (settled || waited >= settleMs) {
                try {
                    out.put("settled", settled);
                    out.put("settle_ms", waited);
                } catch (JSONException ignored) {
                    // Cannot happen for these value types.
                }
                shoot();
            }
        }

        private void shoot() {
            stage = "still";
            stillSent = true;
            try {
                CaptureRequest.Builder builder =
                        device.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
                builder.addTarget(jpeg.getSurface());
                apply(builder, false);
                Integer sensor = chars.get(CameraCharacteristics.SENSOR_ORIENTATION);
                int orientation = rotate >= 0 ? rotate % 360 : (sensor == null ? 0 : sensor);
                builder.set(CaptureRequest.JPEG_ORIENTATION, orientation);
                builder.set(CaptureRequest.JPEG_QUALITY, (byte) quality);
                out.put("jpeg_orientation", orientation);
                out.put("sensor_orientation", sensor);
                session.capture(builder.build(), new CameraCaptureSession.CaptureCallback() {
                    @Override
                    public void onCaptureCompleted(CameraCaptureSession s,
                            CaptureRequest request, TotalCaptureResult result) {
                        try {
                            out.put("ae_state", result.get(CaptureResult.CONTROL_AE_STATE));
                            out.put("af_state", result.get(CaptureResult.CONTROL_AF_STATE));
                            out.put("iso", result.get(CaptureResult.SENSOR_SENSITIVITY));
                            out.put("exposure_ns", result.get(CaptureResult.SENSOR_EXPOSURE_TIME));
                            out.put("focus_diopters",
                                    result.get(CaptureResult.LENS_FOCUS_DISTANCE));
                        } catch (JSONException ignored) {
                            // Non-finite focus distance: leave the field out.
                        }
                        resultSeen = true;
                        maybeFinish();
                    }

                    @Override
                    public void onCaptureFailed(CameraCaptureSession s, CaptureRequest request,
                            CaptureFailure failure) {
                        fail("still capture failed, reason " + failure.getReason());
                    }
                }, handler);
            } catch (CameraAccessException e) {
                fail("camera access: " + e.getMessage());
            } catch (JSONException e) {
                fail("json: " + e.getMessage());
            } catch (RuntimeException e) {
                fail("still: " + e);
            }
        }

        private void save(ImageReader reader) {
            Image image = reader.acquireNextImage();
            if (image == null) {
                return;
            }
            try {
                if (finished) {
                    return;
                }
                ByteBuffer buffer = image.getPlanes()[0].getBuffer();
                byte[] bytes = new byte[buffer.remaining()];
                buffer.get(bytes);
                File partial = new File(dir, id + ".jpg.part");
                FileOutputStream stream = new FileOutputStream(partial);
                try {
                    stream.write(bytes);
                    stream.getFD().sync();
                } finally {
                    stream.close();
                }
                if (!partial.renameTo(new File(dir, id + ".jpg"))) {
                    fail("rename failed");
                    return;
                }
                out.put("bytes", bytes.length);
                imageSaved = true;
                maybeFinish();
            } catch (IOException e) {
                fail("write: " + e.getMessage());
            } catch (JSONException e) {
                fail("json: " + e.getMessage());
            } finally {
                image.close();
            }
        }

        private void maybeFinish() {
            if (imageSaved && resultSeen) {
                finish(true, null);
            }
        }

        private void fail(String error) {
            finish(false, error);
        }

        private void finish(boolean ok, String error) {
            if (finished) {
                return;
            }
            finished = true;
            handler.removeCallbacks(timeout);
            try {
                if (session != null) {
                    session.close();
                }
            } catch (RuntimeException ignored) {
                // Closing a failed session may throw; the device close below still runs.
            }
            try {
                if (device != null) {
                    device.close();
                }
            } catch (RuntimeException ignored) {
                // Nothing further to release.
            }
            if (jpeg != null) {
                jpeg.close();
            }
            if (preview != null) {
                preview.close();
            }
            if (!ok) {
                Log.e(TAG, id + ": " + error);
                if (dir != null) {
                    new File(dir, id + ".jpg").delete();
                    new File(dir, id + ".jpg.part").delete();
                }
            }
            try {
                out.put("id", id);
                out.put("ok", ok);
                if (error != null) {
                    out.put("error", error);
                }
                out.put("stage", stage);
                out.put("frames", frames);
                out.put("af_mode", afMode);
                out.put("manual_exposure", manualExposure);
                out.put("fixed_focus", fixedFocus);
                out.put("notes", notes);
                out.put("elapsed_ms", SystemClock.elapsedRealtime() - started);
                out.put("app_version", VERSION);
            } catch (JSONException ignored) {
                // Cannot happen for these value types.
            }
            if (dir != null) {
                try {
                    File partial = new File(dir, id + ".json.part");
                    FileOutputStream stream = new FileOutputStream(partial);
                    try {
                        stream.write(out.toString().getBytes(StandardCharsets.UTF_8));
                    } finally {
                        stream.close();
                    }
                    partial.renameTo(new File(dir, id + ".json"));
                } catch (IOException e) {
                    Log.e(TAG, id + ": cannot write result: " + e.getMessage());
                }
            }
            if (wake != null && wake.isHeld()) {
                wake.release();
            }
            current = null;
            pump();
        }
    }
}
