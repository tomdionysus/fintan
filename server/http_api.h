//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/http/server.h"
#include "dannan/listen/certificates.h"
#include "dannan/listen/listener.h"
#include "server/access.h"
#include "server/api.h"
#include "server/authenticator.h"

// fintand's Elasticsearch API over HTTP (design 9, step 9c), the adapter between Dannan's HTTP server and Api: every
// method Api answers, on every path, read whole up to a bound and handed to the worker, which calls Api::handle; the
// answer goes back through the exchange, which may be answered from any thread. Every answer, the HTTP core's own
// errors included when the root sets ServerOptions from here, says `X-Elastic-Product: Elasticsearch`, which
// Elasticsearch's own clients look for.
//
// With an authenticator or a local token, a request's credentials are checked before its body is read: none, or
// refused ones, are 401, and an authenticator or roles that cannot answer are 503, never a pass. What the caller may do is then worked out on
// the worker, with each request, and goes with it to the API.
//
// The path's segments are split from the request's raw target, then each percent-decoded, so a document id holding an
// encoded '/' is one segment, as Elasticsearch reads it.

namespace fintan::server {

struct HttpApiOptions {
  std::uint64_t body_limit = std::uint64_t{100} << 20;  // Elasticsearch's http.max_content_length; past it, 413
  // No byte either way for this long closes the connection, the API's work on the answer included: well past what a
  // request may take, as a caller cut off does not know which of its writes stand.
  std::chrono::milliseconds idle{300000};
  // A local node's token (server/local_token.h), empty for none. Given, a Bearer credential equal to it, compared in
  // constant time, is the principal `local` with every privilege when it comes from a loopback peer, and is refused
  // from any other; any other credential goes to the authenticator, and is refused when there is none.
  std::string local_token;
};

// The target's path split on '/', empty segments dropped, each percent-decoded; none for a target that is not a path
// ('/' first) or holds a malformed escape. The query is the HTTP core's, already decoded.
std::optional<std::vector<std::string>> target_segments(std::string_view target);

// Whether an Accept field takes JSON, Elasticsearch's own type of it too, and not plain text. "*/*" takes both.
bool wants_json(std::string_view accept);

// The reply as HTTP: its status, its JSON body or its text (none for HEAD), the Content-Type of either and the product header.
dannan::http::Response http_response(const ApiReply& reply, bool head);

// The HTTP core's own answers (400, 404, 405, 408, 413, 431, 500, 503) in Elasticsearch's error shape, for
// ServerOptions::error_body.
dannan::http::Response core_error(dannan::http::Status status, const std::string& reason);

// The listener the API is served on, named "http": its address and port, and TLS over `certificates` when given,
// offering http/1.1 by ALPN. None: plain HTTP.
dannan::listen::ListenerConfig http_listener(std::string address, std::uint16_t port, std::shared_ptr<dannan::listen::Certificates> certificates);

// The header every answer carries, for ServerOptions::default_headers.
inline constexpr std::string_view kProductHeader = "X-Elastic-Product";
inline constexpr std::string_view kProduct = "Elasticsearch";

// The principal a local node's token names.
inline constexpr std::string_view kLocalPrincipal = "local";

// How callers are known and what they may do.
struct Authentication {
  Authenticator& authenticator;
  // What the principal may do, worked out on the worker; a throw is answered 503.
  std::function<Access(const Principal&)> access;
};

class HttpApi {
 public:
  // Runs the work on the worker, the one thread every call to the API, the indexes and the document store runs on.
  using Post = std::function<void(std::function<void()>)>;

  // `api` is called only through `post`. No `authentication` and no local token: every caller may do everything, so
  // the root must listen on loopback only. Must outlive the server its routes are given to, and the authenticator's last answer.
  HttpApi(Api& api, std::optional<Authentication> authentication, Post post, HttpApiOptions options = {})
      : _api(api), _authentication(std::move(authentication)), _post(std::move(post)), _options(options) {}

  // Adds `/` and `/{path...}` for GET, HEAD, PUT, POST and DELETE.
  void add_routes(dannan::http::Router& router);

 private:
  void serve(const std::shared_ptr<dannan::http::Exchange>& exchange);
  // Who a request is from, once its credentials are checked.
  struct Caller {
    enum class Kind { anyone, local, known };  // anyone: nothing is checked
    Kind kind = Kind::anyone;
    Principal principal;  // known's
  };
  // Whether a Bearer secret is the local token, in constant time.
  bool local_token_is(std::string_view secret) const;
  // Reads the body and hands the request to the API, with what the caller may do.
  void take(const std::shared_ptr<dannan::http::Exchange>& exchange, ApiRequest request, Caller caller);

  Api& _api;
  std::optional<Authentication> _authentication;
  Post _post;
  HttpApiOptions _options;
};

}  // namespace fintan::server
