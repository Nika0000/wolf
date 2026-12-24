#pragma once

#include <algorithm>
#include <cctype>
#include <events/events.hpp>
#include <fmt/format.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/**
 * Pure helpers of the browser (WebRTC) HTTP server: settings, bearer tokens, CORS and ICE `Link` headers.
 * Contract: docs/modules/dev/pages/webrtc.adoc
 */
namespace wolf::webrtc {

using EnvGetter = std::function<std::optional<std::string>(const char *)>;

struct Settings {
  bool enabled = false;
  int port = 47986;
  bool plain_http = false;                       ///< serve HTTP, for deployments behind a TLS terminating reverse proxy
  std::vector<std::string> allowed_origins = {}; ///< CORS, "*" allows any origin
  events::WebRTCIceConfig ice = {};
};

inline std::vector<std::string> split_list(std::string_view list, char sep = ',') {
  std::vector<std::string> out;
  while (!list.empty()) {
    auto end = list.find(sep);
    auto item = list.substr(0, end);
    list = end == std::string_view::npos ? std::string_view{} : list.substr(end + 1);
    auto first = item.find_first_not_of(" \t");
    auto last = item.find_last_not_of(" \t");
    if (first != std::string_view::npos) {
      out.emplace_back(item.substr(first, last - first + 1));
    }
  }
  return out;
}

/**
 * Reads the `WOLF_WEBRTC_*` settings, invalid values fall back to their defaults
 */
inline Settings load_settings(const EnvGetter &get_env) {
  auto get = [&](const char *name) -> std::optional<std::string> {
    auto value = get_env(name);
    return value && !value->empty() ? value : std::nullopt;
  };
  auto get_uint = [&](const char *name, unsigned max) -> std::optional<unsigned> {
    auto value = get(name);
    if (!value || value->find_first_not_of("0123456789") != std::string::npos || value->size() > 5) {
      return std::nullopt;
    }
    auto parsed = static_cast<unsigned>(std::stoul(*value));
    return parsed >= 1 && parsed <= max ? std::optional{parsed} : std::nullopt;
  };
  auto is_true = [&](const char *name, bool def) {
    auto value = get(name);
    return value ? (*value == "true" || *value == "TRUE" || *value == "1") : def;
  };

  Settings settings;
  settings.enabled = is_true("WOLF_WEBRTC_ENABLED", settings.enabled);
  settings.plain_http = is_true("WOLF_WEBRTC_HTTP_ONLY", settings.plain_http);
  settings.port = static_cast<int>(get_uint("WOLF_WEBRTC_PORT", 65535).value_or(settings.port));
  settings.allowed_origins = split_list(get("WOLF_WEBRTC_ALLOWED_ORIGINS").value_or(""));
  settings.ice.stun_server = get("WOLF_WEBRTC_STUN").value_or("");
  settings.ice.turn_server = get("WOLF_WEBRTC_TURN").value_or("");
  settings.ice.nat_1to1_ip = get("WOLF_WEBRTC_NAT_1TO1_IP");
  auto port_min = get_uint("WOLF_WEBRTC_UDP_PORT_MIN", 65535);
  auto port_max = get_uint("WOLF_WEBRTC_UDP_PORT_MAX", 65535);
  if (port_min && port_max && *port_min <= *port_max) { // the ICE agent needs both bounds
    settings.ice.udp_port_min = port_min;
    settings.ice.udp_port_max = port_max;
  }
  return settings;
}

/**
 * @return true for a pairing PIN that can be typed in the PIN page: exactly 4 digits
 */
inline bool is_valid_pin(std::string_view pin) {
  return pin.size() == 4 && pin.find_first_not_of("0123456789") == std::string_view::npos;
}

/**
 * @return the token of an `Authorization: Bearer <token>` header value
 */
inline std::optional<std::string> parse_bearer(std::string_view authorization) {
  constexpr std::string_view prefix = "Bearer ";
  if (authorization.size() <= prefix.size() ||
      !std::equal(prefix.begin(), prefix.end(), authorization.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
      })) {
    return std::nullopt;
  }
  auto token = authorization.substr(prefix.size());
  auto first = token.find_first_not_of(' ');
  if (first == std::string_view::npos) {
    return std::nullopt;
  }
  return std::string(token.substr(first));
}

/**
 * @return the value for `Access-Control-Allow-Origin`, empty when `origin` isn't allowed (or there's none)
 */
inline std::string cors_allow_origin(const std::vector<std::string> &allowed_origins, std::string_view origin) {
  if (origin.empty()) {
    return {};
  }
  for (const auto &allowed : allowed_origins) {
    if (allowed == "*") {
      return "*";
    }
    if (allowed == origin) {
      return std::string(origin);
    }
  }
  return {};
}

inline std::string percent_decode(std::string_view in) {
  std::string out;
  for (std::size_t i = 0; i < in.size(); i++) {
    if (in[i] == '%' && i + 2 < in.size() && std::isxdigit(static_cast<unsigned char>(in[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(in[i + 2]))) {
      out.push_back(static_cast<char>(std::stoi(std::string(in.substr(i + 1, 2)), nullptr, 16)));
      i += 2;
    } else {
      out.push_back(in[i]);
    }
  }
  return out;
}

inline std::string quote_link_param(std::string_view value) {
  std::string out = "\"";
  for (char c : value) {
    if (c == '\\' || c == '"') {
      out.push_back('\\');
    }
    out.push_back(c);
  }
  return out + "\"";
}

/**
 * Converts a webrtcbin server URL (`stun://host:port`, `turn://user:pass@host:port`) into the `Link` header value
 * of an ICE server: `<turn:host:port>; rel="ice-server"; username="user"; credential="pass"`
 *
 * @return std::nullopt for an empty or malformed URL
 */
inline std::optional<std::string> ice_link_header(std::string_view url) {
  auto scheme_end = url.find("://");
  if (scheme_end == std::string_view::npos || scheme_end == 0) {
    return std::nullopt;
  }
  auto scheme = url.substr(0, scheme_end);
  auto rest = url.substr(scheme_end + 3);
  std::string_view userinfo;
  if (auto at = rest.rfind('@'); at != std::string_view::npos) {
    userinfo = rest.substr(0, at);
    rest = rest.substr(at + 1);
  }
  if (rest.empty()) {
    return std::nullopt;
  }

  auto header = fmt::format("<{}:{}>; rel=\"ice-server\"", scheme, rest);
  if (!userinfo.empty()) {
    auto colon = userinfo.find(':');
    header += "; username=" + quote_link_param(percent_decode(userinfo.substr(0, colon)));
    if (colon != std::string_view::npos) {
      header += "; credential=" + quote_link_param(percent_decode(userinfo.substr(colon + 1)));
    }
  }
  return header;
}

/**
 * @return one `Link` header value for each configured ICE server
 */
inline std::vector<std::string> ice_link_headers(const events::WebRTCIceConfig &ice) {
  std::vector<std::string> headers;
  for (const auto &url : {ice.stun_server, ice.turn_server}) {
    if (auto header = ice_link_header(url)) {
      headers.push_back(*header);
    }
  }
  return headers;
}

} // namespace wolf::webrtc
