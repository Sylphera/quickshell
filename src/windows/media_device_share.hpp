#pragma once

namespace qs::windows {

// FFmpeg makes a Direct3D 11 device of its own for each video it decodes, and lets it go with the video: on some
// drivers each costs 150-200 ms of the main thread, so a picker that previews videos one after another stands still.
// From here on every video in this process decodes on one device per adapter, made the first time and kept.
// QS_WINDOWS_SHARED_DECODER=0 leaves it off.
void shareMediaDecoderDevice();

} // namespace qs::windows
