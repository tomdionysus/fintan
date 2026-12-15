//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <string>

#include "server/authenticator.h"

// The Authorization field's credentials, as RFC 7617 and RFC 6750 write them.

using fintan::server::Credentials;
using fintan::server::credentials_of;

TEST(ServerAuthenticator, ReadsBasicAndBearer) {
  const auto basic = credentials_of("Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ==");  // RFC 7617 2
  ASSERT_TRUE(basic);
  EXPECT_EQ(basic->kind, Credentials::Kind::basic);
  EXPECT_EQ(basic->user, "Aladdin");
  EXPECT_EQ(basic->secret, "open sesame");
  const auto colons = credentials_of("basic YTpiOmM=");  // a:b:c
  ASSERT_TRUE(colons);
  EXPECT_EQ(colons->user, "a");
  EXPECT_EQ(colons->secret, "b:c");
  const auto bearer = credentials_of("BEARER  mF_9.B5f-4.1JqM");  // RFC 6750 2.1
  ASSERT_TRUE(bearer);
  EXPECT_EQ(bearer->kind, Credentials::Kind::bearer);
  EXPECT_EQ(bearer->secret, "mF_9.B5f-4.1JqM");
  EXPECT_TRUE(bearer->user.empty());
}

TEST(ServerAuthenticator, RefusesWhatNamesNobody) {
  for (const auto* field : {"", "Basic", "Basic ", "Bearer", "Bearer ", "Bearer a b", "ApiKey YTpi", "Basic !!!!",
                            "Basic YWI=",      // ab, no colon
                            "Basic OmI=",      // :b, no user
                            "Basic YTo=",      // a:, an empty password, which a directory takes as anonymous
                            "Basic YQBiOmM=",  // a NUL in the user's name
                            "QWxhZGRpbjpvcGVuIHNlc2FtZQ=="})
    EXPECT_FALSE(credentials_of(field)) << field;
}
