// gstack-subscriber: the subscribers, home network keys and IMS records of the core
// (core-network.md 5). Works while gstack-core runs. Exit status: 0 done, 1 failed, 2 wrong usage.

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/udm/store/key_file.h"
#include "core/udm/store/store.h"
#include "tools/subscriber/arguments.h"
#include "tools/subscriber/secret_input.h"

namespace gstack::tools {
namespace {

using core::AkaKind;
using core::AkaSecrets;
using core::AuthApp;
using core::HomeKeyInfo;
using core::SessionRecord;
using core::SubscriberDatabase;
using core::SubscriberRecord;
using core::Supi;
using core::UpSecurityPolicy;

constexpr const char* kUsage = R"(usage: gstack-subscriber --db FILE --key-file FILE COMMAND
       gstack-subscriber --key-file FILE keyfile create

  keyfile create                            makes the key that encrypts the keys in the database.
                                            Run it as the user of gstack-core. If the file is lost,
                                            nothing brings the keys back
  add --supi IMSI [subscriber options]      K and OPc (TUAK: TOPc) from stdin; adds slice 1 and
                                            its session "internet" too, and makes the database if
                                            there is none
  set --supi IMSI [subscriber options] [--keys]            --keys: new K and OPc from stdin
  add|set --supi IMSI --slice SLICE [--default yes|no]
  add|set --supi IMSI --slice SLICE --dnn DNN [session options]
  del --supi IMSI [--slice SLICE [--dnn DNN]]
  list [--supi IMSI]
  ims set --supi IMSI --msisdn NUMBER --mnc-digits 2|3 [--slice SLICE] [--isim]
                                            --mnc-digits: length of the MNC in the IMSI
                                            --slice: moves the session "ims" there; without it an
                                            old one stays, a new one gets the default slice
                                            --isim: K and OPc of the ISIM from stdin
  ims list [--supi IMSI]
  ims del --supi IMSI
  hnkey add --id 1-255 --profile a|b        makes a key pair and prints the public key
  hnkey import --id 1-255 --profile a|b     private key from stdin
  hnkey list
  hnkey del --id 1-255

SLICE: SST or SST-SD, for example 1 or 1-0000AB. A subscriber has 1 to 16, at least one a default
Keys on stdin: hexadecimal, one per line
subscriber options: --algorithm milenage|tuak  --tuak-iterations 1-255  --res-len 4|8|16
  --amf-field 8000-FFFF  --sqn N  --ue-ambr-dl BIT/S  --ue-ambr-ul BIT/S  --blocked yes|no
session options: --ambr-dl BIT/S  --ambr-ul BIT/S  --5qi 5-10|69|70|79|80  --arp 1-15  --arp-can-preempt yes|no
  --arp-preemptable yes|no  --up-integrity required|preferred|not_needed|config
  --up-ciphering required|preferred|not_needed|config  --ipv4 ADDRESS|none  --default yes|no
)";

constexpr uint64_t kMinRate = 1000, kMaxRate = 4'000'000'000'000;  // bit/s, schema.sql
constexpr uint64_t kMaxSqn = (uint64_t{1} << 48) - 1;

// A wrong command line has its own exit status.
struct Failure {
  Error error;
  bool usage = false;
};
using Outcome = std::optional<Failure>;  // empty: done

Outcome failed(Error error) { return Failure{std::move(error)}; }
Outcome wrong_usage(std::string message) {
  return Failure{{Errc::invalid_argument, std::move(message)}, true};
}
Outcome outcome(const Result<void>& result) { return result ? Outcome() : failed(result.error()); }

const char* text(bool value) { return value ? "yes" : "no"; }
const char* text(const std::optional<UpSecurityPolicy>& policy) {
  if (!policy) {
    return "config";
  }
  switch (*policy) {
    case UpSecurityPolicy::required:
      return "required";
    case UpSecurityPolicy::preferred:
      return "preferred";
    case UpSecurityPolicy::not_needed:
      return "not_needed";
  }
  return "?";
}

void read_subscriber_options(Arguments& arguments, SubscriberRecord& subscriber) {
  arguments.choice<AkaKind>("--algorithm",
                            {{"milenage", AkaKind::milenage}, {"tuak", AkaKind::tuak}},
                            subscriber.algorithm);
  arguments.number("--tuak-iterations", 1, 255, subscriber.tuak_iterations);
  arguments.choice<uint8_t>("--res-len", {{"4", 4}, {"8", 8}, {"16", 16}}, subscriber.res_len);
  arguments.amf_field("--amf-field", subscriber.amf_field);
  arguments.number("--sqn", 0, kMaxSqn, subscriber.sqn);
  arguments.number("--ue-ambr-dl", kMinRate, kMaxRate, subscriber.ue_ambr.dl);
  arguments.number("--ue-ambr-ul", kMinRate, kMaxRate, subscriber.ue_ambr.ul);
  arguments.yes_no("--blocked", subscriber.blocked);
}

// The rules of the database between options, in the words of the command line.
Outcome check_algorithm(const SubscriberRecord& subscriber) {
  if (subscriber.algorithm == AkaKind::tuak) {
    return {};
  }
  if (subscriber.res_len != 8) {
    return wrong_usage("--res-len: must be 8 with --algorithm milenage");
  }
  if (subscriber.tuak_iterations != 1) {
    return wrong_usage("--tuak-iterations: must be 1 with --algorithm milenage");
  }
  return {};
}

void read_session_options(Arguments& arguments, SessionRecord& session) {
  core::SmSubscription& data = session.data;
  const std::initializer_list<std::pair<std::string_view, std::optional<UpSecurityPolicy>>>
      policies{{"required", UpSecurityPolicy::required},
               {"preferred", UpSecurityPolicy::preferred},
               {"not_needed", UpSecurityPolicy::not_needed},
               {"config", std::nullopt}};
  arguments.number("--ambr-dl", kMinRate, kMaxRate, data.session_ambr.dl);
  arguments.number("--ambr-ul", kMinRate, kMaxRate, data.session_ambr.ul);
  // Non-GBR, TS 23.501 V17.15.0 Table 5.7.4-1: only these fit the default flow.
  arguments.choice<uint8_t>("--5qi",
                            {{"5", 5},
                             {"6", 6},
                             {"7", 7},
                             {"8", 8},
                             {"9", 9},
                             {"10", 10},
                             {"69", 69},
                             {"70", 70},
                             {"79", 79},
                             {"80", 80}},
                            data.five_qi);
  arguments.number("--arp", 1, 15, data.arp.priority);
  arguments.yes_no("--arp-can-preempt", data.arp.can_preempt);
  arguments.yes_no("--arp-preemptable", data.arp.preemptable);
  arguments.choice("--up-integrity", policies, data.integrity);
  arguments.choice("--up-ciphering", policies, data.ciphering);
  arguments.address("--ipv4", data.static_ipv4);
  arguments.yes_no("--default", session.is_default);
}

// owner: what the keys belong to, for the prompts
Result<AkaSecrets> read_secrets(AkaKind algorithm, const std::string& owner = "") {
  const std::string k_name = "K" + owner;
  const std::string opc_name = (algorithm == AkaKind::tuak ? "TOPc" : "OPc") + owner;
  SecretInput input;
  const Result<core::SecretBuffer<32>> k = input.read_key(k_name);
  if (!k) {
    return k.error();
  }
  const Result<core::SecretBuffer<32>> opc = input.read_key(opc_name);
  if (!opc) {
    return opc.error();
  }
  if (const Result<void> end = input.finish(); !end) {
    return end.error();
  }
  AkaSecrets secrets{k.value(), opc.value()};
  if (const Result<void> fits = core::check_key_lengths(algorithm, secrets); !fits) {
    return fits.error();
  }
  return secrets;
}

class Tool {
 public:
  explicit Tool(Arguments arguments) : arguments_(std::move(arguments)) {}
  Outcome run();

 private:
  // The core does not wait that long, but a person rather waits than types again.
  static constexpr std::chrono::milliseconds kWait{10'000};

  // What --slice and --dnn select.
  enum class Target : uint8_t { subscriber, slice, session };

  Outcome add();
  Outcome set();
  Outcome del();
  Outcome list();
  Outcome ims_set();
  Outcome ims_list();
  Outcome ims_del();
  Outcome hnkey_add();
  Outcome hnkey_import();
  Outcome hnkey_list();
  Outcome hnkey_del();
  Outcome keyfile_create();

  void read_supi() {
    arguments_.require("--supi");
    arguments_.digits("--supi", 6, 15, supi_.imsi);
  }
  Target read_target();
  void read_home_key() {
    arguments_.require("--id");
    arguments_.number("--id", 1, 255, home_key_.key_id);
    arguments_.require("--profile");
    arguments_.choice<uint8_t>("--profile", {{"a", 1}, {"b", 2}}, home_key_.scheme);
  }
  enum class Files : uint8_t { database_and_key, key_only };

  // The last step of reading it.
  Outcome check_command_line(Files files = Files::database_and_key);
  // Checks the command line first. A command that creates the database reads the keys before that:
  // a mistake must not leave an empty one.
  Outcome open(bool create = false);
  Outcome print_home_key(const Result<HomeKeyInfo>& key);

  Arguments arguments_;
  core::StoreFiles files_;
  Supi supi_;
  core::SNssai snssai_;
  std::string dnn_;
  core::HomeNetworkKey home_key_;
  std::unique_ptr<SubscriberDatabase> database_;
};

Outcome Tool::check_command_line(Files files) {
  if (files == Files::database_and_key) {
    arguments_.require("--db");
    arguments_.text("--db", files_.database);
  }
  arguments_.require("--key-file");
  arguments_.text("--key-file", files_.key_file);
  const Result<void> checked = arguments_.finish();
  return checked ? Outcome() : wrong_usage(checked.error().message);
}

Outcome Tool::open(bool create) {
  if (Outcome wrong = check_command_line()) {
    return wrong;
  }
  auto opened = create ? SubscriberDatabase::open_or_create(files_, kWait)
                       : SubscriberDatabase::open(files_, kWait);
  if (!opened) {
    return failed(opened.error());
  }
  database_ = std::move(opened).value();
  return {};
}

Tool::Target Tool::read_target() {
  read_supi();
  const bool dnn = arguments_.dnn("--dnn", dnn_);
  if (dnn) {
    arguments_.require("--slice");
  }
  const bool slice = arguments_.slice("--slice", snssai_);
  return dnn ? Target::session : slice ? Target::slice : Target::subscriber;
}

Outcome Tool::add() {
  switch (read_target()) {
    case Target::subscriber: {
      SubscriberRecord subscriber;
      subscriber.supi = supi_;
      read_subscriber_options(arguments_, subscriber);
      if (Outcome wrong = check_command_line()) {
        return wrong;
      }
      if (Outcome wrong = check_algorithm(subscriber)) {
        return wrong;
      }
      const Result<AkaSecrets> secrets = read_secrets(subscriber.algorithm);
      if (!secrets) {
        return failed(secrets.error());
      }
      if (Outcome opened = open(true)) {
        return opened;
      }
      return outcome(database_->add(subscriber, secrets.value()));
    }
    case Target::slice: {
      core::SubscribedNssai slice{snssai_, false};
      arguments_.yes_no("--default", slice.is_default);
      if (Outcome opened = open()) {
        return opened;
      }
      return outcome(database_->add_slice(supi_, slice));
    }
    case Target::session: {
      SessionRecord session = core::internet_session(snssai_);
      session.data.dnn = dnn_;
      session.is_default = false;
      read_session_options(arguments_, session);
      if (Outcome opened = open()) {
        return opened;
      }
      return outcome(database_->add_session(supi_, session));
    }
  }
  return {};
}

Outcome Tool::set() {
  const Target target = read_target();
  const size_t before = arguments_.options_read();
  switch (target) {
    case Target::subscriber: {
      // The options are read twice: here to check them, below into the record of the database.
      SubscriberRecord checked;
      read_subscriber_options(arguments_, checked);
      const bool keys = arguments_.flag("--keys");
      const bool changes = arguments_.options_read() != before;
      if (!changes) {
        return wrong_usage("nothing to change");
      }
      if (Outcome opened = open()) {
        return opened;
      }
      const Result<SubscriberRecord> current = database_->subscriber(supi_);
      if (!current) {
        return failed(current.error());
      }
      SubscriberRecord next = current.value();
      read_subscriber_options(arguments_, next);
      if (Outcome wrong = check_algorithm(next)) {
        return wrong;
      }
      if (next.algorithm != current.value().algorithm && !keys) {
        return wrong_usage("--algorithm: another algorithm needs new keys, with --keys");
      }
      std::optional<AkaSecrets> secrets;
      if (keys) {
        const Result<AkaSecrets> read = read_secrets(next.algorithm);
        if (!read) {
          return failed(read.error());
        }
        secrets = read.value();
      }
      const auto edit = [&](SubscriberRecord& subscriber) {
        read_subscriber_options(arguments_, subscriber);
      };
      return outcome(database_->change(supi_, edit, secrets));
    }
    case Target::slice: {
      core::SubscribedNssai slice{snssai_, false};
      arguments_.require("--default");
      arguments_.yes_no("--default", slice.is_default);
      if (Outcome opened = open()) {
        return opened;
      }
      return outcome(database_->change_slice(supi_, slice));
    }
    case Target::session: {
      SessionRecord checked;
      read_session_options(arguments_, checked);
      const bool changes = arguments_.options_read() != before;
      if (!changes) {
        return wrong_usage("nothing to change");
      }
      if (Outcome opened = open()) {
        return opened;
      }
      const auto edit = [&](SessionRecord& session) { read_session_options(arguments_, session); };
      return outcome(database_->change_session(supi_, snssai_, dnn_, edit));
    }
  }
  return {};
}

Outcome Tool::del() {
  const Target target = read_target();
  if (Outcome opened = open()) {
    return opened;
  }
  switch (target) {
    case Target::subscriber:
      return outcome(database_->remove(supi_));
    case Target::slice:
      return outcome(database_->remove_slice(supi_, snssai_));
    case Target::session:
      return outcome(database_->remove_session(supi_, snssai_, dnn_));
  }
  return {};
}

void print(const SubscriberRecord& s) {
  std::printf("supi=%s algorithm=%s tuak_iterations=%u res_len=%u amf_field=%04X sqn=%" PRIu64
              " ue_ambr_dl=%" PRIu64 " ue_ambr_ul=%" PRIu64 " blocked=%s ims=%s\n",
              s.supi.imsi.c_str(), s.algorithm == AkaKind::tuak ? "tuak" : "milenage",
              unsigned{s.tuak_iterations}, unsigned{s.res_len}, unsigned{s.amf_field}, s.sqn,
              s.ue_ambr.dl, s.ue_ambr.ul, text(s.blocked), text(s.has_ims));
  for (const core::SubscribedNssai& slice : s.nssai) {
    std::printf("  slice=%s default=%s\n", format_slice(slice.snssai).c_str(),
                text(slice.is_default));
  }
  for (const SessionRecord& session : s.sessions) {
    const core::SmSubscription& data = session.data;
    std::printf("  session slice=%s dnn=%s type=ipv4 ambr_dl=%" PRIu64 " ambr_ul=%" PRIu64
                " 5qi=%u arp=%u arp_can_preempt=%s arp_preemptable=%s up_integrity=%s"
                " up_ciphering=%s ipv4=%s default=%s\n",
                format_slice(session.snssai).c_str(), data.dnn.c_str(), data.session_ambr.dl,
                data.session_ambr.ul, unsigned{data.five_qi}, unsigned{data.arp.priority},
                text(data.arp.can_preempt), text(data.arp.preemptable), text(data.integrity),
                text(data.ciphering),
                data.static_ipv4 ? format_address(*data.static_ipv4).c_str() : "none",
                text(session.is_default));
  }
}

void print(const core::ImsRecord& ims) {
  std::printf("supi=%s impi=%s home_domain=%s auth_app=%s\n", ims.supi.imsi.c_str(),
              ims.profile.impi.value.c_str(), ims.home_domain.c_str(),
              ims.auth_app == AuthApp::isim ? "isim" : "usim");
  bool is_default = true;
  for (const core::ImsPublicIdentity& identity : ims.profile.identities) {
    std::printf("  impu=%s default=%s barred=%s\n", identity.impu.uri.c_str(), text(is_default),
                text(identity.barred));
    is_default = false;
  }
}

Outcome Tool::list() {
  const bool one = arguments_.flag("--supi");
  if (one) {
    read_supi();
  }
  if (Outcome opened = open()) {
    return opened;
  }
  const Result<std::vector<Supi>> all =
      one ? Result<std::vector<Supi>>(std::vector{supi_}) : database_->subscribers();
  if (!all) {
    return failed(all.error());
  }
  for (const Supi& supi : all.value()) {
    const Result<SubscriberRecord> subscriber = database_->subscriber(supi);
    if (subscriber) {
      print(subscriber.value());
    } else if (one || subscriber.error().code != Errc::not_found) {  // deleted in the meantime
      return failed(subscriber.error());
    }
  }
  return {};
}

Outcome Tool::ims_set() {
  std::string msisdn;
  uint8_t mnc_digits = 0;
  read_supi();
  arguments_.require("--msisdn");
  arguments_.digits("--msisdn", 1, 15, msisdn);
  // The IMSI does not tell, and a guess would give the phone another home domain than the core.
  arguments_.require("--mnc-digits");
  arguments_.number("--mnc-digits", 2, 3, mnc_digits);
  std::optional<core::SNssai> slice;
  if (arguments_.slice("--slice", snssai_)) {
    slice = snssai_;
  }
  const bool isim = arguments_.flag("--isim");
  if (Outcome opened = open()) {
    return opened;
  }
  Result<core::ImsRecord> record = core::make_ims_record(supi_, msisdn, mnc_digits);
  if (!record) {
    return failed(record.error());
  }
  std::optional<AkaSecrets> secrets;
  if (isim) {
    // The ISIM has the algorithm of the subscriber.
    const Result<SubscriberRecord> subscriber = database_->subscriber(supi_);
    if (!subscriber) {
      return failed(subscriber.error());
    }
    const Result<AkaSecrets> read = read_secrets(subscriber.value().algorithm, " of the ISIM");
    if (!read) {
      return failed(read.error());
    }
    secrets = read.value();
    record.value().auth_app = AuthApp::isim;
  }
  if (const Result<void> done = database_->set_ims(record.value(), secrets, slice); !done) {
    return failed(done.error());
  }
  print(record.value());
  return {};
}

Outcome Tool::ims_list() {
  const bool one = arguments_.flag("--supi");
  if (one) {
    read_supi();
  }
  if (Outcome opened = open()) {
    return opened;
  }
  const Result<std::vector<Supi>> all =
      one ? Result<std::vector<Supi>>(std::vector{supi_}) : database_->subscribers();
  if (!all) {
    return failed(all.error());
  }
  for (const Supi& supi : all.value()) {
    const Result<core::ImsRecord> record = database_->ims_record(supi);
    if (record) {
      print(record.value());
    } else if (one || record.error().code != Errc::not_found) {
      return failed(record.error());
    }
  }
  return {};
}

Outcome Tool::ims_del() {
  read_supi();
  if (Outcome opened = open()) {
    return opened;
  }
  return outcome(database_->remove_ims(supi_));
}

Outcome Tool::print_home_key(const Result<HomeKeyInfo>& key) {
  if (!key) {
    return failed(key.error());
  }
  std::printf("key_id=%u profile=%s public_key=", unsigned{key.value().key_id},
              key.value().scheme == 1 ? "a" : "b");
  for (const uint8_t octet : key.value().public_key) {
    std::printf("%02x", unsigned{octet});
  }
  std::printf("\n");
  return {};
}

Outcome Tool::hnkey_add() {
  read_home_key();
  if (Outcome opened = open(true)) {
    return opened;
  }
  return print_home_key(database_->generate_home_key(home_key_.key_id, home_key_.scheme));
}

Outcome Tool::hnkey_import() {
  read_home_key();
  if (Outcome wrong = check_command_line()) {
    return wrong;
  }
  SecretInput input;
  const Result<core::SecretBuffer<32>> key = input.read_key("private key");
  if (!key) {
    return failed(key.error());
  }
  if (const Result<void> end = input.finish(); !end) {
    return failed(end.error());
  }
  if (key.value().size() != core::Key256::size()) {
    return failed({Errc::invalid_argument, "private key: must have 32 octets"});
  }
  home_key_.private_key = core::Key256(key.value().bytes().first<core::Key256::size()>());
  if (Outcome opened = open(true)) {
    return opened;
  }
  return print_home_key(database_->add_home_key(home_key_));
}

Outcome Tool::hnkey_list() {
  if (Outcome opened = open()) {
    return opened;
  }
  const Result<std::vector<HomeKeyInfo>> keys = database_->home_keys();
  if (!keys) {
    return failed(keys.error());
  }
  for (const HomeKeyInfo& key : keys.value()) {
    print_home_key(key);
  }
  return {};
}

Outcome Tool::hnkey_del() {
  arguments_.require("--id");
  arguments_.number("--id", 1, 255, home_key_.key_id);
  if (Outcome opened = open()) {
    return opened;
  }
  return outcome(database_->remove_home_key(home_key_.key_id));
}

Outcome Tool::keyfile_create() {
  if (Outcome wrong = check_command_line(Files::key_only)) {
    return wrong;
  }
  return outcome(core::store::create_key_file(files_.key_file));
}

Outcome Tool::run() {
  using Command = Outcome (Tool::*)();
  static constexpr std::pair<std::string_view, Command> kCommands[] = {
      {"add", &Tool::add},
      {"set", &Tool::set},
      {"del", &Tool::del},
      {"list", &Tool::list},
      {"ims set", &Tool::ims_set},
      {"ims list", &Tool::ims_list},
      {"ims del", &Tool::ims_del},
      {"hnkey add", &Tool::hnkey_add},
      {"hnkey import", &Tool::hnkey_import},
      {"hnkey list", &Tool::hnkey_list},
      {"hnkey del", &Tool::hnkey_del},
      {"keyfile create", &Tool::keyfile_create},
  };
  for (const auto& [name, command] : kCommands) {
    if (arguments_.command() == name) {
      return (this->*command)();
    }
  }
  return wrong_usage("unknown command; see --help");
}

int run(int argc, const char* const* argv) {
  Result<Arguments> arguments = Arguments::parse(argc, argv);
  if (arguments && arguments.value().flag("--help")) {
    std::fputs(kUsage, stdout);
    return 0;
  }
  const Outcome failure = arguments ? Tool(std::move(arguments).value()).run()
                                    : Outcome(Failure{arguments.error(), true});
  if (failure) {
    std::fprintf(stderr, "gstack-subscriber: %s\n", failure->error.message.c_str());
    return failure->usage ? 2 : 1;
  }
  if (std::fflush(stdout) != 0) {
    std::fprintf(stderr, "gstack-subscriber: cannot write the output\n");
    return 1;
  }
  return 0;
}

}  // namespace
}  // namespace gstack::tools

int main(int argc, char** argv) { return gstack::tools::run(argc, argv); }
