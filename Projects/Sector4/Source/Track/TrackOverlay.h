#pragma once
#include <DirectXMath.h>
#include "Sector4.h"

namespace SE {
class ForwardPipeline;
}

namespace Sector4 {

class RacingLinePlanner;
class TrackNav;

// The track corridor near the eye: centreline, legal/kerb/drivable/wall edges, corners by type, pit lane,
// start line, and the planned optimal lines.
void DrawTrackOverlay(ForwardPipeline& pipeline, const DirectX::XMFLOAT3& eye, const TrackNav& track,
                      const RacingLinePlanner& lines);

} // namespace Sector4
