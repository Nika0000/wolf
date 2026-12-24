#pragma once

namespace streaming::webrtc {

constexpr const char *PLAYOUT_DELAY_URI = "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";

/**
 * Registers the `rtphdrextplayoutdelay` GStreamer element (GStreamer 1.26 doesn't ship one), a header extension
 * that writes min=max=0 to every RTP packet. webrtcbin instantiates it by URI when the browser offers the extmap.
 * Safe to call multiple times.
 */
void register_playout_delay_extension();

} // namespace streaming::webrtc
