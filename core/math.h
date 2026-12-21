// GRINCH math: vectors, matrices, world->screen projection matching Minecraft's camera exactly.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace grinch {

struct Vec2 {
  float x = 0, y = 0;
  Vec2() = default;
  Vec2(float x_, float y_) : x(x_), y(y_) {}
  Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
  Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
  Vec2 operator*(float s) const { return {x * s, y * s}; }
  Vec2 operator/(float s) const { return {x / s, y / s}; }
  Vec2 operator-() const { return {-x, -y}; }
  Vec2& operator+=(const Vec2& o) { x += o.x; y += o.y; return *this; }
  Vec2& operator-=(const Vec2& o) { x -= o.x; y -= o.y; return *this; }
  float dot(const Vec2& o) const { return x * o.x + y * o.y; }
  float length() const { return std::sqrt(x * x + y * y); }
  float lengthSqr() const { return x * x + y * y; }
  Vec2 normalized() const {
    float l = length();
    return l > 1e-8f ? Vec2(x / l, y / l) : Vec2(0, 0);
  }
  Vec2 perp() const { return {-y, x}; }
};

struct Vec3 {
  float x = 0, y = 0, z = 0;
  Vec3() = default;
  Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
  Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
  Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
  Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
  Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
  Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
  Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
  float dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
  Vec3 cross(const Vec3& o) const {
    return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
  }
  float length() const { return std::sqrt(x * x + y * y + z * z); }
  float lengthSqr() const { return x * x + y * y + z * z; }
  float distTo(const Vec3& o) const { return (*this - o).length(); }
  float distToSqr(const Vec3& o) const { return (*this - o).lengthSqr(); }
  Vec3 normalized() const {
    float l = length();
    return l > 1e-8f ? Vec3(x / l, y / l, z / l) : Vec3(0, 0, 0);
  }
};

struct Box3 { Vec3 mn, mx; };

// Column-major 4x4 (OpenGL convention).
struct Vec4; // used as a return type below; defined right after Mat4
struct Mat4 {
  float m[16] = {};
  static Mat4 identity() {
    Mat4 r;
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
  }
  // Perspective projection (same as MC: GameRenderer uses Matrix4f.perspective(fovRad, aspect, 0.05, far)).
  static Mat4 perspective(float fovYRad, float aspect, float zNear, float zFar) {
    Mat4 r;
    float f = 1.0f / std::tan(fovYRad * 0.5f);
    r.m[0] = f / aspect; r.m[5] = f;
    r.m[10] = (zFar + zNear) / (zNear - zFar); r.m[11] = -1.0f;
    r.m[14] = (2.0f * zFar * zNear) / (zNear - zFar);
    return r;
  }
  static Mat4 translate(float tx, float ty, float tz) {
    Mat4 r = identity();
    r.m[12] = tx; r.m[13] = ty; r.m[14] = tz;
    return r;
  }
  Vec4 mul(const Vec4& v) const;
};

struct Vec4 {
  float x = 0, y = 0, z = 0, w = 1;
  Vec4() = default;
  Vec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
};

inline Vec4 Mat4::mul(const Vec4& v) const {
  return {
    m[0]*v.x + m[4]*v.y + m[8]*v.z  + m[12]*v.w,
    m[1]*v.x + m[5]*v.y + m[9]*v.z  + m[13]*v.w,
    m[2]*v.x + m[6]*v.y + m[10]*v.z + m[14]*v.w,
    m[3]*v.x + m[7]*v.y + m[11]*v.z + m[15]*v.w
  };
}

// Minecraft conventions: yaw degrees (0 = +Z/south, 90 = -X/west), pitch positive = looking down.
inline Vec3 mcLookDir(float yawDeg, float pitchDeg) {
  float y = yawDeg * 0.017453292f, p = pitchDeg * 0.017453292f;
  return { -std::sin(y) * std::cos(p), -std::sin(p), std::cos(y) * std::cos(p) };
}

// Builds the view matrix for a camera at `eye` with MC yaw/pitch. Matches MC's world pass:
// MC renders with the camera at the origin looking down -Z; world space = view * translate(-eye).
struct CameraInfo {
  Vec3 eye;
  float yawDeg = 0, pitchDeg = 0;
  float fovYDeg = 70.0f;
  float aspect = 16.0f / 9.0f;
  int screenW = 1920, screenH = 1080;

  Mat4 viewMatrix() const {
    Vec3 f = mcLookDir(yawDeg, pitchDeg).normalized();  // forward
    Vec3 b = f * -1.0f;                                  // back (+Z cam)
    Vec3 r = f.cross(Vec3(0, 1, 0)).normalized();         // right
    Vec3 u = r.cross(f).normalized();                    // up
    Mat4 m = Mat4::identity();
    m.m[0] = r.x; m.m[4] = r.y; m.m[8]  = r.z;
    m.m[1] = u.x; m.m[5] = u.y; m.m[9]  = u.z;
    m.m[2] = b.x; m.m[6] = b.y; m.m[10] = b.z;
    m.m[12] = -r.dot(eye); m.m[13] = -u.dot(eye); m.m[14] = -b.dot(eye);
    return m;
  }
  Mat4 projMatrix() const { return Mat4::perspective(fovYDeg * 0.017453292f, aspect, 0.05f, 8192.0f); }

  // World -> screen. Returns false when behind the camera.
  bool worldToScreen(const Vec3& world, Vec2& out) const {
    Mat4 vp = projMatrix();
    Vec4 view = viewMatrix().mul(Vec4(world.x, world.y, world.z, 1.0f));
    Vec4 clip = vp.mul(view);
    if (clip.w <= 0.0f) return false;
    float nx = clip.x / clip.w, ny = clip.y / clip.w;
    out.x = (nx * 0.5f + 0.5f) * (float)screenW;
    out.y = (1.0f - (ny * 0.5f + 0.5f)) * (float)screenH;
    return true;
  }
  // Distance from the line through the crosshair (for FOV checks); result in degrees.
  float angleTo(const Vec3& world) const {
    Vec3 d = (world - eye).normalized();
    Vec3 f = mcLookDir(yawDeg, pitchDeg).normalized();
    float c = std::max(-1.0f, std::min(1.0f, d.dot(f)));
    return std::acos(c) * 57.29577951f;
  }
};

// Yaw/pitch to look from `from` toward `to` (MC conventions).
inline void anglesTo(const Vec3& from, const Vec3& to, float& yawOut, float& pitchOut) {
  Vec3 d = (to - from);
  float horiz = std::sqrt(d.x * d.x + d.z * d.z);
  yawOut = std::atan2(-d.x, d.z) * 57.29577951f;
  pitchOut = -std::atan2(d.y, horiz) * 57.29577951f;
}

inline float wrapDegrees(float a) {
  a = std::fmod(a + 180.0f, 360.0f);
  if (a < 0) a += 360.0f;
  return a - 180.0f;
}
inline float smoothAngle(float from, float to, float t) {
  return from + wrapDegrees(to - from) * t;
}

} // namespace grinch
