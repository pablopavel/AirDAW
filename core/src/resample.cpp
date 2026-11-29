#include "airdaw/resample.h"
#include <algorithm>
#include <cmath>

namespace airdaw {
static constexpr double kPi = 3.14159265358979323846;

static double besselI0(double x) {
  double sum = 1.0, term = 1.0;
  for (int k = 1; k < 50; ++k) { term *= (x / (2.0 * k)) * (x / (2.0 * k)); sum += term; if (term < 1e-12 * sum) break; }
  return sum;
}

Resampler::Resampler(double inRate, double outRate, int channels) : ratio_(inRate / outRate), ch_(std::max(1, channels)) {
  // cutoff as a fraction of the input's Nyquist: just under the lower of the two Nyquists
  const double fc = 0.95 * std::min(1.0, outRate / inRate);
  half_ = (int)std::ceil(32.0 / fc);
  const double beta = 9.0, i0b = besselI0(beta);
  table_.resize((size_t)half_ * kPhases + 2);
  for (size_t i = 0; i < table_.size(); ++i) {
    const double d = (double)i / kPhases;
    if (d >= half_) { table_[i] = 0.f; continue; }
    const double x = fc * d;
    const double sinc = x < 1e-12 ? 1.0 : std::sin(kPi * x) / (kPi * x);
    const double r = d / half_;
    const double win = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
    table_[i] = (float)(fc * sinc * win);
  }
  w_.resize((size_t)(2 * half_ + 1));
}

float Resampler::kernel(double d) const {
  d = std::fabs(d) * kPhases;
  const size_t i = (size_t)d;
  if (i + 1 >= table_.size()) return 0.f;
  const float f = (float)(d - (double)i);
  return table_[i] + f * (table_[i + 1] - table_[i]);
}

int64_t Resampler::outputFrames(int64_t inFrames) const { return (int64_t)std::ceil((double)inFrames / ratio_ - 1e-9); }

void Resampler::process(const float* in, size_t frames, std::vector<float>& out) {
  buf_.insert(buf_.end(), in, in + frames * (size_t)ch_);
  inTotal_ += (int64_t)frames;
  produce(out, false);
}

void Resampler::finish(std::vector<float>& out) { produce(out, true); }

void Resampler::produce(std::vector<float>& out, bool final) {
  const int64_t want = outputFrames(inTotal_);
  for (;;) {
    if (final ? outK_ >= want : false) break;
    const double x = (double)outK_ * ratio_;
    const int64_t c = (int64_t)std::floor(x);
    const int64_t n0 = c - half_ + 1, n1 = c + half_;
    if (!final && n1 >= inTotal_) break;  // not enough input yet
    const int64_t a = std::max<int64_t>(n0, std::max<int64_t>(0, base_)), b = std::min<int64_t>(n1, inTotal_ - 1);
    const int taps = (int)std::max<int64_t>(0, b - a + 1);
    for (int j = 0; j < taps; ++j) w_[(size_t)j] = kernel(x - (double)(a + j));
    for (int k = 0; k < ch_; ++k) {
      double acc = 0.0;
      const float* p = buf_.data() + (size_t)(a - base_) * (size_t)ch_ + (size_t)k;
      for (int j = 0; j < taps; ++j) acc += (double)p[(size_t)j * (size_t)ch_] * w_[(size_t)j];
      out.push_back((float)acc);
    }
    ++outK_;
    // input the next output no longer needs
    const int64_t keepFrom = (int64_t)std::floor((double)outK_ * ratio_) - half_ + 1;
    if (keepFrom - base_ > 8192) {
      const int64_t drop = std::min<int64_t>(keepFrom - base_, inTotal_ - base_);
      buf_.erase(buf_.begin(), buf_.begin() + (ptrdiff_t)(drop * ch_));
      base_ += drop;
    }
  }
}

}  // namespace airdaw
