// JNI bridge for net.sourceforge.opencamera.NitidaNative.
#include <android/bitmap.h>
#include <android/log.h>
#include <jni.h>

#include <string>
#include <vector>

#include "nitida.h"

#define TAG "NitidaNative"

extern "C" JNIEXPORT jstring JNICALL
Java_net_sourceforge_opencamera_NitidaNative_processBurst(JNIEnv *env, jclass, jobjectArray buffers, jint rowStrideBytes,
                                                          jint width, jint height, jintArray jcfa, jfloatArray jmeta,
                                                          jfloatArray jls, jint lsW, jint lsH, jfloatArray jparams,
                                                          jfloatArray jzoom, jfloat look, jobject bitmap) {
    std::string err;
    nitida::RawMeta m;
    m.width = width;
    m.height = height;
    {
        jint *c = env->GetIntArrayElements(jcfa, nullptr);
        for (int i = 0; i < 4; ++i) m.cfa[i] = c[i];
        env->ReleaseIntArrayElements(jcfa, c, JNI_ABORT);
    }
    // meta layout: black[4], white, wb[3], ccm[9], noiseS, noiseO, iso, exposureS, captureEv  (= 22 floats)
    if (env->GetArrayLength(jmeta) < 22) return env->NewStringUTF("error: meta too short");
    {
        jfloat *v = env->GetFloatArrayElements(jmeta, nullptr);
        int k = 0;
        for (int i = 0; i < 4; ++i) m.black[i] = v[k++];
        m.white = v[k++];
        for (int i = 0; i < 3; ++i) m.wb[i] = v[k++];
        for (int i = 0; i < 9; ++i) m.ccm[i] = v[k++];
        m.noiseS = v[k++];
        m.noiseO = v[k++];
        m.iso = v[k++];
        m.exposureS = v[k++];
        m.captureEv = v[k++];
        env->ReleaseFloatArrayElements(jmeta, v, JNI_ABORT);
    }
    if (jls != nullptr && lsW >= 2 && lsH >= 2 && env->GetArrayLength(jls) >= lsW * lsH * 4) {
        jfloat *v = env->GetFloatArrayElements(jls, nullptr);
        m.lsW = lsW;
        m.lsH = lsH;
        m.ls.assign(v, v + (size_t)lsW * lsH * 4);
        env->ReleaseFloatArrayElements(jls, v, JNI_ABORT);
    }
    nitida::Params p;
    if (jparams != nullptr && env->GetArrayLength(jparams) >= 7) {
        jfloat *v = env->GetFloatArrayElements(jparams, nullptr);
        p.wienerC = v[0];
        p.spatialDenoise = v[1];
        p.shadowsBoost = v[2];
        p.contrast = v[3];
        p.saturation = v[4];
        p.sharpen = v[5];
        p.chromaDenoise = v[6];
        if (env->GetArrayLength(jparams) >= 8) p.clarity = v[7];
        env->ReleaseFloatArrayElements(jparams, v, JNI_ABORT);
    }
    nitida::applyLook(p, look);

    const int n = env->GetArrayLength(buffers);
    std::vector<nitida::Frame> frames;
    for (int i = 0; i < n; ++i) {
        jobject buf = env->GetObjectArrayElement(buffers, i);
        auto *data = static_cast<const uint16_t *>(env->GetDirectBufferAddress(buf));
        jlong cap = env->GetDirectBufferCapacity(buf);
        env->DeleteLocalRef(buf);
        if (data == nullptr || cap < (jlong)rowStrideBytes * (height - 1) + width * 2)
            return env->NewStringUTF("error: bad raw buffer");
        frames.push_back({data, rowStrideBytes / 2});
    }

    // Optional zoom: cropX, cropY, cropW, cropH (raw px), outW, outH -> multi-frame super-resolution.
    bool zoomed = false;
    nitida::ZoomRequest zr;
    if (jzoom != nullptr && env->GetArrayLength(jzoom) >= 6) {
        jfloat *z = env->GetFloatArrayElements(jzoom, nullptr);
        zr.cropX = z[0];
        zr.cropY = z[1];
        zr.cropW = z[2];
        zr.cropH = z[3];
        zr.outW = (int)z[4];
        zr.outH = (int)z[5];
        env->ReleaseFloatArrayElements(jzoom, z, JNI_ABORT);
        zoomed = true;
    }
    nitida::Output out;
    if (!(zoomed ? nitida::processBurstZoom(frames, m, p, zr, out) : nitida::processBurst(frames, m, p, out))) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "%s", out.log.c_str());
        return env->NewStringUTF(("error: " + out.log).c_str());
    }

    AndroidBitmapInfo info;
    void *pixels = nullptr;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
        info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || (int)info.width != out.width ||
        (int)info.height != out.height)
        return env->NewStringUTF("error: bitmap must be RGBA_8888 of output size");
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS)
        return env->NewStringUTF("error: lockPixels");
    for (int y = 0; y < out.height; ++y) {
        auto *dst = reinterpret_cast<uint8_t *>(pixels) + (size_t)y * info.stride;
        const uint8_t *src = out.rgb.data() + (size_t)y * out.width * 3;
        for (int x = 0; x < out.width; ++x) {
            dst[4 * x] = src[3 * x];
            dst[4 * x + 1] = src[3 * x + 1];
            dst[4 * x + 2] = src[3 * x + 2];
            dst[4 * x + 3] = 255;
        }
    }
    AndroidBitmap_unlockPixels(env, bitmap);
    __android_log_print(ANDROID_LOG_INFO, TAG, "%s", out.log.c_str());
    return env->NewStringUTF(("ok ref=" + std::to_string(out.refIndex) + "\n" + out.log).c_str());
}
