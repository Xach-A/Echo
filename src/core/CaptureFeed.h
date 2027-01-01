// The input device thread's side of an endpoint's ring (RenderFeed's
// counterpart): hands over the packets and covers what Windows lost between
// two of them. The position that comes with every packet tells exactly how many
// frames are missing. They are made up where they were lost, by continuing the
// sound (GapFiller): no click, and the ring does not run dry a moment later.
//
// prepare() and write() belong to the device thread.
#pragma once

#include <cstdint>
#include <vector>

#include "core/Endpoint.h"
#include "core/GapFiller.h"
#include "core/SpscRing.h"

namespace echo {

class CaptureFeed {
public:
    void prepare(int channels, double sampleRate);

    // One packet (interleaved; it is changed where it is blended with the sound
    // before it). `position`: the number of its first frame, as the device
    // counts them. `broken`: Windows says it does not follow from the last one.
    void write(SpscRing<float>& ring, float* data, int frames, uint64_t position, bool broken, double now,
               EndpointStats& stats);

    // The newest packet, and when it was handed over.
    bool flowStamp(FlowStamp& out) const { return flow_.read(out); }

private:
    int put(SpscRing<float>& ring, const float* data, int frames, EndpointStats& stats);

    int ch_ = 1;
    double rate_ = 48000.0;
    GapFiller gap_;
    std::vector<float> piece_;
    FlowStampCell flow_;
    uint64_t total_ = 0; // frames written to the ring ...
    uint64_t madeUp_ = 0; // ... of which stand in for lost ones
    uint64_t next_ = 0;  // position expected for the next packet
    double last_ = 0.0;  // when the last packet came
    int trust_ = 0;      // the positions add up (not every stream counts its frames)
    bool started_ = false;
};

} // namespace echo
