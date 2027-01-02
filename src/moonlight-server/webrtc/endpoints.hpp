#pragma once

#include <events/events.hpp> // keep first, it defines BOOST_THREAD_PROVIDES_FUTURE_CONTINUATION before boost/thread/future.hpp
#include <helpers/logger.hpp>
#include <immer/atom.hpp>
#include <immer/map.hpp>
#include <immer/map_transient.hpp>
#include <moonlight/webrtc.hpp>
#include <random>
#include <rest/rest.hpp>
#include <state/config.hpp>
#include <state/data-structures.hpp>
#include <state/sessions.hpp>
#include <streaming/webrtc.hpp>
#include <webrtc/helpers.hpp>

namespace wolf::webrtc {

using namespace wolf::core;

constexpr auto SIGNALING_PATH = "/api/host/stream/webrtc";
/* ICE gathering is capped at 4 s and a fresh session may wait up to 15 s for its display, see sessions/moonlight.cpp */
constexpr auto ANSWER_TIMEOUT = std::chrono::seconds(25);

struct Stream {
  std::string session_id;
  std::size_t client_id;
  std::shared_ptr<streaming::webrtc::Peer> peer;
};

/** The streams that can be reached by `PATCH` and `DELETE`, by their numeric id */
using StreamsAtom = std::shared_ptr<immer::atom<immer::map<std::uint32_t, Stream>>>;

template <class T> using Response = std::shared_ptr<typename SimpleWeb::ServerBase<T>::Response>;
template <class T> using Request = std::shared_ptr<typename SimpleWeb::ServerBase<T>::Request>;

struct PairResponse {
  std::string token;
};

struct PairRequest {
  std::string client_name;
  std::string pin; ///< chosen and displayed by the browser, has to be typed on the host
};

template <class T> SimpleWeb::CaseInsensitiveMultimap cors_headers(const Settings &settings, const Request<T> &req) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  auto origin = req->header.find("Origin");
  if (origin == req->header.end()) {
    return headers;
  }
  if (auto allowed = cors_allow_origin(settings.allowed_origins, origin->second); !allowed.empty()) {
    headers.emplace("Access-Control-Allow-Origin", allowed);
    headers.emplace("Access-Control-Allow-Methods", "POST, PATCH, DELETE, OPTIONS");
    headers.emplace("Access-Control-Allow-Headers", "Authorization, Content-Type, If-Match");
    headers.emplace("Access-Control-Expose-Headers", "Location, Link");
    headers.emplace("Access-Control-Max-Age", "600");
    if (allowed != "*") {
      headers.emplace("Vary", "Origin");
    }
  }
  return headers;
}

template <class T>
void reply(const Response<T> &resp,
           const Request<T> &req,
           const Settings &settings,
           SimpleWeb::StatusCode status,
           std::string_view body = {},
           SimpleWeb::CaseInsensitiveMultimap headers = {}) {
  for (auto &[name, value] : cors_headers<T>(settings, req)) {
    headers.emplace(name, value);
  }
  resp->write(status, std::string(body), headers);
}

/**
 * @return the browser client that owns the request's bearer token: a paired browser, or the one of a session that was
 * created through the API (`transport: webrtc`), which is never paired
 */
template <class T>
std::optional<state::PairedClient> authenticate(const Request<T> &req, const immer::box<state::AppState> &state) {
  auto authorization = req->header.find("Authorization");
  if (authorization == req->header.end()) {
    return std::nullopt;
  }
  auto token = parse_bearer(authorization->second);
  if (!token) {
    return std::nullopt;
  }
  if (auto paired = state::get_client_via_token(state->config, *token)) {
    return paired;
  }
  return state::get_client_via_session_token(*state->running_sessions->load(), *token);
}

inline bool has_content_type(const SimpleWeb::CaseInsensitiveMultimap &header, std::string_view expected) {
  auto it = header.find("Content-Type");
  if (it == header.end()) {
    return false;
  }
  auto type = std::string_view(it->second);
  return type.substr(0, type.find(';')) == expected;
}

inline std::string stream_location(std::uint32_t id) {
  return fmt::format("{}/{}", SIGNALING_PATH, id);
}

/**
 * Looks up a stream by the id in the path, it has to belong to the authenticated client
 */
template <class T>
std::optional<std::pair<std::uint32_t, Stream>>
find_stream(const Request<T> &req, const StreamsAtom &streams, const state::PairedClient &client) {
  try {
    auto id = static_cast<std::uint32_t>(std::stoul(req->path_match[1].str()));
    if (auto stream = streams->load()->find(id); stream && stream->client_id == state::get_client_id(client)) {
      return std::pair{id, *stream};
    }
  } catch (const std::exception &) {
  }
  return std::nullopt;
}

/**
 * Creates the browser session of `client`, or picks the one that is already running (the resume flow:
 * the session keeps its display, runner and devices, only the consumer is replaced).
 */
template <class T>
std::optional<events::StreamSession> start_or_resume_session(const immer::box<state::AppState> &state,
                                                             const state::PairedClient &client,
                                                             const Request<T> &req,
                                                             const moonlight::webrtc::OfferParams &offer,
                                                             bool hdr) {
  auto sessions = state->running_sessions->load();
  if (auto existing = state::get_session_by_client(*sessions, client)) {
    if (existing->transport != events::SessionTransport::WEBRTC) {
      return std::nullopt;
    }
    logs::log(logs::info, "[WEBRTC] Client already has a running session, resuming {}", existing->session_id);
    return existing;
  }

  auto app = state::get_moonlight_app_by_id(state->config, std::to_string(offer.app_id));
  if (!app) {
    logs::log(logs::warning, "[WEBRTC] Requested wrong app_id {}: not found", offer.app_id);
    return std::nullopt;
  }

  auto new_session = state::create_stream_session(state,
                                                  *app,
                                                  client,
                                                  moonlight::DisplayMode{static_cast<int>(offer.width),
                                                                         static_cast<int>(offer.height),
                                                                         static_cast<int>(offer.fps),
                                                                         state->config->support_hevc,
                                                                         state->config->support_av1},
                                                  2, // stereo Opus only
                                                  "",
                                                  "",
                                                  events::SessionTransport::WEBRTC);
  new_session->ip = req->remote_endpoint().address().to_string();
  new_session->hdr = hdr && !(*app)->hdr_producer_buffer_caps.empty();

  // Listed first: what the event starts reads the list to see whether the session has been stopped
  state->running_sessions->update(
      [new_session](const immer::vector<events::StreamSession> &ses_v) { return ses_v.push_back(*new_session); });
  state->event_bus->fire_event(immer::box<events::StreamSession>(*new_session));
  return *new_session;
}

inline std::uint32_t new_stream_id(const StreamsAtom &streams) {
  static thread_local std::mt19937 generator{std::random_device{}()};
  std::uniform_int_distribution<std::uint32_t> ids(1, UINT32_MAX);
  auto current = streams->load();
  for (;;) {
    auto id = ids(generator);
    if (!current->find(id)) {
      return id;
    }
  }
}

/**
 * `POST`: an SDP offer in, the SDP answer out
 */
template <class T>
void post_offer(const Response<T> &resp,
                const Request<T> &req,
                const immer::box<state::AppState> &state,
                const Settings &settings,
                const StreamsAtom &streams) {
  using namespace SimpleWeb;
  auto client = authenticate<T>(req, state);
  if (!client) {
    return reply<T>(resp, req, settings, StatusCode::client_error_unauthorized);
  }
  if (!has_content_type(req->header, "application/sdp")) {
    return reply<T>(resp, req, settings, StatusCode::client_error_unsupported_media_type);
  }
  if (!streaming::webrtc::is_available()) {
    return reply<T>(resp, req, settings, StatusCode::server_error_service_unavailable, "WebRTC is not available");
  }

  auto offer_sdp = req->content.string();
  auto offer = moonlight::webrtc::parse_offer(offer_sdp);
  if (!offer) {
    return reply<T>(resp, req, settings, StatusCode::client_error_bad_request, "Invalid offer attributes");
  }
  auto media = moonlight::webrtc::select_media(offer_sdp,
                                               offer->preferred_codec,
                                               {.h264 = true,
                                                .h265 = state->config->support_hevc,
                                                .av1 = state->config->support_av1,
                                                .h265_main10 = offer->hdr && state->config->support_hdr,
                                                .av1_10bit = offer->hdr && state->config->support_av1_hdr});
  if (!media) {
    return reply<T>(resp, req, settings, StatusCode::client_error_unprocessable_entity, "No usable codec offered");
  }

  auto session = start_or_resume_session<T>(state, *client, req, *offer, media->hdr);
  if (!session) {
    return reply<T>(resp, req, settings, StatusCode::client_error_not_found, "Unable to start the app");
  }
  if (session->hdr && !media->hdr) {
    return reply<T>(resp,
                    req,
                    settings,
                    StatusCode::client_error_conflict,
                    "This session is in HDR: resume it with HDR and H265 or AV1, or quit it");
  }

  // Only one stream per client: older ids stop being reachable
  auto client_id = state::get_client_id(*client);
  auto id = new_stream_id(streams);
  auto peer = std::make_shared<streaming::webrtc::Peer>();
  auto previous = streams->load();
  streams->update([&](const immer::map<std::uint32_t, Stream> &current) {
    auto updated = current.transient();
    for (const auto &[key, stream] : current) {
      if (stream.client_id == client_id) {
        updated.erase(key);
      }
    }
    updated.set(id, Stream{.session_id = session->session_id, .client_id = client_id, .peer = peer});
    return updated.persistent();
  });

  // Its consumer may still be running if the browser vanished without a DELETE. Not on a first connect: a pause
  // would take a session created through the API out of its lobby
  if (std::any_of(previous->begin(), previous->end(), [&](const auto &entry) {
        return entry.second.session_id == session->session_id;
      })) {
    state->event_bus->fire_event(
        immer::box<events::PauseStreamEvent>(events::PauseStreamEvent{.session_id = session->session_id}));
  }

  auto answer = std::make_shared<boost::promise<std::optional<std::string>>>();
  auto answer_future = answer->get_future();
  state->event_bus->fire_event(
      immer::box<events::WebRTCSession>(events::WebRTCSession{.session_id = session->session_id,
                                                              .producer_id = *session->producer_id->load(),
                                                              .offer_sdp = offer_sdp,
                                                              .offer = *offer,
                                                              .media = *media,
                                                              .app_name = session->app->base.title,
                                                              .ice = settings.ice,
                                                              .peer = peer,
                                                              .answer = answer}));

  auto fail = [&](StatusCode status, std::string_view message) {
    // A newer offer may have replaced this stream, pausing would then end its consumer
    if (streams->load()->find(id)) {
      streams->update([id](const immer::map<std::uint32_t, Stream> &current) { return current.erase(id); });
      state->event_bus->fire_event(
          immer::box<events::PauseStreamEvent>(events::PauseStreamEvent{.session_id = session->session_id}));
    }
    reply<T>(resp, req, settings, status, message);
  };
  if (answer_future.wait_for(boost::chrono::seconds(ANSWER_TIMEOUT.count())) != boost::future_status::ready) {
    return fail(StatusCode::server_error_gateway_timeout, "Timed out creating the answer");
  }
  auto answer_sdp = answer_future.get();
  if (!answer_sdp) {
    return fail(StatusCode::server_error_internal_server_error, "Unable to create the answer");
  }
  reply<T>(resp,
           req,
           settings,
           StatusCode::success_created,
           *answer_sdp,
           {{"Content-Type", "application/sdp"}, {"Location", stream_location(id)}});
}

/**
 * `POST /api/webrtc/pair`: the same PIN flow as Moonlight, the answer is a bearer token that is only ever shown here.
 * The request is approved only when the PIN typed on the host is the one that the browser sent, so that the host
 * user can't approve someone else's request by mistake.
 */
template <class T>
void pair_client(const Response<T> &resp,
                 const Request<T> &req,
                 const immer::box<state::AppState> &state,
                 const Settings &settings) {
  using namespace SimpleWeb;
  auto pair_req = rfl::json::read<PairRequest>(req->content.string());
  if (!pair_req || pair_req->client_name.empty() || !is_valid_pin(pair_req->pin)) {
    return reply<T>(resp,
                    req,
                    settings,
                    StatusCode::client_error_bad_request,
                    "Expected {\"client_name\": ..., \"pin\": \"<4 digits>\"}");
  }

  auto client_ip = req->remote_endpoint().address().to_string();
  auto host_ip = req->local_endpoint().address().to_string();
  logs::log(logs::info, "[WEBRTC] {} ({}) asked to pair", pair_req->client_name, client_ip);

  auto pin = std::make_shared<boost::promise<std::string>>();
  state->event_bus->fire_event(
      immer::box<events::PairSignal>(events::PairSignal{.client_ip = client_ip, .host_ip = host_ip, .user_pin = pin}));

  pin->get_future().then([state, resp, req, settings, name = pair_req->client_name, expected_pin = pair_req->pin](
                             boost::future<std::string> done) {
    std::string entered_pin;
    try {
      entered_pin = done.get();
    } catch (const std::exception &) {
      return reply<T>(resp, req, settings, StatusCode::client_error_request_timeout, "Pairing was cancelled");
    }
    if (entered_pin != expected_pin) {
      logs::log(logs::warning, "[WEBRTC] Rejected pairing of {}: wrong PIN", name);
      return reply<T>(resp, req, settings, StatusCode::client_error_forbidden, "Wrong PIN");
    }
    auto token = state::generate_web_token();
    auto client = state::PairedClient{.web_token_hash = state::hash_web_token(token)};
    client.app_state_folder = std::to_string(state::get_client_id(client));
    state::pair(state->config, client);
    logs::log(logs::info, "[WEBRTC] Succesfully paired {}", name);

    reply<T>(resp,
             req,
             settings,
             StatusCode::success_ok,
             rfl::json::write(PairResponse{.token = token}),
             {{"Content-Type", "application/json"}, {"Cache-Control", "no-store"}});
  });
}

template <class T>
void register_endpoints(SimpleWeb::Server<T> &server,
                        const immer::box<state::AppState> &state,
                        const Settings &settings,
                        const StreamsAtom &streams) {
  using namespace SimpleWeb;
  const auto signaling = std::string("^") + SIGNALING_PATH;

  server.default_resource["GET"] = [settings](auto resp, auto req) {
    reply<T>(resp, req, settings, StatusCode::client_error_not_found);
  };

  server.resource["^/api/webrtc/pair$"]["POST"] = [state, settings](auto resp, auto req) {
    pair_client<T>(resp, req, state, settings);
  };

  server.resource["^/api/webrtc/pair$"]["OPTIONS"] = [settings](auto resp, auto req) {
    reply<T>(resp, req, settings, StatusCode::success_no_content);
  };

  server.resource[signaling + "$"]["GET"] = [settings](auto resp, auto req) {
    reply<T>(resp, req, settings, StatusCode::client_error_method_not_allowed);
  };

  server.resource[signaling + "$"]["OPTIONS"] = [state, settings](auto resp, auto req) {
    // Browsers don't send credentials with a CORS preflight, so that one only gets the CORS headers
    bool preflight = req->header.count("Access-Control-Request-Method") > 0 && req->header.count("Authorization") == 0;
    if (!preflight && !authenticate<T>(req, state)) {
      return reply<T>(resp, req, settings, StatusCode::client_error_unauthorized);
    }

    SimpleWeb::CaseInsensitiveMultimap headers{{"Accept-Post", "application/sdp"}};
    if (!preflight) {
      for (const auto &link : ice_link_headers(settings.ice)) {
        headers.emplace("Link", link);
      }
    }
    reply<T>(resp, req, settings, preflight ? StatusCode::success_no_content : StatusCode::success_ok, {}, headers);
  };

  server.resource[signaling + "$"]["POST"] = [state, settings, streams](auto resp, auto req) {
    post_offer<T>(resp, req, state, settings, streams);
  };

  server.resource[signaling + "/([0-9]+)$"]["PATCH"] = [state, settings, streams](auto resp, auto req) {
    auto client = authenticate<T>(req, state);
    if (!client) {
      return reply<T>(resp, req, settings, StatusCode::client_error_unauthorized);
    }
    auto stream = find_stream<T>(req, streams, *client);
    if (!stream) {
      return reply<T>(resp, req, settings, StatusCode::client_error_not_found);
    }
    if (!has_content_type(req->header, "application/trickle-ice-sdpfrag")) {
      return reply<T>(resp, req, settings, StatusCode::client_error_unsupported_media_type);
    }
    if (auto if_match = req->header.find("If-Match"); if_match != req->header.end() && if_match->second == "*") {
      return reply<T>(resp, req, settings, StatusCode::client_error_unprocessable_entity); // no ICE restart
    }
    stream->second.peer->add_remote_candidates(req->content.string());
    reply<T>(resp, req, settings, StatusCode::success_no_content);
  };

  server.resource[signaling + "/([0-9]+)$"]["DELETE"] = [state, settings, streams](auto resp, auto req) {
    auto client = authenticate<T>(req, state);
    if (!client) {
      return reply<T>(resp, req, settings, StatusCode::client_error_unauthorized);
    }
    auto stream = find_stream<T>(req, streams, *client);
    if (!stream) {
      return reply<T>(resp, req, settings, StatusCode::client_error_not_found);
    }
    // Same as a Moonlight disconnect: the consumer ends, the session stays so that a later POST resumes it
    state->event_bus->fire_event(
        immer::box<events::PauseStreamEvent>(events::PauseStreamEvent{.session_id = stream->second.session_id}));
    streams->update(
        [id = stream->first](const immer::map<std::uint32_t, Stream> &current) { return current.erase(id); });
    reply<T>(resp, req, settings, StatusCode::success_ok);
  };
}

} // namespace wolf::webrtc
