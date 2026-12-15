//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "server/api_codec.h"

// A request and its answer as one node sends them to another: what comes back is what went, and what is not one is none.

namespace fintan::server {
namespace {

ApiRequest sample() {
  ApiRequest request;
  request.method = dannan::http::Verb::put;
  request.segments = {"mail", "_doc", "a/b \"c\""};
  request.query = {{"refresh", "wait_for"}, {"x", "1"}, {"x", "2"}};
  request.body = std::string("{\"t\": \"one\"}\n\0\xff", 15);
  request.access = Access("tom", {Grant{{"mail", "log-*"}, {Privilege::write, Privilege::read}}});
  return request;
}

TEST(ServerApiCodec, ARequestComesBackAsItWent) {
  const auto request = sample();
  const auto back = decode_request(encode_request(request));
  ASSERT_TRUE(back);
  EXPECT_EQ(back->method, request.method);
  EXPECT_EQ(back->segments, request.segments);
  EXPECT_EQ(back->query, request.query);
  EXPECT_EQ(back->body, request.body);
  EXPECT_TRUE(back->forwarded);
  EXPECT_EQ(back->access.subject(), "tom");
  EXPECT_FALSE(back->access.administers());
  EXPECT_TRUE(back->access.may(Privilege::write, "log-1"));
  EXPECT_TRUE(back->access.may(Privilege::read, "mail"));
  EXPECT_FALSE(back->access.may(Privilege::manage, "mail"));
  EXPECT_FALSE(back->access.may(Privilege::read, "other"));
}

TEST(ServerApiCodec, AnAdministratorsAccessComesBackWhole) {
  ApiRequest request;
  request.access = Access::everything("root");
  const auto back = decode_request(encode_request(request));
  ASSERT_TRUE(back);
  EXPECT_TRUE(back->access.administers());
  EXPECT_EQ(back->access.subject(), "root");
  // And nothing granted stays nothing.
  request.access = Access();
  EXPECT_FALSE(decode_request(encode_request(request))->access.may_see("mail"));
}

TEST(ServerApiCodec, WhatIsNotARequestIsNone) {
  const auto whole = encode_request(sample());
  const auto head = whole.size() - sample().body.size();
  for (std::size_t length = 0; length < head; ++length) EXPECT_FALSE(decode_request(std::span(whole).first(length))) << length;
  EXPECT_TRUE(decode_request(std::span(whole).first(head)));
  const auto headed = [](const std::string& text) {
    std::vector<std::uint8_t> out{0, 0, 0, static_cast<std::uint8_t>(text.size())};
    out.insert(out.end(), text.begin(), text.end());
    return decode_request(out);
  };
  EXPECT_FALSE(headed("[]"));
  EXPECT_FALSE(headed("{}"));
  EXPECT_FALSE(headed(R"({"method":"NONE","segments":[],"query":[],"access":{"subject":"","everything":true,"grants":[]}})"));
  EXPECT_FALSE(headed(R"({"method":"PUT","segments":[],"query":[["a"]],"access":{"subject":"","everything":true,"grants":[]}})"));
  EXPECT_FALSE(
      headed(R"({"method":"PUT","segments":[],"query":[],"access":{"subject":"","everything":false,"grants":[{"indices":["a"],"privileges":["all"]}]}})"));
  EXPECT_TRUE(headed(R"({"method":"PUT","segments":[],"query":[],"access":{"subject":"","everything":false,"grants":[]}})"));
}

TEST(ServerApiCodec, AnAnswerComesBackAsItWent) {
  const ApiReply reply{.status = dannan::http::Status::created, .body = json::object{{"_id", "1"}, {"n", 3}}};
  const auto back = decode_reply(encode_reply(reply));
  ASSERT_TRUE(back);
  EXPECT_EQ(back->status, reply.status);
  EXPECT_EQ(back->body, reply.body);
  const auto bare = decode_reply(encode_reply(ApiReply{}));
  ASSERT_TRUE(bare);
  EXPECT_FALSE(bare->body);
  for (const std::string text : {"", "[]", "{}", R"({"status": "200"})", R"({"status": 7})"})
    EXPECT_FALSE(decode_reply(std::vector<std::uint8_t>(text.begin(), text.end()))) << text;
}

}  // namespace
}  // namespace fintan::server
