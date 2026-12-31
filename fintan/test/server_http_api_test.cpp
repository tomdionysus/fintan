//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dannan/http/server.h"
#include "dannan/listen/certificates.h"
#include "dannan/listen/listener.h"
#include "dannan/listen/memory.h"
#include "dannan/test/fixtures/temp_dir.h"
#include "fintan/test/api_node.h"
#include "fintan/test/certificate.h"
#include "fintan/test/fake_store.h"
#include "server/authenticator.h"
#include "server/http_api.h"
#include "server/local_token.h"

// fintand's Elasticsearch API over HTTP: Dannan's server with the adapter's routes, driven in memory through the
// listener's injected connections, the worker's posts run on the test's io_context; over TLS, through a loopback
// socket, with a certificate the test makes.

using fintan::server::core_error;
using fintan::server::HttpApi;
using fintan::server::HttpApiOptions;
using fintan::server::target_segments;
using fintan::test::ApiNode;
using fintan::test::certificate;
using fintan::test::FakeCluster;
namespace beast_http = boost::beast::http;
namespace http = dannan::http;
namespace json = dannan::json;

namespace {

using Strings = std::vector<std::string>;

struct Wire {
  explicit Wire(std::shared_ptr<dannan::listen::Certificates> certificates = nullptr,
                std::optional<fintan::server::Authentication> authentication = std::nullopt, std::string local_token = {})
      : http_api(
            node.api, std::move(authentication), [this](std::function<void()> work) { boost::asio::post(io, std::move(work)); },
            HttpApiOptions{.body_limit = 1024, .idle = std::chrono::milliseconds(30000), .local_token = std::move(local_token)}),
        listener(io, fintan::server::http_listener("127.0.0.1", 0, std::move(certificates))) {
    http::Router router;
    http_api.add_routes(router);
    http::ServerOptions options;
    options.default_headers.set(fintan::server::kProductHeader, fintan::server::kProduct);
    options.error_body = core_error;
    server.emplace(io.get_executor(), std::move(options), std::move(router));
    server->serve(listener);
  }

  ~Wire() {
    server->stop();
    listener.stop();
    io.restart();
    io.run_for(std::chrono::milliseconds(200));
  }

  beast_http::response<beast_http::string_body> exchange(http::Verb method, const std::string& target, const std::string& body = "",
                                                         const std::vector<std::string>& authorization = {}, const std::string& accept = "") {
    dannan::listen::MemoryOptions from;
    from.client_address = {boost::asio::ip::make_address(peer), 40000};
    auto injected = listener.inject(io.get_executor(), from);
    auto& client = *injected.client;
    beast_http::request<beast_http::string_body> request{method, target, 11};
    request.set(beast_http::field::host, "localhost");
    if (!body.empty()) request.set(beast_http::field::content_type, "application/json");
    for (const auto& field : authorization) request.insert(beast_http::field::authorization, field);
    if (!accept.empty()) request.set(beast_http::field::accept, accept);
    request.body() = body;
    request.prepare_payload();
    beast_http::response_parser<beast_http::string_body> parser;
    parser.body_limit(1 << 20);
    if (method == http::Verb::head) parser.skip(true);
    boost::beast::flat_buffer buffer;
    bool done = false;
    beast_http::async_write(client, request, [&](boost::system::error_code error, std::size_t) {
      EXPECT_FALSE(error) << error.message();
      beast_http::async_read(client, buffer, parser, [&](boost::system::error_code read_error, std::size_t) {
        EXPECT_FALSE(read_error) << read_error.message();
        done = true;
      });
    });
    io.restart();
    while (!done && io.run_one_for(std::chrono::seconds(5)) > 0) {
    }
    EXPECT_TRUE(done) << "no answer to " << target;
    return parser.release();
  }

  // The address the server sees each request come from.
  std::string peer = "127.0.0.1";
  boost::asio::io_context io;
  FakeCluster documents;
  FakeCluster space;
  ApiNode node{documents, space, "a"};
  HttpApi http_api;
  dannan::listen::StreamListener listener;
  std::optional<http::Server> server;
};

json::value body_of(const beast_http::response<beast_http::string_body>& response) {
  auto value = json::parse(response.body());
  EXPECT_TRUE(value) << response.body();
  return value ? *value : json::value();
}

// Answers as told, keeping what it was asked.
struct FakeAuthenticator : fintan::server::Authenticator {
  void authenticate(const fintan::server::Credentials& credentials, std::function<void(fintan::server::Identity)> done) override {
    asked.push_back(credentials);
    if (fails) throw std::runtime_error("no directory");
    done(answer);
  }

  std::vector<fintan::server::Credentials> asked;
  fintan::server::Identity answer;
  bool fails = false;
};

}  // namespace

TEST(ServerHttpApi, ServesOverTlsGivenACertificate) {
  dannan::test::TempDir directory;
  const auto paths = certificate(directory.path(), false);
  Wire wire(std::make_shared<dannan::listen::Certificates>(paths));
  ASSERT_NE(wire.listener.port(), 0);

  boost::asio::ssl::context client(boost::asio::ssl::context::tls_client);
  client.load_verify_file(paths.chain.string());
  client.set_verify_mode(boost::asio::ssl::verify_peer);
  boost::asio::ssl::stream<boost::asio::ip::tcp::socket> stream(wire.io, client);
  beast_http::request<beast_http::string_body> request{http::Verb::get, "/", 11};
  request.set(beast_http::field::host, "localhost");
  beast_http::response<beast_http::string_body> response;
  boost::beast::flat_buffer buffer;
  bool done = false;
  const boost::asio::ip::tcp::endpoint at(boost::asio::ip::make_address("127.0.0.1"), wire.listener.port());
  stream.next_layer().async_connect(at, [&](boost::system::error_code error) {
    if (error) return ADD_FAILURE() << "connect: " << error.message();
    stream.async_handshake(boost::asio::ssl::stream_base::client, [&](boost::system::error_code handshake) {
      if (handshake) return ADD_FAILURE() << "handshake: " << handshake.message();
      beast_http::async_write(stream, request, [&](boost::system::error_code written, std::size_t) {
        if (written) return ADD_FAILURE() << "write: " << written.message();
        beast_http::async_read(stream, buffer, response, [&](boost::system::error_code read, std::size_t) {
          EXPECT_FALSE(read) << read.message();
          done = true;
        });
      });
    });
  });
  wire.io.restart();
  while (!done && wire.io.run_one_for(std::chrono::seconds(5)) > 0) {
  }
  ASSERT_TRUE(done);
  EXPECT_EQ(response.result(), http::Status::ok);
  EXPECT_EQ(response[fintan::server::kProductHeader], fintan::server::kProduct);
  EXPECT_EQ(body_of(response).at("version").at("number"), "8.15.0");
  boost::system::error_code ignored;
  stream.next_layer().close(ignored);
}

TEST(ServerHttpApi, AClientOfferingOnlyTls12IsTurnedAway) {
  dannan::test::TempDir directory;
  const auto paths = certificate(directory.path(), false);
  Wire wire(std::make_shared<dannan::listen::Certificates>(paths));
  boost::asio::ssl::context client(boost::asio::ssl::context::tls_client);
  client.load_verify_file(paths.chain.string());
  SSL_CTX_set_max_proto_version(client.native_handle(), TLS1_2_VERSION);
  boost::asio::ssl::stream<boost::asio::ip::tcp::socket> stream(wire.io, client);
  std::optional<boost::system::error_code> outcome;
  const boost::asio::ip::tcp::endpoint at(boost::asio::ip::make_address("127.0.0.1"), wire.listener.port());
  stream.next_layer().async_connect(at, [&](boost::system::error_code error) {
    if (error) return ADD_FAILURE() << "connect: " << error.message();
    stream.async_handshake(boost::asio::ssl::stream_base::client, [&](boost::system::error_code handshake) { outcome = handshake; });
  });
  wire.io.restart();
  while (!outcome && wire.io.run_one_for(std::chrono::seconds(5)) > 0) {
  }
  ASSERT_TRUE(outcome);
  EXPECT_TRUE(*outcome) << "a TLS 1.2 handshake was accepted";
  boost::system::error_code ignored;
  stream.next_layer().close(ignored);
}

TEST(ServerHttpApi, AnRsaCertificateIsRefused) {
  dannan::test::TempDir directory;
  EXPECT_THROW(dannan::listen::Certificates(certificate(directory.path(), true)), std::exception);
}

TEST(ServerHttpApi, SplitsTheRawTargetThenDecodesEachSegment) {
  EXPECT_EQ(target_segments("/"), Strings{});
  EXPECT_EQ(target_segments("/mail/_doc/a%2Fb?refresh=true"), (Strings{"mail", "_doc", "a/b"}));
  EXPECT_EQ(target_segments("/mail//_doc/"), (Strings{"mail", "_doc"}));
  EXPECT_EQ(target_segments("/caf%C3%A9%20x"), Strings{"caf\xC3\xA9 x"});
  EXPECT_FALSE(target_segments("/a%zz"));
  EXPECT_FALSE(target_segments("/a%4"));
  EXPECT_FALSE(target_segments("mail"));
  EXPECT_FALSE(target_segments(""));
}

TEST(ServerHttpApi, KnowsAnAcceptThatTakesJsonAndNotText) {
  using fintan::server::wants_json;
  for (const auto* json_alone :
       {"application/json", "Application/JSON; charset=utf-8", "application/vnd.elasticsearch+json; compatible-with=8", "application/*"})
    EXPECT_TRUE(wants_json(json_alone)) << json_alone;
  for (const auto* not_so : {"", "*/*", "text/plain", "text/plain, application/json", "application/json, */*;q=0.1", "application/yaml"})
    EXPECT_FALSE(wants_json(not_so)) << not_so;
}

TEST(ServerHttpApi, ServesCatAsTextOrAsJson) {
  Wire wire;
  EXPECT_EQ(wire.exchange(http::Verb::put, "/mail").result(), http::Status::ok);
  const auto text = wire.exchange(http::Verb::get, "/_cat/indices?h=index,pri");
  EXPECT_EQ(text.result(), http::Status::ok);
  EXPECT_EQ(text[beast_http::field::content_type], "text/plain; charset=UTF-8");
  EXPECT_EQ(text[fintan::server::kProductHeader], fintan::server::kProduct);
  EXPECT_EQ(text.body(), "mail 1\n");
  const auto given = wire.exchange(http::Verb::get, "/_cat/indices?h=index,pri", "", {}, "application/json");
  EXPECT_EQ(given[beast_http::field::content_type], "application/json");
  EXPECT_EQ(body_of(given), json::parse(R"([{"index": "mail", "pri": "1"}])").value());
}

TEST(ServerHttpApi, ServesTheApiAsElasticsearch) {
  Wire wire;
  const auto root = wire.exchange(http::Verb::get, "/");
  EXPECT_EQ(root.result(), http::Status::ok);
  EXPECT_EQ(root[fintan::server::kProductHeader], fintan::server::kProduct);
  EXPECT_EQ(root[beast_http::field::content_type], "application/json");
  EXPECT_EQ(body_of(root).at("version").at("number"), "8.15.0");

  const auto put = wire.exchange(http::Verb::put, "/mail/_doc/a%2Fb", R"({"t": "one"})");
  EXPECT_EQ(put.result(), http::Status::created) << put.body();
  const auto got = wire.exchange(http::Verb::get, "/mail/_doc/a%2Fb?_source=true");
  EXPECT_EQ(got.result(), http::Status::ok);
  EXPECT_EQ(body_of(got).at("_id"), "a/b");
  EXPECT_EQ(body_of(got).at("_source"), json::parse(R"({"t": "one"})").value());

  const auto exists = wire.exchange(http::Verb::head, "/mail");
  EXPECT_EQ(exists.result(), http::Status::ok);
  EXPECT_TRUE(exists.body().empty());
  EXPECT_EQ(wire.exchange(http::Verb::head, "/other").result(), http::Status::not_found);
  const auto unknown = wire.exchange(http::Verb::get, "/mail/_nothing/a/b");
  EXPECT_EQ(unknown.result(), http::Status::bad_request);
  EXPECT_EQ(unknown[fintan::server::kProductHeader], fintan::server::kProduct);
}

TEST(ServerHttpApi, TheCoresOwnAnswersAreElasticsearchsToo) {
  Wire wire;
  const auto large = wire.exchange(http::Verb::put, "/mail/_doc/1", R"({"t": ")" + std::string(2000, 'x') + R"("})");
  EXPECT_EQ(large.result(), http::Status::payload_too_large);
  EXPECT_EQ(large[fintan::server::kProductHeader], fintan::server::kProduct);
  EXPECT_EQ(body_of(large).at("status"), 413);

  const auto patch = wire.exchange(http::Verb::patch, "/mail");
  EXPECT_EQ(patch.result(), http::Status::method_not_allowed);
  EXPECT_EQ(patch[fintan::server::kProductHeader], fintan::server::kProduct);
  EXPECT_EQ(body_of(patch).at("error").at("type"), "http_exception");
}

TEST(ServerHttpApi, ACallerIsKnownBeforeItsRequestIsTaken) {
  FakeAuthenticator authenticator;
  std::vector<std::string> principals;
  bool roles_answer = true;
  const auto access = [&](const fintan::server::Principal& principal) {
    if (!roles_answer) throw std::runtime_error("the roles' space did not answer");
    principals.push_back(principal.subject);
    return fintan::server::Access(principal.subject, {{.indices = {"mail"}, .privileges = {fintan::server::Privilege::read}}});
  };
  Wire wire(nullptr, fintan::server::Authentication{authenticator, access});
  const Strings bearer{"Bearer token-1"};

  // None, two, or one that cannot be read: 401, and the authenticator is not asked.
  for (const auto& fields : {Strings{}, Strings{"Bearer a", "Bearer b"}, Strings{"Basic YTo="}, Strings{"ApiKey x"}}) {
    const auto refused = wire.exchange(http::Verb::get, "/", "", fields);
    EXPECT_EQ(refused.result(), http::Status::unauthorized);
    EXPECT_EQ(body_of(refused).at("error").at("type"), "security_exception");
    EXPECT_EQ(refused.count(beast_http::field::www_authenticate), 2u);
    EXPECT_EQ(refused[fintan::server::kProductHeader], fintan::server::kProduct);
  }
  EXPECT_TRUE(authenticator.asked.empty());

  authenticator.answer = {.verdict = fintan::server::Verdict::refused, .principal = {}};
  EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", bearer).result(), http::Status::unauthorized);
  ASSERT_EQ(authenticator.asked.size(), 1u);
  EXPECT_EQ(authenticator.asked[0].secret, "token-1");
  const auto head = wire.exchange(http::Verb::head, "/", "", bearer);
  EXPECT_EQ(head.result(), http::Status::unauthorized);

  // Refused before its body is read: 401, not the 413 its size would get.
  EXPECT_EQ(wire.exchange(http::Verb::put, "/mail/_doc/1", R"({"t": ")" + std::string(2000, 'x') + R"("})", bearer).result(), http::Status::unauthorized);

  // No answer, a throw, or an acceptance naming nobody: 503.
  authenticator.answer = {.verdict = fintan::server::Verdict::unavailable, .principal = {}};
  EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", bearer).result(), http::Status::service_unavailable);
  authenticator.answer = {.verdict = fintan::server::Verdict::accepted, .principal = {}};
  EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", bearer).result(), http::Status::service_unavailable);
  authenticator.fails = true;
  EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", bearer).result(), http::Status::service_unavailable);
  authenticator.fails = false;
  EXPECT_TRUE(principals.empty());

  // Known, it is served what its roles allow.
  authenticator.answer = {.verdict = fintan::server::Verdict::accepted, .principal = {.subject = "bob", .scopes = {}, .groups = {}}};
  EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", bearer).result(), http::Status::ok);
  EXPECT_EQ(wire.exchange(http::Verb::get, "/mail", "", bearer).result(), http::Status::not_found);
  EXPECT_EQ(wire.exchange(http::Verb::put, "/mail", "", bearer).result(), http::Status::forbidden);
  EXPECT_EQ(wire.exchange(http::Verb::get, "/other", "", bearer).result(), http::Status::forbidden);
  EXPECT_EQ(principals, (Strings{"bob", "bob", "bob", "bob"}));
  roles_answer = false;
  EXPECT_EQ(wire.exchange(http::Verb::get, "/mail", "", bearer).result(), http::Status::service_unavailable);
}

// A local node's token (design 9.2): from a loopback peer, the principal `local` with every privilege; from any other
// peer, refused, so the token alone never reaches the node from the network. Other credentials go to the authenticator.
TEST(ServerHttpApi, ALocalTokenIsTakenFromALoopbackPeerOnly) {
  const std::string token(fintan::server::kTokenLength, 'T');
  const Strings bearer{"Bearer " + token};
  Wire wire(nullptr, std::nullopt, token);

  // With a token set, nothing passes unchecked.
  for (const auto& fields : {Strings{}, Strings{"Bearer " + std::string(fintan::server::kTokenLength, 'U')}, Strings{"Bearer " + token + "T"},
                             Strings{"Bearer " + token.substr(1)}, Strings{"Basic bG9jYWw6" + std::string("VFRU")}}) {
    const auto refused = wire.exchange(http::Verb::get, "/", "", fields);
    EXPECT_EQ(refused.result(), http::Status::unauthorized);
    EXPECT_EQ(body_of(refused).at("error").at("type"), "security_exception");
  }

  // From loopback, everything: an index made, a document written and read, and the roles, an administrator's.
  for (const auto* own : {"127.0.0.1", "127.0.0.2", "::1", "::ffff:127.0.0.1"}) {
    wire.peer = own;
    EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", bearer).result(), http::Status::ok) << own;
  }
  wire.peer = "127.0.0.1";
  EXPECT_EQ(wire.exchange(http::Verb::put, "/mail", "", bearer).result(), http::Status::ok);
  EXPECT_EQ(wire.exchange(http::Verb::put, "/mail/_doc/1", R"({"t": "x"})", bearer).result(), http::Status::created);
  EXPECT_EQ(wire.exchange(http::Verb::get, "/mail/_doc/1", "", bearer).result(), http::Status::ok);
  EXPECT_EQ(wire.exchange(http::Verb::get, "/_security/role", "", bearer).result(), http::Status::ok);

  // From any other peer, the right token is refused, before the body is read.
  for (const auto* other : {"10.44.1.247", "192.168.1.2", "::ffff:10.0.0.1", "fe80::1", "2001:db8::1"}) {
    wire.peer = other;
    const auto refused = wire.exchange(http::Verb::get, "/mail/_doc/1", "", bearer);
    EXPECT_EQ(refused.result(), http::Status::unauthorized) << other;
    EXPECT_EQ(body_of(refused).at("error").at("type"), "security_exception") << other;
    EXPECT_EQ(refused.body().find(token), std::string::npos);
    EXPECT_EQ(wire.exchange(http::Verb::put, "/mail/_doc/2", R"({"t": ")" + std::string(2000, 'x') + R"("})", bearer).result(), http::Status::unauthorized)
        << other;
  }
}

// With an authenticator as well, the token is still the local caller's, and any other credential is the authenticator's.
TEST(ServerHttpApi, ALocalTokenStandsBesideTheAuthenticator) {
  const std::string token(fintan::server::kTokenLength, 'T');
  FakeAuthenticator authenticator;
  authenticator.answer = {.verdict = fintan::server::Verdict::accepted, .principal = {.subject = "bob", .scopes = {}, .groups = {}}};
  std::vector<std::string> principals;
  const auto access = [&](const fintan::server::Principal& principal) {
    principals.push_back(principal.subject);
    return fintan::server::Access(principal.subject, {});
  };
  Wire wire(nullptr, fintan::server::Authentication{authenticator, access}, token);
  EXPECT_EQ(wire.exchange(http::Verb::get, "/_security/role", "", {"Bearer " + token}).result(), http::Status::ok);
  EXPECT_TRUE(authenticator.asked.empty());
  EXPECT_EQ(wire.exchange(http::Verb::get, "/_security/role", "", {"Bearer other"}).result(), http::Status::forbidden);
  ASSERT_EQ(authenticator.asked.size(), 1u);
  EXPECT_EQ(authenticator.asked[0].secret, "other");
  EXPECT_EQ(principals, (Strings{"bob"}));
  // From another peer the token is refused, and never handed to the authenticator.
  wire.peer = "10.44.1.247";
  EXPECT_EQ(wire.exchange(http::Verb::get, "/", "", {"Bearer " + token}).result(), http::Status::unauthorized);
  EXPECT_EQ(authenticator.asked.size(), 1u);
}
