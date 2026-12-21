#include "internal/internal.h"
#include "core/interop/mcapi.h"

#include <wingdi.h>
#include <exception>

namespace {
void reportFailure(JNIEnv* env, const char* message) {
  if (env->ExceptionCheck()) return;
  jclass error = env->FindClass("java/lang/IllegalStateException");
  if (error) env->ThrowNew(error, message);
}
}

extern "C" JNIEXPORT void JNICALL Java_grinch_fabric_GrinchClient_nativeStart(
    JNIEnv* env, jclass, jobject loader) {
  using namespace grinch::jvm;
  if (attached) return;
  if (!loader || env->GetJavaVM(&vm) != JNI_OK) {
    reportFailure(env, "Grinch could not bind to Fabric's JVM.");
    return;
  }
  jclass loaderClass = env->FindClass("java/lang/ClassLoader");
  if (!loaderClass) return;
  gLoadClass = env->GetMethodID(loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
  if (!gLoadClass) return;
  gClassLoader = env->NewGlobalRef(loader);
  if (!gClassLoader) {
    reportFailure(env, "Grinch could not retain Fabric's class loader.");
    return;
  }
  attached = true;
}

extern "C" JNIEXPORT jint JNICALL Java_grinch_fabric_GrinchClient_nativeFrame(JNIEnv* env, jclass) {
  using namespace grinch::internal;
  if (!grinch::jvm::attached) return static_cast<jint>(PresentStatus::Failed);
  grinch::jvm::env = env;
  try {
    return static_cast<jint>(presentFrame(wglGetCurrentDC()));
  } catch (const std::exception& e) {
    grinch::dlogf("fabric: frame failed: %s", e.what());
    reportFailure(env, "Grinch's native presenter failed. See the debug log.");
  } catch (...) {
    reportFailure(env, "Grinch's native presenter failed.");
  }
  return static_cast<jint>(PresentStatus::Failed);
}

extern "C" JNIEXPORT void JNICALL Java_grinch_fabric_GrinchClient_nativeCameraUpdated(
    JNIEnv* env, jclass, jobject camera) {
  if (!grinch::internal::acceptsInput()) return;
  grinch::jvm::env = env;
  grinch::internal::gameAdapter().updateFreecamCamera(camera);
}

extern "C" JNIEXPORT jboolean JNICALL Java_grinch_fabric_GrinchClient_nativeTurnCamera(
    JNIEnv* env, jclass, jobject entity, jdouble dx, jdouble dy) {
  if (!grinch::internal::acceptsInput()) return JNI_FALSE;
  grinch::jvm::env = env;
  return grinch::internal::gameAdapter().turnFreecam(entity, dx, dy) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL Java_grinch_fabric_GrinchClient_nativeStop(JNIEnv* env, jclass) {
  using namespace grinch::jvm;
  if (!attached) return;
  grinch::jvm::env = env;
  try {
    grinch::internal::stopPresentation();
  } catch (...) {
    reportFailure(env, "Grinch's native presenter could not shut down.");
  }
  env->DeleteGlobalRef(gClassLoader);
  gClassLoader = nullptr;
  attached = false;
}
