// AES-128-CCM and key derivation for lora_proto.h (mbedTLS, part of the ESP32 core; also builds on a PC).
#pragma once
#include <mbedtls/ccm.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include "lora_proto.h"

namespace lora {

bool ccmSeal(const uint8_t key[16], const uint8_t nonce[13], const uint8_t* aad, size_t aadLen,
             const uint8_t* pt, size_t n, uint8_t* ct, uint8_t* tag) {
  mbedtls_ccm_context c;
  mbedtls_ccm_init(&c);
  bool ok = mbedtls_ccm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
            mbedtls_ccm_encrypt_and_tag(&c, n, nonce, 13, aad, aadLen, pt, ct, tag, TAG) == 0;
  mbedtls_ccm_free(&c);
  return ok;
}

bool ccmOpen(const uint8_t key[16], const uint8_t nonce[13], const uint8_t* aad, size_t aadLen,
             const uint8_t* ct, size_t n, const uint8_t* tag, uint8_t* pt) {
  mbedtls_ccm_context c;
  mbedtls_ccm_init(&c);
  bool ok = mbedtls_ccm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
            mbedtls_ccm_auth_decrypt(&c, n, nonce, 13, aad, aadLen, ct, pt, tag, TAG) == 0;
  mbedtls_ccm_free(&c);
  return ok;
}

// Group code typed in the web app -> AES key. Same code on the gateway and all of its nodes.
bool deriveKey(const char* code, size_t len, uint8_t key[16]) {
  static const uint8_t SALT[] = "PlugPilot-LoRa-v1";
  mbedtls_md_context_t md;
  mbedtls_md_init(&md);
  bool ok = mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) == 0 &&
            mbedtls_pkcs5_pbkdf2_hmac(&md, (const uint8_t*)code, len, SALT, sizeof(SALT) - 1, 2000, 16, key) == 0;
  mbedtls_md_free(&md);
  return ok;
}

}  // namespace lora
