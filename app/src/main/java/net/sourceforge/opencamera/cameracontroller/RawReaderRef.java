package net.sourceforge.opencamera.cameracontroller;

import android.media.ImageReader;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import net.sourceforge.opencamera.MyDebug;

/** Nitida: keeps the RAW ImageReader open while RawImages from it are still in use.
 *  Closing an ImageReader frees the memory of every Image it produced. When the user left the app
 *  during Nitida processing, the camera was released, the reader closed, and the native burst
 *  processing read freed memory: SIGSEGV in ImageSaver, shot and queued shots lost, debug DNGs
 *  written empty (16 Dec 2026). Now the reader is closed when its last RawImage is closed, or after
 *  FORCE_CLOSE_MS as a safety net against RawImages that are never closed (which would otherwise
 *  keep the reader's buffers, several hundred MB, alive for ever).
 */
public class RawReaderRef {
    private static final String TAG = "RawReaderRef";
    private static final long FORCE_CLOSE_MS = 60_000;

    private final ImageReader reader;
    private int open; // RawImages from this reader not yet closed
    private boolean closeRequested;
    private boolean closed;

    RawReaderRef(ImageReader reader) {
        this.reader = reader;
    }

    synchronized void acquire() {
        open++;
    }

    public synchronized void release() {
        open--;
        if( closeRequested && open <= 0 )
            closeNow("last RawImage closed");
    }

    /** Called where the reader used to be closed directly. */
    synchronized void requestClose() {
        closeRequested = true;
        if( open <= 0 ) {
            closeNow("no RawImage in use");
            return;
        }
        Log.d(TAG, "deferring close of RAW reader: " + open + " RawImage(s) still in use");
        new Handler(Looper.getMainLooper()).postDelayed(() -> {
            synchronized( RawReaderRef.this ) {
                if( !closed ) {
                    Log.e(TAG, "forcing close of RAW reader, " + open + " RawImage(s) never closed");
                    closeNow("timeout");
                }
            }
        }, FORCE_CLOSE_MS);
    }

    private void closeNow(String why) {
        if( closed )
            return;
        closed = true;
        if( MyDebug.LOG )
            Log.d(TAG, "closing RAW reader: " + why);
        reader.close();
    }
}
