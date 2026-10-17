#pragma once
#include <cmath>

namespace tahoe {

// Параметры пружины в терминах Apple (WWDC23 «Animate with springs»).
struct SpringParams {
    double response = 0.5;  // секунды: «длительность ощущения»
    double damping = 1.0;   // dampingFraction: 1 — без отскока, < 1 — с отскоком
    bool operator==(const SpringParams&) const = default;
};

// Аналитическая пружина (масса 1): ω₀ = 2π/response, ζ = damping.
// Состояние хранится как смещение от цели в момент последней смены цели + время с тех пор,
// поэтому результат не зависит от частоты кадров. Смена цели/параметров посреди движения
// сохраняет текущие позицию и скорость — анимация перенаправляется без рывка.
class Spring {
public:
    explicit Spring(double value = 0.0) { snap(value); }

    void snap(double value) {
        target_ = pos_ = value;
        vel_ = x0_ = v0_ = t_ = 0;
        resting_ = true;
    }

    void setParams(const SpringParams& p) {
        if (p == params_) return;
        rebase();
        params_ = p;
    }

    void setTarget(double target) {
        if (target == target_) return;
        rebase();
        target_ = target;
        x0_ = pos_ - target_;
        resting_ = false;
    }

    void setTarget(double target, const SpringParams& p) {
        setParams(p);
        setTarget(target);
    }

    // Толчок (например, «отпустили с инерцией»)
    void setVelocity(double v) {
        rebase();
        vel_ = v0_ = v;
        resting_ = false;
    }

    // Порог покоя в единицах значения (для пикселей ~0.05, для долей ~0.001)
    void setEpsilon(double eps) { eps_ = eps; }

    // Возвращает true, пока пружина движется.
    bool step(double dt) {
        if (resting_) return false;
        t_ += dt;
        double x, v;
        evaluate(t_, x, v);
        pos_ = target_ + x;
        vel_ = v;
        double velEps = eps_ * 2.0 * 3.14159265358979 / (params_.response > 1e-4 ? params_.response : 1e-4);
        if (std::abs(x) < eps_ && std::abs(v) < velEps) {
            pos_ = target_;
            vel_ = 0;
            resting_ = true;
        }
        return !resting_;
    }

    double value() const { return pos_; }
    double velocity() const { return vel_; }
    double target() const { return target_; }
    bool resting() const { return resting_; }
    const SpringParams& params() const { return params_; }

private:
    void rebase() {
        x0_ = pos_ - target_;
        v0_ = vel_;
        t_ = 0;
    }

    void evaluate(double t, double& x, double& v) const {
        const double response = params_.response > 1e-4 ? params_.response : 1e-4;
        const double w = 2.0 * 3.14159265358979 / response;
        const double z = params_.damping;
        if (z < 0.9999) {
            // Недодемпфированная: затухающие колебания
            const double wd = w * std::sqrt(1.0 - z * z);
            const double e = std::exp(-z * w * t);
            const double A = x0_;
            const double B = (v0_ + z * w * x0_) / wd;
            const double c = std::cos(wd * t), s = std::sin(wd * t);
            x = e * (A * c + B * s);
            v = e * (-z * w * (A * c + B * s) + (-A * wd * s + B * wd * c));
        } else if (z < 1.0001) {
            // Критическая
            const double e = std::exp(-w * t);
            const double B = v0_ + w * x0_;
            x = e * (x0_ + B * t);
            v = e * (B - w * (x0_ + B * t));
        } else {
            // Передемпфированная
            const double s = std::sqrt(z * z - 1.0);
            const double r1 = -w * (z - s);
            const double r2 = -w * (z + s);
            const double c2 = (v0_ - r1 * x0_) / (r2 - r1);
            const double c1 = x0_ - c2;
            const double e1 = std::exp(r1 * t), e2 = std::exp(r2 * t);
            x = c1 * e1 + c2 * e2;
            v = c1 * r1 * e1 + c2 * r2 * e2;
        }
    }

    SpringParams params_;
    double target_ = 0, pos_ = 0, vel_ = 0;
    double x0_ = 0, v0_ = 0, t_ = 0;
    double eps_ = 0.001;
    bool resting_ = true;
};

} // namespace tahoe
