#include "desk_orientation.hpp"
#include <cassert>
#include <initializer_list>

int main() {
    for (bool use_y : {false, true}) {
        okou::DeskOrientation sensor;
        const auto sample = [&](int gravity, int face = 0) {
            return sensor.sample(use_y ? 0 : gravity, use_y ? gravity : 0, face);
        };
        for (int i = 0; i < 8; ++i) assert(!sample(-16384));
        assert(!sensor.flipped());
        for (int i = 0; i < 3; ++i) assert(!sample(16384));
        sensor.interrupt(); // A failed read breaks the consecutive-sample window.
        for (int i = 0; i < 3; ++i) assert(!sample(12000, 11000));
        assert(sample(12000, 11000));
        assert(sensor.flipped());
        for (int i = 0; i < 8; ++i) {
            assert(!sample(0, 16384));                // flat
            assert(!sensor.sample(11585, 11585, 0)); // diagonal
            assert(!sample(-25000));                  // acceleration spike
        }
        assert(sensor.flipped());
        for (int i = 0; i < 3; ++i) assert(!sample(-16384));
        assert(sample(-16384));
        assert(!sensor.flipped());
    }
}
