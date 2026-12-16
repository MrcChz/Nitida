package net.sourceforge.opencamera;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Matrix;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.params.BlackLevelPattern;
import android.hardware.camera2.params.ColorSpaceTransform;
import android.hardware.camera2.params.LensShadingMap;
import android.hardware.camera2.params.RggbChannelVector;
import androidx.exifinterface.media.ExifInterface;
import android.media.Image;
import android.os.Build;
import android.util.Log;
import android.util.Pair;
import android.util.Rational;

import android.preference.PreferenceManager;

import net.sourceforge.opencamera.cameracontroller.RawImage;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/** Turns a Nitida RAW burst into a developed bitmap via the native pipeline. */
public class NitidaProcessor {
    private static final String TAG = "NitidaProcessor";
    /** Debug: when true, the RAW frames of each burst are also written as DNG to
     *  Android/data/<package>/files/nitida-dng/ (used to tune the pipeline on a PC). */
    public static final String SaveDngPreferenceKey = "preference_nitida_save_dng";
    public static final String LookPreferenceKey = "preference_nitida_look";

    // XYZ (D50) -> linear sRGB (D65), Bradford adapted.
    private static final double[] XYZ_D50_TO_SRGB = {
            3.1338561, -1.6168667, -0.4906146,
            -0.9787684, 1.9161415, 0.0334540,
            0.0719453, -0.2289914, 1.4052427};

    /** Returns the developed bitmap, oriented like the pixels of {@code jpeg} (so its EXIF
     *  orientation still applies), or null on failure. Does not close the raws. */
    public static Bitmap process(Context context, List<RawImage> raws, byte[] jpeg, float captureEv) {
        long t0 = System.currentTimeMillis();
        RawImage first = raws.get(0);
        CameraCharacteristics ch = first.getCharacteristics();
        CaptureResult res = first.getCaptureResult();
        Image img0 = first.getImage();
        final int w = img0.getWidth(), h = img0.getHeight();
        final int rowStride = img0.getPlanes()[0].getRowStride();

        ByteBuffer[] buffers = new ByteBuffer[raws.size()];
        for(int i=0;i<raws.size();i++) {
            Image img = raws.get(i).getImage();
            Image.Plane plane = img.getPlanes()[0];
            if( img.getWidth() != w || img.getHeight() != h || plane.getRowStride() != rowStride || plane.getPixelStride() != 2 ) {
                Log.e(TAG, "inconsistent raw frame " + i);
                return null;
            }
            buffers[i] = plane.getBuffer();
        }

        int[] cfa = cfaOf(ch);
        float[] meta = new float[22];
        int k = 0;
        float[] black = blackLevels(ch, res);
        for(int i=0;i<4;i++)
            meta[k++] = black[i];
        Integer white = Build.VERSION.SDK_INT >= Build.VERSION_CODES.P ? res.get(CaptureResult.SENSOR_DYNAMIC_WHITE_LEVEL) : null;
        if( white == null )
            white = ch.get(CameraCharacteristics.SENSOR_INFO_WHITE_LEVEL);
        meta[k++] = white != null ? white : 1023;
        float[] wb = whiteBalance(res);
        for(int i=0;i<3;i++)
            meta[k++] = wb[i];
        float[] ccm = colorMatrix(ch);
        for(int i=0;i<9;i++)
            meta[k++] = ccm[i];
        float[] noise = noiseProfile(res);
        meta[k++] = noise[0];
        meta[k++] = noise[1];
        Integer iso = res.get(CaptureResult.SENSOR_SENSITIVITY);
        Long exposure = res.get(CaptureResult.SENSOR_EXPOSURE_TIME);
        meta[k++] = iso != null ? iso : 100;
        meta[k++] = exposure != null ? exposure / 1.0e9f : 0.01f;
        // Gain the ISP applies after the RAW (100 = none): fold it into the capture EV.
        Integer boost = res.get(CaptureResult.CONTROL_POST_RAW_SENSITIVITY_BOOST);
        if( boost != null && boost > 100 )
            captureEv -= (float)(Math.log(boost / 100.0) / Math.log(2.0));
        meta[k] = captureEv;

        int lsW = 0, lsH = 0;
        float[] ls = null;
        Boolean shadingApplied = ch.get(CameraCharacteristics.SENSOR_INFO_LENS_SHADING_APPLIED);
        LensShadingMap lsm = res.get(CaptureResult.STATISTICS_LENS_SHADING_CORRECTION_MAP);
        if( lsm != null && (shadingApplied == null || !shadingApplied) ) {
            lsW = lsm.getColumnCount();
            lsH = lsm.getRowCount();
            ls = new float[lsW * lsH * 4];
            for(int r=0;r<lsH;r++) {
                for(int c=0;c<lsW;c++) {
                    for(int p=0;p<4;p++) {
                        int channel;
                        switch( cfa[p] ) {
                            case 0: channel = RggbChannelVector.RED; break;
                            case 2: channel = RggbChannelVector.BLUE; break;
                            default: channel = p < 2 ? RggbChannelVector.GREEN_EVEN : RggbChannelVector.GREEN_ODD; break;
                        }
                        ls[(r * lsW + c) * 4 + p] = lsm.getGainFactor(channel, c, r);
                    }
                }
            }
        }
        if( MyDebug.LOG ) {
            Log.d(TAG, "raw " + w + "x" + h + " stride " + rowStride + " frames " + raws.size());
            Log.d(TAG, "cfa " + cfa[0] + cfa[1] + cfa[2] + cfa[3] + " black " + black[0] + " white " + white + " wb " + wb[0] + "," + wb[1] + "," + wb[2]);
            Log.d(TAG, "captureEv " + captureEv + " noise " + noise[0] + " " + noise[1] + " iso " + iso + " exp " + exposure + " shading " + lsW + "x" + lsH + " applied " + shadingApplied);
        }

        float[] zoom = zoomRequest(ch, res, w, h);
        int outW = zoom != null ? (int)zoom[4] : w, outH = zoom != null ? (int)zoom[5] : h;
        Bitmap out = Bitmap.createBitmap(outW, outH, Bitmap.Config.ARGB_8888);
        String log = NitidaNative.processBurst(buffers, rowStride, w, h, cfa, meta, ls, lsW, lsH, null, zoom, lookOf(context), out);
        Log.i(TAG, "native: " + log);
        if( !log.startsWith("ok") ) {
            out.recycle();
            return null;
        }

        int rotation = pixelRotation(res, jpeg);
        if( rotation != 0 ) {
            Matrix m = new Matrix();
            m.postRotate(rotation);
            Bitmap rotated = Bitmap.createBitmap(out, 0, 0, outW, outH, m, true);
            if( rotated != out )
                out.recycle();
            out = rotated;
        }
        Log.i(TAG, "nitida total " + (System.currentTimeMillis() - t0) + " ms, pixel rotation " + rotation);

        SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context);
        if( prefs.getBoolean(SaveDngPreferenceKey, false) ) {
            saveDebug(context, raws, log);
        }
        return out;
    }

    /** Largest upscale the super-resolution renders; beyond it the crop is rendered at 2x and stays smaller. */
    private static final float MAX_SUPER_RES = 2.0f;

    /** The RAW is always the full sensor: the zoom the user chose (zoom ratio and/or crop region)
     *  becomes a crop of the RAW, rendered by multi-frame super-resolution. Null at 1x.
     */
    /** Strength of the look from Settings/Nitida/Style. */
    static float lookOf(Context context) {
        SharedPreferences prefs = PreferenceManager.getDefaultSharedPreferences(context);
        switch( prefs.getString(LookPreferenceKey, "standard") ) {
            case "natural":
                return 0.6f;
            case "vivid":
                return 1.35f;
            default:
                return 1.0f;
        }
    }

    static float[] zoomRequest(CameraCharacteristics ch, CaptureResult res, int w, int h) {
        android.graphics.Rect active = ch.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE);
        if( active == null || active.width() <= 0 )
            return null;
        // Crop region (active-array coordinates); with CONTROL_ZOOM_RATIO it stays the full array.
        float cx = active.width() / 2.0f, cy = active.height() / 2.0f;
        float zoom = 1.0f;
        android.graphics.Rect crop = res.get(CaptureResult.SCALER_CROP_REGION);
        if( crop != null && crop.width() > 0 && crop.height() > 0 ) {
            zoom = Math.min(active.width() / (float)crop.width(), active.height() / (float)crop.height());
            cx = crop.exactCenterX() - active.left;
            cy = crop.exactCenterY() - active.top;
        }
        if( Build.VERSION.SDK_INT >= Build.VERSION_CODES.R ) {
            Float ratio = res.get(CaptureResult.CONTROL_ZOOM_RATIO);
            if( ratio != null && ratio > 0 )
                zoom *= ratio;
        }
        if( zoom < 1.05f )
            return null;
        // Active array -> RAW pixels (the RAW normally is the active array).
        float sx = w / (float)active.width(), sy = h / (float)active.height();
        float cropW = w / zoom, cropH = h / zoom;
        float x0 = Math.max(0, Math.min(w - cropW, cx * sx - cropW / 2));
        float y0 = Math.max(0, Math.min(h - cropH, cy * sy - cropH / 2));
        float scale = Math.min(zoom, MAX_SUPER_RES);
        int outW = ((int)(cropW * scale)) & ~1, outH = ((int)(cropH * scale)) & ~1;
        Log.i(TAG, "zoom " + zoom + " crop " + cropW + "x" + cropH + " at " + x0 + "," + y0 + " -> " + outW + "x" + outH);
        return new float[]{x0, y0, cropW, cropH, outW, outH};
    }

    private static int[] cfaOf(CameraCharacteristics ch) {
        Integer arr = ch.get(CameraCharacteristics.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT);
        int a = arr != null ? arr : CameraCharacteristics.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB;
        switch( a ) {
            case CameraCharacteristics.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG: return new int[]{1, 0, 2, 1};
            case CameraCharacteristics.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GBRG: return new int[]{1, 2, 0, 1};
            case CameraCharacteristics.SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_BGGR: return new int[]{2, 1, 1, 0};
            default: return new int[]{0, 1, 1, 2};
        }
    }

    private static float[] blackLevels(CameraCharacteristics ch, CaptureResult res) {
        float[] out = new float[]{64, 64, 64, 64};
        float[] dyn = Build.VERSION.SDK_INT >= Build.VERSION_CODES.P ? res.get(CaptureResult.SENSOR_DYNAMIC_BLACK_LEVEL) : null;
        if( dyn != null && dyn.length >= 4 ) {
            System.arraycopy(dyn, 0, out, 0, 4);
            return out;
        }
        BlackLevelPattern pattern = ch.get(CameraCharacteristics.SENSOR_BLACK_LEVEL_PATTERN);
        if( pattern != null ) {
            for(int p=0;p<4;p++)
                out[p] = pattern.getOffsetForIndex(p & 1, p >> 1);
        }
        return out;
    }

    private static float[] whiteBalance(CaptureResult res) {
        Rational[] neutral = res.get(CaptureResult.SENSOR_NEUTRAL_COLOR_POINT);
        if( neutral != null && neutral.length >= 3 && neutral[0].floatValue() > 0 && neutral[2].floatValue() > 0 ) {
            float g = neutral[1].floatValue();
            return new float[]{g / neutral[0].floatValue(), 1.0f, g / neutral[2].floatValue()};
        }
        RggbChannelVector gains = res.get(CaptureResult.COLOR_CORRECTION_GAINS);
        if( gains != null ) {
            float g = 0.5f * (gains.getGreenEven() + gains.getGreenOdd());
            return new float[]{gains.getRed() / g, 1.0f, gains.getBlue() / g};
        }
        return new float[]{2.0f, 1.0f, 1.6f};
    }

    /** camera RGB (white balanced) -> linear sRGB, from the forward matrix calibrated for D65. */
    private static float[] colorMatrix(CameraCharacteristics ch) {
        Integer ill1 = ch.get(CameraCharacteristics.SENSOR_REFERENCE_ILLUMINANT1);
        ColorSpaceTransform fm1 = ch.get(CameraCharacteristics.SENSOR_FORWARD_MATRIX1);
        ColorSpaceTransform fm2 = ch.get(CameraCharacteristics.SENSOR_FORWARD_MATRIX2);
        ColorSpaceTransform fm = (ill1 != null && ill1 == CameraCharacteristics.SENSOR_REFERENCE_ILLUMINANT1_D65) || fm2 == null ? fm1 : fm2;
        float[] out = new float[]{1, 0, 0, 0, 1, 0, 0, 0, 1};
        if( fm == null )
            return out;
        double[] f = new double[9];
        for(int r=0;r<3;r++)
            for(int c=0;c<3;c++)
                f[r * 3 + c] = fm.getElement(c, r).doubleValue();
        for(int r=0;r<3;r++)
            for(int c=0;c<3;c++) {
                double acc = 0;
                for(int i=0;i<3;i++)
                    acc += XYZ_D50_TO_SRGB[r * 3 + i] * f[i * 3 + c];
                out[r * 3 + c] = (float)acc;
            }
        return out;
    }

    private static float[] noiseProfile(CaptureResult res) {
        Pair<Double, Double>[] np = res.get(CaptureResult.SENSOR_NOISE_PROFILE);
        if( np == null || np.length == 0 )
            return new float[]{2e-4f, 1e-6f};
        double s = 0, o = 0;
        for(Pair<Double, Double> p : np) {
            s += p.first;
            o += p.second;
        }
        return new float[]{(float)(s / np.length), (float)(o / np.length)};
    }

    /** Clockwise rotation the HAL applied to the JPEG pixels: the requested JPEG orientation
     *  minus whatever was left to the EXIF tag. The raw frames are in sensor orientation. */
    private static int pixelRotation(CaptureResult res, byte[] jpeg) {
        Integer requested = res.get(CaptureResult.JPEG_ORIENTATION);
        if( requested == null || jpeg == null )
            return 0;
        int exifRot = 0;
        try {
            ExifInterface exif = new ExifInterface(new ByteArrayInputStream(jpeg));
            switch( exif.getAttributeInt(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL) ) {
                case ExifInterface.ORIENTATION_ROTATE_90: exifRot = 90; break;
                case ExifInterface.ORIENTATION_ROTATE_180: exifRot = 180; break;
                case ExifInterface.ORIENTATION_ROTATE_270: exifRot = 270; break;
            }
        }
        catch(IOException e) {
            Log.e(TAG, "cannot read jpeg exif", e);
        }
        return ((requested - exifRot) % 360 + 360) % 360;
    }

    private static void saveDebug(Context context, List<RawImage> raws, String log) {
        File dir = new File(context.getExternalFilesDir(null), "nitida-dng");
        if( !dir.exists() && !dir.mkdirs() ) {
            Log.e(TAG, "cannot create " + dir);
            return;
        }
        String stamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
        for(int i=0;i<raws.size();i++) {
            File f = new File(dir, stamp + "_" + i + ".dng");
            try( OutputStream os = new FileOutputStream(f) ) {
                raws.get(i).writeImage(os);
            }
            catch(IOException e) {
                Log.e(TAG, "cannot write " + f, e);
            }
        }
        try( OutputStream os = new FileOutputStream(new File(dir, stamp + ".log")) ) {
            os.write(log.getBytes());
        }
        catch(IOException e) {
            Log.e(TAG, "cannot write log", e);
        }
    }
}
