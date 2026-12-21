#include "core/interop/mcapi.h"
// The isolated observer fixture never accesses a game or defines a JVM agent.
namespace grinch::mc { jobject player() { return nullptr; } }
extern "C" const unsigned char grinch_activity_observer[] = {0};
extern "C" const unsigned int grinch_activity_observer_size = 1;
