#include "core/udm/store/store.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <chrono>
#include <system_error>
#include <thread>
#include <utility>

#include "core/udm/store/home_key.h"
#include "core/udm/store/key_file.h"
#include "core/udm/store/schema.h"
#include "core/udm/store/sealed_value.h"
#include "core/udm/store/sqlite.h"

namespace gstack::core {

using store::Access;
using store::Connection;
using store::for_each_row;
using store::run_alone;
using store::Statement;
using store::transact;

namespace {

constexpr const char* kImsDnn = "ims";

template <class T>
constexpr int64_t i64(T value) {
  return static_cast<int64_t>(value);
}

// Names of the columns in the associated data (core-network.md 5).
constexpr std::string_view kSubscriberK = "subscriber.k";
constexpr std::string_view kSubscriberOpc = "subscriber.opc";
constexpr std::string_view kIsimK = "ims_identity.isim_k";
constexpr std::string_view kIsimOpc = "ims_identity.isim_opc";
constexpr std::string_view kKeyCheck = "meta.key_check";

// TS 23.501 V17.15.0 5.15.3: the UDM sends at most 16 subscribed S-NSSAIs, one of them a default.
constexpr int64_t kMaxSlices = 16;

Error no_subscriber() { return {Errc::not_found, "no such subscriber"}; }
Error no_slice() { return {Errc::not_found, "no such subscriber or slice"}; }
Error no_ims() { return {Errc::not_found, "no such IMS record"}; }
Error no_session() { return {Errc::not_found, "no such session"}; }
Error no_home_key() { return {Errc::not_found, "no such home network key"}; }

const char* name(AkaKind kind) { return kind == AkaKind::tuak ? "tuak" : "milenage"; }
AkaKind to_kind(const std::string& text) {
  return text == "tuak" ? AkaKind::tuak : AkaKind::milenage;
}

Result<void> check_limits(const SubscriberRecord& subscriber) {
  if (subscriber.algorithm == AkaKind::milenage &&
      (subscriber.res_len != 8 || subscriber.tuak_iterations != 1)) {
    return Error{Errc::invalid_argument,
                 "Milenage has a RES of 8 octets and no number of iterations"};
  }
  return {};
}

SessionRecord make_session(const SNssai& snssai, const char* dnn, uint64_t ambr, uint8_t five_qi,
                           Arp arp, bool is_default) {
  SessionRecord session;
  session.snssai = snssai;
  session.data.dnn = dnn;
  session.data.session_ambr = {ambr, ambr};
  session.data.five_qi = five_qi;
  session.data.arp = arp;
  session.is_default = is_default;
  return session;
}

// The columns of one SELECT, in the order in which the functions below read them.
constexpr const char* kSelectSubscriber =
    "SELECT supi, algorithm, tuak_iterations, res_len, amf_field, sqn, ue_ambr_dl, ue_ambr_ul,"
    " blocked, EXISTS(SELECT 1 FROM ims_identity i WHERE i.supi = s.supi)"
    " FROM subscriber s WHERE supi = ?1";

Result<SubscriberRecord> read_subscriber(Connection& db, const Supi& supi) {
  Statement row(db, kSelectSubscriber, supi);
  const Result<bool> found = row.step();
  if (!found) {
    return found.error();
  }
  if (!found.value()) {
    return no_subscriber();
  }
  SubscriberRecord subscriber;
  subscriber.supi.imsi = row.text(0);
  subscriber.algorithm = to_kind(row.text(1));
  subscriber.tuak_iterations = static_cast<uint8_t>(row.integer(2));
  subscriber.res_len = static_cast<uint8_t>(row.integer(3));
  subscriber.amf_field = static_cast<AmfField>(row.integer(4));
  subscriber.sqn = static_cast<Sqn>(row.integer(5));
  subscriber.ue_ambr = {static_cast<uint64_t>(row.integer(6)),
                        static_cast<uint64_t>(row.integer(7))};
  subscriber.blocked = row.integer(8) != 0;
  subscriber.has_ims = row.integer(9) != 0;
  subscriber.nssai.clear();
  subscriber.sessions.clear();
  return subscriber;
}

constexpr const char* kSelectSessions =
    "SELECT sst, sd, dnn, pdu_type, ambr_dl, ambr_ul, five_qi, arp, arp_can_preempt,"
    " arp_preemptable, up_integrity, up_ciphering, static_ipv4, is_default"
    " FROM session WHERE supi = ?1";

std::optional<UpSecurityPolicy> to_policy(std::optional<int64_t> value) {
  return value ? std::optional(static_cast<UpSecurityPolicy>(*value)) : std::nullopt;
}

SNssai read_snssai(const Statement& row) {
  return {static_cast<uint8_t>(row.integer(0)), static_cast<uint32_t>(row.integer(1))};
}

SessionRecord read_session(const Statement& row) {
  SessionRecord session;
  session.snssai = read_snssai(row);
  session.data.dnn = row.text(2);
  session.data.type = static_cast<PduSessionType>(row.integer(3));
  session.data.session_ambr = {static_cast<uint64_t>(row.integer(4)),
                               static_cast<uint64_t>(row.integer(5))};
  session.data.five_qi = static_cast<uint8_t>(row.integer(6));
  session.data.arp = {static_cast<uint8_t>(row.integer(7)), row.integer(8) != 0,
                      row.integer(9) != 0};
  session.data.integrity = to_policy(row.optional_integer(10));
  session.data.ciphering = to_policy(row.optional_integer(11));
  if (const std::optional<int64_t> address = row.optional_integer(12)) {
    session.data.static_ipv4 = Ipv4{static_cast<uint32_t>(*address)};
  }
  session.is_default = row.integer(13) != 0;
  return session;
}

std::optional<int64_t> to_column(const std::optional<UpSecurityPolicy>& policy) {
  return policy ? std::optional(i64(*policy)) : std::nullopt;
}

enum class IfPresent : uint8_t { fail, keep, replace };

Result<void> write_session(Connection& db, const Supi& supi, const SessionRecord& session,
                           IfPresent if_present) {
  const SmSubscription& data = session.data;
  if (data.dnn.empty()) {
    return Error{Errc::invalid_argument, "the DNN is empty"};
  }
  // Two would leave open which one counts for IMS (core-network.md 4.4).
  Statement other_ims(db,
                      "SELECT 1 FROM session WHERE supi = ?1 AND dnn = 'ims' AND dnn = ?4"
                      " AND NOT (sst = ?2 AND sd = ?3)",
                      supi, i64(session.snssai.sst), i64(session.snssai.sd), data.dnn);
  const Result<bool> second_ims = other_ims.step();
  if (!second_ims) {
    return second_ims.error();
  }
  if (second_ims.value()) {
    return Error{Errc::invalid_state, "the subscriber has an \"ims\" session in another slice"};
  }
  if (session.is_default) {
    Statement clear(db,
                    "UPDATE session SET is_default = 0"
                    " WHERE supi = ?1 AND sst = ?2 AND sd = ?3 AND dnn <> ?4 AND is_default = 1",
                    supi, i64(session.snssai.sst), i64(session.snssai.sd), data.dnn);
    if (const Result<int64_t> cleared = clear.run(); !cleared) {
      return cleared.error();
    }
  }
  std::string sql =
      "INSERT INTO session(supi, sst, sd, dnn, pdu_type, ambr_dl, ambr_ul, five_qi, arp,"
      " arp_can_preempt, arp_preemptable, up_integrity, up_ciphering, static_ipv4, is_default)"
      " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15)";
  if (if_present == IfPresent::keep) {
    sql += " ON CONFLICT(supi, sst, sd, dnn) DO NOTHING";
  } else if (if_present == IfPresent::replace) {
    sql +=
        " ON CONFLICT(supi, sst, sd, dnn) DO UPDATE SET pdu_type = ?5, ambr_dl = ?6, ambr_ul = ?7,"
        " five_qi = ?8, arp = ?9, arp_can_preempt = ?10, arp_preemptable = ?11,"
        " up_integrity = ?12, up_ciphering = ?13, static_ipv4 = ?14, is_default = ?15";
  }
  const std::optional<int64_t> address =
      data.static_ipv4 ? std::optional(i64(data.static_ipv4->addr)) : std::nullopt;
  Statement insert(db, sql.c_str(), supi, i64(session.snssai.sst), i64(session.snssai.sd), data.dnn,
                   i64(data.type), i64(data.session_ambr.dl), i64(data.session_ambr.ul),
                   i64(data.five_qi), i64(data.arp.priority), i64(data.arp.can_preempt),
                   i64(data.arp.preemptable), to_column(data.integrity), to_column(data.ciphering),
                   address, i64(session.is_default));
  const Result<int64_t> inserted = insert.run();
  return inserted ? Result<void>() : inserted.error();
}

Result<void> insert_slice(Connection& db, const Supi& supi, const SubscribedNssai& slice) {
  Statement insert(db, "INSERT INTO nssai(supi, sst, sd, is_default) VALUES(?1, ?2, ?3, ?4)", supi,
                   i64(slice.snssai.sst), i64(slice.snssai.sd), i64(slice.is_default));
  const Result<int64_t> inserted = insert.run();
  return inserted ? Result<void>() : inserted.error();
}

// After every change of the slices, before the COMMIT.
Result<void> check_slices(Connection& db, const Supi& supi) {
  Statement row(db, "SELECT count(*), coalesce(sum(is_default), 0) FROM nssai WHERE supi = ?1",
                supi);
  const Result<bool> found = row.step();
  if (!found) {
    return found.error();
  }
  if (row.integer(0) > kMaxSlices) {
    return Error{Errc::invalid_argument, "a subscriber has at most 16 slices"};
  }
  if (row.integer(1) == 0) {
    return Error{Errc::invalid_argument, "a subscriber needs a default slice"};
  }
  return {};
}

// For statements that name one record: `missing` if there was none.
Result<void> expect_change(const Result<int64_t>& changed, Error missing) {
  if (!changed) {
    return changed.error();
  }
  if (changed.value() == 0) {
    return missing;
  }
  return {};
}

// Leaves the subscriber with one "ims" session. snssai empty: where it is, or in the first default
// slice; otherwise in that slice, and one in another slice goes.
Result<void> place_ims_session(Connection& db, const Supi& supi,
                               const std::optional<SNssai>& snssai) {
  if (snssai) {
    Statement others(db,
                     "DELETE FROM session WHERE supi = ?1 AND dnn = ?4"
                     " AND NOT (sst = ?2 AND sd = ?3)",
                     supi, i64(snssai->sst), i64(snssai->sd), kImsDnn);
    if (const Result<int64_t> removed = others.run(); !removed) {
      return removed.error();
    }
    return write_session(db, supi, ims_session(*snssai), IfPresent::keep);
  }
  Statement place(db,
                  "SELECT sst, sd, 0 AS missing FROM session WHERE supi = ?1 AND dnn = ?2"
                  " UNION ALL SELECT sst, sd, 1 FROM (SELECT sst, sd FROM nssai WHERE supi = ?1"
                  " AND is_default = 1 ORDER BY rowid LIMIT 1) ORDER BY missing LIMIT 1",
                  supi, kImsDnn);
  const Result<bool> found = place.step();
  if (!found) {
    return found.error();
  }
  if (!found.value()) {
    return no_slice();
  }
  return write_session(db, supi, ims_session(read_snssai(place)), IfPresent::keep);
}

// Without the public identities. `where`: selects one row of ims_identity by ?1.
Result<ImsRecord> read_ims_row(Connection& db, const std::string& where, const std::string& key) {
  const std::string sql =
      "SELECT supi, impi, home_domain, auth_app FROM ims_identity WHERE " + where;
  Statement row(db, sql.c_str(), key);
  const Result<bool> found = row.step();
  if (!found) {
    return found.error();
  }
  if (!found.value()) {
    return no_ims();
  }
  ImsRecord record;
  record.supi.imsi = row.text(0);
  record.profile.impi.value = row.text(1);
  record.home_domain = row.text(2);
  record.auth_app = row.text(3) == "isim" ? AuthApp::isim : AuthApp::usim;
  return record;
}

Result<ImsRecord> read_ims(Connection& db, const std::string& where, const std::string& key) {
  return transact(db, Access::read, [&]() -> Result<ImsRecord> {
    Result<ImsRecord> found = read_ims_row(db, where, key);
    if (!found) {
      return found;
    }
    ImsRecord& record = found.value();
    // api.h: the default IMPU first, barred ones last.
    Statement identity(db,
                       "SELECT impu, barred FROM ims_public_identity WHERE supi = ?1"
                       " ORDER BY is_default DESC, barred, rowid",
                       record.supi);
    const Result<void> done = for_each_row(identity, [&]() -> Result<void> {
      record.profile.identities.push_back({{identity.text(0)}, identity.integer(1) != 0});
      return {};
    });
    if (!done) {
      return done.error();
    }
    return found;
  });
}

// First column of the first row.
Result<std::string> query_text(Connection& db, const char* sql) {
  Statement statement(db, sql);
  const Result<bool> row = statement.step();
  if (!row) {
    return row.error();
  }
  return row.value() ? statement.text(0) : std::string();
}

// Under the lock. The switch needs the database for itself, and SQLite does not wait for that in
// every case.
Result<void> switch_to_wal(Connection& db) {
  constexpr std::chrono::milliseconds kPause{1};
  const auto deadline = std::chrono::steady_clock::now() + db.wait();
  for (;;) {
    Statement statement(db, "PRAGMA journal_mode = WAL");
    const Result<bool> row = statement.step();
    if (row) {
      return row.value() && statement.text(0) == "wal"
                 ? Result<void>()
                 : Error{Errc::io_error,
                         "this file system does not support the write-ahead log of SQLite"};
    }
    if (!statement.busy() || std::chrono::steady_clock::now() >= deadline) {
      return row.error();
    }
    std::this_thread::sleep_for(kPause);
  }
}

// The first look at the database; switches it to WAL if it is ours. Result: its schema version
Result<int> identify(Connection& db, bool create) {
  // Taken before the first read: that one rolls back the journal of a killed process.
  const Result<store::WriteLock::Held> lock = db.lock();
  if (!lock) {
    return lock.error();
  }
  Result<int> version = store::schema_version(db);
  if (!version) {
    return version;
  }
  // Up to here gStack writes nothing: it could be the database of another or of a newer program.
  if (version.value() > store::newest_version(store::migrations())) {
    return store::migrate(db, store::migrations()).error();  // says what is wrong
  }
  if (version.value() == 0 && !create) {
    return Error{Errc::not_found, "the database is empty"};
  }
  db.checkpoint_on_close();
  if (const Result<void> done = switch_to_wal(db); !done) {
    return done.error();
  }
  return version;
}

Result<void> set_up(Connection& db, bool create, const std::string& key_check) {
  const Result<int> version = identify(db, create);
  if (!version) {
    return version.error();
  }
  // With less than FULL a power cut can take back an SQN that was used (core-network.md 5).
  for (const char* sql : {"PRAGMA synchronous = FULL", "PRAGMA foreign_keys = ON"}) {
    if (Result<void> done = db.execute(sql); !done) {
      return done;
    }
  }
  const Result<std::string> check = query_text(db, "PRAGMA quick_check(1)");
  if (!check) {
    return check.error();
  }
  if (check.value() != "ok") {
    return Error{Errc::io_error, "the database is damaged: " + check.value()};
  }
  if (version.value() == 0) {
    if (Result<void> created = store::create_schema(db, key_check); !created) {
      return created;
    }
  }
  return store::migrate(db, store::migrations());
}

}  // namespace

// K and OPc: TS 35.206 V17.0.0 2.3; TUAK: TS 35.231 V17.0.0 5.1.
Result<void> check_key_lengths(AkaKind kind, const AkaSecrets& secrets) {
  const size_t k = secrets.k.size();
  const bool tuak = kind == AkaKind::tuak;
  if (k != 16 && !(tuak && k == 32)) {
    return Error{Errc::invalid_argument, tuak ? "K of TUAK must have 16 or 32 octets"
                                              : "K of Milenage must have 16 octets"};
  }
  if (secrets.opc.size() != (tuak ? size_t{32} : size_t{16})) {
    return Error{Errc::invalid_argument,
                 tuak ? "TOPc must have 32 octets" : "OPc must have 16 octets"};
  }
  return {};
}

SessionRecord internet_session(const SNssai& snssai) {
  return make_session(snssai, "internet", 1'000'000'000, 9, {8, false, false}, true);
}
SessionRecord ims_session(const SNssai& snssai) {
  return make_session(snssai, kImsDnn, 4'000'000, 5, {1, true, false}, false);
}

Result<ImsRecord> make_ims_record(const Supi& supi, std::string_view msisdn, uint8_t mnc_digits) {
  const auto digits = [](std::string_view text, size_t min, size_t max) {
    return text.size() >= min && text.size() <= max &&
           text.find_first_not_of("0123456789") == std::string_view::npos;
  };
  if (!digits(supi.imsi, 6, 15)) {
    return Error{Errc::invalid_argument, "the IMSI must have 6 to 15 digits"};
  }
  if (!digits(msisdn, 1, 15)) {
    return Error{Errc::invalid_argument, "the MSISDN must have 1 to 15 digits, without \"+\""};
  }
  if (mnc_digits != 2 && mnc_digits != 3) {
    return Error{Errc::invalid_argument, "an MNC has 2 or 3 digits"};
  }
  const std::string mnc = (mnc_digits == 2 ? "0" : "") + supi.imsi.substr(3, mnc_digits);
  const std::string number(msisdn);
  ImsRecord record;
  record.supi = supi;
  record.home_domain = "ims.mnc" + mnc + ".mcc" + supi.imsi.substr(0, 3) + ".3gppnetwork.org";
  record.profile.impi.value = supi.imsi + "@" + record.home_domain;
  record.profile.identities = {{{"sip:+" + number + "@" + record.home_domain}, false},
                               {{"tel:+" + number}, false},
                               {{"sip:" + record.profile.impi.value}, true}};
  return record;
}

struct SubscriberDatabase::Impl {
  Connection db;
  store::ValueCipher cipher;

  Bytes seal(const SecretBuffer<32>& value, std::string_view column, const Supi& supi) const {
    return cipher.seal(value.bytes(), store::column_aad(column, supi));
  }
  std::optional<Bytes> seal(const std::optional<AkaSecrets>& secrets,
                            SecretBuffer<32> AkaSecrets::*which, std::string_view column,
                            const Supi& supi) const {
    return secrets ? std::optional(seal((*secrets).*which, column, supi)) : std::nullopt;
  }

  // Columns 0 and 1: key_id, scheme.
  static Bytes home_key_aad(const Statement& row) {
    return store::home_key_aad(static_cast<uint8_t>(row.integer(0)),
                               static_cast<uint8_t>(row.integer(1)));
  }
};

SubscriberDatabase::SubscriberDatabase(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SubscriberDatabase::~SubscriberDatabase() = default;

namespace {

// A key file of another database would make every value unreadable, and add values that the right
// one cannot read. The row meta.key_check, a fixed text, tells them apart at once; a damaged value
// of a subscriber concerns only that one.
std::string make_key_check(const store::ValueCipher& cipher) {
  constexpr std::string_view kText = "gstack";
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string digits;
  for (const uint8_t octet :
       cipher.seal(Bytes(kText.begin(), kText.end()), store::column_aad(kKeyCheck, {}))) {
    digits += kDigits[octet >> 4];
    digits += kDigits[octet & 0xF];
  }
  return digits;
}

Result<void> check_key(Connection& db, const store::ValueCipher& cipher) {
  Statement row(db, "SELECT value FROM meta WHERE key = 'key_check'");
  const Result<bool> found = row.step();
  if (!found) {
    return found.error();
  }
  if (!found.value()) {
    return Error{Errc::invalid_argument, "no key check; create the database again"};
  }
  const std::string text = row.text(0);
  Bytes sealed(text.size() / 2);
  for (size_t i = 0; i < sealed.size(); ++i) {
    std::from_chars(text.data() + 2 * i, text.data() + 2 * i + 2, sealed[i], 16);
  }
  if (!cipher.open(sealed, store::column_aad(kKeyCheck, {}))) {
    return Error{Errc::permission_denied, "the key file does not belong to this database"};
  }
  return {};
}

// SQLite would use the umask; its -wal and -shm files take over the mode of the database.
Result<void> create_file(const std::string& path) {
  // O_EXCL: closing any descriptor of an existing database would drop the locks that another
  // connection of this process has on it (POSIX locks belong to the process and the file).
  const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0 && errno == EEXIST) {
    return {};
  }
  if (fd < 0) {
    return Error{Errc::io_error, path + ": " + std::generic_category().message(errno)};
  }
  ::close(fd);
  return {};
}

}  // namespace

Result<std::unique_ptr<SubscriberDatabase>> SubscriberDatabase::open(
    const StoreFiles& files, std::chrono::milliseconds wait) {
  return open(files, wait, false);
}
Result<std::unique_ptr<SubscriberDatabase>> SubscriberDatabase::open_or_create(
    const StoreFiles& files, std::chrono::milliseconds wait) {
  return open(files, wait, true);
}

Result<std::unique_ptr<SubscriberDatabase>> SubscriberDatabase::open(const StoreFiles& files,
                                                                     std::chrono::milliseconds wait,
                                                                     bool create) {
  const std::string& path = files.database;
  const Result<Key256> key = store::read_key_file(files.key_file);
  if (!key) {
    return key.error();
  }
  if (create) {
    if (const Result<void> created = create_file(path); !created) {
      return created.error();
    }
  } else if (::access(path.c_str(), F_OK) != 0 && errno == ENOENT) {
    return Error{Errc::not_found, path + ": no such database"};
  }
  Result<Connection> db = Connection::open(path, wait);
  if (!db) {
    return db.error();
  }
  const store::ValueCipher cipher(key.value());
  Result<void> ready = set_up(db.value(), create, make_key_check(cipher));
  if (ready) {
    ready = check_key(db.value(), cipher);
  }
  if (!ready) {
    return Error{ready.error().code, path + ": " + ready.error().message};
  }
  auto impl = std::make_unique<Impl>(Impl{std::move(db).value(), cipher});
  return std::unique_ptr<SubscriberDatabase>(new SubscriberDatabase(std::move(impl)));
}

// ---- SubscriberStore ----

Result<AkaRecord> SubscriberDatabase::aka_record(const Supi& supi, AuthApp app) {
  const bool isim = app == AuthApp::isim;
  Statement row(impl_->db,
                isim ? "SELECT s.algorithm, i.isim_k_enc, i.isim_opc_enc, s.tuak_iterations,"
                       " s.res_len, s.amf_field, i.isim_sqn"
                       " FROM ims_identity i JOIN subscriber s ON s.supi = i.supi"
                       " WHERE i.supi = ?1 AND i.auth_app = 'isim'"
                     : "SELECT algorithm, k_enc, opc_enc, tuak_iterations, res_len, amf_field, sqn"
                       " FROM subscriber WHERE supi = ?1",
                supi);
  const Result<bool> found = row.step();
  if (!found) {
    return found.error();
  }
  if (!found.value()) {
    return isim ? Error{Errc::not_found, "no such subscriber with ISIM keys"} : no_subscriber();
  }
  Result<SecretBuffer<32>> k =
      impl_->cipher.open(row.blob(1), store::column_aad(isim ? kIsimK : kSubscriberK, supi));
  if (!k) {
    return k.error();
  }
  Result<SecretBuffer<32>> opc =
      impl_->cipher.open(row.blob(2), store::column_aad(isim ? kIsimOpc : kSubscriberOpc, supi));
  if (!opc) {
    return opc.error();
  }
  AkaRecord record;
  record.keys.kind = to_kind(row.text(0));
  record.keys.k = k.value();
  record.keys.opc = opc.value();
  record.keys.tuak_iterations = static_cast<uint8_t>(row.integer(3));
  record.keys.res_len = static_cast<uint8_t>(row.integer(4));
  record.amf_field = static_cast<AmfField>(row.integer(5));
  record.sqn = static_cast<Sqn>(row.integer(6));
  return record;
}

Result<void> SubscriberDatabase::write_sqn(const Supi& supi, AuthApp app, Sqn expected, Sqn next) {
  // Returns after the COMMIT and its fsync().
  const bool isim = app == AuthApp::isim;
  Statement update(impl_->db,
                   isim ? "UPDATE ims_identity SET isim_sqn = ?3"
                          " WHERE supi = ?1 AND isim_sqn = ?2 AND auth_app = 'isim'"
                        : "UPDATE subscriber SET sqn = ?3 WHERE supi = ?1 AND sqn = ?2",
                   supi, i64(expected), i64(next));
  const Result<int64_t> updated = run_alone(impl_->db, update);
  if (!updated) {
    return updated.error();
  }
  if (updated.value() == 1) {
    return {};
  }
  Statement exists(impl_->db,
                   isim ? "SELECT 1 FROM ims_identity WHERE supi = ?1 AND auth_app = 'isim'"
                        : "SELECT 1 FROM subscriber WHERE supi = ?1",
                   supi);
  const Result<bool> found = exists.step();
  if (!found) {
    return found.error();
  }
  return found.value() ? Error{Errc::invalid_state, "the SQN was changed by somebody else"}
                       : no_subscriber();
}

Result<HomeNetworkKey> SubscriberDatabase::home_key(uint8_t key_id) {
  Statement row(impl_->db, "SELECT key_id, scheme, priv_enc FROM home_key WHERE key_id = ?1",
                i64(key_id));
  const Result<bool> found = row.step();
  if (!found) {
    return found.error();
  }
  if (!found.value()) {
    return no_home_key();
  }
  const Result<SecretBuffer<32>> value = impl_->cipher.open(row.blob(2), Impl::home_key_aad(row));
  if (!value) {
    return value.error();
  }
  HomeNetworkKey key;
  if (value.value().size() != Key256::size()) {
    return Error{Errc::io_error, "a home network key does not have 32 octets"};
  }
  key.key_id = key_id;
  key.scheme = static_cast<uint8_t>(row.integer(1));
  key.private_key = Key256(value.value().bytes().first<Key256::size()>());
  return key;
}

Result<SubscriberRecord> SubscriberDatabase::subscriber(const Supi& supi) {
  Connection& db = impl_->db;
  return transact(db, Access::read, [&]() -> Result<SubscriberRecord> {
    Result<SubscriberRecord> subscriber = read_subscriber(db, supi);
    if (!subscriber) {
      return subscriber;
    }
    Statement slice(db, "SELECT sst, sd, is_default FROM nssai WHERE supi = ?1 ORDER BY rowid",
                    supi);
    Result<void> done = for_each_row(slice, [&]() -> Result<void> {
      subscriber.value().nssai.push_back({read_snssai(slice), slice.integer(2) != 0});
      return {};
    });
    if (!done) {
      return done.error();
    }
    Statement session(db, (std::string(kSelectSessions) + " ORDER BY rowid").c_str(), supi);
    done = for_each_row(session, [&]() -> Result<void> {
      subscriber.value().sessions.push_back(read_session(session));
      return {};
    });
    if (!done) {
      return done.error();
    }
    return subscriber;
  });
}

Result<ImsRecord> SubscriberDatabase::ims_record(const Supi& supi) {
  return read_ims(impl_->db, "supi = ?1", supi.imsi);
}
Result<ImsRecord> SubscriberDatabase::ims_record(const Impi& impi) {
  return read_ims(impl_->db, "impi = ?1", impi.value);
}
Result<ImsRecord> SubscriberDatabase::ims_record(const Impu& impu) {
  return read_ims(impl_->db, "supi = (SELECT supi FROM ims_public_identity WHERE impu = ?1)",
                  impu.uri);
}

Result<void> SubscriberDatabase::checkpoint() {
  // The result row says whether a reader kept part of the log alive. That is no error: the log is
  // on disk, and the next open() reads it.
  Statement statement(impl_->db, "PRAGMA wal_checkpoint(TRUNCATE)");
  const Result<int64_t> done = run_alone(impl_->db, statement);
  return done ? Result<void>() : done.error();
}

// ---- Administration ----

Result<std::vector<Supi>> SubscriberDatabase::subscribers() {
  std::vector<Supi> all;
  Statement row(impl_->db, "SELECT supi FROM subscriber ORDER BY supi");
  const Result<void> done = for_each_row(row, [&]() -> Result<void> {
    all.push_back({row.text(0)});
    return {};
  });
  if (!done) {
    return done.error();
  }
  return all;
}

Result<void> SubscriberDatabase::add(const SubscriberRecord& subscriber,
                                     const AkaSecrets& secrets) {
  if (Result<void> checked = check_key_lengths(subscriber.algorithm, secrets); !checked) {
    return checked;
  }
  if (Result<void> checked = check_limits(subscriber); !checked) {
    return checked;
  }
  const Supi& supi = subscriber.supi;
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Statement insert(db,
                     "INSERT INTO subscriber(supi, algorithm, k_enc, opc_enc, tuak_iterations,"
                     " res_len, amf_field, sqn, ue_ambr_dl, ue_ambr_ul, blocked)"
                     " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)",
                     supi, name(subscriber.algorithm), impl_->seal(secrets.k, kSubscriberK, supi),
                     impl_->seal(secrets.opc, kSubscriberOpc, supi),
                     i64(subscriber.tuak_iterations), i64(subscriber.res_len),
                     i64(subscriber.amf_field), i64(subscriber.sqn), i64(subscriber.ue_ambr.dl),
                     i64(subscriber.ue_ambr.ul), i64(subscriber.blocked));
    if (const Result<int64_t> inserted = insert.run(); !inserted) {
      return inserted.error();
    }
    for (const SubscribedNssai& slice : subscriber.nssai) {
      if (Result<void> done = insert_slice(db, supi, slice); !done) {
        return done;
      }
    }
    if (Result<void> done = check_slices(db, supi); !done) {
      return done;
    }
    for (const SessionRecord& session : subscriber.sessions) {
      if (Result<void> done = write_session(db, supi, session, IfPresent::fail); !done) {
        return done;
      }
    }
    return {};
  });
}

Result<void> SubscriberDatabase::change(const Supi& supi,
                                        const std::function<void(SubscriberRecord&)>& edit,
                                        const std::optional<AkaSecrets>& secrets) {
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Result<SubscriberRecord> current = read_subscriber(db, supi);
    if (!current) {
      return current.error();
    }
    SubscriberRecord& subscriber = current.value();
    const AkaKind old_algorithm = subscriber.algorithm;
    edit(subscriber);
    if (Result<void> checked = check_limits(subscriber); !checked) {
      return checked;
    }
    if (secrets) {
      if (Result<void> checked = check_key_lengths(subscriber.algorithm, *secrets); !checked) {
        return checked;
      }
    }
    if (subscriber.algorithm != old_algorithm) {
      if (!secrets) {
        return Error{Errc::invalid_argument, "another algorithm needs new keys"};
      }
      const Result<ImsRecord> ims = read_ims_row(db, "supi = ?1", supi.imsi);
      if (ims && ims.value().auth_app == AuthApp::isim) {
        return Error{Errc::invalid_state,
                     "the ISIM keys are for the old algorithm; delete the IMS record first"};
      }
      if (!ims && ims.error().code != Errc::not_found) {
        return ims.error();
      }
    }
    Statement update(db,
                     "UPDATE subscriber SET algorithm = ?2, tuak_iterations = ?3, res_len = ?4,"
                     " amf_field = ?5, sqn = ?6, ue_ambr_dl = ?7, ue_ambr_ul = ?8, blocked = ?9,"
                     " k_enc = coalesce(?10, k_enc), opc_enc = coalesce(?11, opc_enc)"
                     " WHERE supi = ?1",
                     supi, name(subscriber.algorithm), i64(subscriber.tuak_iterations),
                     i64(subscriber.res_len), i64(subscriber.amf_field), i64(subscriber.sqn),
                     i64(subscriber.ue_ambr.dl), i64(subscriber.ue_ambr.ul),
                     i64(subscriber.blocked),
                     impl_->seal(secrets, &AkaSecrets::k, kSubscriberK, supi),
                     impl_->seal(secrets, &AkaSecrets::opc, kSubscriberOpc, supi));
    const Result<int64_t> updated = update.run();
    return updated ? Result<void>() : updated.error();
  });
}

Result<void> SubscriberDatabase::remove(const Supi& supi) {
  Statement remove(impl_->db, "DELETE FROM subscriber WHERE supi = ?1", supi);
  return expect_change(run_alone(impl_->db, remove), no_subscriber());
}

Result<void> SubscriberDatabase::add_slice(const Supi& supi, const SubscribedNssai& slice) {
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Result<void> added = insert_slice(db, supi, slice);
    return added ? check_slices(db, supi) : added;
  });
}

Result<void> SubscriberDatabase::change_slice(const Supi& supi, const SubscribedNssai& slice) {
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Statement update(db,
                     "UPDATE nssai SET is_default = ?4 WHERE supi = ?1 AND sst = ?2 AND sd = ?3",
                     supi, i64(slice.snssai.sst), i64(slice.snssai.sd), i64(slice.is_default));
    Result<void> changed = expect_change(update.run(), no_slice());
    return changed ? check_slices(db, supi) : changed;
  });
}

Result<void> SubscriberDatabase::remove_slice(const Supi& supi, const SNssai& snssai) {
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Statement remove(db, "DELETE FROM nssai WHERE supi = ?1 AND sst = ?2 AND sd = ?3", supi,
                     i64(snssai.sst), i64(snssai.sd));
    Result<void> removed = expect_change(remove.run(), no_slice());
    return removed ? check_slices(db, supi) : removed;
  });
}

Result<void> SubscriberDatabase::add_session(const Supi& supi, const SessionRecord& session) {
  Connection& db = impl_->db;
  return transact(db, Access::write,
                  [&] { return write_session(db, supi, session, IfPresent::fail); });
}

Result<void> SubscriberDatabase::change_session(const Supi& supi, const SNssai& snssai,
                                                std::string_view dnn,
                                                const std::function<void(SessionRecord&)>& edit) {
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Statement row(db,
                  (std::string(kSelectSessions) + " AND sst = ?2 AND sd = ?3 AND dnn = ?4").c_str(),
                  supi, i64(snssai.sst), i64(snssai.sd), dnn);
    const Result<bool> found = row.step();
    if (!found) {
      return found.error();
    }
    if (!found.value()) {
      return no_session();
    }
    SessionRecord session = read_session(row);
    const std::string stored_dnn = session.data.dnn;
    edit(session);
    session.snssai = snssai;
    session.data.dnn = stored_dnn;
    return write_session(db, supi, session, IfPresent::replace);
  });
}

Result<void> SubscriberDatabase::remove_session(const Supi& supi, const SNssai& snssai,
                                                std::string_view dnn) {
  Statement remove(impl_->db,
                   "DELETE FROM session WHERE supi = ?1 AND sst = ?2 AND sd = ?3 AND dnn = ?4",
                   supi, i64(snssai.sst), i64(snssai.sd), dnn);
  return expect_change(run_alone(impl_->db, remove), no_session());
}

Result<void> SubscriberDatabase::set_ims(const ImsRecord& record,
                                         const std::optional<AkaSecrets>& isim,
                                         const std::optional<SNssai>& snssai) {
  const bool has_isim = record.auth_app == AuthApp::isim;
  if (has_isim != isim.has_value()) {
    return Error{Errc::invalid_argument, "ISIM keys go with an ISIM record only"};
  }
  Connection& db = impl_->db;
  const Supi& supi = record.supi;
  return transact(db, Access::write, [&]() -> Result<void> {
    const Result<SubscriberRecord> subscriber = read_subscriber(db, supi);
    if (!subscriber) {
      return subscriber.error();
    }
    if (isim) {
      if (Result<void> checked = check_key_lengths(subscriber.value().algorithm, *isim); !checked) {
        return checked;
      }
    }
    // isim_sqn is left out: the counter must not go back because the MSISDN changes.
    Statement identity(db,
                       "INSERT INTO ims_identity(supi, impi, home_domain, auth_app, isim_k_enc,"
                       " isim_opc_enc) VALUES(?1, ?2, ?3, ?4, ?5, ?6)"
                       " ON CONFLICT(supi) DO UPDATE SET impi = ?2, home_domain = ?3,"
                       " auth_app = ?4, isim_k_enc = ?5, isim_opc_enc = ?6",
                       supi, record.profile.impi.value, record.home_domain,
                       has_isim ? "isim" : "usim", impl_->seal(isim, &AkaSecrets::k, kIsimK, supi),
                       impl_->seal(isim, &AkaSecrets::opc, kIsimOpc, supi));
    if (const Result<int64_t> written = identity.run(); !written) {
      return written.error();
    }
    Statement clear(db, "DELETE FROM ims_public_identity WHERE supi = ?1", supi);
    if (const Result<int64_t> cleared = clear.run(); !cleared) {
      return cleared.error();
    }
    bool is_default = true;  // the first one, api.h
    for (const ImsPublicIdentity& impu : record.profile.identities) {
      Statement insert(db,
                       "INSERT INTO ims_public_identity(impu, supi, is_default, barred)"
                       " VALUES(?1, ?2, ?3, ?4)",
                       impu.impu.uri, supi, i64(is_default), i64(impu.barred));
      if (const Result<int64_t> inserted = insert.run(); !inserted) {
        return inserted.error();
      }
      is_default = false;
    }
    if (is_default) {
      return Error{Errc::invalid_argument, "an IMS record needs a public identity"};
    }
    return place_ims_session(db, supi, snssai);
  });
}

Result<void> SubscriberDatabase::remove_ims(const Supi& supi) {
  Connection& db = impl_->db;
  return transact(db, Access::write, [&]() -> Result<void> {
    Statement identity(db, "DELETE FROM ims_identity WHERE supi = ?1", supi);
    if (Result<void> removed = expect_change(identity.run(), no_ims()); !removed) {
      return removed;
    }
    Statement sessions(db, "DELETE FROM session WHERE supi = ?1 AND dnn = ?2", supi, kImsDnn);
    const Result<int64_t> removed = sessions.run();
    return removed ? Result<void>() : removed.error();
  });
}

Result<std::vector<HomeKeyInfo>> SubscriberDatabase::home_keys() {
  std::vector<HomeKeyInfo> keys;
  Statement row(impl_->db, "SELECT key_id, scheme, pub FROM home_key ORDER BY key_id");
  const Result<void> done = for_each_row(row, [&]() -> Result<void> {
    const BytesView pub = row.blob(2);
    keys.push_back({static_cast<uint8_t>(row.integer(0)), static_cast<uint8_t>(row.integer(1)),
                    Bytes(pub.begin(), pub.end())});
    return {};
  });
  if (!done) {
    return done.error();
  }
  return keys;
}

Result<HomeKeyInfo> SubscriberDatabase::generate_home_key(uint8_t key_id, uint8_t scheme) {
  const Result<Key256> key = store::generate_home_key(scheme);
  if (!key) {
    return key.error();
  }
  return add_home_key({key_id, scheme, key.value()});
}

Result<HomeKeyInfo> SubscriberDatabase::add_home_key(const HomeNetworkKey& key) {
  Result<Bytes> pub = store::home_public_key(key.scheme, key.private_key);
  if (!pub) {
    return pub.error();
  }
  Statement insert(
      impl_->db, "INSERT INTO home_key(key_id, scheme, priv_enc, pub) VALUES(?1, ?2, ?3, ?4)",
      i64(key.key_id), i64(key.scheme),
      impl_->cipher.seal(key.private_key.bytes(), store::home_key_aad(key.key_id, key.scheme)),
      pub.value());
  if (const Result<int64_t> inserted = run_alone(impl_->db, insert); !inserted) {
    return inserted.error();
  }
  return HomeKeyInfo{key.key_id, key.scheme, std::move(pub).value()};
}

Result<void> SubscriberDatabase::remove_home_key(uint8_t key_id) {
  Statement remove(impl_->db, "DELETE FROM home_key WHERE key_id = ?1", i64(key_id));
  return expect_change(run_alone(impl_->db, remove), no_home_key());
}

}  // namespace gstack::core
