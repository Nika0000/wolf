#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <gst/gst.h>
#include <sessions/handlers.hpp>
#include <state/config.hpp>
#include <streaming/clip.hpp>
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

TEST_CASE("A state folder with a trailing slash still has its own clips folder", "[CLIP]") {
  REQUIRE(streaming::clip::clips_folder("state", "state/profile/game/") == "state/clips/profile/game");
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
    auto factory = gst_element_factory_find(element);
    if (!factory) {
      SKIP("GStreamer element " << element << " is not installed");
    }
    gst_object_unref(factory);
  }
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
  TestWolf(int duration_sec, bool with_audio, const std::string &element = "", const std::string &replacement = "") {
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

    recorder = std::thread([session, cfg, video_context] {
      streaming::clip::start_session_recorder(immer::box<events::StreamSession>(session),
                                              cfg,
                                              streaming::clip::clips_folder("clips_test", "clips_test/profile/game"),
                                              video_context);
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
