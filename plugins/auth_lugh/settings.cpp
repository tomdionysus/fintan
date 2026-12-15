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

namespace {

std::variant<Ldap, std::string> read_ldap(const YAML::Node& node) {
  if (!node.IsMap()) return std::string("ldap is a map: host, port and base_dn");
  Ldap out;
  for (const auto& entry : node) {
    const auto key = entry.first.as<std::string>();
    if (key == "host") {
      out.host = entry.second.as<std::string>();
    } else if (key == "port") {
      out.port = entry.second.as<std::uint16_t>();
      if (out.port == 0) return std::string("ldap.port is 1 to 65535");
    } else if (key == "base_dn") {
      out.base_dn = entry.second.as<std::string>();
    } else {
      return "there is no setting \"ldap." + key + "\"";
    }
  }
  if (out.host.empty()) return std::string("ldap.host is required");
  if (out.base_dn.empty()) return std::string("ldap.base_dn is required: the top of Lugh's tree");
  return out;
}

std::variant<Client, std::string> read_client(const YAML::Node& node) {
  if (!node.IsMap()) return std::string("client is a map: id, key and kid");
  Client out;
  for (const auto& entry : node) {
    const auto key = entry.first.as<std::string>();
    if (key != "id" && key != "key" && key != "kid") return "there is no setting \"client." + key + "\"";
    (key == "id" ? out.id : key == "key" ? out.key : out.kid) = entry.second.as<std::string>();
  }
  if (out.id.empty()) return std::string("client.id is required: the plugin's own client_id at Lugh");
  if (out.key.empty()) return std::string("client.key is required: the file of its private key");
  if (out.kid.empty()) return std::string("client.kid is required: that key's kid, as registered at Lugh");
  return out;
}

}  // namespace

std::variant<Settings, std::string> read_settings(const std::string& yaml) {
  Settings out;
  try {
    const auto root = YAML::Load(yaml);
    if (!root.IsMap()) return std::string("the settings are a map: issuers, audience, ca, ldap and client");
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
      } else if (key == "ldap") {
        auto ldap = read_ldap(value);
        if (auto* why = std::get_if<std::string>(&ldap)) return std::move(*why);
        out.ldap = std::get<Ldap>(std::move(ldap));
      } else if (key == "client") {
        auto client = read_client(value);
        if (auto* why = std::get_if<std::string>(&client)) return std::move(*why);
        out.client = std::get<Client>(std::move(client));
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
