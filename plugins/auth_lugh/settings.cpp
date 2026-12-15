//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/settings.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>

#include "lugh/client/https.h"

namespace fintan::auth_lugh {

std::variant<Settings, std::string> read_settings(const std::string& yaml) {
  Settings out;
  try {
    const auto root = YAML::Load(yaml);
    if (!root.IsMap()) return std::string("the settings are a map: issuers, audience and, for roots of your own, ca");
    for (const auto& entry : root) {
      const auto key = entry.first.as<std::string>();
      const auto& value = entry.second;
      if (key == "issuers") {
        if (!value.IsSequence()) return std::string("issuers is a list of https URLs");
        for (const auto& item : value) {
          auto issuer = item.as<std::string>();
          if (!lugh::client::https_target(issuer)) return "an issuer is an https URL, not \"" + issuer + "\"";
          if (std::find(out.issuers.begin(), out.issuers.end(), issuer) != out.issuers.end()) return "the issuer " + issuer + " is given twice";
          out.issuers.push_back(std::move(issuer));
        }
      } else if (key == "audience" || key == "ca") {
        auto text = value.as<std::string>();
        if (text.empty()) return key + " is empty";
        (key == "ca" ? out.ca : out.audience) = std::move(text);
      } else {
        return "there is no setting \"" + key + "\"";
      }
    }
  } catch (const YAML::Exception& error) {
    return std::string("the settings cannot be read: ") + error.what();
  }
  if (out.issuers.empty()) return std::string("issuers is required: each Lugh whose tokens are taken");
  if (out.audience.empty()) return std::string("audience is required: what a token must be for");
  return out;
}

}  // namespace fintan::auth_lugh
