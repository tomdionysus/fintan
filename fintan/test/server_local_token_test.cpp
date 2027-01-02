//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A local node's token (server/local_token.h, design 9.2): made once from the random source and kept in a file of
// mode 0600 that the node's user owns; a file wider, another user's, or holding anything but one token stops the
// start, and the reason never holds the token. Over a fake file, and the adapter over a real one.

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <boost/asio/ip/address.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "dannan/config/config.h"
#include "server/local_token.h"
#include "server/posix_token_file.h"

namespace fintan::server {
namespace {

// A token file in memory, keeping what was written.
class FakeTokenFile : public TokenFile {
 public:
  std::string where() const override { return "/var/lib/fintand/local-token"; }
  TokenFileState read() override {
    if (unreadable) throw std::runtime_error("permission denied");
    return state;
  }
  void create(const std::string& text) override {
    if (state.exists) throw std::runtime_error("it is there");
    created.push_back(text);
    state = {.exists = true, .regular = true, .mode = 0600, .owned = true, .text = text};
  }

  TokenFileState state;
  std::vector<std::string> created;
  bool unreadable = false;
};

// Counts what is drawn, and draws 0, 1, 2 ...
struct Drawn {
  std::vector<std::uint8_t> operator()(std::size_t count) {
    asked.push_back(count);
    std::vector<std::uint8_t> out(count);
    for (std::size_t i = 0; i < count; ++i) out[i] = static_cast<std::uint8_t>(i);
    return out;
  }
  std::vector<std::size_t> asked;
};

const std::string kGiven(kTokenLength, 'Q');

// The reason the token was refused; none when it was not.
std::optional<std::string> refusal(FakeTokenFile& file) {
  Drawn drawn;
  try {
    (void)local_token(file, std::ref(drawn));
  } catch (const dannan::config::ConfigError& failure) {
    EXPECT_TRUE(drawn.asked.empty());
    return failure.what();
  }
  return std::nullopt;
}

TEST(LocalToken, WithNoFileOneIsDrawnFromTheRandomSourceAndKept) {
  FakeTokenFile file;
  Drawn drawn;
  const auto token = local_token(file, std::ref(drawn));
  EXPECT_EQ(drawn.asked, (std::vector<std::size_t>{kTokenBytes}));
  EXPECT_EQ(token.size(), kTokenLength);
  EXPECT_EQ(token.substr(0, 4), "AAEC");  // base64url of 0, 1, 2
  EXPECT_EQ(file.created, (std::vector<std::string>{token}));
  // The next start reads it, and draws nothing.
  Drawn again;
  EXPECT_EQ(local_token(file, std::ref(again)), token);
  EXPECT_TRUE(again.asked.empty());
}

TEST(LocalToken, AFileOfTheNodesUserAtMost0600IsRead) {
  FakeTokenFile file;
  for (const unsigned mode : {0600u, 0400u}) {
    file.state = {.exists = true, .regular = true, .mode = mode, .owned = true, .text = kGiven};
    Drawn drawn;
    EXPECT_EQ(local_token(file, std::ref(drawn)), kGiven);
    EXPECT_TRUE(drawn.asked.empty());
  }
  file.state.text = kGiven + "\n";
  EXPECT_EQ(local_token(file, Drawn{}), kGiven);
  EXPECT_TRUE(file.created.empty());
}

TEST(LocalToken, AFileWiderThan0600OrAnotherUsersStopsTheStartWithoutTheToken) {
  FakeTokenFile file;
  for (const unsigned mode : {0640u, 0604u, 0700u, 0666u, 0601u}) {
    file.state = {.exists = true, .regular = true, .mode = mode, .owned = true, .text = kGiven};
    const auto why = refusal(file);
    ASSERT_TRUE(why) << std::oct << mode;
    EXPECT_NE(why->find("/var/lib/fintand/local-token"), std::string::npos) << *why;
    EXPECT_NE(why->find("0600"), std::string::npos) << *why;
    EXPECT_EQ(why->find(kGiven), std::string::npos) << *why;
  }
  file.state = {.exists = true, .regular = true, .mode = 0600, .owned = false, .text = kGiven};
  const auto theirs = refusal(file);
  ASSERT_TRUE(theirs);
  EXPECT_NE(theirs->find("owned"), std::string::npos) << *theirs;
  EXPECT_EQ(theirs->find(kGiven), std::string::npos) << *theirs;
  EXPECT_TRUE(file.created.empty());
}

TEST(LocalToken, AFileHoldingAnythingButOneTokenStopsTheStart) {
  FakeTokenFile file;
  for (const std::string& text : {std::string(), std::string("\n"), kGiven.substr(1), kGiven + "Q", kGiven + "\n\n", kGiven + " ",
                                  std::string(kTokenLength - 1, 'Q') + "+", std::string(kTokenLength - 1, 'Q') + "="}) {
    file.state = {.exists = true, .regular = true, .mode = 0600, .owned = true, .text = text};
    const auto why = refusal(file);
    ASSERT_TRUE(why) << text;
    if (text.size() > 1) {
      EXPECT_EQ(why->find(text), std::string::npos) << *why;
    }
  }
  file.state = {.exists = true, .regular = false, .mode = 0600, .owned = true, .text = kGiven};
  EXPECT_TRUE(refusal(file));
  file.unreadable = true;
  const auto unread = refusal(file);
  ASSERT_TRUE(unread);
  EXPECT_NE(unread->find("permission denied"), std::string::npos) << *unread;
  EXPECT_TRUE(file.created.empty());
}

TEST(LocalToken, OnlyThisMachinesOwnAddressesAreLoopback) {
  namespace ip = boost::asio::ip;
  for (const auto* own : {"127.0.0.1", "127.8.9.10", "::1", "::ffff:127.0.0.1"}) EXPECT_TRUE(is_loopback(ip::make_address(own))) << own;
  for (const auto* other : {"10.9.8.7", "0.0.0.0", "::", "::ffff:10.0.0.1", "fe80::1", "128.0.0.1"})
    EXPECT_FALSE(is_loopback(ip::make_address(other))) << other;
}

// The adapter, over a real file in the test's own directory.
class PosixTokenFileTest : public testing::Test {
 protected:
  void SetUp() override {
    directory = std::filesystem::path(testing::TempDir()) / ("token-" + std::string(testing::UnitTest::GetInstance()->current_test_info()->name()));
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
  }
  void TearDown() override { std::filesystem::remove_all(directory); }

  std::filesystem::path directory;
};

TEST_F(PosixTokenFileTest, MakesTheFile0600OnceWhateverTheUmask) {
  PosixTokenFile file(directory / "local-token");
  EXPECT_EQ(file.where(), (directory / "local-token").string());
  EXPECT_FALSE(file.read().exists);
  const auto was = ::umask(0);
  file.create(kGiven);
  ::umask(was);
  const auto state = file.read();
  EXPECT_TRUE(state.exists);
  EXPECT_TRUE(state.regular);
  EXPECT_EQ(state.mode, 0600u);
  EXPECT_TRUE(state.owned);
  EXPECT_EQ(state.text, kGiven);
  EXPECT_THROW(file.create(kGiven), std::runtime_error);
}

TEST_F(PosixTokenFileTest, ReportsTheModeFoundAndMakesTheDirectoryWhenMissing) {
  PosixTokenFile file(directory / "state" / "local-token");
  file.create(kGiven);
  EXPECT_EQ(std::filesystem::status(directory / "state").permissions() & std::filesystem::perms::all, std::filesystem::perms::owner_all);
  std::filesystem::permissions(directory / "state" / "local-token",
                               std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read);
  EXPECT_EQ(file.read().mode, 0640u);
}

TEST_F(PosixTokenFileTest, ALinkOrADirectoryIsNotARegularFile) {
  std::ofstream(directory / "elsewhere") << kGiven;
  std::filesystem::create_symlink(directory / "elsewhere", directory / "local-token");
  PosixTokenFile linked(directory / "local-token");
  const auto state = linked.read();
  EXPECT_TRUE(state.exists);
  EXPECT_FALSE(state.regular);
  EXPECT_TRUE(state.text.empty());
  EXPECT_THROW(linked.create(kGiven), std::runtime_error);
  std::filesystem::create_directories(directory / "dir");
  PosixTokenFile folder(directory / "dir");
  EXPECT_TRUE(folder.read().exists);
  EXPECT_FALSE(folder.read().regular);
}

}  // namespace
}  // namespace fintan::server
