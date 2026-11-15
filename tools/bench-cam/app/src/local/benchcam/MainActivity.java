package local.benchcam;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.widget.TextView;

/** Shows the permission state; asks for the camera permission when it is missing. */
public final class MainActivity extends Activity {
    private TextView text;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        text = new TextView(this);
        text.setPadding(48, 48, 48, 48);
        text.setTextSize(18);
        setContentView(text);
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.CAMERA}, 1);
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        show();
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        show();
    }

    private void show() {
        boolean granted =
                checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED;
        text.setText(
                "Bench Cam\n\nCamera permission: " + (granted ? "granted" : "MISSING")
                        + "\n\nPhotos are taken only on request over USB (adb) and stay on the"
                        + " connected computer. The app has no network access and does not use"
                        + " the microphone.\n\nYou can leave this screen and lock the phone.");
    }
}
