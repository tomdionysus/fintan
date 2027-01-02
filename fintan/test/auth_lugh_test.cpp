//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <array>
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/json.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define FINTAN_KEEP_LUGH_PLUGIN_MAPPED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FINTAN_KEEP_LUGH_PLUGIN_MAPPED 1
#endif
#endif
#ifdef FINTAN_KEEP_LUGH_PLUGIN_MAPPED
#include <dlfcn.h>
#endif

#include "dannan/contract/time_source.h"
#include "dannan/listen/listener.h"
#include "dannan/test/fixtures/recording_sink.h"
#include "dannan/test/fixtures/stepped_time.h"
#include "dannan/test/fixtures/temp_dir.h"
#include "fintan/test/certificate.h"
#include "lugh/client/testing.h"
#include "plugins/auth_lugh/basic_check.h"
#include "plugins/auth_lugh/key_file.h"
#include "plugins/auth_lugh/ldap.h"
#include "plugins/auth_lugh/ldaps_directory.h"
#include "plugins/auth_lugh/settings.h"
#include "plugins/auth_lugh/token_check.h"
#include "plugins/auth_lugh/token_groups.h"
#include "server/plugin_authenticator.h"
#include "server/plugin_library.h"

#ifndef FINTAN_LUGH_PLUGIN
#error "FINTAN_LUGH_PLUGIN must name the Lugh plugin"
#endif

// The Lugh authenticator plugin (design 9.3): its parts over a fake HTTPS and tokens signed as Lugh signs them, then the
// built library through fintand's own loader.

namespace fintan::auth_lugh {
namespace {

using namespace std::chrono_literals;
using dannan::identity::SigningAlgorithm;
using dannan::identity::SigningKey;
using Verdict = Answer::Verdict;
namespace fake = lugh::client::testing;

constexpr std::uint64_t kNow = 1'800'000'000;
const std::string kIssuer = "https://lugh.example";
const std::string kOther = "https://other.example";

std::string why_not(const std::string& yaml) {
  const auto read = read_settings(yaml);
  const auto* why = std::get_if<std::string>(&read);
  return why != nullptr ? *why : "(read)";
}

TEST(AuthLughSettings, IssuersAnAudienceAndRoots) {
  const auto read = read_settings("issuers: [https://a.example, 'https://b.example:8443']\naudience: fintan\nca: /etc/ca.pem\n");
  const auto* settings = std::get_if<Settings>(&read);
  ASSERT_NE(settings, nullptr);
  EXPECT_EQ(settings->issuers, (std::vector<std::string>{"https://a.example", "https://b.example:8443"}));
  EXPECT_EQ(settings->audience, "fintan");
  EXPECT_EQ(settings->ca, "/etc/ca.pem");
  EXPECT_FALSE(settings->ldap);
}

TEST(AuthLughSettings, LdapNamesAHostAndABase) {
  const std::string good = "issuers: [https://a.example]\naudience: fintan\n";
  const auto read = read_settings(good + "ldap: {host: lugh.example, base_dn: 'dc=example,dc=com'}");
  const auto* settings = std::get_if<Settings>(&read);
  ASSERT_NE(settings, nullptr);
  ASSERT_TRUE(settings->ldap);
  EXPECT_EQ(settings->ldap->host, "lugh.example");
  EXPECT_EQ(settings->ldap->port, 636);
  EXPECT_EQ(settings->ldap->base_dn, "dc=example,dc=com");
  EXPECT_NE(why_not(good + "ldap: x").find("ldap is a map"), std::string::npos);
  EXPECT_NE(why_not(good + "ldap: {host: a}").find("ldap.base_dn is required"), std::string::npos);
  EXPECT_NE(why_not(good + "ldap: {base_dn: 'dc=a'}").find("ldap.host is required"), std::string::npos);
  EXPECT_NE(why_not(good + "ldap: {host: a, base_dn: 'dc=a', port: 0}").find("ldap.port"), std::string::npos);
  EXPECT_NE(why_not(good + "ldap: {host: a, base_dn: 'dc=a', port: 70000}").find("cannot be read"), std::string::npos);
  EXPECT_NE(why_not(good + "ldap: {host: a, base_dn: 'dc=a', starttls: true}").find("no setting \"ldap.starttls\""), std::string::npos);
}

TEST(AuthLughSettings, AClientNamesItsKeyAndKid) {
  const std::string good = "issuers: [https://a.example]\naudience: fintan\n";
  const auto read = read_settings(good + "client: {id: fintan-groups, key: /etc/key.pem, kid: k1}");
  const auto* settings = std::get_if<Settings>(&read);
  ASSERT_NE(settings, nullptr);
  ASSERT_TRUE(settings->client);
  EXPECT_EQ(settings->client->id, "fintan-groups");
  EXPECT_EQ(settings->client->key, "/etc/key.pem");
  EXPECT_EQ(settings->client->kid, "k1");
  EXPECT_NE(why_not(good + "client: x").find("client is a map"), std::string::npos);
  EXPECT_NE(why_not(good + "client: {key: a, kid: b}").find("client.id is required"), std::string::npos);
  EXPECT_NE(why_not(good + "client: {id: a, kid: b}").find("client.key is required"), std::string::npos);
  EXPECT_NE(why_not(good + "client: {id: a, key: b}").find("client.kid is required"), std::string::npos);
  EXPECT_NE(why_not(good + "client: {id: a, key: b, kid: c, secret: d}").find("no setting \"client.secret\""), std::string::npos);
}

TEST(AuthLughSettings, WhatCannotBeUsedIsRefusedWithItsReason) {
  const std::string good = "issuers: [https://a.example]\naudience: fintan\n";
  EXPECT_EQ(why_not(good), "(read)");
  EXPECT_NE(why_not("").find("are a map"), std::string::npos);
  EXPECT_NE(why_not("audience: fintan").find("issuers is required"), std::string::npos);
  EXPECT_NE(why_not("issuers: []\naudience: fintan").find("issuers is required"), std::string::npos);
  EXPECT_NE(why_not("issuers: https://a.example\naudience: fintan").find("is a list"), std::string::npos);
  EXPECT_NE(why_not("issuers: ['http://a.example']\naudience: fintan").find("https URL"), std::string::npos);
  EXPECT_NE(why_not("issuers: [https://a.example, https://a.example]\naudience: fintan").find("twice"), std::string::npos);
  EXPECT_NE(why_not("issuers: [https://a.example]").find("audience is required"), std::string::npos);
  EXPECT_NE(why_not("issuers: [https://a.example]\naudience: ''").find("audience is empty"), std::string::npos);
  EXPECT_NE(why_not(good + "audiense: x").find("no setting \"audiense\""), std::string::npos);
  EXPECT_NE(why_not(good + "ca: [a]").find("cannot be read"), std::string::npos);
  EXPECT_NE(why_not("{").find("cannot be read"), std::string::npos);
}

struct Fixture {
  dannan::test::SteppedTime time;
  dannan::test::SteppedWall wall{kNow * 1000};
  boost::asio::io_context io;
  fake::FakeHttps https;
  SigningKey key = SigningKey::generate(SigningAlgorithm::ed25519);
  lugh::client::RelyingParty tokens{https, io.get_executor(), {.issuers = {kIssuer, kOther}, .audience = "fintan", .ca_path = {}, .keys = {}}, time, wall};

  // Only the first issuer answers.
  void serve() {
    https.answer(kIssuer + "/.well-known/openid-configuration", 200, {{"issuer", kIssuer}, {"jwks_uri", kIssuer + "/jwks"}});
    https.answer(kIssuer + "/jwks", 200, fake::jwks(key, "k1"));
  }
  void run() {
    tokens.start();
    for (int i = 0; i < 20; ++i) {
      io.restart();
      io.run_for(1ms);
    }
  }
  static boost::json::object claims(const std::string& issuer = kIssuer) {
    return {{"iss", issuer},     {"sub", "user-1"}, {"aud", "fintan"}, {"client_id", "app"},
            {"exp", kNow + 300}, {"iat", kNow},     {"jti", "j1"},     {"scope", "search logs"}};
  }
  Answer check(const boost::json::object& with, const std::string& kid = "k1") { return check_token(tokens, fake::sign_access_token(key, kid, with)).answer; }
};

TEST(AuthLughToken, AGoodTokenGivesItsSubjectAndScopes) {
  Fixture f;
  f.serve();
  f.run();
  const auto got = f.check(Fixture::claims());
  EXPECT_EQ(got.verdict, Verdict::accepted) << got.why;
  EXPECT_EQ(got.subject, "user-1");
  EXPECT_EQ(got.scopes, (std::vector<std::string>{"search", "logs"}));
  EXPECT_TRUE(got.groups.empty());
}

TEST(AuthLughToken, AnApplicationsOwnTokenIsNotAPersons) {
  Fixture f;
  f.serve();
  f.run();
  const auto person = check_token(f.tokens, fake::sign_access_token(f.key, "k1", Fixture::claims()));
  EXPECT_TRUE(person.person);
  EXPECT_EQ(person.issuer, kIssuer);
  auto own = Fixture::claims();
  own["sub"] = "app";
  const auto application = check_token(f.tokens, fake::sign_access_token(f.key, "k1", own));
  EXPECT_EQ(application.answer.verdict, Verdict::accepted);
  EXPECT_FALSE(application.person);
}

TEST(AuthLughToken, ATokenNotForFintanOrNotInTimeOrNotSignedByItsIssuerIsRefused) {
  Fixture f;
  f.serve();
  f.run();
  auto audience = Fixture::claims();
  audience["aud"] = "another";
  EXPECT_EQ(f.check(audience).verdict, Verdict::refused);
  auto late = Fixture::claims();
  late["exp"] = kNow - 120;
  EXPECT_EQ(f.check(late).verdict, Verdict::refused);
  EXPECT_EQ(f.check(Fixture::claims(), "k2").verdict, Verdict::refused);
  EXPECT_EQ(f.check(Fixture::claims("https://unknown.example")).verdict, Verdict::refused);
  const auto forger = SigningKey::generate(SigningAlgorithm::ed25519);
  const auto forged = check_token(f.tokens, fake::sign_access_token(forger, "k1", Fixture::claims())).answer;
  EXPECT_EQ(forged.verdict, Verdict::refused);
  EXPECT_TRUE(forged.subject.empty());
  EXPECT_TRUE(forged.scopes.empty());
  for (const auto* junk : {"junk", "a.b", "a.b.c", "..", "a.!!.c", "a.e30.c"}) EXPECT_EQ(check_token(f.tokens, junk).answer.verdict, Verdict::refused) << junk;
}

TEST(AuthLughToken, ATokenBoundToAKeyOrCertificateIsRefused) {
  Fixture f;
  f.serve();
  f.run();
  for (const auto* binding : {"jkt", "x5t#S256"}) {
    auto bound = Fixture::claims();
    bound["cnf"] = boost::json::object{{binding, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"}};
    const auto got = f.check(bound);
    EXPECT_EQ(got.verdict, Verdict::refused) << binding;
    EXPECT_NE(got.why.find("bound to"), std::string::npos) << got.why;
  }
}

TEST(AuthLughToken, UntilItsIssuersKeysComeATokenIsUnavailableAndOthersAreStillRefused) {
  Fixture f;
  f.serve();
  f.run();
  const auto waiting = f.check(Fixture::claims(kOther));
  EXPECT_EQ(waiting.verdict, Verdict::unavailable);
  EXPECT_NE(waiting.why.find(kOther), std::string::npos) << waiting.why;
  EXPECT_EQ(check_token(f.tokens, "junk").answer.verdict, Verdict::refused);
  EXPECT_EQ(f.check(Fixture::claims(), "k2").verdict, Verdict::refused);
}

struct Groups {
  dannan::test::SteppedTime time;
  dannan::test::SteppedWall wall{kNow * 1000};
  boost::asio::io_context io;
  fake::FakeHttps https;
  std::variant<std::string, TokenGroups::None> own = "own-token";
  std::vector<std::string> warnings;
  TokenGroups groups{
      https, io.get_executor(), time, wall, {{kIssuer, [this] { return own; }}, {kOther, [] { return "other-token"; }}}, [this](const std::string& why) {
        warnings.push_back(why);
      }};
  std::vector<std::vector<std::string>> answers;

  static std::string url(const std::string& subject, const std::string& issuer = kIssuer) { return issuer + "/api/v1/users/" + subject + "/groups"; }
  static boost::json::object listed(const std::string& name) { return {{"groups", boost::json::array{{{"id", "g-1"}, {"name", name}}}}}; }
  void find(const std::string& subject = "user-1", const std::string& issuer = kIssuer) {
    groups.find(issuer, subject, 5s, [this](std::vector<std::string> found) { answers.push_back(std::move(found)); });
  }
  void run() {
    io.restart();
    io.run_for(20ms);
  }
};
using Names = std::vector<std::string>;

TEST(AuthLughGroups, AreReadAtTheTokensIssuerWithThePluginsOwnToken) {
  Groups f;
  f.https.answer(Groups::url("user-1"), 200, Groups::listed("ops"));
  f.https.answer(Groups::url("user-1", kOther), 200, Groups::listed("guests"));
  f.find();
  f.run();
  f.find("user-1", kOther);
  f.run();
  EXPECT_EQ(f.answers, (std::vector<Names>{{"ops"}, {"guests"}}));
  EXPECT_EQ(f.https.header(0, "Authorization"), "Bearer own-token");
  EXPECT_EQ(f.https.header(1, "Authorization"), "Bearer other-token");
  EXPECT_TRUE(f.warnings.empty());
}

TEST(AuthLughGroups, AreKeptForTheirTime) {
  Groups f;
  f.https.answer(Groups::url("user-1"), 200, Groups::listed("ops"));
  f.find();
  f.run();
  f.time.advance(TokenGroups::kKept - 1ms);
  f.find();
  EXPECT_EQ(f.answers, (std::vector<Names>{{"ops"}, {"ops"}}));
  EXPECT_EQ(f.https.sent().size(), 1u);
  f.time.advance(1ms);
  f.find();
  f.run();
  EXPECT_EQ(f.https.sent().size(), 2u);
  EXPECT_EQ(f.answers.size(), 3u);
}

TEST(AuthLughGroups, CallersAskingForOnePersonAtOnceShareOneCall) {
  Groups f;
  f.https.hold(Groups::url("user-1"));
  for (int i = 0; i < 3; ++i) f.find();
  f.run();
  EXPECT_EQ(f.https.sent().size(), 1u);
  EXPECT_TRUE(f.answers.empty());
  f.https.release(lugh::Outcome<fake::FakeHttps::Response>::success(fake::FakeHttps::json(200, Groups::listed("ops"))));
  f.run();
  EXPECT_EQ(f.answers, (std::vector<Names>{{"ops"}, {"ops"}, {"ops"}}));
}

TEST(AuthLughGroups, AFailureGivesNoneIsToldOnceAndKeptBriefly) {
  Groups f;
  f.find();
  f.run();
  f.find();
  EXPECT_EQ(f.answers, (std::vector<Names>{{}, {}}));
  EXPECT_EQ(f.https.sent().size(), 1u);
  ASSERT_EQ(f.warnings.size(), 1u);
  EXPECT_NE(f.warnings[0].find("user-1 at " + kIssuer), std::string::npos) << f.warnings[0];
  f.https.answer(Groups::url("user-1"), 200, Groups::listed("ops"));
  f.time.advance(TokenGroups::kFailureKept);
  f.find();
  f.run();
  EXPECT_EQ(f.answers.back(), (Names{"ops"}));
}

TEST(AuthLughGroups, AnAnswerThatIsNotAListOfGroupsGivesNone) {
  Groups f;
  const std::vector<boost::json::value> bad{boost::json::object{},
                                            boost::json::array{},
                                            {{"groups", "ops"}},
                                            {{"groups", boost::json::array{"ops"}}},
                                            {{"groups", boost::json::array{{{"id", "g"}}}}}};
  for (std::size_t i = 0; i < bad.size(); ++i) {
    const auto subject = "user-" + std::to_string(i);
    f.https.answer(Groups::url(subject), 200, bad[i]);
    f.find(subject);
    f.run();
    ASSERT_EQ(f.answers.size(), i + 1);
    EXPECT_TRUE(f.answers.back().empty()) << i;
    EXPECT_EQ(f.warnings.size(), i + 1) << i;
  }
}

TEST(AuthLughGroups, NothingIsAskedWithoutATokenAnIssuerOrAUserId) {
  Groups f;
  f.own = TokenGroups::None{"no such client"};
  f.find();
  f.find("user-1", "https://unknown.example");
  for (const auto* subject : {"", "..", "a/b", "a?b", "a%2fb", "a b"}) f.find(subject);
  f.run();
  EXPECT_TRUE(f.https.sent().empty());
  EXPECT_EQ(f.answers, std::vector<Names>(8));
  ASSERT_EQ(f.warnings.size(), 8u);
  EXPECT_NE(f.warnings[0].find("no such client"), std::string::npos);
}

TEST(AuthLughGroups, WhatIsKeptIsBounded) {
  Groups f;
  f.own = TokenGroups::None{"none"};
  for (std::size_t i = 0; i <= TokenGroups::kMostKept; ++i) f.find("user-" + std::to_string(i));
  const auto before = f.warnings.size();
  f.find("user-0");
  EXPECT_EQ(f.warnings.size(), before + 1);
  f.find("user-" + std::to_string(TokenGroups::kMostKept));
  EXPECT_EQ(f.warnings.size(), before + 1);
}

std::string refusal(const std::string& path) {
  try {
    read_key(path);
    return "(read)";
  } catch (const std::runtime_error& error) {
    return error.what();
  }
}

TEST(AuthLughKey, AP256KeyIsReadAndAnythingElseRefusedByName) {
  dannan::test::TempDir directory;
  const auto paths = test::certificate(directory.path(), false);
  EXPECT_EQ(read_key(paths.key.string()).algorithm(), SigningAlgorithm::es256);
  EXPECT_NE(refusal(paths.chain.string()).find(paths.chain.string()), std::string::npos);
  EXPECT_NE(refusal("/nonexistent/key.pem").find("/nonexistent/key.pem cannot be opened"), std::string::npos);
  dannan::test::TempDir other;
  EXPECT_NE(refusal(test::certificate(other.path(), true).key.string()).find("neither P-256 nor Ed25519"), std::string::npos);
}

// One BER element, encoded here by hand so the codec is not checked against itself; contents under 128 bytes.
std::string ber(int tag, const std::string& content) { return std::string{static_cast<char>(tag), static_cast<char>(content.size())} + content; }
std::string number(int tag, int value) { return ber(tag, std::string(1, static_cast<char>(value))); }
std::string result(int id, int op, int code) { return ber(0x30, number(2, id) + ber(op, number(0x0a, code) + ber(4, "") + ber(4, "why"))); }
std::string entry(int id, const std::string& uuid, const std::string& group) {
  return ber(0x30, number(2, id) + ber(0x64, ber(4, "uid=al") + ber(0x30, ber(0x30, ber(4, "entryUUID") + ber(0x31, ber(4, uuid))) +
                                                                              ber(0x30, ber(4, "memberOf") + ber(0x31, ber(4, group))))));
}

TEST(AuthLughLdap, RequestsAreWrittenAsRfc4511Says) {
  EXPECT_EQ(ldap::bind_request(1, "uid=al", "pw"), ber(0x30, number(2, 1) + ber(0x60, number(2, 3) + ber(4, "uid=al") + ber(0x80, "pw"))));
  EXPECT_EQ(ldap::read_request(2, "uid=al", {"entryUUID"}),
            ber(0x30, number(2, 2) + ber(0x63, ber(4, "uid=al") + number(0x0a, 0) + number(0x0a, 0) + number(2, 0) + number(2, 0) + number(1, 0) +
                                                   ber(0x87, "objectClass") + ber(0x30, ber(4, "entryUUID")))));
  EXPECT_EQ(ldap::unbind_request(3), std::string("\x30\x05\x02\x01\x03\x42\x00", 7));
  // Lengths of 128 and more are written long.
  const auto longer = ldap::bind_request(1, "", std::string(300, 'p'));
  EXPECT_EQ(longer.substr(0, 4), std::string("\x30\x82\x01\x3c", 4));
  EXPECT_EQ(longer.size(), 4u + 0x13c);
}

TEST(AuthLughLdap, AnswersAreTakenOneByOneAndOnlyWhole) {
  using State = ldap::Taken::State;
  const auto first = entry(2, "u-1", "cn=ops,ou=groups,dc=x");
  const auto both = first + result(2, 0x65, 0);
  for (std::size_t size = 0; size < first.size(); ++size) {
    auto part = both.substr(0, size);
    EXPECT_EQ(ldap::take(part).state, State::more) << size;
    EXPECT_EQ(part.size(), size);
  }
  auto held = both;
  const auto found = ldap::take(held);
  ASSERT_EQ(found.state, State::message);
  EXPECT_EQ(found.message.id, 2);
  EXPECT_EQ(found.message.op, ldap::kSearchEntry);
  ASSERT_EQ(found.message.attributes.size(), 2u);
  EXPECT_EQ(found.message.attributes[0], (std::pair<std::string, std::vector<std::string>>{"entryUUID", {"u-1"}}));
  const auto done = ldap::take(held);
  ASSERT_EQ(done.state, State::message);
  EXPECT_EQ(done.message.op, ldap::kSearchDone);
  EXPECT_EQ(done.message.code, 0);
  EXPECT_TRUE(held.empty());
}

TEST(AuthLughLdap, WhatIsNotAnAnswerIsInvalid) {
  using State = ldap::Taken::State;
  const std::vector<std::string> bad{
      "HTTP/1.1 400 Bad Request",
      std::string("\x30\x80\x00\x00", 4),          // an indefinite length
      std::string("\x30\x84\x7f\xff\xff\xff", 6),  // too large
      ber(0x30, ""),
      ber(0x30, number(2, 1)),
      ber(0x30, number(2, 1) + ber(0x61, "")),
      ber(0x30, number(2, 1) + std::string("\x61\x20\x0a", 3)),  // longer than what holds it
      ber(0x30, number(2, 2) + ber(0x64, ber(4, "dn") + ber(0x30, ber(4, "x")))),
  };
  for (const auto& bytes : bad) {
    auto held = bytes;
    EXPECT_EQ(ldap::take(held).state, State::invalid) << ::testing::PrintToString(bytes);
  }
}

TEST(AuthLughLdap, NamesAreEscapedInADnAndGroupsReadFromOne) {
  EXPECT_EQ(ldap::escaped("alice"), "alice");
  EXPECT_EQ(ldap::escaped("a,ou=services"), "a\\,ou=services");
  EXPECT_EQ(ldap::escaped(R"x( #a"+;<>\ )x"), R"x(\ #a\"\+\;\<\>\\\ )x");
  EXPECT_EQ(ldap::escaped("#a"), "\\#a");
  EXPECT_EQ(ldap::group_name("cn=ops,ou=groups,dc=x"), "ops");
  EXPECT_EQ(ldap::group_name("CN=a\\,b\\2b,ou=groups"), "a,b+");
  EXPECT_FALSE(ldap::group_name("ou=groups,dc=x"));
  EXPECT_FALSE(ldap::group_name("cn=,ou=groups"));
  EXPECT_FALSE(ldap::group_name("cn=a\\"));
}

struct FakeDirectory final : Directory {
  struct Asked {
    std::string dn;
    std::string password;
    std::function<void(Answer)> done;
  };
  void sign_in(std::string dn, std::string password, std::chrono::milliseconds, std::function<void(Answer)> done) override {
    asked.push_back({std::move(dn), std::move(password), std::move(done)});
  }
  std::vector<Asked> asked;
};

struct Basic {
  dannan::test::SteppedTime time;
  FakeDirectory directory;
  BasicCheck basic{directory, time, "dc=x", std::vector<std::uint8_t>(32, 7)};
  std::vector<Answer> answers;

  void check(const std::string& name, const std::string& password) {
    basic.check(name, password, 5s, [this](Answer answer) { answers.push_back(std::move(answer)); });
  }
  static Answer answer(Verdict verdict) { return {.verdict = verdict, .subject = "u-1", .scopes = {}, .groups = {"ops"}, .why = {}}; }
};

TEST(AuthLughBasic, APlainNameIsAPersonAndAPrefixedOneAService) {
  Basic f;
  f.check("alice", "pw");
  f.check("service/indexer", "pw");
  f.check("a,ou=services", "pw");
  ASSERT_EQ(f.directory.asked.size(), 3u);
  EXPECT_EQ(f.directory.asked[0].dn, "uid=alice,ou=people,dc=x");
  EXPECT_EQ(f.directory.asked[0].password, "pw");
  EXPECT_EQ(f.directory.asked[1].dn, "uid=indexer,ou=services,dc=x");
  EXPECT_EQ(f.directory.asked[2].dn, "uid=a\\,ou=services,ou=people,dc=x");
}

TEST(AuthLughBasic, AnEmptyNameOrPasswordOrANulIsRefusedUnasked) {
  Basic f;
  f.check("", "pw");
  f.check("service/", "pw");
  f.check("alice", "");
  f.check(std::string("a\0b", 3), "pw");
  f.check("alice", std::string("p\0w", 3));
  EXPECT_TRUE(f.directory.asked.empty());
  ASSERT_EQ(f.answers.size(), 5u);
  for (const auto& one : f.answers) EXPECT_EQ(one.verdict, Verdict::refused);
}

TEST(AuthLughBasic, ASuccessIsKeptForItsTimeAndForItsPasswordOnly) {
  Basic f;
  f.check("alice", "pw");
  f.directory.asked[0].done(Basic::answer(Verdict::accepted));
  f.time.advance(BasicCheck::kKept - 1ms);
  f.check("alice", "pw");
  EXPECT_EQ(f.directory.asked.size(), 1u);
  ASSERT_EQ(f.answers.size(), 2u);
  EXPECT_EQ(f.answers[1].subject, "u-1");
  EXPECT_EQ(f.answers[1].groups, (std::vector<std::string>{"ops"}));
  f.check("alice", "other");
  f.check("service/alice", "pw");
  EXPECT_EQ(f.directory.asked.size(), 3u);
  f.time.advance(1ms);
  f.check("alice", "pw");
  EXPECT_EQ(f.directory.asked.size(), 4u);
}

TEST(AuthLughBasic, AFailureIsNotKept) {
  Basic f;
  for (const auto verdict : {Verdict::refused, Verdict::unavailable}) {
    f.check("alice", "pw");
    f.directory.asked.back().done(Basic::answer(verdict));
    EXPECT_EQ(f.answers.back().verdict, verdict);
  }
  EXPECT_EQ(f.directory.asked.size(), 2u);
}

TEST(AuthLughBasic, CallersAskingTheSameAtOnceShareOneSignIn) {
  Basic f;
  for (int i = 0; i < 3; ++i) f.check("alice", "pw");
  ASSERT_EQ(f.directory.asked.size(), 1u);
  EXPECT_TRUE(f.answers.empty());
  f.directory.asked[0].done(Basic::answer(Verdict::refused));
  EXPECT_EQ(f.answers.size(), 3u);
}

TEST(AuthLughBasic, WhatIsKeptIsBounded) {
  Basic f;
  for (std::size_t i = 0; i <= BasicCheck::kMostKept; ++i) {
    f.check("user" + std::to_string(i), "pw");
    f.directory.asked.back().done(Basic::answer(Verdict::accepted));
  }
  const auto before = f.directory.asked.size();
  f.check("user0", "pw");
  EXPECT_EQ(f.directory.asked.size(), before + 1);
  f.check("user" + std::to_string(BasicCheck::kMostKept), "pw");
  EXPECT_EQ(f.directory.asked.size(), before + 1);
}

// An LDAPS server on loopback that answers each request with the next of its replies, and nothing once they run out.
struct LdapsServer {
  explicit LdapsServer(boost::asio::io_context& on, std::vector<std::string> answers) : io(on), replies(std::move(answers)), listener(io, config(), &time) {
    listener.start(io.get_executor(), [this](std::shared_ptr<dannan::listen::Stream> stream) { read(std::move(stream)); });
  }
  ~LdapsServer() {
    // On the io context's thread: from outside, a stop waits for a context that is not running.
    boost::asio::post(io, [this] { listener.stop(); });
    io.restart();
    io.run_for(100ms);
  }
  dannan::listen::ListenerConfig config() const {
    dannan::listen::ListenerConfig out;
    out.name = "ldaps";
    out.host = "127.0.0.1";
    out.certificates = std::make_shared<dannan::listen::Certificates>(paths);
    return out;
  }
  void read(std::shared_ptr<dannan::listen::Stream> stream) {
    auto& from = *stream;
    from.async_read_some(boost::asio::buffer(chunk), [this, stream = std::move(stream)](boost::system::error_code error, std::size_t size) mutable {
      if (error) return;
      requests.emplace_back(chunk.data(), size);
      if (requests.size() <= replies.size()) stream->send(replies[requests.size() - 1]);
      read(std::move(stream));
    });
  }

  boost::asio::io_context& io;
  dannan::contract::SteadyTimeSource time;
  dannan::test::TempDir directory;
  dannan::listen::CertificatePaths paths = test::certificate(directory.path(), false);
  std::vector<std::string> replies;
  std::vector<std::string> requests;
  std::array<char, 4096> chunk{};
  dannan::listen::StreamListener listener;
};

struct Ldaps {
  explicit Ldaps(std::vector<std::string> replies) : server(io, std::move(replies)) {}
  Answer sign_in(const std::string& host = "localhost", std::chrono::milliseconds deadline = 5s, const std::string& ca = "") {
    LdapsDirectory directory(io, time, host, server.listener.port(), ca.empty() ? server.paths.chain.string() : ca);
    std::vector<Answer> answers;
    directory.sign_in("uid=al", "pw", deadline, [&](Answer answer) { answers.push_back(std::move(answer)); });
    EXPECT_TRUE(answers.empty());
    io.restart();
    const auto until = std::chrono::steady_clock::now() + 10s;
    while (answers.empty() && std::chrono::steady_clock::now() < until) io.run_one_for(100ms);
    // Long enough for the unbind, or a second answer, to come.
    io.restart();
    io.run_for(50ms);
    EXPECT_EQ(answers.size(), 1u);
    return answers.empty() ? Answer{} : answers.front();
  }
  boost::asio::io_context io;
  dannan::contract::SteadyTimeSource time;
  LdapsServer server;
};

TEST(AuthLughLdaps, ASignInGivesTheEntrysSubjectAndGroups) {
  Ldaps f({result(1, 0x61, 0), entry(2, "u-1", "cn=ops,ou=groups,dc=x") + result(2, 0x65, 0)});
  const auto got = f.sign_in();
  EXPECT_EQ(got.verdict, Verdict::accepted) << got.why;
  EXPECT_EQ(got.subject, "u-1");
  EXPECT_EQ(got.groups, (std::vector<std::string>{"ops"}));
  EXPECT_TRUE(got.scopes.empty());
  EXPECT_EQ(f.server.requests, (std::vector<std::string>{ldap::bind_request(1, "uid=al", "pw"), ldap::read_request(2, "uid=al", {"entryUUID", "memberOf"}),
                                                         ldap::unbind_request(3)}));
}

TEST(AuthLughLdaps, OnlyABadPasswordIsARefusal) {
  const auto bound = result(1, 0x61, 0);
  const auto found = entry(2, "u-1", "cn=ops");
  const std::vector<std::pair<std::vector<std::string>, Verdict>> cases{
      {{result(1, 0x61, 49)}, Verdict::refused},
      {{result(1, 0x61, 48)}, Verdict::refused},
      {{result(1, 0x61, 51)}, Verdict::unavailable},        // busy
      {{result(9, 0x61, 0)}, Verdict::unavailable},         // another's answer
      {{result(1, 0x65, 0)}, Verdict::unavailable},         // not a bind's
      {{"not LDAP"}, Verdict::unavailable},                 //
      {{bound, result(2, 0x65, 0)}, Verdict::unavailable},  // no entry
      {{bound, found + result(2, 0x65, 32)}, Verdict::unavailable},
      {{bound, entry(2, "", "cn=ops") + result(2, 0x65, 0)}, Verdict::unavailable},
  };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    Ldaps f(cases[i].first);
    const auto got = f.sign_in();
    EXPECT_EQ(got.verdict, cases[i].second) << i << ": " << got.why;
    EXPECT_FALSE(got.why.empty()) << i;
  }
}

TEST(AuthLughLdaps, ASilentServerIsUnavailableAtTheDeadline) {
  Ldaps f({});
  const auto got = f.sign_in("localhost", 300ms);
  EXPECT_EQ(got.verdict, Verdict::unavailable);
  EXPECT_EQ(f.server.requests.size(), 1u);
}

TEST(AuthLughLdaps, NoPasswordIsSentToAServerThatCannotProveItsName) {
  const std::vector<std::string> good{result(1, 0x61, 0), entry(2, "u-1", "cn=ops") + result(2, 0x65, 0)};
  Ldaps named(good);
  // The certificate is localhost's.
  EXPECT_EQ(named.sign_in("127.0.0.1").verdict, Verdict::unavailable);
  EXPECT_TRUE(named.server.requests.empty());
  Ldaps trusted(good);
  dannan::test::TempDir other;
  EXPECT_EQ(trusted.sign_in("localhost", 5s, test::certificate(other.path(), false).chain.string()).verdict, Verdict::unavailable);
  EXPECT_TRUE(trusted.server.requests.empty());
}

// Lugh's HTTPS on loopback: each path's answer, and what was asked.
struct LughServer {
  explicit LughServer(boost::asio::io_context& on) : io(on), listener(io, config(), &time) {
    listener.start(io.get_executor(), [this](std::shared_ptr<dannan::listen::Stream> stream) { read(std::move(stream), {}); });
    issuer = "https://localhost:" + std::to_string(listener.port());
    answers["/.well-known/openid-configuration"] = {
        {"issuer", issuer}, {"jwks_uri", issuer + "/jwks"}, {"authorization_endpoint", issuer + "/authorize"}, {"token_endpoint", issuer + "/token"}};
    answers["/jwks"] = fake::jwks(key, "k1");
    answers["/token"] = {{"access_token", "own-token"}, {"token_type", "Bearer"}, {"expires_in", 300}};
    answers["/api/v1/users/user-1/groups"] = Groups::listed("ops");
  }
  ~LughServer() {
    boost::asio::post(io, [this] { listener.stop(); });
    io.restart();
    io.run_for(100ms);
  }
  dannan::listen::ListenerConfig config() const {
    dannan::listen::ListenerConfig out;
    out.name = "lugh";
    out.host = "127.0.0.1";
    out.certificates = std::make_shared<dannan::listen::Certificates>(paths);
    return out;
  }
  void read(std::shared_ptr<dannan::listen::Stream> stream, std::string held) {
    auto& from = *stream;
    const auto chunk = std::make_shared<std::array<char, 4096>>();
    from.async_read_some(boost::asio::buffer(*chunk), [this, chunk, stream = std::move(stream), held = std::move(held)](boost::system::error_code error,
                                                                                                                        std::size_t size) mutable {
      if (error) return;
      held.append(chunk->data(), size);
      const auto end = held.find("\r\n\r\n");
      // A token request's body ends with its form, whose length the head gives.
      const auto length = held.find("Content-Length: ");
      const auto body = length < end ? std::stoul(held.substr(length + 16)) : 0;
      if (end == std::string::npos || held.size() < end + 4 + body) return read(std::move(stream), std::move(held));
      const auto path = held.substr(held.find(' ') + 1, held.find(" HTTP/") - held.find(' ') - 1);
      requests[path] = held;
      const auto found = answers.find(path);
      const auto text = found == answers.end() ? "{}" : boost::json::serialize(found->second);
      stream->send(std::string("HTTP/1.1 ") + (found == answers.end() ? "404 Not Found" : "200 OK") +
                   "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + std::to_string(text.size()) + "\r\n\r\n" + text);
      stream->close();
    });
  }

  boost::asio::io_context& io;
  dannan::contract::SteadyTimeSource time;
  dannan::test::TempDir directory;
  dannan::listen::CertificatePaths paths = test::certificate(directory.path(), false);
  SigningKey key = SigningKey::generate(SigningAlgorithm::ed25519);
  std::string issuer;
  std::map<std::string, boost::json::object> answers;
  std::map<std::string, std::string> requests;
  dannan::listen::StreamListener listener;
};

#ifdef FINTAN_KEEP_LUGH_PLUGIN_MAPPED
// Under the address sanitizer alone, the plugin is kept mapped after PluginLibrary closes it,
// which it still does as in production. The Dannan this plugin's Lugh is built on (0.14) keeps
// a function-static clock, never freed, that Lugh's HttpsClient takes for its connector; once
// the module is unmapped its 8 bytes lose their root and LeakSanitizer reports them. What this
// hides: a leak still reachable from the plugin's globals. It goes when the plugin is on a Lugh
// built on Dannan 0.15 or later, which has no such static (the plan). The unload itself was
// run under ASan with no report but that leak (gate-0.1.0-asan-plugin-lsan-red.log).
// Each call adds a reference that is never dropped, so none is kept here.
void keep_plugin_mapped() {
  if (dlopen(FINTAN_LUGH_PLUGIN, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE) == nullptr) {
    const char* why = dlerror();
    ADD_FAILURE() << (why != nullptr ? why : "dlopen failed");
  }
}
#endif

struct Loaded {
  dannan::contract::SteadyTimeSource time;
  dannan::contract::SystemWallClock wall;
  boost::asio::io_context io;
  std::shared_ptr<dannan::test::RecordingSink> sink = std::make_shared<dannan::test::RecordingSink>();
  server::PluginLibrary library{FINTAN_LUGH_PLUGIN};
  std::unique_ptr<server::PluginAuthenticator> plugin;

  std::string start(const std::string& settings) {
#ifdef FINTAN_KEEP_LUGH_PLUGIN_MAPPED
    keep_plugin_mapped();
#endif
    EXPECT_EQ(library.open(), "");
    plugin = std::make_unique<server::PluginAuthenticator>(library.entry(), settings,
                                                           server::PluginAuthenticator::Host{time, wall, io.get_executor(), {sink, "authenticator"}, 5s});
    return plugin->start();
  }
  server::Verdict ask(const server::Credentials& credentials) {
    bool told = false;
    plugin->authenticate(credentials, [&](server::Identity identity) {
      got = std::move(identity);
      told = true;
    });
    io.restart();
    const auto until = std::chrono::steady_clock::now() + 10s;
    while (!told && std::chrono::steady_clock::now() < until) io.run_one_for(100ms);
    EXPECT_TRUE(told);
    return got.verdict;
  }
  server::Identity got;
};

TEST(AuthLughPlugin, TheLibraryLoadsAnswersAndStops) {
  Loaded f;
  // Nothing listens there, so no keys come.
  ASSERT_EQ(f.start("issuers: ['https://127.0.0.1:1']\naudience: fintan"), "");
  const auto key = SigningKey::generate(SigningAlgorithm::ed25519);
  const auto token = fake::sign_access_token(key, "k1", Fixture::claims("https://127.0.0.1:1"));
  EXPECT_EQ(f.ask({server::Credentials::Kind::bearer, "", token}), server::Verdict::unavailable);
  EXPECT_EQ(f.ask({server::Credentials::Kind::bearer, "", "junk"}), server::Verdict::refused);
  EXPECT_EQ(f.ask({server::Credentials::Kind::basic, "alice", "x"}), server::Verdict::refused);
  f.plugin->stop();
}

TEST(AuthLughPlugin, AUserAndPasswordAreCheckedOverLdaps) {
  Loaded f;
  LdapsServer server(f.io, {result(1, 0x61, 0), entry(2, "u-1", "cn=ops,ou=groups,dc=x") + result(2, 0x65, 0)});
  ASSERT_EQ(f.start("issuers: ['https://127.0.0.1:1']\naudience: fintan\nca: " + server.paths.chain.string() +
                    "\nldap: {host: localhost, port: " + std::to_string(server.listener.port()) + ", base_dn: 'dc=x'}"),
            "");
  EXPECT_EQ(f.ask({server::Credentials::Kind::basic, "al", "pw"}), server::Verdict::accepted);
  EXPECT_EQ(f.got.principal.subject, "u-1");
  EXPECT_EQ(f.got.principal.groups, (std::set<std::string>{"ops"}));
  ASSERT_FALSE(server.requests.empty());
  EXPECT_EQ(server.requests.front(), ldap::bind_request(1, "uid=al,ou=people,dc=x", "pw"));
  // Kept, so no more is asked of the server.
  EXPECT_EQ(f.ask({server::Credentials::Kind::basic, "al", "pw"}), server::Verdict::accepted);
  f.plugin->stop();
}

TEST(AuthLughPlugin, ATokenIsCheckedAndItsGroupsReadOverHttps) {
  Loaded f;
  LughServer server(f.io);
  const auto settings = "issuers: ['" + server.issuer + "']\naudience: fintan\nca: " + server.paths.chain.string();
  ASSERT_EQ(f.start(settings + "\nclient: {id: fintan-groups, key: " + server.paths.key.string() + ", kid: c1}"), "");
  // Long enough for the keys and the plugin's own token to come.
  const auto until = std::chrono::steady_clock::now() + 10s;
  while (!server.requests.contains("/token") && std::chrono::steady_clock::now() < until) {
    f.io.restart();
    f.io.run_for(20ms);
  }
  ASSERT_TRUE(server.requests.contains("/token"));
  f.io.restart();
  f.io.run_for(200ms);
  auto claims = Fixture::claims(server.issuer);
  const auto now = f.wall.unix_ms() / 1000;
  claims["iat"] = now;
  claims["exp"] = now + 300;
  EXPECT_EQ(f.ask({server::Credentials::Kind::bearer, "", fake::sign_access_token(server.key, "k1", claims)}), server::Verdict::accepted);
  EXPECT_EQ(f.got.principal.subject, "user-1");
  EXPECT_EQ(f.got.principal.scopes, (std::set<std::string>{"logs", "search"}));
  EXPECT_EQ(f.got.principal.groups, (std::set<std::string>{"ops"}));
  EXPECT_NE(server.requests["/token"].find("directory.read"), std::string::npos) << server.requests["/token"];
  EXPECT_NE(server.requests["/api/v1/users/user-1/groups"].find("Bearer own-token"), std::string::npos);
  // An application's own token is good and has no groups to ask for.
  claims["sub"] = "app";
  EXPECT_EQ(f.ask({server::Credentials::Kind::bearer, "", fake::sign_access_token(server.key, "k1", claims)}), server::Verdict::accepted);
  EXPECT_TRUE(f.got.principal.groups.empty());
  EXPECT_FALSE(server.requests.contains("/api/v1/users/app/groups"));
  f.plugin->stop();
}

TEST(AuthLughPlugin, SettingsItCannotUseStopItStartingAndSayWhy) {
  using dannan::status::LogLevel;
  Loaded unnamed;
  EXPECT_NE(unnamed.start("issuers: [https://a.example]"), "");
  EXPECT_EQ(unnamed.sink->count(LogLevel::error, "audience is required"), 1u);
  Loaded roots;
  EXPECT_NE(roots.start("issuers: [https://a.example]\naudience: fintan\nca: /nonexistent/ca.pem"), "");
  EXPECT_EQ(roots.sink->count(LogLevel::error, "/nonexistent/ca.pem"), 1u);
  Loaded keyless;
  EXPECT_NE(keyless.start("issuers: [https://a.example]\naudience: fintan\nclient: {id: a, key: /nonexistent/key.pem, kid: b}"), "");
  EXPECT_EQ(keyless.sink->count(LogLevel::error, "/nonexistent/key.pem"), 1u);
}

}  // namespace
}  // namespace fintan::auth_lugh
