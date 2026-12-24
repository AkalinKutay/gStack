#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/aka.h"
#include "tests/ims/client/sec_agree.h"
#include "tests/ims/client/transport.h"

namespace gstack::ims_client {

// Keys for ESP (TS 33.203 V11.2.0, Annex I; V17.1.0 no longer lists MD5 and 3DES, phones still
// offer them).
std::vector<uint8_t> esp_integrity_key(Integrity algorithm, const Block& ik);
std::vector<uint8_t> esp_encryption_key(Encryption algorithm, const Block& ck);

// SAs and policies in the kernel of the current network namespace, over rtnetlink's sibling
// NETLINK_XFRM. Needs CAP_NET_ADMIN. Nothing is changed before open() has succeeded, and that fails
// in the machine's own namespace.
class XfrmDatabase final : public SaDatabase {
 public:
  // Addresses in dotted form.
  XfrmDatabase(const std::string& ue, const std::string& pcscf);
  ~XfrmDatabase() override;

  Result<void> open();

  Result<void> guard(uint16_t port) override;
  void unguard(uint16_t port) override;
  Result<void> install(const SaSet& sa, const Block& ck, const Block& ik) override;
  void remove(const SaSet& sa) override;

 private:
  struct Request;
  struct OneWay;

  std::vector<OneWay> one_ways(const SaSet& sa) const;
  Result<void> exchange(Request& request);
  Result<void> add_state(const OneWay& way, const SaSet& sa, const Block& ck, const Block& ik);
  Result<void> add_policy(const OneWay& way);
  void remove_one_way(const OneWay& way);

  uint32_t ue_;  // network byte order
  uint32_t pcscf_;
  int socket_ = -1;
  uint32_t sequence_ = 0;
};

}  // namespace gstack::ims_client
