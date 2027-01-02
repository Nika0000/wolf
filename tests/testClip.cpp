#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <gst/gst.h>
#include <sessions/handlers.hpp>
#include <state/config.hpp>
#include <streaming/clip.hpp>
#include <streaming/streaming.hpp>
#include <thread>

namespace events = wolf::core::events;
using streaming::clip::sample_ptr;

static sample_ptr make_sample(int second, bool keyframe = true) {
  auto buffer = gst_buffer_new();
  GST_BUFFER_PTS(buffer) = second * GST_SECOND;
  if (!keyframe) {
    GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
  }
  sample_ptr sample(gst_sample_new(buffer, nullptr, nullptr, nullptr), gst_sample_unref);
  gst_buffer_unref(buffer);
  return sample;
}

static GstClockTime pts_of(const sample_ptr &sample) {
  return GST_BUFFER_PTS(gst_sample_get_buffer(sample.get()));
}

TEST_CASE("Clip recording keeps the last seconds", "[CLIP]") {
  gst_init(nullptr, nullptr);
  constexpr auto duration = 5 * GST_SECOND;

  SECTION("The video starts on a keyframe and the audio follows it") {
    streaming::clip::Recording recording;
    for (int second = 0; second <= 10; second++) {
      recording = streaming::clip::add_video(recording, make_sample(second, second % 4 == 0), duration);
      recording = streaming::clip::add_audio(recording, make_sample(second), duration);
    }

    // The last 5 seconds start at 5, the keyframe before that is at 4
    REQUIRE(recording.video.size() == 7);
    REQUIRE(pts_of(recording.video.front()) == 4 * GST_SECOND);
    REQUIRE(recording.audio.size() == 7);
    REQUIRE(pts_of(recording.audio.front()) == 4 * GST_SECOND);
  }

  SECTION("Audio without video stays bounded") {
    streaming::clip::Recording recording;
    for (int second = 0; second <= 30; second++) {
      recording = streaming::clip::add_audio(recording, make_sample(second), duration);
    }

    REQUIRE(pts_of(recording.audio.front()) == 20 * GST_SECOND);
  }
}

TEST_CASE("The thumbnail of an HDR clip is tone mapped", "[CLIP]") {
  auto tone_map = [](std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    std::array<std::uint8_t, 4> pixel{r, g, b, 255};
    streaming::clip::tone_map_pq(pixel);
    return pixel;
  };
  auto grey = [&](int code) { return tone_map(code, code, code)[1]; };

  REQUIRE(grey(0) == 0);
  // 148 is the PQ code of the 203 nits SDR white
  REQUIRE(grey(148) > 240);
  REQUIRE(grey(148) < 255);
  REQUIRE(grey(255) == 255);
  for (int code = 1; code < 256; code++) {
    REQUIRE(grey(code) >= grey(code - 1));
  }

  // A BT.2020 red is outside of BT.709
  const auto red = tone_map(148, 0, 0);
  REQUIRE(red[0] > 240);
  REQUIRE(red[1] == 0);
  REQUIRE(red[2] == 0);
}

TEST_CASE("A state folder with a trailing slash still has its own clips folder", "[CLIP]") {
  REQUIRE(streaming::clip::clips_folder("state", "state/profile/game/") == "state/clips/profile/game");
}

TEST_CASE("A clip is never larger than its stream", "[CLIP]") {
  const auto size = [](int width, int height) {
    const auto clip = streaming::clip::fit_to_stream({.width = 1920, .height = 1080}, width, height);
    return std::pair{clip.width, clip.height};
  };
  REQUIRE(size(1280, 720) == std::pair{1280, 720});
  REQUIRE(size(2560, 1080) == std::pair{1920, 810});
}

TEST_CASE("A cut short save leaves nothing behind", "[CLIP]") {
  const std::filesystem::path folder = "clips_leftover_test/clips/profile/game";
  std::filesystem::create_directories(folder);
  for (const auto name : {"cut.mp4.part", "cut.jpg", "kept.mp4", "kept.jpg"}) {
    std::ofstream(folder / name) << name;
  }

  streaming::clip::remove_unfinished_clips("clips_leftover_test");

  REQUIRE_FALSE(std::filesystem::exists(folder / "cut.mp4.part"));
  REQUIRE_FALSE(std::filesystem::exists(folder / "cut.jpg"));
  REQUIRE(std::filesystem::exists(folder / "kept.mp4"));
  REQUIRE(std::filesystem::exists(folder / "kept.jpg"));
  std::filesystem::remove_all("clips_leftover_test");
}

// config.test.toml has placeholder pipelines, this needs the ones Wolf ships
static events::App app_with_clips(const std::shared_ptr<events::EventBusType> &event_bus) {
  const auto config_file = "config.clip.toml";
  auto running_sessions = std::make_shared<immer::atom<immer::vector<events::StreamSession>>>();
  std::filesystem::remove(config_file);
  state::load_or_default(config_file, event_bus, running_sessions); // creates it
  std::ofstream(config_file, std::ios::app) << "\n[gstreamer.clip]\nenabled = true\n";

  auto config = state::load_or_default(config_file, event_bus, running_sessions);
  immer::vector<immer::box<events::App>> apps = state::get_moonlight_profile(config).value()->apps->load();
  return *apps.at(0);
}

struct Mp4Info {
  int tracks;
  gint64 duration;
  std::string video_type;
};

static Mp4Info probe_mp4(const std::string &path) {
  auto description = fmt::format("filesrc location=\"{}\" ! qtdemux name=demux demux. ! fakesink", path);
  auto pipeline = gst_parse_launch(description.c_str(), nullptr);
  gst_element_set_state(pipeline, GST_STATE_PAUSED);
  gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND);

  Mp4Info info{};
  auto demux = gst_bin_get_by_name(GST_BIN(pipeline), "demux");
  info.tracks = demux->numsrcpads;
  gst_element_query_duration(pipeline, GST_FORMAT_TIME, &info.duration);
  if (auto pad = gst_element_get_static_pad(demux, "video_0")) {
    if (auto caps = gst_pad_get_current_caps(pad)) {
      info.video_type = gst_structure_get_name(gst_caps_get_structure(caps, 0));
      gst_caps_unref(caps);
    }
    gst_object_unref(pad);
  }

  gst_object_unref(demux);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(pipeline);
  return info;
}

/** The size of a JPEG, 0x0 when it can't be decoded */
static std::pair<int, int> probe_jpeg(const std::filesystem::path &path) {
  auto description = fmt::format("filesrc location=\"{}\" ! jpegdec ! fakesink name=sink", path.string());
  auto pipeline = gst_parse_launch(description.c_str(), nullptr);
  gst_element_set_state(pipeline, GST_STATE_PAUSED);
  gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND);

  std::pair<int, int> size{};
  auto sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
  auto pad = gst_element_get_static_pad(sink, "sink");
  if (auto caps = gst_pad_get_current_caps(pad)) {
    auto structure = gst_caps_get_structure(caps, 0);
    gst_structure_get_int(structure, "width", &size.first);
    gst_structure_get_int(structure, "height", &size.second);
    gst_caps_unref(caps);
  }

  gst_object_unref(pad);
  gst_object_unref(sink);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(pipeline);
  return size;
}

static GstElement *start_producers(const std::string &producer_id, const std::string &video_caps, bool with_audio) {
  auto description =
      fmt::format("videotestsrc is-live=true ! {} ! interpipesink name={}_video sync=false", video_caps, producer_id);
  if (with_audio) {
    description += fmt::format(" audiotestsrc is-live=true ! audio/x-raw,rate=48000,channels=2 ! "
                               "interpipesink name={}_audio sync=false",
                               producer_id);
  }
  auto producers = gst_parse_launch(description.c_str(), nullptr);
  gst_element_set_state(producers, GST_STATE_PLAYING);
  return producers;
}

struct Refusal {
  GstPadEventFunction forward;
  std::atomic<bool> pending;
};

static gboolean refuse_once(GstPad *pad, GstObject *parent, GstEvent *event) {
  auto &refusal = *static_cast<Refusal *>(pad->eventdata);
  if (GST_EVENT_TYPE(event) == GST_EVENT_RECONFIGURE && refusal.pending.exchange(false)) {
    gst_event_unref(event);
    return FALSE;
  }
  return refusal.forward(pad, parent, event);
}

static void skip_without(const char *element) {
  auto factory = gst_element_factory_find(element);
  if (!factory) {
    SKIP("GStreamer element " << element << " is not installed");
  }
  gst_object_unref(factory);
}

static void skip_without_clip_elements() {
  gst_init(nullptr, nullptr);
  for (const auto *element : {"interpipesink",
                              "interpipesrc",
                              "x264enc",
                              "opusenc",
                              "opusparse",
                              "openh264dec",
                              "jpegenc",
                              "jpegdec",
                              "mp4mux",
                              "qtdemux",
                              "videotestsrc",
                              "audiotestsrc"}) {
    skip_without(element);
  }
}

/** The HDR clip pipelines need a GPU, this one encodes HEVC in software */
static std::string software_hevc(const std::string &h264_pipeline) {
  const auto encoder = h264_pipeline.find("x264enc");
  const auto sink = h264_pipeline.find("appsink");
  REQUIRE(encoder != std::string::npos);
  REQUIRE(sink != std::string::npos);
  return h264_pipeline.substr(0, encoder) +
         "x265enc speed-preset=ultrafast tune=zerolatency ! h265parse ! "
         "video/x-h265, stream-format=byte-stream, alignment=au ! " +
         h264_pipeline.substr(sink);
}

static void sleep_sec(int seconds) {
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
}

/**
 * Session 9002 and the lobby "clip_lobby" with the real lobby handlers, fed by test producers.
 * The recorder of the session runs on its own thread, the one of the lobby is started by joining it.
 */
class TestWolf {
public:
  const std::shared_ptr<events::EventBusType> event_bus = std::make_shared<events::EventBusType>();
  const events::Lobby lobby{.id = "clip_lobby",
                            .multi_user = true,
                            .runner_state_folder = "lobby/game",
                            .display_mode = {.width = 854, .height = 480, .refreshRate = 24}};

  struct Clip {
    std::filesystem::path folder;
    Mp4Info info;
    std::pair<int, int> thumbnail;
  };

  /** `replacement` takes the place of `element` in the video pipeline of the recorder of the session */
  TestWolf(int duration_sec,
           bool with_audio,
           const std::string &element = "",
           const std::string &replacement = "",
           bool hdr = false) {
    producers = start_producers("9002", "video/x-raw,width=640,height=480,framerate=60/1", with_audio);
    lobby_producers = start_producers(lobby.id, "video/x-raw,width=854,height=480,framerate=24/1", with_audio);

    events::StreamSession session{};
    session.display_mode = {.width = 640, .height = 480, .refreshRate = 60};
    session.session_id = "9002";
    session.event_bus = event_bus;
    auto app = app_with_clips(event_bus);
    if (!element.empty()) {
      const auto at = app.h264_clip_gst_pipeline.find(element);
      REQUIRE(at != std::string::npos);
      app.h264_clip_gst_pipeline.replace(at, element.size(), replacement);
    }
    if (hdr) {
      session.hdr = true;
      app.hevc_hdr_clip_gst_pipeline = software_hevc(app.h264_clip_gst_pipeline);
      app.h264_clip_gst_pipeline.clear();
    }
    session.app = std::make_shared<events::App>(app);
    session.producer_id->store("9002");
    producer_id = session.producer_id;

    const wolf::config::GstClipCfg cfg{.enabled = true,
                                       .width = 320,
                                       .height = 320,
                                       .bitrate = 1000,
                                       .duration_sec = duration_sec};
    auto video_context = std::make_shared<immer::atom<gst_video_context::gst_context_ptr>>();
    auto app_state = immer::box<state::AppState>(state::AppState{
        .config = immer::box<state::Config>(state::Config{.clip = cfg}),
        .host = immer::box<state::Host>(state::Host{.local_base_state_folder = "clips_test"}),
        .event_bus = event_bus,
        .lobbies = std::make_shared<immer::atom<immer::vector<events::Lobby>>>(immer::vector<events::Lobby>{lobby}),
        .gst_context = video_context,
        .running_sessions = std::make_shared<immer::atom<immer::vector<events::StreamSession>>>(
            immer::vector<events::StreamSession>{session})});
    handlers = wolf::core::sessions::setup_lobbies_handlers(app_state, ".", {});

    recorder = std::thread([session, cfg, video_context, sessions = app_state->running_sessions] {
      streaming::clip::start_session_recorder(immer::box<events::StreamSession>(session),
                                              cfg,
                                              streaming::clip::clips_folder("clips_test", "clips_test/profile/game"),
                                              video_context,
                                              sessions);
    });
    // Events fired before the recorder has registered its handlers are lost
    sleep_sec(1);
  }

  ~TestWolf() {
    fire(events::StopStreamEvent{.session_id = "9002"});
    fire(events::StopLobbyEvent{.lobby_id = lobby.id});
    recorder.join();
    sleep_sec(1); // the recorder of the lobby is detached
    for (auto pipeline : {producers, lobby_producers}) {
      gst_element_set_state(pipeline, GST_STATE_NULL);
      gst_object_unref(pipeline);
    }
    std::filesystem::remove_all("clips_test");
  }

  template <class Event> void fire(const Event &event) {
    event_bus->fire_event(immer::box<Event>(event));
  }

  void join() {
    events::JoinLobbyEvent join{.lobby_id = lobby.id, .moonlight_session_id = "9002"};
    fire(join);
    REQUIRE(join.error_message.get()->get_future().get() == "");
    sleep_sec(1); // for the recorder of the lobby to start
  }

  void leave() {
    fire(events::LeaveLobbyEvent{.lobby_id = lobby.id, .moonlight_session_id = "9002"});
  }

  /** Changes what the session shows without the lobby knowing about it */
  void switch_to(const std::string &id) {
    producer_id->store(id);
    fire(events::SwitchStreamProducerEvents{.session_id = "9002", .interpipe_src_id = id});
  }

  /** The video producer of the session turns down the next renegotiation that a listener asks for */
  void refuse_next_reconfigure() {
    auto sink = gst_bin_get_by_name(GST_BIN(producers), "9002_video");
    auto pad = gst_element_get_static_pad(sink, "sink");
    auto upstream = gst_pad_get_peer(pad);
    refusal.forward = GST_PAD_EVENTFUNC(upstream);
    refusal.pending = true;
    gst_pad_set_event_function_full(upstream, refuse_once, &refusal, nullptr);
    gst_object_unref(upstream);
    gst_object_unref(pad);
    gst_object_unref(sink);
  }

  /** How many sources the video producer of the session pushes to */
  guint listeners() {
    auto sink = gst_bin_get_by_name(GST_BIN(producers), "9002_video");
    guint count = 0;
    g_object_get(sink, "num-listeners", &count, nullptr);
    gst_object_unref(sink);
    return count;
  }

  /** The id of the saved clip, empty when there's none. Requires that exactly one recorder answers */
  std::string answer() {
    auto saved = std::make_shared<immer::atom<immer::vector<std::string>>>();
    auto saved_handler = event_bus->register_handler<immer::box<events::ClipSavedEvent>>(
        [saved](const immer::box<events::ClipSavedEvent> &ev) {
          saved->update([&](const auto &ids) { return ids.push_back(ev->clip_id.value_or("")); });
        });
    fire(events::SaveClipEvent{.session_id = "9002"});

    for (int i = 0; i < 200 && saved->load()->empty(); i++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    sleep_sec(1); // for a second answer to show up
    const immer::vector<std::string> ids = saved->load();
    REQUIRE(ids.size() == 1);
    return ids[0];
  }

  Clip save() {
    const auto video = streaming::clip::find_clip("clips_test", answer());
    REQUIRE(video);
    return {.folder = video->parent_path(),
            .info = probe_mp4(video->string()),
            .thumbnail = probe_jpeg(streaming::clip::thumbnail_of(*video))};
  }

private:
  GstElement *producers;
  GstElement *lobby_producers;
  std::shared_ptr<immer::atom<std::string>> producer_id;
  Refusal refusal{};
  immer::vector<immer::box<events::EventBusHandlers>> handlers;
  std::thread recorder;
};

static gint64 seconds(int count) {
  return static_cast<gint64>(count * GST_SECOND);
}

TEST_CASE("Save a clip of a running session", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  // Apps without an audio server have no audio producer
  const bool with_audio = GENERATE(true, false);
  TestWolf wolf(2, with_audio);

  // Long enough to forget the first keyframes
  sleep_sec(6);

  const auto clip = wolf.save();
  REQUIRE(clip.folder == "clips_test/clips/profile/game");
  REQUIRE(clip.info.tracks == (with_audio ? 2 : 1));
  // At least the requested duration, plus at most one keyframe interval
  REQUIRE(clip.info.duration >= seconds(2));
  REQUIRE(clip.info.duration < seconds(5));
  // 480 wide, in the aspect ratio of the stream rather than of the configured size
  REQUIRE(clip.thumbnail == std::pair{480, 360});
}

TEST_CASE("An HDR session records its clips in HEVC", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  skip_without("x265enc");
  TestWolf wolf(2, true, "", "", true);

  sleep_sec(6);

  // The thumbnail needs an HEVC decoder, not every system has one
  const auto clip = wolf.save();
  REQUIRE(clip.info.video_type == "video/x-h265");
  REQUIRE(clip.info.tracks == 2);
  REQUIRE(clip.info.duration >= seconds(2));
  REQUIRE(clip.info.duration < seconds(5));
}

TEST_CASE("A recorder that fails still answers", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  const auto [element, replacement] = GENERATE(table<std::string, std::string>(
      {{"x264enc", "{unknown}"},                                                 // invalid template
       {"x264enc", "missingenc"},                                                // encoder isn't installed
       {"interpipesrc", "filesrc location=/nowhere ! fakesink interpipesrc"}})); // errors once playing
  TestWolf wolf(2, true, element, replacement);

  REQUIRE(wolf.answer().empty());
}

TEST_CASE("Nothing is recorded while paused", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  TestWolf wolf(30, true);
  sleep_sec(2);

  wolf.fire(events::PauseStreamEvent{.session_id = "9002"});
  sleep_sec(3);
  wolf.fire(events::RunnerPauseEvent{.session_id = "9002"});
  wolf.fire(events::ResumeStreamEvent{.session_id = "9002"});
  sleep_sec(3); // the app is still paused
  wolf.fire(events::RunnerResumeEvent{.session_id = "9002"});
  sleep_sec(2);

  const auto clip = wolf.save();
  REQUIRE(clip.info.tracks == 2);
  // 5 seconds of play, none of the 6 spent paused
  REQUIRE(clip.info.duration >= seconds(4));
  REQUIRE(clip.info.duration < seconds(7));

  // A client can quit while it's disconnected, the recorder has to stop from there
  wolf.fire(events::PauseStreamEvent{.session_id = "9002"});
}

TEST_CASE("A lobby has a single clip recorder", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  TestWolf wolf(30, true);
  sleep_sec(4);

  wolf.join();
  sleep_sec(2);
  const auto lobby = wolf.save();
  REQUIRE(lobby.folder == "clips_test/clips/lobby/game");
  REQUIRE(lobby.thumbnail == std::pair{480, 270});
  REQUIRE(lobby.info.duration >= seconds(2));
  REQUIRE(lobby.info.duration < seconds(5));

  // The clip of the session starts over, without the 5 seconds played before joining
  wolf.leave();
  sleep_sec(3);
  const auto own = wolf.save();
  REQUIRE(own.folder == "clips_test/clips/profile/game");
  REQUIRE(own.info.duration >= seconds(2));
  REQUIRE(own.info.duration < seconds(5));

  // The same recorder carries on, the lobby wasn't recorded while empty
  wolf.join();
  sleep_sec(1);
  const auto again = wolf.save();
  REQUIRE(again.folder == lobby.folder);
  REQUIRE(again.info.duration > lobby.info.duration);
  REQUIRE(again.info.duration < seconds(9));

  // The recorder of the lobby holds a copy of it for as long as it runs
  wolf.fire(events::StopLobbyEvent{.lobby_id = wolf.lobby.id});
  sleep_sec(1);
  REQUIRE(wolf.lobby.connected_sessions.use_count() == 1);

  // A client can quit before the lobby handlers take it out of one, the recorder has to stop from there
  wolf.switch_to("clip_lobby");
}

TEST_CASE("A recorder that's stuck in GStreamer doesn't hold up the event bus", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  TestWolf wolf(30, false);
  wolf.switch_to("clip_lobby"); // the recorder releases its pipeline
  sleep_sec(1);

  // Takes no buffer while paused: the producer stays inside the lock that interpipe needs to add a listener
  auto blocker = gst_parse_launch(
      "interpipesrc name=src listen-to=9002_video is-live=true block=true max-bytes=1 ! fakesink",
      nullptr);
  gst_element_set_state(blocker, GST_STATE_PAUSED);
  sleep_sec(1);

  // The recorder starts again, and hangs
  auto restarted = std::async(std::launch::async, [&] { wolf.switch_to("9002"); });
  sleep_sec(1);
  auto stopped = std::async(std::launch::async, [&] {
    wolf.fire(events::StopStreamEvent{.session_id = "9002"}); // the client quits
    wolf.fire(events::StopStreamEvent{.session_id = "9002"}); // then its runner exits
  });
  const auto timeout = std::chrono::seconds(5);
  const bool returned = restarted.wait_for(timeout) == std::future_status::ready &&
                        stopped.wait_for(timeout) == std::future_status::ready;

  // Lets the recorder go, or the test would hang instead of failing
  auto src = gst_bin_get_by_name(GST_BIN(blocker), "src");
  g_object_set(src, "block", FALSE, nullptr);
  gst_object_unref(src);
  gst_element_set_state(blocker, GST_STATE_PLAYING);
  restarted.get();
  stopped.get();
  sleep_sec(1);
  gst_element_set_state(blocker, GST_STATE_NULL);
  gst_object_unref(blocker);

  REQUIRE(returned);
}

static GstBusSyncReply count_starts(GstBus *, GstMessage *message, gpointer starts) {
  if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_STATE_CHANGED && GST_IS_PIPELINE(GST_MESSAGE_SRC(message))) {
    GstState old_state, new_state;
    gst_message_parse_state_changed(message, &old_state, &new_state, nullptr);
    if (old_state == GST_STATE_READY && new_state == GST_STATE_PAUSED) {
      (*static_cast<int *>(starts))++;
    }
  }
  return GST_BUS_PASS;
}

static gboolean stop_and_end(gpointer pipeline) {
  gst_element_set_state(static_cast<GstElement *>(pipeline), GST_STATE_READY);
  streaming::end_pipeline(static_cast<GstElement *>(pipeline));
  return G_SOURCE_REMOVE;
}

TEST_CASE("A stopped pipeline isn't started again on its way out", "[CLIP][GSTPlugin]") {
  gst_init(nullptr, nullptr);
  int starts = 0;

  streaming::run_pipeline("fakesrc ! fakesink async=false", [&](auto pipeline) {
    auto bus = gst_element_get_bus(pipeline.get());
    gst_bus_set_sync_handler(bus, count_starts, &starts, nullptr);
    gst_object_unref(bus);

    auto stop = g_idle_source_new();
    g_source_set_callback(stop, stop_and_end, pipeline.get(), nullptr);
    g_source_attach(stop, g_main_context_get_thread_default());
    g_source_unref(stop);
    return immer::array<immer::box<events::EventBusHandlers>>{};
  });

  REQUIRE(starts == 1);
}

TEST_CASE("A recorder started after its session has stopped ends by itself", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  events::StreamSession session{};
  session.session_id = "9002";
  session.display_mode = {.width = 640, .height = 480, .refreshRate = 60};
  session.event_bus = std::make_shared<events::EventBusType>();
  session.app = std::make_shared<events::App>(app_with_clips(session.event_bus));

  auto recorder = std::async(std::launch::async, [&] {
    streaming::clip::start_session_recorder(immer::box<events::StreamSession>(session),
                                            {.enabled = true},
                                            "clips_test",
                                            std::make_shared<immer::atom<gst_video_context::gst_context_ptr>>(),
                                            std::make_shared<immer::atom<immer::vector<events::StreamSession>>>());
  });
  const bool returned = recorder.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
  // Lets the recorder go, or the test would hang instead of failing
  session.event_bus->fire_event(immer::box<events::StopStreamEvent>(events::StopStreamEvent{.session_id = "9002"}));
  recorder.get();

  REQUIRE(returned);
}

TEST_CASE("A recorder records again after its session has left a lobby", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  TestWolf wolf(2, false);
  sleep_sec(1);
  wolf.switch_to("clip_lobby");
  sleep_sec(1);

  wolf.refuse_next_reconfigure();
  wolf.switch_to("9002");
  sleep_sec(3);

  REQUIRE_FALSE(wolf.answer().empty());
}

TEST_CASE("The next session records after one that quit while its clip was being saved", "[CLIP][GSTPlugin]") {
  skip_without_clip_elements();
  {
    TestWolf wolf(2, true);
    sleep_sec(2);
    wolf.refuse_next_reconfigure();
    // The session quits while the clip is still being written
    wolf.fire(events::SaveClipEvent{.session_id = "9002"});
    wolf.fire(events::StopStreamEvent{.session_id = "9002"});
    sleep_sec(2);
    REQUIRE(wolf.listeners() == 0);
  }

  // The same client gets the same session id, its recorder reuses the names of the last one
  TestWolf next(2, true);
  sleep_sec(2);
  const auto clip = next.save();
  REQUIRE(clip.info.tracks == 2);
  REQUIRE(clip.info.duration >= seconds(2));
}
