#include <streaming/playout_delay.hpp>

#ifdef WOLF_WEBRTC_ENABLED

#include <gst/gst.h>
#include <gst/rtp/gstrtphdrext.h>
#include <mutex>

namespace streaming::webrtc {

/* https://webrtc.googlesource.com/src/+/refs/heads/main/docs/native-code/rtp-hdrext/playout-delay */
constexpr gsize PLAYOUT_DELAY_SIZE = 3;

#define WOLF_TYPE_RTP_HDREXT_PLAYOUT_DELAY (wolf_rtp_hdrext_playout_delay_get_type())

typedef struct {
  GstRTPHeaderExtension parent;
} WolfRTPHeaderExtPlayoutDelay;

typedef struct {
  GstRTPHeaderExtensionClass parent_class;
} WolfRTPHeaderExtPlayoutDelayClass;

G_DEFINE_TYPE(WolfRTPHeaderExtPlayoutDelay, wolf_rtp_hdrext_playout_delay, GST_TYPE_RTP_HEADER_EXTENSION)

static GstRTPHeaderExtensionFlags get_supported_flags(GstRTPHeaderExtension *) {
  return GST_RTP_HEADER_EXTENSION_ONE_BYTE;
}

static gsize get_max_size(GstRTPHeaderExtension *, const GstBuffer *) {
  return PLAYOUT_DELAY_SIZE;
}

static gssize write_ext(GstRTPHeaderExtension *,
                        const GstBuffer *,
                        GstRTPHeaderExtensionFlags write_flags,
                        GstBuffer *,
                        guint8 *data,
                        gsize size) {
  if (size < PLAYOUT_DELAY_SIZE || !(write_flags & GST_RTP_HEADER_EXTENSION_ONE_BYTE)) {
    return -1;
  }
  // 12 bits min and 12 bits max, in units of 10ms: both zero means "render as soon as possible"
  data[0] = data[1] = data[2] = 0;
  return PLAYOUT_DELAY_SIZE;
}

static gboolean read_ext(GstRTPHeaderExtension *, GstRTPHeaderExtensionFlags, const guint8 *, gsize, GstBuffer *) {
  return TRUE;
}

static void wolf_rtp_hdrext_playout_delay_class_init(WolfRTPHeaderExtPlayoutDelayClass *klass) {
  auto element_class = GST_ELEMENT_CLASS(klass);
  auto ext_class = GST_RTP_HEADER_EXTENSION_CLASS(klass);

  ext_class->get_supported_flags = get_supported_flags;
  ext_class->get_max_size = get_max_size;
  ext_class->write = write_ext;
  ext_class->read = read_ext;

  gst_element_class_set_static_metadata(element_class,
                                        "Playout Delay",
                                        GST_RTP_HDREXT_ELEMENT_CLASS,
                                        "Zero playout delay RTP header extension",
                                        "Wolf");
  gst_rtp_header_extension_class_set_uri(ext_class, PLAYOUT_DELAY_URI);
}

static void wolf_rtp_hdrext_playout_delay_init(WolfRTPHeaderExtPlayoutDelay *) {}

void register_playout_delay_extension() {
  static std::once_flag once;
  std::call_once(once, []() {
    gst_element_register(nullptr,
                         "rtphdrextplayoutdelay",
                         GST_RANK_MARGINAL,
                         WOLF_TYPE_RTP_HDREXT_PLAYOUT_DELAY);
  });
}

} // namespace streaming::webrtc

#else

namespace streaming::webrtc {
void register_playout_delay_extension() {}
} // namespace streaming::webrtc

#endif
