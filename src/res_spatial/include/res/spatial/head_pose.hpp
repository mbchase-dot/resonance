#pragma once
// Head-tracking hook (brief section 2.3). Interface only in v1: nothing implements it yet.
// Polled by the control thread; the pose reaches the rt thread as a smoothed parameter.

namespace res::spatial {

struct Quat {
    double w = 1.0, x = 0.0, y = 0.0, z = 0.0;
};

class IHeadPoseSource {
public:
    virtual ~IHeadPoseSource() = default;
    // Returns false when no fresh pose is available; out is left unchanged.
    virtual bool poll(Quat& out) = 0;
};

} // namespace res::spatial
