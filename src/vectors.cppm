module;

#include <cmath>
#include <format>

export module orbit.vectors;

import orbit.utils;

export class Vec2 {
public:
    double x = 0.0;
    double y = 0.0;

    Vec2() = default;

    Vec2(const double x, const double y) : x(x), y(y) {
    }
};


export class Vec3 {
public:
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    Vec3() = default;

    Vec3(const double x, const double y, const double z) : x(x), y(y), z(z) {
    }

    bool operator==(const Vec3&) const = default;

    bool is_finite() const {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
    }

    Vec3 operator+(const Vec3& v) const {
        return {x + v.x, y + v.y, z + v.z};
    }

    Vec3 operator-(const Vec3& v) const {
        return {x - v.x, y - v.y, z - v.z};
    }

    Vec3 operator*(const double step) const {
        return {x * step, y * step, z * step};
    }

    Vec3 operator/(const double step) const {
        return {x / step, y / step, z / step};
    }

    Vec3& operator+=(const Vec3& v) {
        x += v.x;
        y += v.y;
        z += v.z;
        return *this;
    }

    Vec3& operator-=(const Vec3& v) {
        x -= v.x;
        y -= v.y;
        z -= v.z;
        return *this;
    }

    [[nodiscard]] double length() const {
        return sqrt(x * x + y * y + z * z);
    }

    [[nodiscard]] double dot(const Vec3& v) const {
        return x * v.x + y * v.y + z * v.z;
    }

    [[nodiscard]] str to_string() const {
        return std::format("[{:.2e}, {:.2e}, {:.2e}]", x, y, z);
    }

    [[nodiscard]] str to_exact_string() const {
        return std::format("[{}, {}, {}]", x, y, z);
    }

    [[nodiscard]] Vec2 to_vec2() const {
        return {x, y};
    }

    [[nodiscard]] Vec3 cross(const Vec3& v) const {
        return {y * v.z - z * v.y, z * v.x - x * v.z, x * v.y - y * v.x};
    }
};
