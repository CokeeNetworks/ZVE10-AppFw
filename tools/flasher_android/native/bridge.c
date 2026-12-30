#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern char *astra_run(const uint8_t *, size_t);
extern char *astra_status(void);
extern void astra_free(char *);
extern void astra_cancel(void);

// Connection and local references belong to the synchronous JNI worker only.
static _Thread_local JNIEnv *worker;
static _Thread_local jobject pipe_obj;
static _Thread_local jmethodID exchange_id;

int android_usb(int read, uint8_t *data, int len, int timeout) {
    JNIEnv *e = worker;
    if (!e || !pipe_obj || !exchange_id || len <= 0) return -1;
    jbyteArray bytes = (*e)->NewByteArray(e, len);
    if (!bytes) return -1;
    if (!read) (*e)->SetByteArrayRegion(e, bytes, 0, len, (jbyte *)data);
    jint n = (*e)->CallIntMethod(e, pipe_obj, exchange_id, (jboolean)read, bytes, (jint)timeout);
    if ((*e)->ExceptionCheck(e)) {
        (*e)->ExceptionClear(e);
        n = -1;
    }
    if (read && n > 0 && n <= len) (*e)->GetByteArrayRegion(e, bytes, 0, n, (jbyte *)data);
    (*e)->DeleteLocalRef(e, bytes);
    return n;
}

static jbyteArray output(JNIEnv *e, char *text) {
    if (!text) return NULL;
    size_t n = strlen(text);
    jbyteArray result = (*e)->NewByteArray(e, (jsize)n);
    if (result) (*e)->SetByteArrayRegion(e, result, 0, (jsize)n, (const jbyte *)text);
    astra_free(text);
    return result;
}

JNIEXPORT jbyteArray JNICALL Java_com_astra_flasher_Core_execute(JNIEnv *e, jobject self, jbyteArray input, jobject usb) {
    jsize len = (*e)->GetArrayLength(e, input);
    if (len < 1 || len > 65536) return NULL;
    uint8_t *req = malloc(len);
    if (!req) return NULL;
    (*e)->GetByteArrayRegion(e, input, 0, len, (jbyte *)req);
    worker = e;
    pipe_obj = usb;
    exchange_id = usb ? (*e)->GetMethodID(e, (*e)->GetObjectClass(e, usb), "exchange", "(Z[BI)I") : NULL;
    char *result = (*e)->ExceptionCheck(e) ? NULL : astra_run(req, len);
    worker = NULL;
    pipe_obj = NULL;
    exchange_id = NULL;
    free(req);
    return output(e, result);
}

JNIEXPORT jbyteArray JNICALL Java_com_astra_flasher_Core_snapshot(JNIEnv *e, jobject self) {
    return output(e, astra_status());
}
JNIEXPORT void JNICALL Java_com_astra_flasher_Core_cancel(JNIEnv *e, jobject self) {
    astra_cancel();
}
