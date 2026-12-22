#pragma once

#include <cmath>
#include <cstdint>

namespace Fast {

// N64 RSP vertex fog factor:
//   alpha(fog) = clamp(ndc_z * fog_mul + fog_offset, 0, 255)
// where ndc_z is clip z / clip w in [-1, 1].
//
// Vertices at or behind the eye (w <= 0) have no defined projected z. The
// previous interpreter substituted INT16_MAX for 1/w, so a negative clip z
// multiplying a negative fog_mul produced a large positive value that
// saturated to 255 (opaque fog, appearing as a blue ground/world fill when the
// level fog color is blue). Use the near-plane factor instead:
//   clamp((-1) * fog_mul + fog_offset, 0, 255)
// and clamp the ndc range for positive-w vertices outside the view frustum so
// vertices just in front of the near plane cannot overflow the opposite way.
inline float n64_fog_factor(float z, float w, int16_t fog_mul, int16_t fog_offset) {
    float ndc_z = -1.0f;
    if (!std::isnan(w) && w > 0.0f && !std::isnan(z)) {
        if (std::isinf(w) && !std::isinf(z)) {
            ndc_z = 0.0f;
        } else {
            ndc_z = z / w;
            if (std::isnan(ndc_z)) {
                ndc_z = -1.0f;
            }
        }
    }
    if (ndc_z < -1.0f) {
        ndc_z = -1.0f;
    } else if (ndc_z > 1.0f) {
        ndc_z = 1.0f;
    }

    float factor = ndc_z * static_cast<float>(fog_mul) +
                   static_cast<float>(fog_offset);
    if (factor < 0.0f) {
        return 0.0f;
    }
    if (factor > 255.0f) {
        return 255.0f;
    }
    return factor;
}

} // namespace Fast
