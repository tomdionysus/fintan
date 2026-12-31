//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/http_api.h"

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

#include "dannan/identity/crypto.h"
#include "server/local_token.h"

namespace fintan::server {

namespace {

using dannan::http::Response;
using dannan::http::Status;
using dannan::http::Verb;

std::optional<int> hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return std::nullopt;
}

std::optional<std::string> percent_decoded(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t at = 0; at < text.size(); ++at) {
    if (text[at] != '%') {
      out.push_back(text[at]);
      continue;
    }
    if (at + 2 >= text.size()) return std::nullopt;
    const auto high = hex_digit(text[at + 1]);
    const auto low = hex_digit(text[at + 2]);
    if (!high || !low) return std::nullopt;
    out.push_back(static_cast<char>(*high * 16 + *low));
    at += 2;
  }
  return out;
}

Response json_response(Status status, const std::optional<json::value>& body) {
  Response out;
  out.status = status;
  out.headers.set(boost::beast::http::field::content_type, "application/json");
  out.headers.set(kProductHeader, kProduct);
  if (body) {
    const auto bytes = json::to_bytes(*body);
    out.body.assign(bytes.begin(), bytes.end());
  }
  return out;
}

// A refusal of the caller, in the shape Elasticsearch's security answers with.
Response security_error(Status status, const std::string& reason, bool head) {
  if (head) return json_response(status, std::nullopt);
  const auto code = static_cast<std::int64_t>(static_cast<unsigned>(status));
  const json::object cause{{"type", "security_exception"}, {"reason", reason}};
  json::object error{{"root_cause", json::array{cause}}, {"type", "security_exception"}, {"reason", reason}};
  return json_response(status, json::value(json::object{{"error", std::move(error)}, {"status", code}}));
}

Response unauthenticated(const std::string& reason, bool head) {
  auto out = security_error(Status::unauthorized, reason, head);
  out.headers.insert(boost::beast::http::field::www_authenticate, "Basic realm=\"fintand\", charset=\"UTF-8\"");
  out.headers.insert(boost::beast::http::field::www_authenticate, "Bearer realm=\"fintand\"");
  return out;
}

Response unavailable(const std::string& reason, bool head) { return security_error(Status::service_unavailable, reason, head); }

}  // namespace

std::optional<std::vector<std::string>> target_segments(std::string_view target) {
  const auto path = target.substr(0, target.find_first_of("?#"));
  if (path.empty() || path.front() != '/') return std::nullopt;
  std::vector<std::string> out;
  std::size_t at = 1;
  while (at <= path.size()) {
    const auto slash = path.find('/', at);
    const auto end = slash == std::string_view::npos ? path.size() : slash;
    if (end > at) {
      auto segment = percent_decoded(path.substr(at, end - at));
      if (!segment) return std::nullopt;
      out.push_back(std::move(*segment));
    }
    at = end + 1;
  }
  return out;
}

bool wants_json(std::string_view accept) {
  std::string lower(accept);
  std::transform(lower.begin(), lower.end(), lower.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
  const auto holds = [&](std::string_view type) { return lower.find(type) != std::string::npos; };
  if (holds("text/plain") || holds("text/*") || holds("*/*")) return false;
  return holds("application/json") || holds("application/vnd.elasticsearch+json") || holds("application/*");
}

Response http_response(const ApiReply& reply, bool head) {
  if (!reply.text) return json_response(reply.status, head ? std::nullopt : reply.body);
  auto out = json_response(reply.status, std::nullopt);
  out.headers.set(boost::beast::http::field::content_type, "text/plain; charset=UTF-8");
  if (!head) out.body.assign(reply.text->begin(), reply.text->end());
  return out;
}

Response core_error(Status status, const std::string& reason) {
  const auto code = static_cast<std::int64_t>(static_cast<unsigned>(status));
  const json::object cause{{"type", "http_exception"}, {"reason", reason}};
  json::object error{{"root_cause", json::array{cause}}, {"type", "http_exception"}, {"reason", reason}};
  return json_response(status, json::value(json::object{{"error", std::move(error)}, {"status", code}}));
}

dannan::listen::ListenerConfig http_listener(std::string address, std::uint16_t port, std::shared_ptr<dannan::listen::Certificates> certificates) {
  dannan::listen::ListenerConfig out;
  out.name = "http";
  out.host = std::move(address);
  out.port = port;
  if (certificates) {
    out.tls.alpn = {"http/1.1"};
    out.tls.minimum = dannan::listen::TlsVersion::tls13;  // design 9: TLS 1.3 only, above Dannan's 1.2 default
  }
  out.certificates = std::move(certificates);
  return out;
}

void HttpApi::add_routes(dannan::http::Router& router) {
  const dannan::http::RouteOptions options{.body_limit = _options.body_limit, .idle = _options.idle, .total = std::nullopt};
  for (const auto method : {Verb::get, Verb::head, Verb::put, Verb::post, Verb::delete_}) {
    for (const auto* pattern : {"/", "/{path...}"})
      router.add(method, pattern, [this](std::shared_ptr<dannan::http::Exchange> exchange) { serve(exchange); }, options);
  }
}

void HttpApi::serve(const std::shared_ptr<dannan::http::Exchange>& exchange) {
  const auto head = exchange->head().method() == Verb::head;
  auto segments = target_segments(exchange->head().target());
  if (!segments) {
    exchange->respond(core_error(Status::bad_request, "the request's path holds a malformed escape"));
    return;
  }
  ApiRequest request{.method = exchange->head().method(), .segments = std::move(*segments), .query = exchange->query(), .body = {}, .access = {}};
  std::string accept;
  for (auto [at, end] = exchange->head().equal_range(boost::beast::http::field::accept); at != end; ++at) accept += std::string(at->value()) + ",";
  request.wants_json = wants_json(accept);
  if (!_authentication && _options.local_token.empty()) {
    take(exchange, std::move(request), Caller{});
    return;
  }
  const auto& fields = exchange->head();
  const auto given = fields.count(boost::beast::http::field::authorization);
  if (given == 0) {
    exchange->respond(unauthenticated("missing authentication credentials", head));
    return;
  }
  // Two fields could name two callers, so neither is taken.
  const auto credentials = given == 1 ? credentials_of(fields[boost::beast::http::field::authorization]) : std::nullopt;
  if (!credentials) {
    exchange->respond(unauthenticated("the Authorization field is not one Basic or Bearer credential", head));
    return;
  }
  if (!_options.local_token.empty() && credentials->kind == Credentials::Kind::bearer && local_token_is(credentials->secret)) {
    // The token stands for this machine's own user: from anywhere else it is refused, and goes no further.
    if (!is_loopback(exchange->client())) {
      exchange->respond(unauthenticated("the local token is taken from this machine only", head));
      return;
    }
    take(exchange, std::move(request), Caller{.kind = Caller::Kind::local, .principal = {}});
    return;
  }
  if (!_authentication) {
    exchange->respond(unauthenticated("unable to authenticate with the credentials given", head));
    return;
  }
  try {
    _authentication->authenticator.authenticate(*credentials, [this, exchange, head, request = std::move(request)](Identity identity) mutable {
      if (identity.verdict == Verdict::refused) {
        exchange->respond(unauthenticated("unable to authenticate with the credentials given", head));
      } else if (identity.verdict != Verdict::accepted || identity.principal.subject.empty()) {
        exchange->respond(unavailable("the authenticator did not answer", head));
      } else {
        take(exchange, std::move(request), Caller{.kind = Caller::Kind::known, .principal = std::move(identity.principal)});
      }
    });
  } catch (const std::exception&) {
    exchange->respond(unavailable("the authenticator did not answer", head));
  }
}

bool HttpApi::local_token_is(std::string_view secret) const {
  const auto* given = reinterpret_cast<const std::uint8_t*>(secret.data());
  const auto* held = reinterpret_cast<const std::uint8_t*>(_options.local_token.data());
  return dannan::identity::constant_time_equal({given, secret.size()}, {held, _options.local_token.size()});
}

void HttpApi::take(const std::shared_ptr<dannan::http::Exchange>& exchange, ApiRequest request, Caller caller) {
  const auto head = request.method == Verb::head;
  exchange->read_whole(_options.body_limit,
                       [this, exchange, head, request = std::move(request), caller = std::move(caller)](std::optional<std::string> body, std::string) mutable {
                         if (!body) return;  // past the bound the core has answered 413; otherwise the connection is gone
                         request.body = std::move(*body);
                         _post([this, exchange, head, request = std::move(request), caller = std::move(caller)]() mutable {
                           try {
                             switch (caller.kind) {
                               case Caller::Kind::anyone:
                                 request.access = Access::everything();
                                 break;
                               case Caller::Kind::local:
                                 request.access = Access::everything(std::string(kLocalPrincipal));
                                 break;
                               case Caller::Kind::known:
                                 request.access = _authentication->access(caller.principal);
                                 break;
                             }
                           } catch (const std::exception&) {
                             exchange->respond(unavailable("the caller's roles could not be read", head));
                             return;
                           }
                           _api.handle(request, [exchange, head](ApiReply reply) { exchange->respond(http_response(reply, head)); });
                         });
                       });
}

}  // namespace fintan::server
