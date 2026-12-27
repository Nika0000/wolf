---
paths:
  - "src/moonlight-server/streaming/**/*"
  - "src/moonlight-server/gst-plugin/**/*"
  - "src/moonlight-server/audio/**/*"
  - "src/gst-video-context/**/*"
  - "src/core/src/core/gstreamer.hpp"
  - "src/core/src/platforms/linux/virtual-display/**/*"
---

Check each touched GStreamer/GLib API's transfer semantics. Match ref/unref and
map/unmap ownership; preserve existing shared-pointer deleters and callback lifetime.
Keep owning pipelines alive while callbacks or retained source elements depend on
them; inspect release order on error/EOS/shutdown paths.

Preserve configured encoder pipelines, negotiated formats, and zero-copy fallback.
Avoid implicit copies or blocking work in frame/packet callbacks. Changes to RTP
payload/FEC must preserve Moonlight wire layout and buffer bounds.

Audio sink/router cleanup must match session lifetime. Check embedded PulseAudio
and external-server behavior when changing connection or startup logic.
