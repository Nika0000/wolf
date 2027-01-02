#pragma once

#include <events/events.hpp>
#include <filesystem>
#include <immer/flex_vector.hpp>
#include <memory>
#include <span>
#include <state/serialised_config.hpp>
#include <streaming/streaming.hpp>

namespace streaming::clip {

using namespace wolf::core;
using sample_ptr = std::shared_ptr<GstSample>;

/**
 * The latest encoded samples of a producer, timestamped in pipeline running time.
 * The video always starts on a keyframe, so it can be muxed as it is.
 */
struct Recording {
  immer::flex_vector<sample_ptr> video;
  immer::flex_vector<sample_ptr> audio;
};

/**
 * Appends a sample and forgets what's older than `duration`.
 * The video is only cut on a keyframe, so it can hold up to one keyframe interval more than asked.
 */
Recording add_video(Recording recording, sample_ptr sample, GstClockTime duration);
Recording add_audio(Recording recording, sample_ptr sample, GstClockTime duration);

/** Where the clips of an app or lobby go, named after the folder that holds its state */
std::filesystem::path clips_folder(const std::filesystem::path &wolf_state_folder,
                                   const std::filesystem::path &app_state_folder);

struct SavedClip {
  rfl::Description<"Where the clip is inside the clips folder, without the extension", std::string> id;
  std::string app_state_folder;
  std::string app;
  rfl::Description<"Unix time in seconds", std::int64_t> created_at;
  rfl::Description<"Size of the video in bytes", std::uintmax_t> size;
};

/**
 * The largest clip size that has the shape of a `width`x`height` stream and is within both the configured size and
 * the stream's, in the even numbers 4:2:0 needs
 */
wolf::config::GstClipCfg fit_to_stream(wolf::config::GstClipCfg cfg, int width, int height);

/** The clip video pipeline of `app` for a producer, empty when no clip can be recorded */
const std::string &video_pipeline(const events::App &app, bool hdr);

/** All the saved clips, newest first */
std::vector<SavedClip> list_clips(const std::filesystem::path &wolf_state_folder);

/** The video of a clip, only ids that list_clips returns are found */
std::optional<std::filesystem::path> find_clip(const std::filesystem::path &wolf_state_folder, std::string_view id);

/** Renders PQ BT.2020 pixels in SDR, in place */
void tone_map_pq(std::span<std::uint8_t> rgbx);

/** The JPEG next to `video`, missing when the clip couldn't be decoded */
std::filesystem::path thumbnail_of(std::filesystem::path video);

/** Removes a video and its thumbnail */
bool delete_clip(const std::filesystem::path &video);

/** Removes what cut short saves have left behind, only to be called while nothing can be saving */
void remove_unfinished_clips(const std::filesystem::path &wolf_state_folder);

/**
 * Encodes what the session producer outputs, apart from the stream, until the session stops.
 * Nothing is recorded while the client is disconnected or its app is paused, and the clip is dropped when
 * the session joins a lobby: it starts over once it leaves.
 * Each SaveClipEvent writes what's in memory to an MP4 and its thumbnail in `clips_dir` and answers with a
 * ClipSavedEvent.
 */
void start_session_recorder(immer::box<events::StreamSession> session,
                            const wolf::config::GstClipCfg &cfg,
                            const std::filesystem::path &clips_dir,
                            std::shared_ptr<immer::atom<gst_video_context::gst_context_ptr>> video_context,
                            std::shared_ptr<immer::atom<immer::vector<events::StreamSession>>> running_sessions);

/**
 * The single recorder of a lobby, until the lobby stops: any session in it can save the clip.
 * Nothing is recorded while the lobby is empty.
 * `app` gives the pipelines, the ones of a session that's streaming this lobby.
 */
void start_lobby_recorder(events::Lobby lobby,
                          std::shared_ptr<events::App> app,
                          const wolf::config::GstClipCfg &cfg,
                          const std::filesystem::path &clips_dir,
                          std::shared_ptr<events::EventBusType> event_bus,
                          std::shared_ptr<immer::atom<gst_video_context::gst_context_ptr>> video_context,
                          std::shared_ptr<immer::atom<immer::vector<events::Lobby>>> lobbies);

} // namespace streaming::clip
