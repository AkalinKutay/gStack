#include "core/udm/store/store.h"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/udm/store/key_file.h"
#include "core/udm/store/sealed_value.h"
#include "tests/core/udm_store/support.h"

namespace gstack::core {

// Not in the interface; found by argument-dependent lookup only here.
static bool operator==(const BitRates& a, const BitRates& b) {
  return a.dl == b.dl && a.ul == b.ul;
}
static bool operator==(const ImsPublicIdentity& a, const ImsPublicIdentity& b) {
  return a.impu == b.impu && a.barred == b.barred;
}

namespace {

using testing::contains;
using testing::hex;
using testing::kK;
using testing::kOpc;
using testing::kOtherSupi;
using testing::kSupi;
using testing::make_subscriber;
using testing::milenage_secrets;
using testing::RawDatabase;
using testing::read_file;
using testing::secret;
using testing::StoreDirectory;
using testing::unhex;
using testing::write_file;

constexpr const char* kLongK = "abababababababababababababababababababababababababababababababab";
constexpr const char* kTopc = "bd04d9530e87513c5d837ac2ad954623a8e2330c115305a73eb45d1f40cccbff";
constexpr const char* kIsimK = "0396eb317b6d1c36f19c1c84cd6ffd16";
constexpr const char* kIsimOpc = "53c15671c60a4b731c55b4a441c0bde2";

class Store : public ::testing::Test {
 protected:
  template <class T>
  void expect_error(const Result<T>& result, Errc code) {
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, code) << result.error().message;
    EXPECT_FALSE(result.error().message.empty());
  }
  void add(const Supi& supi = kSupi) {
    ASSERT_TRUE(store_->add(make_subscriber(supi), milenage_secrets()));
  }
  static AkaSecrets isim_secrets() { return {secret<32>(kIsimK), secret<32>(kIsimOpc)}; }
  static ImsRecord ims(const Supi& supi = kSupi, std::string_view msisdn = "905550000001") {
    return make_ims_record(supi, msisdn, 2).value();
  }

  const StoreDirectory directory_;
  std::unique_ptr<SubscriberDatabase> store_ = directory_.open();
  RawDatabase raw_{directory_.files().database};
};

// ---- Opening ----

TEST_F(Store, SettingsOfTheDatabase) {
  EXPECT_EQ(raw_.query("PRAGMA journal_mode"), "wal");
  struct stat status {};
  ASSERT_EQ(::stat(directory_.files().database.c_str(), &status), 0);
  EXPECT_EQ(status.st_mode & 0777, 0600U);
  ASSERT_EQ(::stat((directory_.files().database + "-wal").c_str(), &status), 0);
  EXPECT_EQ(status.st_mode & 0777, 0600U);
}

TEST_F(Store, OpenDoesNotCreate) {
  StoreFiles files = directory_.files();
  files.database = directory_.directory().file("typo.db");
  expect_error(SubscriberDatabase::open(files), Errc::not_found);
  EXPECT_FALSE(std::filesystem::exists(files.database));
  write_file(files.database, {}, 0600);  // left by a creation that was killed
  expect_error(SubscriberDatabase::open(files), Errc::not_found);
  ASSERT_TRUE(SubscriberDatabase::open_or_create(files));
  EXPECT_TRUE(SubscriberDatabase::open(files));
}

TEST_F(Store, RefusesFilesThatAreNotItsOwn) {
  StoreFiles files = directory_.files();
  files.database = directory_.directory().file("other.db");
  RawDatabase(files.database).run("CREATE TABLE t(x); INSERT INTO t VALUES(1)");
  const Bytes before = read_file(files.database);
  expect_error(SubscriberDatabase::open_or_create(files), Errc::invalid_argument);
  EXPECT_EQ(read_file(files.database), before);

  write_file(files.database, Bytes(5000, 0x55), 0600);
  expect_error(SubscriberDatabase::open(files), Errc::io_error);
}

// A newer program may have changed anything, and it may be running: nothing is written, neither at
// the start nor when the last connection closes.
TEST_F(Store, RefusesANewerSchemaWithoutWriting) {
  add();
  raw_.run("UPDATE meta SET value = '2' WHERE key = 'schema_version'");
  const testing::TemporaryDirectory copy;
  StoreFiles files = directory_.files();
  files.database = copy.file("newer.db");
  const std::string log = files.database + "-wal";
  // As left by a killed process: the rows are in the log only.
  std::filesystem::copy_file(directory_.files().database, files.database);
  std::filesystem::copy_file(directory_.files().database + "-wal", log);
  const auto refused = [&] {
    const Bytes database_before = read_file(files.database);
    const Bytes log_before = read_file(log);
    expect_error(SubscriberDatabase::open(files), Errc::unsupported);
    expect_error(SubscriberDatabase::open_or_create(files), Errc::unsupported);
    EXPECT_EQ(read_file(files.database), database_before);
    EXPECT_EQ(read_file(log), log_before);
  };
  ASSERT_FALSE(read_file(log).empty());
  refused();
  EXPECT_EQ(RawDatabase(files.database).query("PRAGMA journal_mode = DELETE"), "delete");
  refused();
}

TEST_F(Store, RefusesADamagedDatabase) {
  add();
  store_.reset();
  raw_.run("PRAGMA ignore_check_constraints = ON; UPDATE subscriber SET sqn = -1");
  expect_error(SubscriberDatabase::open(directory_.files()), Errc::io_error);
}

TEST_F(Store, ChecksTheKeyFile) {
  const StoreFiles& files = directory_.files();
  ASSERT_EQ(::chmod(files.key_file.c_str(), 0640), 0);
  expect_error(SubscriberDatabase::open(files), Errc::permission_denied);
  ASSERT_EQ(::chmod(files.key_file.c_str(), 0600), 0);
  ASSERT_TRUE(SubscriberDatabase::open(files));

  // Another key, also in a database without any encrypted value yet
  StoreFiles other = files;
  other.key_file = directory_.directory().file("other.key");
  write_file(other.key_file, Bytes(32, 0x77), 0600);
  expect_error(SubscriberDatabase::open(other), Errc::permission_denied);
  expect_error(SubscriberDatabase::open_or_create(other), Errc::permission_denied);
  add();
  expect_error(SubscriberDatabase::open(other), Errc::permission_denied);
  EXPECT_TRUE(SubscriberDatabase::open(files));
  for (const char* damage : {"", "xyz", "00"}) {
    raw_.run(std::string("UPDATE meta SET value = '") + damage + "' WHERE key = 'key_check'");
    expect_error(SubscriberDatabase::open(files), Errc::permission_denied);
  }
}

// Not the fault of the key file, and the message says what to do.
TEST_F(Store, DatabaseWithoutKeyCheck) {
  raw_.run("DELETE FROM meta WHERE key = 'key_check'");
  const auto opened = SubscriberDatabase::open(directory_.files());
  expect_error(opened, Errc::invalid_argument);
  EXPECT_EQ(opened.error().message,
            directory_.files().database + ": no key check; create the database again");
}

// The associated data of the row in core-network.md 5
TEST_F(Store, KeyCheckIsBoundToItsPlace) {
  const store::ValueCipher cipher(store::read_key_file(directory_.files().key_file).value());
  const Bytes sealed = unhex(raw_.query("SELECT value FROM meta WHERE key = 'key_check'"));
  EXPECT_TRUE(cipher.open(sealed, unhex("6d6574612e6b65795f636865636b"  // "meta.key_check"
                                        "00")));
}

// Also if it is the only one: the others work, and gstack-subscriber can repair or delete it.
TEST_F(Store, BadValueConcernsItsSubscriberOnly) {
  add();
  raw_.run("UPDATE subscriber SET k_enc = zeroblob(44)");
  const auto opened = SubscriberDatabase::open(directory_.files());
  ASSERT_TRUE(opened) << opened.error().message;
  SubscriberDatabase& store = *opened.value();
  ASSERT_TRUE(store.add(make_subscriber(kOtherSupi), milenage_secrets()));
  expect_error(store.aka_record(kSupi, AuthApp::usim), Errc::permission_denied);
  EXPECT_TRUE(store.aka_record(kOtherSupi, AuthApp::usim));
  EXPECT_TRUE(store.subscriber(kSupi));
  ASSERT_TRUE(store.change(
      kSupi, [](SubscriberRecord&) {}, milenage_secrets()));
  EXPECT_TRUE(store.aka_record(kSupi, AuthApp::usim));
  raw_.run("UPDATE subscriber SET k_enc = zeroblob(44)");
  EXPECT_TRUE(store.remove(kSupi));
}

// Neither SQLite's URIs nor its database in memory
TEST_F(Store, PathIsAPath) {
  const std::filesystem::path old = std::filesystem::current_path();
  std::filesystem::current_path(directory_.directory().path());
  for (const char* name : {":memory:", "file:x.db?mode=memory", "plain.db"}) {
    SCOPED_TRACE(name);
    {
      const auto opened = SubscriberDatabase::open_or_create({name, directory_.files().key_file});
      EXPECT_TRUE(opened) << (opened ? "" : opened.error().message);
    }
    EXPECT_TRUE(SubscriberDatabase::open({name, directory_.files().key_file}));
    EXPECT_GT(std::filesystem::file_size(directory_.directory().file(name)), 4096U);
  }
  std::filesystem::current_path(old);
}

// ---- Subscribers ----

// core-network.md 4.4, column "Varsayılan"
TEST_F(Store, Defaults) {
  add();
  EXPECT_EQ(raw_.query("SELECT supi, algorithm, tuak_iterations, res_len, amf_field, sqn,"
                       " ue_ambr_dl, ue_ambr_ul, blocked FROM subscriber"),
            "001010000000001|milenage|1|8|32768|0|1000000000|1000000000|0");
  EXPECT_EQ(raw_.query("SELECT sst, sd, is_default FROM nssai"), "1|16777215|1");
  EXPECT_EQ(raw_.query("SELECT sst, sd, dnn, pdu_type, ambr_dl, ambr_ul, five_qi, arp,"
                       " arp_can_preempt, arp_preemptable, up_integrity, up_ciphering,"
                       " static_ipv4, is_default FROM session"),
            "1|16777215|internet|1|1000000000|1000000000|9|8|0|0|NULL|NULL|NULL|1");
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  EXPECT_EQ(raw_.query("SELECT sst, sd, dnn, pdu_type, ambr_dl, ambr_ul, five_qi, arp,"
                       " arp_can_preempt, arp_preemptable, up_integrity, up_ciphering,"
                       " static_ipv4, is_default FROM session WHERE dnn = 'ims'"),
            "1|16777215|ims|1|4000000|4000000|5|1|1|0|NULL|NULL|NULL|0");
}

SubscriberRecord unusual_subscriber() {
  SubscriberRecord s;
  s.supi = kSupi;
  s.algorithm = AkaKind::tuak;
  s.tuak_iterations = 255;
  s.res_len = 16;
  s.amf_field = 0xB9B9;
  s.sqn = 0xFFFFFFFFFFFF;
  s.ue_ambr = {4'000'000'000'000, 1000};
  s.blocked = true;
  s.nssai = {{{2, 0x0000AB}, false}, {{1, SNssai::kNoSd}, true}, {{255, 0}, true}};
  SessionRecord session;
  session.snssai = {2, 0x0000AB};
  session.data.dnn = "enterprise.example";
  session.data.session_ambr = {2'000'000, 3'000'000};
  session.data.five_qi = 70;
  session.data.arp = {15, true, true};
  session.data.integrity = UpSecurityPolicy::required;
  session.data.ciphering = UpSecurityPolicy::not_needed;
  session.data.static_ipv4 = Ipv4{0xFFFFFFFE};
  session.is_default = false;
  s.sessions = {session, internet_session()};
  return s;
}

void expect_equal(const SubscriberRecord& a, const SubscriberRecord& b) {
  EXPECT_EQ(a.supi, b.supi);
  EXPECT_EQ(a.algorithm, b.algorithm);
  EXPECT_EQ(a.tuak_iterations, b.tuak_iterations);
  EXPECT_EQ(a.res_len, b.res_len);
  EXPECT_EQ(a.amf_field, b.amf_field);
  EXPECT_EQ(a.sqn, b.sqn);
  EXPECT_TRUE(a.ue_ambr == b.ue_ambr);
  EXPECT_EQ(a.blocked, b.blocked);
  EXPECT_EQ(a.has_ims, b.has_ims);
  ASSERT_EQ(a.nssai.size(), b.nssai.size());
  for (size_t i = 0; i < a.nssai.size(); ++i) {
    EXPECT_EQ(a.nssai[i].snssai, b.nssai[i].snssai);
    EXPECT_EQ(a.nssai[i].is_default, b.nssai[i].is_default);
  }
  ASSERT_EQ(a.sessions.size(), b.sessions.size());
  for (size_t i = 0; i < a.sessions.size(); ++i) {
    const SessionRecord& x = a.sessions[i];
    const SessionRecord& y = b.sessions[i];
    EXPECT_EQ(x.snssai, y.snssai);
    EXPECT_EQ(x.is_default, y.is_default);
    EXPECT_EQ(x.data.dnn, y.data.dnn);
    EXPECT_EQ(x.data.type, y.data.type);
    EXPECT_TRUE(x.data.session_ambr == y.data.session_ambr);
    EXPECT_EQ(x.data.five_qi, y.data.five_qi);
    EXPECT_EQ(x.data.arp.priority, y.data.arp.priority);
    EXPECT_EQ(x.data.arp.can_preempt, y.data.arp.can_preempt);
    EXPECT_EQ(x.data.arp.preemptable, y.data.arp.preemptable);
    EXPECT_EQ(x.data.integrity, y.data.integrity);
    EXPECT_EQ(x.data.ciphering, y.data.ciphering);
    EXPECT_EQ(x.data.static_ipv4, y.data.static_ipv4);
  }
}

TEST_F(Store, KeepsEveryField) {
  const SubscriberRecord written = unusual_subscriber();
  ASSERT_TRUE(store_->add(written, {secret<32>(kLongK), secret<32>(kTopc)}));
  const Result<SubscriberRecord> read = store_->subscriber(kSupi);
  ASSERT_TRUE(read);
  expect_equal(read.value(), written);
  EXPECT_EQ(raw_.query("SELECT up_integrity, up_ciphering, static_ipv4 FROM session"
                       " WHERE dnn = 'enterprise.example'"),
            "0|2|4294967294");  // the codes of schema.sql

  const Result<AkaRecord> aka = store_->aka_record(kSupi, AuthApp::usim);
  ASSERT_TRUE(aka);
  EXPECT_EQ(aka.value().keys.kind, AkaKind::tuak);
  EXPECT_EQ(hex(aka.value().keys.k.bytes()), kLongK);
  EXPECT_EQ(hex(aka.value().keys.opc.bytes()), kTopc);
  EXPECT_EQ(aka.value().keys.tuak_iterations, 255);
  EXPECT_EQ(aka.value().keys.res_len, 16);
  EXPECT_EQ(aka.value().amf_field, 0xB9B9);
  EXPECT_EQ(aka.value().sqn, 0xFFFFFFFFFFFFU);
}

TEST_F(Store, UnknownSubscriber) {
  add();
  expect_error(store_->subscriber(kOtherSupi), Errc::not_found);
  expect_error(store_->aka_record(kOtherSupi, AuthApp::usim), Errc::not_found);
  expect_error(store_->aka_record(kSupi, AuthApp::isim), Errc::not_found);
  expect_error(store_->write_sqn(kOtherSupi, AuthApp::usim, 0, 1), Errc::not_found);
  expect_error(store_->write_sqn(kSupi, AuthApp::isim, 0, 1), Errc::not_found);
  expect_error(store_->ims_record(kSupi), Errc::not_found);
  expect_error(store_->remove(kOtherSupi), Errc::not_found);
  expect_error(store_->change(kOtherSupi, [](SubscriberRecord&) {}, {}), Errc::not_found);
  expect_error(store_->add_slice(kOtherSupi, {{1, 5}, false}), Errc::not_found);
  expect_error(store_->add_session(kSupi, internet_session({9, 9})), Errc::not_found);
  expect_error(store_->set_ims(ims(kOtherSupi), {}, {}), Errc::not_found);
  expect_error(store_->home_key(1), Errc::not_found);
  expect_error(store_->remove_home_key(1), Errc::not_found);
}

TEST_F(Store, AddIsAllOrNothing) {
  add();
  expect_error(store_->add(make_subscriber(), milenage_secrets()), Errc::invalid_state);
  SubscriberRecord broken = make_subscriber(kOtherSupi);
  broken.sessions.push_back(internet_session({7, 7}));  // no such slice
  expect_error(store_->add(broken, milenage_secrets()), Errc::not_found);
  expect_error(store_->subscriber(kOtherSupi), Errc::not_found);
  EXPECT_EQ(raw_.query("SELECT count(*) FROM nssai"), "1");
}

TEST_F(Store, LengthOfTheKeys) {
  const auto try_add = [&](AkaKind kind, size_t k, size_t opc) {
    SubscriberRecord subscriber = make_subscriber();
    subscriber.algorithm = kind;
    AkaSecrets secrets;
    secrets.k.resize(k);
    secrets.opc.resize(opc);
    const Result<void> added = store_->add(subscriber, secrets);
    if (added) {
      EXPECT_TRUE(store_->remove(kSupi));
    } else {
      EXPECT_EQ(added.error().code, Errc::invalid_argument);
    }
    return static_cast<bool>(added);
  };
  for (const size_t k : {0U, 8U, 16U, 24U, 32U}) {
    for (const size_t opc : {0U, 16U, 32U}) {
      EXPECT_EQ(try_add(AkaKind::milenage, k, opc), k == 16 && opc == 16) << k << " " << opc;
      EXPECT_EQ(try_add(AkaKind::tuak, k, opc), (k == 16 || k == 32) && opc == 32)
          << k << " " << opc;
    }
  }
}

// The message is for a person: no SQL.
TEST_F(Store, ValuesOutsideOfTheLimits) {
  const auto refused = [&](const Result<void>& result, const std::string& message) {
    expect_error(result, Errc::invalid_argument);
    EXPECT_EQ(result.error().message, message);
  };
  SubscriberRecord subscriber = make_subscriber();
  subscriber.res_len = 16;
  refused(store_->add(subscriber, milenage_secrets()),
          "Milenage has a RES of 8 octets and no number of iterations");
  subscriber = make_subscriber();
  subscriber.ue_ambr.dl = 999;
  refused(store_->add(subscriber, milenage_secrets()),
          "a value is outside of the limits of the database");
  add();
  refused(store_->change(kSupi, [](SubscriberRecord& s) { s.tuak_iterations = 2; }, {}),
          "Milenage has a RES of 8 octets and no number of iterations");
  const Result<void> twice = store_->add(make_subscriber(), milenage_secrets());
  expect_error(twice, Errc::invalid_state);
  EXPECT_EQ(twice.error().message, "exists already: subscriber.supi");
}

TEST_F(Store, ChangesOnlyWhatIsEdited) {
  ASSERT_TRUE(store_->add(unusual_subscriber(), {secret<32>(kLongK), secret<32>(kTopc)}));
  const std::string keys = raw_.query("SELECT hex(k_enc), hex(opc_enc) FROM subscriber");
  ASSERT_TRUE(store_->change(kSupi, [](SubscriberRecord& s) { s.blocked = false; }, {}));
  SubscriberRecord expected = unusual_subscriber();
  expected.blocked = false;
  expect_equal(store_->subscriber(kSupi).value(), expected);
  EXPECT_EQ(raw_.query("SELECT hex(k_enc), hex(opc_enc) FROM subscriber"), keys);
  expect_error(store_->change(kSupi, [](SubscriberRecord& s) { s.res_len = 5; }, {}),
               Errc::invalid_argument);
  expect_equal(store_->subscriber(kSupi).value(), expected);
}

TEST_F(Store, AnotherAlgorithmNeedsItsKeys) {
  add();
  const auto to_tuak = [](SubscriberRecord& s) { s.algorithm = AkaKind::tuak; };
  const AkaSecrets tuak{secret<32>(kLongK), secret<32>(kTopc)};
  expect_error(store_->change(kSupi, to_tuak, {}), Errc::invalid_argument);
  expect_error(store_->change(kSupi, to_tuak, milenage_secrets()), Errc::invalid_argument);
  ImsRecord record = ims();
  record.auth_app = AuthApp::isim;
  ASSERT_TRUE(store_->set_ims(record, isim_secrets(), {}));
  expect_error(store_->change(kSupi, to_tuak, tuak), Errc::invalid_state);
  ASSERT_TRUE(store_->remove_ims(kSupi));
  ASSERT_TRUE(store_->change(kSupi, to_tuak, tuak));
  EXPECT_EQ(hex(store_->aka_record(kSupi, AuthApp::usim).value().keys.k.bytes()), kLongK);
  // New keys alone; the counter stays.
  ASSERT_TRUE(store_->write_sqn(kSupi, AuthApp::usim, 0, 77));
  const AkaSecrets other{secret<32>(kK), secret<32>(kTopc)};
  ASSERT_TRUE(store_->change(
      kSupi, [](SubscriberRecord&) {}, other));
  EXPECT_EQ(hex(store_->aka_record(kSupi, AuthApp::usim).value().keys.k.bytes()), kK);
  EXPECT_EQ(store_->aka_record(kSupi, AuthApp::usim).value().sqn, 77U);
}

TEST_F(Store, RemoveTakesEverything) {
  add();
  add(kOtherSupi);
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  ASSERT_TRUE(store_->remove(kSupi));
  for (const char* table : {"subscriber", "nssai", "session", "ims_identity"}) {
    EXPECT_EQ(raw_.query(std::string("SELECT count(*) FROM ") + table + " WHERE supi = '" +
                         kSupi.imsi + "'"),
              "0");
  }
  EXPECT_EQ(raw_.query("SELECT count(*) FROM ims_public_identity"), "0");
  EXPECT_EQ(store_->subscribers().value(), std::vector{kOtherSupi});
}

TEST_F(Store, Slices) {
  add();
  ASSERT_TRUE(store_->add_slice(kSupi, {{1, 0xAB}, false}));
  expect_error(store_->add_slice(kSupi, {{1, 0xAB}, false}), Errc::invalid_state);
  ASSERT_TRUE(store_->change_slice(kSupi, {{1, 0xAB}, true}));
  expect_error(store_->change_slice(kSupi, {{1, 0xAC}, true}), Errc::not_found);
  EXPECT_EQ(raw_.query("SELECT sst, sd, is_default FROM nssai ORDER BY sd"),
            "1|171|1\n1|16777215|1");
  ASSERT_TRUE(store_->remove_slice(kSupi, {}));
  expect_error(store_->remove_slice(kSupi, {}), Errc::not_found);
  EXPECT_TRUE(store_->subscriber(kSupi).value().sessions.empty());
}

// TS 23.501 V17.15.0 5.15.3: at least one default S-NSSAI, at most 16
TEST_F(Store, NumberOfSlices) {
  SubscriberRecord none = make_subscriber(kOtherSupi);
  none.nssai.clear();
  none.sessions.clear();
  expect_error(store_->add(none, milenage_secrets()), Errc::invalid_argument);
  none.nssai = {{SNssai{}, false}};
  expect_error(store_->add(none, milenage_secrets()), Errc::invalid_argument);
  expect_error(store_->subscriber(kOtherSupi), Errc::not_found);

  add();
  expect_error(store_->change_slice(kSupi, {SNssai{}, false}), Errc::invalid_argument);
  expect_error(store_->remove_slice(kSupi, {}), Errc::invalid_argument);
  for (uint32_t sd = 1; sd <= 15; ++sd) {
    ASSERT_TRUE(store_->add_slice(kSupi, {{1, sd}, false}));
  }
  expect_error(store_->add_slice(kSupi, {{1, 16}, false}), Errc::invalid_argument);
  expect_error(store_->remove_slice(kSupi, {}), Errc::invalid_argument);  // the only default
  EXPECT_EQ(store_->subscriber(kSupi).value().nssai.size(), 16U);
  EXPECT_EQ(store_->subscriber(kSupi).value().sessions.size(), 1U);  // nothing went with it
  ASSERT_TRUE(store_->change_slice(kSupi, {{1, 3}, true}));
  EXPECT_TRUE(store_->change_slice(kSupi, {SNssai{}, false}));
  EXPECT_TRUE(store_->remove_slice(kSupi, {}));
}

TEST_F(Store, Sessions) {
  add();
  SessionRecord second = internet_session();
  second.data.dnn = "second";
  second.data.static_ipv4 = Ipv4{0x0A2D0002};
  ASSERT_TRUE(store_->add_session(kSupi, second));  // takes over the default
  EXPECT_EQ(raw_.query("SELECT dnn, is_default FROM session ORDER BY dnn"), "internet|0\nsecond|1");
  expect_error(store_->add_session(kSupi, second), Errc::invalid_state);
  second.data.dnn = "SECOND";  // TS 23.003 9.1: the case of a DNN does not count
  expect_error(store_->add_session(kSupi, second), Errc::invalid_state);
  second.data.dnn = "third";
  expect_error(store_->add_session(kSupi, second), Errc::invalid_state);  // the address is taken
  second.data.dnn = "";
  expect_error(store_->add_session(kSupi, second), Errc::invalid_argument);
  // A refused session does not take the default away.
  EXPECT_EQ(raw_.query("SELECT dnn, is_default FROM session ORDER BY dnn"), "internet|0\nsecond|1");

  const auto edit = [](SessionRecord& s) {
    s.data.five_qi = 6;
    s.is_default = true;
    s.snssai = {9, 9};
    s.data.dnn = "ignored";
  };
  ASSERT_TRUE(store_->change_session(kSupi, {}, "Internet", edit));
  EXPECT_EQ(raw_.query("SELECT sst, dnn, five_qi, is_default FROM session ORDER BY dnn"),
            "1|internet|6|1\n1|second|9|0");
  expect_error(store_->change_session(kSupi, {}, "none", edit), Errc::not_found);
  expect_error(
      store_->change_session(kSupi, {}, "internet", [](SessionRecord& s) { s.data.five_qi = 1; }),
      Errc::invalid_argument);  // GBR
  ASSERT_TRUE(store_->remove_session(kSupi, {}, "SECOND"));
  expect_error(store_->remove_session(kSupi, {}, "second"), Errc::not_found);
}

// ---- SQN ----

TEST_F(Store, SqnIsComparedAndSet) {
  add();
  constexpr Sqn kLast = 0xFFFFFFFFFFFF;
  ASSERT_TRUE(store_->write_sqn(kSupi, AuthApp::usim, 0, 33));
  expect_error(store_->write_sqn(kSupi, AuthApp::usim, 0, 34), Errc::invalid_state);
  EXPECT_EQ(raw_.query("SELECT sqn FROM subscriber"), "33");
  ASSERT_TRUE(store_->write_sqn(kSupi, AuthApp::usim, 33, 32));  // resynchronization can go back
  ASSERT_TRUE(store_->write_sqn(kSupi, AuthApp::usim, 32, kLast));
  expect_error(store_->write_sqn(kSupi, AuthApp::usim, kLast, kLast + 1), Errc::invalid_argument);
  expect_error(store_->write_sqn(kSupi, AuthApp::usim, kLast, ~Sqn{0}), Errc::invalid_argument);
  EXPECT_EQ(store_->aka_record(kSupi, AuthApp::usim).value().sqn, kLast);
}

// gstack-subscriber works on the same file while the core runs.
TEST_F(Store, SeesChangesOfOthersAtOnce) {
  add();
  const auto other = directory_.open();
  ASSERT_TRUE(other->change(kSupi, [](SubscriberRecord& s) { s.sqn = 500; }, {}));
  expect_error(store_->write_sqn(kSupi, AuthApp::usim, 0, 1), Errc::invalid_state);
  EXPECT_EQ(store_->aka_record(kSupi, AuthApp::usim).value().sqn, 500U);
  ASSERT_TRUE(other->add(make_subscriber(kOtherSupi), milenage_secrets()));
  EXPECT_TRUE(store_->subscriber(kOtherSupi));
}

TEST_F(Store, ReadsWhileAnotherWritesAndGivesUpWriting) {
  add();
  raw_.run("BEGIN IMMEDIATE; UPDATE subscriber SET sqn = 9");
  EXPECT_EQ(store_->aka_record(kSupi, AuthApp::usim).value().sqn, 0U);
  EXPECT_TRUE(store_->subscriber(kSupi));
  const auto start = std::chrono::steady_clock::now();
  expect_error(store_->write_sqn(kSupi, AuthApp::usim, 0, 1), Errc::io_error);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(3));
  raw_.run("ROLLBACK");
  EXPECT_TRUE(store_->write_sqn(kSupi, AuthApp::usim, 0, 1));
}

TEST_F(Store, CheckpointEmptiesTheLog) {
  add();
  const std::string log = directory_.files().database + "-wal";
  ASSERT_GT(std::filesystem::file_size(log), 0U);
  ASSERT_TRUE(store_->checkpoint());
  EXPECT_EQ(std::filesystem::file_size(log), 0U);
  // A reader in the way is no error; the log stays.
  raw_.run("BEGIN");
  raw_.query("SELECT count(*) FROM subscriber");
  ASSERT_TRUE(store_->write_sqn(kSupi, AuthApp::usim, 0, 1));
  EXPECT_TRUE(store_->checkpoint());
  raw_.run("COMMIT");
  EXPECT_EQ(raw_.query("SELECT sqn FROM subscriber"), "1");
}

// ---- Encrypted values ----

TEST_F(Store, KeysAreNeverInTheFiles) {
  add();
  ImsRecord record = ims();
  record.auth_app = AuthApp::isim;
  ASSERT_TRUE(store_->set_ims(record, isim_secrets(), {}));
  const Key256 home = [] {
    const Bytes octets = unhex(kLongK);
    return Key256(std::span<const uint8_t, 32>(octets));
  }();
  ASSERT_TRUE(store_->add_home_key({1, 1, home}));
  Bytes files = read_file(directory_.files().database);
  const Bytes log = read_file(directory_.files().database + "-wal");
  files.insert(files.end(), log.begin(), log.end());
  ASSERT_TRUE(contains(files, unhex("6d696c656e616765")));  // "milenage": the scan reads the rows
  for (const std::string_view key :
       {kK, kOpc, std::string_view(kIsimK), std::string_view(kIsimOpc), std::string_view(kLongK)}) {
    EXPECT_FALSE(contains(files, unhex(key))) << key;
    EXPECT_FALSE(contains(files, Bytes(key.begin(), key.end()))) << key;
  }
}

TEST_F(Store, ValuesOpenOnlyInTheirRowAndColumn) {
  add();
  add(kOtherSupi);
  const auto refused = [&](const std::string& sql) {
    SCOPED_TRACE(sql);
    raw_.run("BEGIN; " + sql + "; COMMIT");
    expect_error(store_->aka_record(kSupi, AuthApp::usim), Errc::permission_denied);
  };
  ASSERT_TRUE(store_->aka_record(kSupi, AuthApp::usim));
  // From the other subscriber, who has the same K and OPc.
  refused(
      "CREATE TEMP TABLE old AS SELECT * FROM subscriber;"
      "UPDATE subscriber SET k_enc = (SELECT k_enc FROM old WHERE supi = '001010000000002')"
      " WHERE supi = '001010000000001'");
  raw_.run(
      "UPDATE subscriber SET k_enc = (SELECT k_enc FROM old o WHERE o.supi = subscriber.supi)");
  ASSERT_TRUE(store_->aka_record(kSupi, AuthApp::usim));
  refused(
      "UPDATE subscriber SET opc_enc = (SELECT opc_enc FROM old WHERE supi = '001010000000002')"
      " WHERE supi = '001010000000001'");
  raw_.run(
      "UPDATE subscriber SET opc_enc = (SELECT opc_enc FROM old o WHERE o.supi = subscriber.supi)");
  // From the other column.
  refused("UPDATE subscriber SET opc_enc = k_enc");
  raw_.run(
      "UPDATE subscriber SET opc_enc = (SELECT opc_enc FROM old o WHERE o.supi = subscriber.supi)");
  EXPECT_TRUE(store_->aka_record(kSupi, AuthApp::usim));
  // The USIM keys as ISIM keys, and the other way round.
  ImsRecord record = ims();
  record.auth_app = AuthApp::isim;
  ASSERT_TRUE(store_->set_ims(record, isim_secrets(), {}));
  ASSERT_TRUE(store_->aka_record(kSupi, AuthApp::isim));
  raw_.run(
      "UPDATE ims_identity SET isim_k_enc = (SELECT k_enc FROM old o WHERE o.supi ="
      " ims_identity.supi)");
  expect_error(store_->aka_record(kSupi, AuthApp::isim), Errc::permission_denied);
}

TEST_F(Store, HomeKeyOpensOnlyWithItsIdAndProfile) {
  ASSERT_TRUE(store_->generate_home_key(1, 1));
  ASSERT_TRUE(store_->home_key(1));
  raw_.run("UPDATE home_key SET key_id = 2");
  expect_error(store_->home_key(2), Errc::permission_denied);
  raw_.run("UPDATE home_key SET key_id = 1, scheme = 2");
  expect_error(store_->home_key(1), Errc::permission_denied);
}

// ---- Home network keys ----

// TS 33.501 V17.16.0 C.4.3.1
TEST_F(Store, HomeKeys) {
  const Bytes octets = unhex("c53c22208b61860b06c62e5406a7b330c2b577aa5558981510d128247d38bd1d");
  const HomeNetworkKey key{255, 1, Key256(std::span<const uint8_t, 32>(octets))};
  const Result<HomeKeyInfo> added = store_->add_home_key(key);
  ASSERT_TRUE(added);
  EXPECT_EQ(hex(added.value().public_key),
            "5a8d38864820197c3394b92613b20b91633cbd897119273bf8e4a6f4eec0a650");
  const Result<HomeNetworkKey> read = store_->home_key(255);
  ASSERT_TRUE(read);
  EXPECT_EQ(read.value().key_id, 255);
  EXPECT_EQ(read.value().scheme, 1);
  EXPECT_TRUE(read.value().private_key == key.private_key);

  expect_error(store_->add_home_key(key), Errc::invalid_state);  // never replaced
  expect_error(store_->generate_home_key(255, 2), Errc::invalid_state);
  expect_error(store_->generate_home_key(0, 1), Errc::invalid_argument);
  expect_error(store_->generate_home_key(3, 3), Errc::invalid_argument);
  ASSERT_TRUE(store_->generate_home_key(7, 2));
  const std::vector<HomeKeyInfo> all = store_->home_keys().value();
  ASSERT_EQ(all.size(), 2U);
  EXPECT_EQ(all[0].key_id, 7);
  EXPECT_EQ(all[0].scheme, 2);
  EXPECT_EQ(all[0].public_key.size(), 33U);
  EXPECT_EQ(all[1].public_key, added.value().public_key);
  ASSERT_TRUE(store_->remove_home_key(7));
  EXPECT_EQ(store_->home_keys().value().size(), 1U);
}

// ---- IMS ----

// The example of TS 23.003 V17.11.0 13.2, 13.3 and 13.4B, and an MNC of three digits
TEST_F(Store, ImsIdentities) {
  const ImsRecord record = make_ims_record({"234150999999999"}, "447700900000", 2).value();
  EXPECT_EQ(record.home_domain, "ims.mnc015.mcc234.3gppnetwork.org");
  EXPECT_EQ(record.profile.impi.value, "234150999999999@ims.mnc015.mcc234.3gppnetwork.org");
  EXPECT_EQ(record.profile.identities,
            (std::vector<ImsPublicIdentity>{
                {{"sip:+447700900000@ims.mnc015.mcc234.3gppnetwork.org"}, false},
                {{"tel:+447700900000"}, false},
                {{"sip:234150999999999@ims.mnc015.mcc234.3gppnetwork.org"}, true}}));
  EXPECT_EQ(make_ims_record({"315010000000001"}, "1", 3).value().home_domain,
            "ims.mnc010.mcc315.3gppnetwork.org");
  for (const char* msisdn : {"", "+905550000001", "1234567890123456", "90555 1", "90a"}) {
    expect_error(make_ims_record(kSupi, msisdn, 2), Errc::invalid_argument);
  }
  expect_error(make_ims_record(kSupi, "1", 1), Errc::invalid_argument);
  expect_error(make_ims_record(kSupi, "1", 4), Errc::invalid_argument);
  expect_error(make_ims_record({"12345"}, "1", 2), Errc::invalid_argument);
}

TEST_F(Store, ImsRecordIsFoundByEveryIdentity) {
  add();
  add(kOtherSupi);
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  ASSERT_TRUE(store_->set_ims(ims(kOtherSupi, "905550000002"), {}, {}));
  const ImsRecord expected = ims();
  const auto same = [&](const Result<ImsRecord>& found) {
    ASSERT_TRUE(found);
    EXPECT_EQ(found.value().supi, expected.supi);
    EXPECT_EQ(found.value().home_domain, expected.home_domain);
    EXPECT_EQ(found.value().auth_app, AuthApp::usim);
    EXPECT_EQ(found.value().profile.impi, expected.profile.impi);
    EXPECT_EQ(found.value().profile.identities, expected.profile.identities);  // and the order
  };
  same(store_->ims_record(kSupi));
  same(store_->ims_record(expected.profile.impi));
  for (const ImsPublicIdentity& identity : expected.profile.identities) {
    same(store_->ims_record(identity.impu));
  }
  expect_error(store_->ims_record(Impi{"nobody"}), Errc::not_found);
  expect_error(store_->ims_record(Impu{"tel:+1"}), Errc::not_found);
  EXPECT_TRUE(store_->subscriber(kSupi).value().has_ims);
}

TEST_F(Store, BarredIdentitiesAreLast) {
  add();
  ImsRecord record = ims();
  std::swap(record.profile.identities[1], record.profile.identities[2]);  // barred before tel
  ASSERT_TRUE(store_->set_ims(record, {}, {}));
  EXPECT_EQ(store_->ims_record(kSupi).value().profile.identities, ims().profile.identities);
  std::swap(record.profile.identities[0], record.profile.identities[1]);  // the default is barred
  expect_error(store_->set_ims(record, {}, {}), Errc::invalid_argument);
  record.profile.identities.clear();
  expect_error(store_->set_ims(record, {}, {}), Errc::invalid_argument);
}

TEST_F(Store, SetImsIsAllOrNothing) {
  add();
  add(kOtherSupi);
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  // The number belongs to somebody else.
  expect_error(store_->set_ims(ims(kOtherSupi), {}, {}), Errc::invalid_state);
  EXPECT_FALSE(store_->subscriber(kOtherSupi).value().has_ims);
  EXPECT_EQ(store_->subscriber(kOtherSupi).value().sessions.size(), 1U);
  // No such slice: also the replacement of an old record is undone.
  expect_error(store_->set_ims(ims(kSupi, "905550000009"), {}, SNssai{5, 5}), Errc::not_found);
  EXPECT_EQ(store_->ims_record(kSupi).value().profile.identities, ims().profile.identities);
}

TEST_F(Store, SetImsAgainKeepsCounterAndSession) {
  add();
  ImsRecord record = ims();
  record.auth_app = AuthApp::isim;
  expect_error(store_->set_ims(record, {}, {}), Errc::invalid_argument);
  expect_error(store_->set_ims(ims(), isim_secrets(), {}), Errc::invalid_argument);
  expect_error(store_->set_ims(record, AkaSecrets{secret<32>(kLongK), secret<32>(kTopc)}, {}),
               Errc::invalid_argument);  // TUAK keys for a Milenage subscriber
  ASSERT_TRUE(store_->set_ims(record, isim_secrets(), {}));
  const AkaRecord aka = store_->aka_record(kSupi, AuthApp::isim).value();
  EXPECT_EQ(hex(aka.keys.k.bytes()), kIsimK);
  EXPECT_EQ(hex(aka.keys.opc.bytes()), kIsimOpc);
  EXPECT_EQ(aka.keys.kind, AkaKind::milenage);
  EXPECT_EQ(aka.amf_field, 0x8000);

  // Two counters
  ASSERT_TRUE(store_->write_sqn(kSupi, AuthApp::isim, 0, 40));
  EXPECT_EQ(store_->aka_record(kSupi, AuthApp::usim).value().sqn, 0U);
  ASSERT_TRUE(store_->change_session(kSupi, {}, "ims", [](SessionRecord& s) {
    s.data.session_ambr = {5'000'000, 5'000'000};
  }));
  ImsRecord renumbered = ims(kSupi, "905550000009");
  renumbered.auth_app = AuthApp::isim;
  ASSERT_TRUE(store_->set_ims(renumbered, isim_secrets(), {}));
  EXPECT_EQ(store_->aka_record(kSupi, AuthApp::isim).value().sqn, 40U);
  EXPECT_EQ(raw_.query("SELECT ambr_dl FROM session WHERE dnn = 'ims'"), "5000000");
  expect_error(store_->ims_record(Impu{"tel:+905550000001"}), Errc::not_found);

  // Back to the keys of the USIM: the ISIM keys are gone.
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  EXPECT_EQ(raw_.query("SELECT isim_k_enc, isim_opc_enc, isim_sqn FROM ims_identity"),
            "NULL|NULL|40");
  expect_error(store_->aka_record(kSupi, AuthApp::isim), Errc::not_found);
  expect_error(store_->write_sqn(kSupi, AuthApp::isim, 40, 41), Errc::not_found);
  EXPECT_EQ(raw_.query("SELECT isim_sqn FROM ims_identity"), "40");
}

// One "ims" session for each subscriber: with two it would be open which slice the phone gets.
TEST_F(Store, PlaceOfTheImsSession) {
  const auto place = [&] {
    return raw_.query("SELECT sst, sd, ambr_dl FROM session WHERE dnn = 'ims'");
  };
  SubscriberRecord subscriber = make_subscriber();
  subscriber.nssai = {{{1, 1}, false}, {{1, 2}, true}, {{1, 3}, true}};
  subscriber.sessions.clear();
  ASSERT_TRUE(store_->add(subscriber, milenage_secrets()));
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  EXPECT_EQ(place(), "1|2|4000000");  // the first default slice
  ASSERT_TRUE(store_->set_ims(ims(), {}, SNssai{1, 1}));
  EXPECT_EQ(place(), "1|1|4000000");
  ASSERT_TRUE(store_->change_session(kSupi, {1, 1}, "ims",
                                     [](SessionRecord& s) { s.data.session_ambr.dl = 5000; }));
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  EXPECT_EQ(place(), "1|1|5000");  // stays, with its settings
  ASSERT_TRUE(store_->set_ims(ims(), {}, SNssai{1, 1}));
  EXPECT_EQ(place(), "1|1|5000");

  SessionRecord second = ims_session({1, 3});
  expect_error(store_->add_session(kSupi, second), Errc::invalid_state);
  second.data.dnn = "IMS";
  expect_error(store_->add_session(kSupi, second), Errc::invalid_state);
  EXPECT_EQ(place(), "1|1|5000");
}

TEST_F(Store, RemoveImsKeepsTheData) {
  add();
  ASSERT_TRUE(store_->set_ims(ims(), {}, {}));
  ASSERT_TRUE(store_->remove_ims(kSupi));
  expect_error(store_->remove_ims(kSupi), Errc::not_found);
  const SubscriberRecord subscriber = store_->subscriber(kSupi).value();
  EXPECT_FALSE(subscriber.has_ims);
  ASSERT_EQ(subscriber.sessions.size(), 1U);
  EXPECT_EQ(subscriber.sessions[0].data.dnn, "internet");
  EXPECT_EQ(raw_.query("SELECT count(*) FROM ims_public_identity"), "0");
}

}  // namespace
}  // namespace gstack::core
