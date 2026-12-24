#pragma once

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/udm/arpf/arpf.h"
#include "tests/core/aka/usim.h"
#include "tests/core/security/support.h"
#include "tests/core/udm_store/support.h"

namespace gstack::core::test {

inline constexpr std::string_view kSnn = "5G:mnc001.mcc001.3gppnetwork.org";

// Passes the calls of core-ctrl to a real database and lets a test act between them.
class StoreProxy final : public SubscriberStore {
 public:
  explicit StoreProxy(SubscriberStore& store) : store_(store) {}

  std::function<void()> before_write, after_write;  // around each write_sqn()
  std::optional<Errc> write_fault;                  // instead of writing
  int reads = 0, writes = 0;                        // of the counters

  Result<AkaRecord> aka_record(const Supi& supi, AuthApp app) override {
    ++reads;
    return store_.aka_record(supi, app);
  }
  Result<void> write_sqn(const Supi& supi, AuthApp app, Sqn expected, Sqn next) override {
    ++writes;
    if (before_write) {
      before_write();
    }
    if (write_fault) {
      return Error{*write_fault, "injected fault"};
    }
    Result<void> written = store_.write_sqn(supi, app, expected, next);
    if (after_write) {
      after_write();
    }
    return written;
  }
  Result<HomeNetworkKey> home_key(uint8_t key_id) override { return store_.home_key(key_id); }
  Result<SubscriberRecord> subscriber(const Supi& supi) override { return store_.subscriber(supi); }
  Result<ImsRecord> ims_record(const Supi& supi) override { return store_.ims_record(supi); }
  Result<ImsRecord> ims_record(const Impi& impi) override { return store_.ims_record(impi); }
  Result<ImsRecord> ims_record(const Impu& impu) override { return store_.ims_record(impu); }
  Result<void> checkpoint() override { return store_.checkpoint(); }

 private:
  SubscriberStore& store_;
};

// The number from which next_sqn() makes `sqn`.
inline Sqn sqn_before(Sqn sqn) { return make_sqn(sqn / 32 - 1, (sqn + 31) % 32); }

// The sets of TS 35.233 V17.0.0 with CK and IK of 128 bits, the only length that is used (TS 35.231
// V17.0.0 7.2): 6.3, 6.4 and 6.6, with a RES of 4, 8 and 16 octets.
inline std::vector<Vector> tuak_sets() {
  std::vector<Vector> sets;
  for (const Vector& v : vectors("tuak")) {
    if (v.has("f1") && v.has("f2") && v["f3"].size() == 16 && v["f4"].size() == 16) {
      sets.push_back(v);
    }
  }
  return sets;
}
// testing::kSupi with the keys and the AMF field of a set; his next SQN is that of the set.
inline void add_tuak_subscriber(SubscriberDatabase& db, const Vector& v) {
  SubscriberRecord subscriber = testing::make_subscriber();
  subscriber.algorithm = AkaKind::tuak;
  subscriber.tuak_iterations = v["iterations"].at(0);
  subscriber.res_len = static_cast<uint8_t>(v["f2"].size());
  subscriber.amf_field = static_cast<AmfField>(number(v["amf"]));
  subscriber.sqn = sqn_before(number(v["sqn"]));
  AkaSecrets secrets;
  ASSERT_TRUE(secrets.k.assign(v["k"]) && secrets.opc.assign(v["topc"]));
  ASSERT_TRUE(db.add(subscriber, secrets));
}

// A database with the subscriber testing::kSupi, his SIM and, with add_isim(), an ISIM with keys of
// its own.
struct Home {
  Home() { EXPECT_TRUE(db->add(testing::make_subscriber(), testing::milenage_secrets())); }

  Sqn sqn(AuthApp app = AuthApp::usim) const {
    const Result<AkaRecord> record = db->aka_record(testing::kSupi, app);
    EXPECT_TRUE(record) << (record ? "" : record.error().message);
    return record ? record.value().sqn : 0;
  }
  void set_sqn(Sqn sqn) const {
    EXPECT_TRUE(db->change(testing::kSupi,
                           [&](SubscriberRecord& subscriber) { subscriber.sqn = sqn; }, {}));
  }
  Usim add_isim() const {
    ImsRecord record = make_ims_record(testing::kSupi, "491700000001", 2).value();
    record.auth_app = AuthApp::isim;
    // TS 35.208 V17.0.0 4.3.4, test set 4
    constexpr std::string_view kIsimK = "9e5944aea94b81165c82fbf9f32db751";
    constexpr std::string_view kIsimOpc = "a64a507ae1a2a98bb88eb4210135dc87";
    EXPECT_TRUE(db->set_ims(
        record, AkaSecrets{testing::secret<32>(kIsimK), testing::secret<32>(kIsimOpc)}, SNssai{}));
    return {from_hex(kIsimK), from_hex(kIsimOpc)};
  }

  const testing::StoreDirectory directory;
  const std::unique_ptr<SubscriberDatabase> db = directory.open();
  StoreProxy store{*db};
  Usim usim{from_hex(testing::kK), from_hex(testing::kOpc)};
};

class AkaTest : public ::testing::Test, protected Home {};

}  // namespace gstack::core::test
