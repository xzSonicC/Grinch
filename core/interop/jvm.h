// GRINCH JNI core: attaches to the running JVM and resolves classes through the Knot classloader.
// Production Fabric runtime uses intermediary names (net.minecraft.class_310) loaded by Knot --
// the system classloader knows nothing about them, so we go through the current thread's
// context classloader (Knot sets it on game threads).
#pragma once
#include "core/util.h" // windows.h (HMODULE/GetProcAddress), dlogf
#include <jni.h>
#include <string>
#include <unordered_map>

namespace grinch::jvm {

inline JavaVM* vm = nullptr;
inline JNIEnv* env = nullptr; // valid on the render thread (where our hook runs)
inline bool attached = false;

inline jclass gStringClass = nullptr;
inline jobject gClassLoader = nullptr;   // global ref: Knot ClassLoader
inline jmethodID gLoadClass = nullptr;  // ClassLoader.loadClass(String)Class

inline bool init() {
  if (attached) return true;
  HMODULE jvmDll = GetModuleHandleA("jvm.dll");
  if (!jvmDll) { jvmDll = GetModuleHandleA("java.dll"); if (!jvmDll) return false; }
  using FnGetCreated = jint(JNICALL*)(JavaVM**, jsize, jsize*);
  auto fn = (FnGetCreated)GetProcAddress(jvmDll, "JNI_GetCreatedJavaVMs");
  if (!fn) return false;
  JavaVM* vms[4] = {};
  jsize n = 0;
  if (fn(vms, 4, &n) != JNI_OK || n == 0) return false;
  vm = vms[0];
  // The render thread is a JVM thread; GetEnv yields its JNIEnv.
  if (vm->GetEnv((void**)&env, JNI_VERSION_1_8) != JNI_OK) return false;

  jclass threadClass = env->FindClass("java/lang/Thread");
  if (!threadClass) { env->ExceptionClear(); return false; }
  jmethodID currentThread = env->GetStaticMethodID(threadClass, "currentThread", "()Ljava/lang/Thread;");
  jmethodID getCCL = env->GetMethodID(threadClass, "getContextClassLoader", "()Ljava/lang/ClassLoader;");
  jclass loaderClass = env->FindClass("java/lang/ClassLoader");
  gLoadClass = env->GetMethodID(loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
  if (!currentThread || !getCCL || !gLoadClass) { env->ExceptionClear(); return false; }

  jobject thread = env->CallStaticObjectMethod(threadClass, currentThread);
  jobject cl = env->CallObjectMethod(thread, getCCL);
  if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
  if (!cl) return false;
  gClassLoader = env->NewGlobalRef(cl);
  gStringClass = (jclass)env->NewGlobalRef(env->FindClass("java/lang/String"));
  attached = true;
  return true;
}

// Re-read Thread.currentThread().getContextClassLoader() and swap the cached global
// ref if it changed. During game startup our first attempts may cache the app
// classloader before Knot is installed on the thread; retry paths call this.
inline void refreshClassLoader() {
  if (!attached || !env) return;
  jclass threadClass = env->FindClass("java/lang/Thread");
  if (!threadClass) { env->ExceptionClear(); return; }
  jmethodID currentThread = env->GetStaticMethodID(threadClass, "currentThread", "()Ljava/lang/Thread;");
  jmethodID getCCL = env->GetMethodID(threadClass, "getContextClassLoader", "()Ljava/lang/ClassLoader;");
  if (!currentThread || !getCCL) { env->ExceptionClear(); return; }
  jobject thread = env->CallStaticObjectMethod(threadClass, currentThread);
  jobject cl = thread ? env->CallObjectMethod(thread, getCCL) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
  if (cl && (gClassLoader == nullptr || !env->IsSameObject(cl, gClassLoader))) {
    jobject old = gClassLoader;
    gClassLoader = env->NewGlobalRef(cl);
    if (old) env->DeleteGlobalRef(old);
    dlogf("jvm: context classloader refreshed");
  }
  if (thread) env->DeleteLocalRef(thread);
  if (cl) env->DeleteLocalRef(cl);
}

// Resolve a class through Knot. `name` uses dots. Returns a global ref (never local-ref freed).
inline jclass classGlobal(const char* name) {
  static std::unordered_map<std::string, jclass> cache;
  auto it = cache.find(name);
  if (it != cache.end()) return it->second;
  if (!attached || !gClassLoader) return nullptr;
  jstring js = env->NewStringUTF(name);
  jobject c = env->CallObjectMethod(gClassLoader, gLoadClass, js);
  env->DeleteLocalRef(js);
  if (env->ExceptionCheck()) { env->ExceptionClear(); return nullptr; }
  if (!c) return nullptr;
  jclass g = (jclass)env->NewGlobalRef(c);
  env->DeleteLocalRef(c);
  cache[name] = g;
  return g;
}

inline jstring str(const char* s) { return env->NewStringUTF(s); }
inline std::string toStr(jstring s) {
  if (!s) return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string r = c ? c : "";
  if (c) env->ReleaseStringUTFChars(s, c);
  return r;
}

} // namespace grinch::jvm
