//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/key_file.h"

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <cstddef>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>

namespace fintan::auth_lugh {

namespace {

// Without this OpenSSL would ask the terminal for an encrypted key's password.
int no_password(char*, int, int, void*) { return -1; }

struct Wiped {
  ~Wiped() { OPENSSL_clear_free(bytes, size); }
  unsigned char* bytes = nullptr;
  std::size_t size = 0;
};

}  // namespace

dannan::identity::SigningKey read_key(const std::string& path) {
  const std::unique_ptr<BIO, decltype(&BIO_free)> file(BIO_new_file(path.c_str(), "r"), BIO_free);
  if (!file) throw std::runtime_error("the key " + path + " cannot be opened");
  const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(PEM_read_bio_PrivateKey(file.get(), nullptr, no_password, nullptr), EVP_PKEY_free);
  if (!key) throw std::runtime_error("the key " + path + " is not a PEM private key without a password");
  const std::unique_ptr<PKCS8_PRIV_KEY_INFO, decltype(&PKCS8_PRIV_KEY_INFO_free)> info(EVP_PKEY2PKCS8(key.get()), PKCS8_PRIV_KEY_INFO_free);
  Wiped der;
  const int size = info ? i2d_PKCS8_PRIV_KEY_INFO(info.get(), &der.bytes) : -1;
  if (size <= 0) throw std::runtime_error("the key " + path + " cannot be used");
  der.size = static_cast<std::size_t>(size);
  try {
    return dannan::identity::SigningKey::from_pkcs8(std::span(der.bytes, der.size));
  } catch (const std::exception&) {
    throw std::runtime_error("the key " + path + " is neither P-256 nor Ed25519");
  }
}

}  // namespace fintan::auth_lugh
