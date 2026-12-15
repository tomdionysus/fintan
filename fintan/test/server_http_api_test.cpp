//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dannan/http/server.h"
#include "dannan/listen/listener.h"
#include "fintan/test/api_node.h"
#include "fintan/test/fake_store.h"
#include "server/http_api.h"

// fintand's Elasticsearch API over HTTP: Dannan's server with the adapter's routes, driven in memory through the
// listener's injected connections, the worker's posts run on the test's io_context.

using fintan::server::core_error;
using fintan::server::HttpApi;
using fintan::server::HttpApiOptions;
using fintan::server::target_segments;
using fintan::test::ApiNode;
using fintan::test::FakeCluster;
namespace beast_http = boost::beast::http;
namespace http = dannan::http;
namespace json = dannan::json;

namespace {

using Strings = std::vector<std::string>;

dannan::listen::ListenerConfig loopback() {
  dannan::listen::ListenerConfig config;
  config.name = "api";
  config.host = "127.0.0.1";
  return config;
}

struct Wire {
  Wire()
      : http_api(
            node.api, [this](std::function<void()> work) { boost::asio::post(io, std::move(work)); },
            HttpApiOptions{.body_limit = 1024, .idle = std::chrono::milliseconds(30000)}),
        listener(io, loopback()) {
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

  beast_http::response<beast_http::string_body> exchange(http::Verb method, const std::string& target, const std::string& body = "") {
    auto injected = listener.inject(io.get_executor());
    auto& client = *injected.client;
    beast_http::request<beast_http::string_body> request{method, target, 11};
    request.set(beast_http::field::host, "localhost");
    if (!body.empty()) request.set(beast_http::field::content_type, "application/json");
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

}  // namespace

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
