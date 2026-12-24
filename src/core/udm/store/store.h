#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/security/api.h"
#include "core/udm/api.h"

namespace gstack::core {

// Application on the SIM whose keys and SQN counter a vector uses (core-network.md 3.3): `usim` for
// 5G-AKA and for IMS without separate keys, `isim` for an ISIM with keys of its own.
enum class AuthApp : uint8_t { usim, isim };

struct AkaRecord {
  AkaKeys keys;  // algorithm, iterations and RES length of an ISIM are those of the subscriber
  AmfField amf_field = 0x8000;
  Sqn sqn = 0;  // highest one used
};

struct SessionRecord {
  SNssai snssai;
  SmSubscription data;
  bool is_default = false;  // the DNN for requests without one
};
// The defaults of core-network.md 4.4.
SessionRecord internet_session(const SNssai& snssai = {});  // "internet", 1 Gbit/s, default
SessionRecord ims_session(const SNssai& snssai = {});       // "ims", 4 Mbit/s, 5QI 5

// Everything about a subscriber but the keys. nssai and sessions are in the order of their
// creation.
struct SubscriberRecord {
  Supi supi;
  AkaKind algorithm = AkaKind::milenage;
  uint8_t tuak_iterations = 1, res_len = 8;
  AmfField amf_field = 0x8000;
  Sqn sqn = 0;
  BitRates ue_ambr{1'000'000'000, 1'000'000'000};
  bool blocked = false;
  bool has_ims = false;  // there is an IMS record; read only
  std::vector<SubscribedNssai> nssai{{SNssai{}, true}};
  std::vector<SessionRecord> sessions{internet_session()};
};

struct ImsRecord {
  Supi supi;
  std::string home_domain;
  AuthApp auth_app = AuthApp::usim;
  ImsProfile profile;
};
// The identities of core-network.md 4.4, derived as in TS 23.003 V17.11.0 13.2, 13.3 and 13.4B.
// mnc_digits: 2 or 3; the IMSI does not tell. msisdn: 1 to 15 digits, without "+".
Result<ImsRecord> make_ims_record(const Supi& supi, std::string_view msisdn, uint8_t mnc_digits);

// What the core needs of the subscriber database (core-network.md 5), and the only way to it.
// Called from core-ctrl only. Every call reads the current state, so changes made by
// gstack-subscriber count at once.
//
// Errors of all calls: not_found; permission_denied: an encrypted value was moved, changed or
// written with another key file; io_error: the database failed.
class SubscriberStore {
 public:
  virtual ~SubscriberStore() = default;

  // not_found for `isim` too if the IMS record uses the keys of the USIM
  virtual Result<AkaRecord> aka_record(const Supi& supi, AuthApp app) = 0;
  // Returns after `next` is on disk: only then may the vector be used. invalid_state: the counter
  // is not `expected` any more, somebody else moved it; read it again.
  virtual Result<void> write_sqn(const Supi& supi, AuthApp app, Sqn expected, Sqn next) = 0;
  virtual Result<HomeNetworkKey> home_key(uint8_t key_id) = 0;

  virtual Result<SubscriberRecord> subscriber(const Supi& supi) = 0;
  // The identities have the order that ImsProfile asks for.
  virtual Result<ImsRecord> ims_record(const Supi& supi) = 0;
  virtual Result<ImsRecord> ims_record(const Impi& impi) = 0;
  virtual Result<ImsRecord> ims_record(const Impu& impu) = 0;

  // Moves the write-ahead log into the database file, for the shutdown (core-network.md 7.2).
  virtual Result<void> checkpoint() = 0;
};

struct StoreFiles {
  std::string database;  // db.path
  std::string key_file;  // db.key_file: 32 octets, mode 0600
};
// K and OPc, or K and TOPc.
struct AkaSecrets {
  SecretBuffer<32> k, opc;
};
// Milenage: 16 and 16 octets; TUAK: 16 or 32, and 32. invalid_argument: other lengths
Result<void> check_key_lengths(AkaKind kind, const AkaSecrets& secrets);
struct HomeKeyInfo {
  uint8_t key_id = 0, scheme = 0;
  Bytes public_key;  // as in EF_SUCI_Calc_Info
};

// The SQLite database, with the calls that change subscribers. Each of them is one transaction.
// More errors: invalid_state: exists already; invalid_argument: refused by a constraint of
// schema.sql, a key of the wrong length, or no default slice left.
class SubscriberDatabase final : public SubscriberStore {
 public:
  // How long a write waits for one of another process before it fails with io_error. The threads of
  // the core wait too, so it is short; the writes of gstack-subscriber take milliseconds.
  static constexpr std::chrono::milliseconds kCoreWait{1000};

  // Checks the key file and the database and brings its schema up to date. not_found: a file is
  // missing or empty; invalid_argument: not a database of gStack; unsupported: the schema is newer
  // than this program; permission_denied: the mode of the key file, or a key file of another
  // database. Makes <database>-lock, the lock of all writers.
  static Result<std::unique_ptr<SubscriberDatabase>> open(
      const StoreFiles& files, std::chrono::milliseconds wait = kCoreWait);
  // As open(), but makes the database, mode 0600, if there is none. The core does not: a wrong path
  // would give it a network without subscribers.
  static Result<std::unique_ptr<SubscriberDatabase>> open_or_create(
      const StoreFiles& files, std::chrono::milliseconds wait = kCoreWait);
  ~SubscriberDatabase() override;

  Result<AkaRecord> aka_record(const Supi& supi, AuthApp app) override;
  Result<void> write_sqn(const Supi& supi, AuthApp app, Sqn expected, Sqn next) override;
  Result<HomeNetworkKey> home_key(uint8_t key_id) override;
  Result<SubscriberRecord> subscriber(const Supi& supi) override;
  Result<ImsRecord> ims_record(const Supi& supi) override;
  Result<ImsRecord> ims_record(const Impi& impi) override;
  Result<ImsRecord> ims_record(const Impu& impu) override;
  Result<void> checkpoint() override;

  Result<std::vector<Supi>> subscribers();
  Result<void> add(const SubscriberRecord& subscriber, const AkaSecrets& secrets);
  // `edit` gets the current record; its changes of supi, has_ims, nssai and sessions do not count.
  // Another algorithm needs new secrets, and no ISIM keys.
  Result<void> change(const Supi& supi, const std::function<void(SubscriberRecord&)>& edit,
                      const std::optional<AkaSecrets>& secrets);
  Result<void> remove(const Supi& supi);  // with everything that belongs to it

  // A subscriber has 1 to 16 slices, at least one of them a default; a change that would break this
  // is refused with invalid_argument.
  Result<void> add_slice(const Supi& supi, const SubscribedNssai& slice);
  Result<void> change_slice(const Supi& supi, const SubscribedNssai& slice);
  Result<void> remove_slice(const Supi& supi, const SNssai& snssai);  // with its sessions

  // A new default session of a slice replaces the old one. invalid_state also for an "ims" session
  // if there is one in another slice.
  Result<void> add_session(const Supi& supi, const SessionRecord& session);
  // `edit`: its changes of the S-NSSAI and the DNN do not count.
  Result<void> change_session(const Supi& supi, const SNssai& snssai, std::string_view dnn,
                              const std::function<void(SessionRecord&)>& edit);
  Result<void> remove_session(const Supi& supi, const SNssai& snssai, std::string_view dnn);

  // Writes the IMS record, its identities and, if it is missing, the "ims" session. An old record
  // is replaced, but its ISIM counter stays. isim: the keys, for AuthApp::isim only. snssai: slice
  // of the session; one in another slice goes. Empty: an old session stays where it is, a new one
  // gets the first default slice.
  Result<void> set_ims(const ImsRecord& record, const std::optional<AkaSecrets>& isim,
                       const std::optional<SNssai>& snssai);
  Result<void> remove_ims(const Supi& supi);  // with the "ims" sessions

  Result<std::vector<HomeKeyInfo>> home_keys();
  // Makes a new private key, or takes the given one. Never replaces a key.
  Result<HomeKeyInfo> generate_home_key(uint8_t key_id, uint8_t scheme);
  Result<HomeKeyInfo> add_home_key(const HomeNetworkKey& key);
  Result<void> remove_home_key(uint8_t key_id);

 private:
  struct Impl;
  static Result<std::unique_ptr<SubscriberDatabase>> open(const StoreFiles& files,
                                                          std::chrono::milliseconds wait,
                                                          bool create);
  explicit SubscriberDatabase(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace gstack::core
