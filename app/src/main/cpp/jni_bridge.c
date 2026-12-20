/*
 * FireMirror Personal - JNI bridge between the ported AirPlay receiver
 * (RPiPlay/UxPlay lib) and the Kotlin app.
 *
 * GNU General Public License version 3 or later.
 */

#include <jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>

#include "airplay/raop.h"
#include "airplay/dnssd.h"
#include "airplay/logger.h"
#include "airplay/stream.h"
#include "third_party/alac/alac.h"
#include "third_party/ed25519/ed25519.h"

#define TAG "FireMirrorNative"

static JavaVM *g_vm = NULL;
static pthread_key_t g_env_key;
static pthread_once_t g_key_once = PTHREAD_ONCE_INIT;

typedef struct {
    raop_t *raop;
    dnssd_t *dnssd;
    jobject listener;              /* global ref */
    jmethodID on_video_config;     /* (byte[] annexB, int w, int h) */
    jmethodID on_video_frame;      /* (byte[] annexB, long ptsUs, boolean idr) */
    jmethodID on_audio_start;      /* (int ct, int spf) */
    jmethodID on_audio_stop;       /* () */
    jmethodID on_audio_frame;      /* (byte[] data, boolean pcm) */
    jmethodID on_audio_flush;      /* () */
    jmethodID on_volume;           /* (float dB) */
    jmethodID on_mirror_start;     /* () */
    jmethodID on_mirror_stop;      /* () */

    pthread_mutex_t audio_lock;
    int audio_ct;
    int audio_spf;
    alac_file *alac;
    unsigned char *alac_in;
    int alac_in_size;
    unsigned char *alac_out;
    int alac_out_size;
} receiver_t;

/* ---------------------------------------------------------------- JNI env per thread */

static void detach_thread(void *env) {
    (void) env;
    if (g_vm) (*g_vm)->DetachCurrentThread(g_vm);
}

static void make_key(void) {
    pthread_key_create(&g_env_key, detach_thread);
}

static JNIEnv *get_env(void) {
    JNIEnv *env = NULL;
    if (!g_vm) return NULL;
    if ((*g_vm)->GetEnv(g_vm, (void **) &env, JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    JavaVMAttachArgs args = { JNI_VERSION_1_6, "airplay-native", NULL };
    if ((*g_vm)->AttachCurrentThread(g_vm, &env, &args) != JNI_OK) {
        return NULL;
    }
    pthread_once(&g_key_once, make_key);
    pthread_setspecific(g_env_key, env);   /* detaches when the native thread exits */
    return env;
}

static void clear_exception(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
}

static jbyteArray to_byte_array(JNIEnv *env, const void *data, int len) {
    jbyteArray arr = (*env)->NewByteArray(env, len);
    if (arr) (*env)->SetByteArrayRegion(env, arr, 0, len, (const jbyte *) data);
    return arr;
}

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void) reserved;
    g_vm = vm;
    return JNI_VERSION_1_6;
}

/* ---------------------------------------------------------------- logging */

static void log_callback(void *cls, int level, const char *msg) {
    (void) cls;
    int prio;
    switch (level) {
        case LOGGER_EMERG: case LOGGER_ALERT: case LOGGER_CRIT: case LOGGER_ERR: prio = ANDROID_LOG_ERROR; break;
        case LOGGER_WARNING: prio = ANDROID_LOG_WARN; break;
        case LOGGER_NOTICE: case LOGGER_INFO: prio = ANDROID_LOG_INFO; break;
        default: prio = ANDROID_LOG_DEBUG; break;
    }
    __android_log_write(prio, TAG, msg);
}

/* ---------------------------------------------------------------- receiver callbacks */

static void cb_video_process(void *cls, raop_ntp_t *ntp, h264_decode_struct *data) {
    (void) ntp;
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env || data->data_len <= 0) return;
    jbyteArray arr = to_byte_array(env, data->data, data->data_len);
    if (!arr) { clear_exception(env); return; }
    if (data->frame_type == 0) {
        (*env)->CallVoidMethod(env, r->listener, r->on_video_config, arr, (jint) data->width, (jint) data->height);
    } else {
        (*env)->CallVoidMethod(env, r->listener, r->on_video_frame, arr, (jlong) data->pts, (jboolean) (data->is_idr != 0));
    }
    clear_exception(env);
    (*env)->DeleteLocalRef(env, arr);
}

/* default ALAC configuration used by AirPlay senders ("96 352 0 16 40 10 14 2 255 0 0 44100") */
static void alac_setup(receiver_t *r, int spf) {
    if (r->alac) {
        alac_free(r->alac);
        r->alac = NULL;
    }
    if (spf <= 0 || spf > 4096) spf = 352;
    alac_file *a = alac_create(16, 2);
    if (!a) return;
    a->setinfo_max_samples_per_frame = spf;
    a->setinfo_7a = 0;
    a->setinfo_sample_size = 16;
    a->setinfo_rice_historymult = 40;
    a->setinfo_rice_initialhistory = 10;
    a->setinfo_rice_kmodifier = 14;
    a->setinfo_7f = 2;
    a->setinfo_80 = 255;
    a->setinfo_82 = 0;
    a->setinfo_86 = 0;
    a->setinfo_8a_rate = 44100;
    alac_allocate_buffers(a);
    r->alac = a;
    free(r->alac_out);
    r->alac_out_size = spf * 4;          /* 16-bit stereo */
    r->alac_out = malloc(r->alac_out_size + 64);
}

static void cb_audio_start(void *cls, int ct, int spf) {
    receiver_t *r = cls;
    pthread_mutex_lock(&r->audio_lock);
    r->audio_ct = ct;
    r->audio_spf = spf;
    if (ct == 2) alac_setup(r, spf);
    pthread_mutex_unlock(&r->audio_lock);

    JNIEnv *env = get_env();
    if (!env) return;
    (*env)->CallVoidMethod(env, r->listener, r->on_audio_start, (jint) ct, (jint) spf);
    clear_exception(env);
}

static void cb_audio_stop(void *cls) {
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env) return;
    (*env)->CallVoidMethod(env, r->listener, r->on_audio_stop);
    clear_exception(env);
}

static void cb_audio_process(void *cls, raop_ntp_t *ntp, aac_decode_struct *data) {
    (void) ntp;
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env || data->data_len <= 0) return;

    jbyteArray arr = NULL;
    jboolean pcm = JNI_FALSE;
    pthread_mutex_lock(&r->audio_lock);
    if (r->audio_ct == 2) {
        if (r->alac && r->alac_out) {
            /* pad the input: the decoder reads ahead a few bytes past the frame */
            if (data->data_len + 64 > r->alac_in_size) {
                free(r->alac_in);
                r->alac_in_size = data->data_len + 64;
                r->alac_in = malloc(r->alac_in_size);
            }
            if (r->alac_in) {
                memset(r->alac_in, 0, r->alac_in_size);
                memcpy(r->alac_in, data->data, data->data_len);
                int out_size = 0;
                alac_decode_frame(r->alac, r->alac_in, r->alac_out, &out_size);
                if (out_size > 0 && out_size <= r->alac_out_size) {
                    arr = to_byte_array(env, r->alac_out, out_size);
                    pcm = JNI_TRUE;
                }
            }
        }
    } else {
        arr = to_byte_array(env, data->data, data->data_len);
    }
    pthread_mutex_unlock(&r->audio_lock);

    if (!arr) { clear_exception(env); return; }
    (*env)->CallVoidMethod(env, r->listener, r->on_audio_frame, arr, pcm);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, arr);
}

static void cb_audio_flush(void *cls) {
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env) return;
    (*env)->CallVoidMethod(env, r->listener, r->on_audio_flush);
    clear_exception(env);
}

static void cb_audio_set_volume(void *cls, float volume) {
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env) return;
    (*env)->CallVoidMethod(env, r->listener, r->on_volume, (jfloat) volume);
    clear_exception(env);
}

static void cb_mirror_start(void *cls) {
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env) return;
    (*env)->CallVoidMethod(env, r->listener, r->on_mirror_start);
    clear_exception(env);
}

static void cb_mirror_stop(void *cls) {
    receiver_t *r = cls;
    JNIEnv *env = get_env();
    if (!env) return;
    (*env)->CallVoidMethod(env, r->listener, r->on_mirror_stop);
    clear_exception(env);
}

static void cb_conn_init(void *cls) {
    (void) cls;
    __android_log_write(ANDROID_LOG_INFO, TAG, "client connected");
}

static void cb_conn_destroy(void *cls) {
    (void) cls;
    __android_log_write(ANDROID_LOG_INFO, TAG, "client connection closed");
}

static void cb_video_flush(void *cls) {
    (void) cls;
}

/* ---------------------------------------------------------------- JNI entry points */

#define JNI_FN(name) Java_com_firemirror_personal_airplay_NativeReceiver_##name

static void destroy_receiver(JNIEnv *env, receiver_t *r) {
    if (!r) return;
    if (r->raop) raop_destroy(r->raop);
    if (r->dnssd) dnssd_destroy(r->dnssd);
    if (r->listener) (*env)->DeleteGlobalRef(env, r->listener);
    if (r->alac) alac_free(r->alac);
    free(r->alac_in);
    free(r->alac_out);
    pthread_mutex_destroy(&r->audio_lock);
    free(r);
}

JNIEXPORT jlong JNICALL
JNI_FN(nativeCreate)(JNIEnv *env, jclass clazz, jobject listener, jstring jname, jbyteArray jhw_addr,
                     jbyteArray jseed, jbyteArray jairplay_txt, jbyteArray jraop_txt, jlong features) {
    (void) clazz;
    receiver_t *r = calloc(1, sizeof(receiver_t));
    if (!r) return 0;
    pthread_mutex_init(&r->audio_lock, NULL);

    r->listener = (*env)->NewGlobalRef(env, listener);
    jclass cls = (*env)->GetObjectClass(env, listener);
    r->on_video_config = (*env)->GetMethodID(env, cls, "onVideoConfig", "([BII)V");
    r->on_video_frame = (*env)->GetMethodID(env, cls, "onVideoFrame", "([BJZ)V");
    r->on_audio_start = (*env)->GetMethodID(env, cls, "onAudioStart", "(II)V");
    r->on_audio_stop = (*env)->GetMethodID(env, cls, "onAudioStop", "()V");
    r->on_audio_frame = (*env)->GetMethodID(env, cls, "onAudioFrame", "([BZ)V");
    r->on_audio_flush = (*env)->GetMethodID(env, cls, "onAudioFlush", "()V");
    r->on_volume = (*env)->GetMethodID(env, cls, "onVolume", "(F)V");
    r->on_mirror_start = (*env)->GetMethodID(env, cls, "onMirrorStart", "()V");
    r->on_mirror_stop = (*env)->GetMethodID(env, cls, "onMirrorStop", "()V");
    (*env)->DeleteLocalRef(env, cls);
    if (!r->on_video_config || !r->on_video_frame || !r->on_audio_start || !r->on_audio_stop ||
        !r->on_audio_frame || !r->on_audio_flush || !r->on_volume || !r->on_mirror_start || !r->on_mirror_stop) {
        clear_exception(env);
        destroy_receiver(env, r);
        return 0;
    }

    const char *name = (*env)->GetStringUTFChars(env, jname, NULL);
    jsize hw_len = (*env)->GetArrayLength(env, jhw_addr);
    jbyte *hw = (*env)->GetByteArrayElements(env, jhw_addr, NULL);
    jsize at_len = (*env)->GetArrayLength(env, jairplay_txt);
    jbyte *at = (*env)->GetByteArrayElements(env, jairplay_txt, NULL);
    jsize rt_len = (*env)->GetArrayLength(env, jraop_txt);
    jbyte *rt = (*env)->GetByteArrayElements(env, jraop_txt, NULL);
    r->dnssd = dnssd_init(name, (const char *) hw, hw_len, (const char *) at, at_len, (const char *) rt, rt_len,
                          (uint64_t) features);
    (*env)->ReleaseByteArrayElements(env, jraop_txt, rt, JNI_ABORT);
    (*env)->ReleaseByteArrayElements(env, jairplay_txt, at, JNI_ABORT);
    (*env)->ReleaseByteArrayElements(env, jhw_addr, hw, JNI_ABORT);
    (*env)->ReleaseStringUTFChars(env, jname, name);

    unsigned char seed[32] = {0};
    if ((*env)->GetArrayLength(env, jseed) != 32) {
        destroy_receiver(env, r);
        return 0;
    }
    (*env)->GetByteArrayRegion(env, jseed, 0, 32, (jbyte *) seed);

    raop_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.cls = r;
    cbs.audio_process = cb_audio_process;
    cbs.video_process = cb_video_process;
    cbs.conn_init = cb_conn_init;
    cbs.conn_destroy = cb_conn_destroy;
    cbs.audio_flush = cb_audio_flush;
    cbs.video_flush = cb_video_flush;
    cbs.audio_set_volume = cb_audio_set_volume;
    cbs.mirror_start = cb_mirror_start;
    cbs.mirror_stop = cb_mirror_stop;
    cbs.audio_start = cb_audio_start;
    cbs.audio_stop = cb_audio_stop;

    r->raop = raop_init(8, &cbs, seed);
    memset(seed, 0, sizeof(seed));
    if (!r->raop || !r->dnssd) {
        destroy_receiver(env, r);
        return 0;
    }
    raop_set_log_callback(r->raop, log_callback, NULL);
    raop_set_log_level(r->raop, LOGGER_INFO);
    raop_set_dnssd(r->raop, r->dnssd);
    return (jlong) (intptr_t) r;
}

JNIEXPORT jint JNICALL
JNI_FN(nativeStart)(JNIEnv *env, jclass clazz, jlong handle, jint port) {
    (void) env; (void) clazz;
    receiver_t *r = (receiver_t *) (intptr_t) handle;
    if (!r) return -1;
    unsigned short p = (unsigned short) port;
    raop_set_port(r->raop, p);
    if (raop_start(r->raop, &p) < 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "could not listen on port %d", port);
        return -1;
    }
    raop_set_port(r->raop, p);
    __android_log_print(ANDROID_LOG_INFO, TAG, "AirPlay RTSP server listening on port %d", p);
    return p;
}

JNIEXPORT void JNICALL
JNI_FN(nativeStop)(JNIEnv *env, jclass clazz, jlong handle) {
    (void) env; (void) clazz;
    receiver_t *r = (receiver_t *) (intptr_t) handle;
    if (r) raop_stop(r->raop);
}

JNIEXPORT void JNICALL
JNI_FN(nativeDisconnectAll)(JNIEnv *env, jclass clazz, jlong handle) {
    (void) env; (void) clazz;
    receiver_t *r = (receiver_t *) (intptr_t) handle;
    if (r) raop_disconnect_all(r->raop);
}

JNIEXPORT void JNICALL
JNI_FN(nativeDestroy)(JNIEnv *env, jclass clazz, jlong handle) {
    (void) clazz;
    destroy_receiver(env, (receiver_t *) (intptr_t) handle);
}

JNIEXPORT jbyteArray JNICALL
JNI_FN(nativePublicKey)(JNIEnv *env, jclass clazz, jbyteArray jseed) {
    (void) clazz;
    if ((*env)->GetArrayLength(env, jseed) != 32) return NULL;
    unsigned char seed[32], pub[32], priv[64];
    (*env)->GetByteArrayRegion(env, jseed, 0, 32, (jbyte *) seed);
    ed25519_create_keypair(pub, priv, seed);
    memset(seed, 0, sizeof(seed));
    memset(priv, 0, sizeof(priv));
    return to_byte_array(env, pub, 32);
}
