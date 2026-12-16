package net.sourceforge.opencamera.cameracontroller;

import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.DngCreator;
import android.media.Image;
import android.util.Log;

import net.sourceforge.opencamera.MyDebug;

import java.io.IOException;
import java.io.OutputStream;

/** Wrapper class to store DngCreator and Image.
 */
public class RawImage {
    private static final String TAG = "RawImage";

    private final DngCreator dngCreator;
    private final Image image;
    // Kept for Nitida burst processing (the DngCreator doesn't expose them).
    private final CameraCharacteristics characteristics;
    private final CaptureResult captureResult;

    private final RawReaderRef readerRef; // may be null
    private boolean closed;

    public RawImage(DngCreator dngCreator, Image image, CameraCharacteristics characteristics, CaptureResult captureResult) {
        this(dngCreator, image, characteristics, captureResult, null);
    }

    RawImage(DngCreator dngCreator, Image image, CameraCharacteristics characteristics, CaptureResult captureResult, RawReaderRef readerRef) {
        this.readerRef = readerRef;
        if( readerRef != null )
            readerRef.acquire();
        this.dngCreator = dngCreator;
        this.image = image;
        this.characteristics = characteristics;
        this.captureResult = captureResult;
    }

    public Image getImage() {
        return image;
    }

    public CameraCharacteristics getCharacteristics() {
        return characteristics;
    }

    public CaptureResult getCaptureResult() {
        return captureResult;
    }

    /** Writes the dng file to the supplied output.
     */
    public void writeImage(OutputStream dngOutput) throws IOException {
        if( MyDebug.LOG )
            Log.d(TAG, "writeImage");
        try {
            dngCreator.writeImage(dngOutput, image);
        }
        catch(AssertionError e) {
            // have had AssertionError from OnePlus 5 on Google Play; rethrow as an IOException so it's handled
            // in the same way
            MyDebug.logStackTrace(TAG, "failed to write SNG image", e);
            throw new IOException();
        }
        catch(IllegalStateException e) {
            // have had IllegalStateException from Galaxy Note 8 on Google Play; rethrow as an IOException so it's handled
            // in the same way
            MyDebug.logStackTrace(TAG, "failed to write SNG image", e);
            throw new IOException();
        }
    }

    /** Closes the image. Must be called to free up resources when no longer needed. After calling
     *  this method, this object should not be used.
     */
    public void close() {
        if( MyDebug.LOG )
            Log.d(TAG, "close");
        if( closed )
            return;
        closed = true;
        image.close();
        dngCreator.close();
        if( readerRef != null )
            readerRef.release(); // after image.close(): the reader may close now
    }
}
