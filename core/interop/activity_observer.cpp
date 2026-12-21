// Installs the read-only Java inbound observer and receives bounded copied data.
// Native callbacks use their own JNIEnv; they never use render-thread jvm::env.
#include "core/interop/mcapi.h"
#include <atomic>
#include <deque>
#include <mutex>

#ifndef GRINCH_FABRIC_STARTUP
extern "C" const unsigned char grinch_activity_observer[];
extern "C" const unsigned int grinch_activity_observer_size;
#endif

namespace grinch::mc {
namespace {
struct EventQueue {
  std::mutex mutex;
  std::deque<activity::Event> events;
  uint64_t sequence = 1, dropped = 0;
  size_t bytes = 0;
};
EventQueue queue;
std::atomic<bool> accepting{false};
std::atomic<uint64_t> protocolRevision{1};
jclass observer = nullptr;
jmethodID installMethod = nullptr, disableMethod = nullptr, statusMethod = nullptr;
jmethodID connectionMethod = nullptr;
jfieldID channelField = nullptr;
bool failed = false;
size_t cost(const activity::Event& event) { return sizeof(event) + event.light.size() + event.changes.size() * sizeof(int) + event.detail.size(); }
bool clear(JNIEnv* e) { if (!e->ExceptionCheck()) return false; e->ExceptionClear(); return true; }

void JNICALL publish(JNIEnv* e, jclass, jlong revision, jint kind, jint cx, jint cz, jint section, jint auxiliary,
  jdouble x, jdouble y, jdouble z, jbyteArray light, jintArray changes, jstring detail) noexcept {
  if (!accepting.load(std::memory_order_acquire) || kind < 1 || kind > 7) return;
  if ((kind == 1 || kind == 2) && (section < 0 || section >= 128 || !light)) return;
  try {
    activity::Event event;
    event.revision = uint64_t(revision); event.kind = activity::EventKind(kind); event.chunk = {cx, cz};
    event.section = section; event.auxiliary = auxiliary; event.position = {x, y, z}; event.at = nowMs();
    if (!activity::validChunk(event.chunk) || !activity::valid(event.position)) return;
    if (light) {
      int count = e->GetArrayLength(light); if (clear(e) || count != 2048) return;
      event.light.resize(2048); e->GetByteArrayRegion(light, 0, 2048, reinterpret_cast<jbyte*>(event.light.data())); if (clear(e)) return;
    }
    if (changes) {
      int count = e->GetArrayLength(changes); if (clear(e) || count < 0 || count > 20480 || count % 5 != 0) return;
      event.changes.resize(size_t(count)); e->GetIntArrayRegion(changes, 0, count, reinterpret_cast<jint*>(event.changes.data())); if (clear(e)) return;
    }
    if (detail) {
      if (e->GetStringUTFLength(detail) > 512 || clear(e)) return;
      const char* text = e->GetStringUTFChars(detail, nullptr);
      if (!text) { clear(e); return; }
      try { event.detail = text; } catch (...) { e->ReleaseStringUTFChars(detail, text); throw; }
      e->ReleaseStringUTFChars(detail, text);
    }
    std::lock_guard<std::mutex> lock(queue.mutex);
    if (!accepting.load(std::memory_order_relaxed)) return;
    if (event.revision < protocolRevision.load(std::memory_order_relaxed)) return;
    if (event.kind == activity::EventKind::Reset) {
      protocolRevision.store(event.revision, std::memory_order_release);
      queue.events.clear(); queue.bytes = 0;
    }
    event.sequence = ++queue.sequence;
    size_t bytes = cost(event);
    while (!queue.events.empty() && (queue.events.size() >= 4096 || queue.bytes + bytes > 16 * 1024 * 1024)) {
      queue.dropped = queue.events.front().sequence; queue.bytes -= cost(queue.events.front()); queue.events.pop_front();
    }
    queue.bytes += bytes; queue.events.push_back(std::move(event));
  } catch (...) {
    clear(e);
    try { std::lock_guard<std::mutex> lock(queue.mutex); queue.dropped = ++queue.sequence; } catch (...) { }
  }
}
bool initializeObserver() {
  if (observer) return true;
  if (failed || !jvm::env || !jvm::gClassLoader) return false;
  auto* e = jvm::env;
  jclass existing = jvm::classGlobal("grinch.observe.ActivityObserver");
  if (existing) observer = existing;
#ifndef GRINCH_FABRIC_STARTUP
  else {
    jclass local = e->DefineClass("grinch/observe/ActivityObserver", jvm::gClassLoader,
      reinterpret_cast<const jbyte*>(grinch_activity_observer), jsize(grinch_activity_observer_size));
    if (clear(e) || !local) { failed = true; dlogf("activity: observer class could not be defined"); return false; }
    observer = (jclass)e->NewGlobalRef(local); e->DeleteLocalRef(local);
  }
#endif
  if (!observer) { clear(e); failed = true; return false; }
  JNINativeMethod native[] = {{const_cast<char*>("publish"), const_cast<char*>("(JIIIIIDDD[B[ILjava/lang/String;)V"), reinterpret_cast<void*>(publish)}};
  if (e->RegisterNatives(observer, native, 1) != JNI_OK || clear(e)) { failed = true; observer = nullptr; dlogf("activity: observer native registration failed"); return false; }
  installMethod = e->GetStaticMethodID(observer, "install", "(Ljava/lang/Object;Ljava/lang/Object;)V");
  disableMethod = e->GetStaticMethodID(observer, "disable", "()V");
  statusMethod = e->GetStaticMethodID(observer, "status", "()I");
  jclass listener = jvm::classGlobal(::mc::Cpl::kClass), connection = jvm::classGlobal(::mc::Conn::kClass);
  connectionMethod = listener ? e->GetMethodID(listener, "method_48296", "()Lnet/minecraft/class_2535;") : nullptr;
  channelField = connection ? e->GetFieldID(connection, ::mc::Conn::f_channel, ::mc::Conn::fd_channel) : nullptr;
  if (clear(e) || !installMethod || !disableMethod || !statusMethod || !connectionMethod || !channelField) {
    failed = true; observer = nullptr; dlogf("activity: observer binding unavailable"); return false;
  }
  return true;
}
}
uint64_t activityProtocolRevision() { return protocolRevision.load(std::memory_order_acquire); }
int activityObserverStatus() {
  if (!observer || !statusMethod || !jvm::env) return failed ? -1 : 0;
  int state = jvm::env->CallStaticIntMethod(observer, statusMethod);
  return clear(jvm::env) ? -1 : state;
}
void setActivityObserver(bool enabled) {
  auto* e = jvm::env;
  if (!enabled) {
    accepting.store(false, std::memory_order_release);
    if (e && observer && disableMethod) { e->CallStaticVoidMethod(observer, disableMethod); clear(e); }
    std::lock_guard<std::mutex> lock(queue.mutex); queue.events.clear(); queue.bytes = 0; return;
  }
  if (!e || !initializeObserver()) return;
  if (e->PushLocalFrame(32) != JNI_OK) { clear(e); return; }
  jobject pl = player();
  auto f = e->GetFieldID(jvm::classGlobal(::mc::Lp::kClass), ::mc::Lp::f_connection, ::mc::Lp::fd_connection);
  jobject listener = pl && f ? e->GetObjectField(pl, f) : nullptr;
  jobject connection = listener ? e->CallObjectMethod(listener, connectionMethod) : nullptr;
  jobject channel = connection ? e->GetObjectField(connection, channelField) : nullptr;
  if (!clear(e) && channel) {
    accepting.store(true, std::memory_order_release);
    e->CallStaticVoidMethod(observer, installMethod, channel, connection); clear(e);
  }
  e->PopLocalFrame(nullptr);
}
bool readActivityEvents(uint64_t& cursor, std::vector<activity::Event>& out, bool& gap) {
  out.clear(); gap = false;
  std::lock_guard<std::mutex> lock(queue.mutex);
  if (!cursor) { cursor = queue.sequence; return true; }
  gap = cursor < queue.dropped;
  uint64_t revision = activityProtocolRevision();
  size_t copied = 0;
  for (const auto& event : queue.events) {
    if (event.sequence <= cursor) continue;
    cursor = event.sequence;
    if (event.revision == revision) { copied += cost(event); out.push_back(event); }
    if (out.size() >= 128 || copied >= 512 * 1024) break;
  }
  if (queue.events.empty()) cursor = queue.sequence;
  return true;
}

#ifdef GRINCH_ACTIVITY_OBSERVER_FIXTURE
// These exports exist only in the isolated test DLL, never in grinch-internal.dll.
static uint64_t fixtureCursor = 1;
static std::deque<activity::Event> fixtureEvents;
extern "C" JNIEXPORT void JNICALL Java_ActivityObserverTest_begin(JNIEnv*, jclass) {
  std::lock_guard<std::mutex> lock(queue.mutex);
  queue.events.clear(); queue.bytes = 0; queue.sequence = 1; queue.dropped = 0;
  protocolRevision = 1; fixtureCursor = 1; fixtureEvents.clear(); accepting = true;
}
extern "C" JNIEXPORT void JNICALL Java_grinch_observe_ActivityObserver_publish(JNIEnv* e, jclass c,
  jlong revision, jint kind, jint cx, jint cz, jint section, jint auxiliary, jdouble x, jdouble y, jdouble z,
  jbyteArray light, jintArray changes, jstring detail) {
  publish(e, c, revision, kind, cx, cz, section, auxiliary, x, y, z, light, changes, detail);
}
extern "C" JNIEXPORT jstring JNICALL Java_ActivityObserverTest_take(JNIEnv* e, jclass) {
  if (fixtureEvents.empty()) {
    std::vector<activity::Event> events; bool gap = false;
    readActivityEvents(fixtureCursor, events, gap);
    for (auto& event : events) fixtureEvents.push_back(std::move(event));
  }
  if (fixtureEvents.empty()) return e->NewStringUTF("");
  auto event = std::move(fixtureEvents.front()); fixtureEvents.pop_front();
  std::string out = std::to_string(int(event.kind)) + ":" + std::to_string(event.chunk.x) + ":" + std::to_string(event.chunk.z) + ":" + std::to_string(event.section) + ":" +
    std::to_string(event.light.size()) + ":" + std::to_string(event.light.empty() ? -1 : int(event.light.front())) + ":" + std::to_string(event.changes.size()) + ":" + event.detail;
  return e->NewStringUTF(out.c_str());
}
#endif
} // namespace grinch::mc
