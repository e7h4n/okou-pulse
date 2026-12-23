#pragma once
#include <cstdint>
#include <cstdlib>

namespace okou {

// QMI8658 at +/-2 g yields 16384 counts/g. Only two landscape layouts exist.
class DeskOrientation {
public:
    bool sample(int x, int y, int z) {
        const auto norm = int64_t{x} * x + int64_t{y} * y + int64_t{z} * z;
        const int ax = std::abs(x), ay = std::abs(y);
        // Ignore motion, near-flat poses and the diagonal between the two sensor axes.
        if (norm < int64_t{13000} * 13000 || norm > int64_t{20000} * 20000 ||
            std::abs(ax - ay) < 4000 || (ax < 7500 && ay < 7500)) {
            interrupt();
            return false;
        }
        const int direction = ax > ay ? (x < 0 ? -1 : 1) : (y < 0 ? -2 : 2);
        if (direction != candidate_) {
            candidate_ = direction;
            samples_ = 0;
        }
        if (samples_ < 4) ++samples_;
        // The 3.49B V2 panel needs a half-turn for positive acceleration.
        const bool flip = direction > 0;
        if (samples_ < 4 || flipped_ == flip) return false;
        flipped_ = flip;
        return true;
    }
    void interrupt() { samples_ = 0; }
    bool flipped() const { return flipped_; }

private:
    int candidate_ = 0;
    unsigned samples_ = 0;
    bool flipped_ = false;
};
} // namespace okou
