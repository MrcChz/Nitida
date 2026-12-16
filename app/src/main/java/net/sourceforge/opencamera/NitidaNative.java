package net.sourceforge.opencamera;

import android.graphics.Bitmap;

import java.nio.ByteBuffer;

/** JNI entry point of the native burst pipeline (app/src/main/cpp). */
public class NitidaNative {
    static {
        System.loadLibrary("nitida");
    }

    /** Aligns and merges the RAW frames and develops the result into {@code out}.
     * @param buffers        direct buffers of the RAW_SENSOR planes (16-bit), one per frame
     * @param rowStrideBytes row stride shared by all frames
     * @param cfa            colour (0=R 1=G 2=B) of each 2x2 position, index (y&1)*2+(x&1)
     * @param meta           black[4], white, wb[3], ccm[9], noiseS, noiseO, iso, exposureS, captureEv
     * @param lensShading    lsH*lsW*4 gains (per 2x2 position), or null
     * @param params         wienerC, spatialDenoise, shadowsBoost, contrast, saturation, sharpen, chromaDenoise; or null for defaults
     * @param zoom           null for 1x, else cropX, cropY, cropW, cropH (raw px), outW, outH: the crop is
     *                       rendered by multi-frame super-resolution
     * @param look           strength of the look (Settings/Nitida/Style): 0.6 natural, 1 standard, 1.35 vivid
     * @param out            RGBA_8888 bitmap of the output size (raw size, or outW x outH), in sensor orientation
     * @return "ok ..." with timings, or "error: ..."
     */
    public static native String processBurst(ByteBuffer[] buffers, int rowStrideBytes, int width, int height,
                                             int[] cfa, float[] meta, float[] lensShading, int lsW, int lsH,
                                             float[] params, float[] zoom, float look, Bitmap out);
}
