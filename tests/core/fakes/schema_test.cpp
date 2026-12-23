#include <gtest/gtest.h>
#include <sqlite3.h>

#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Every constraint of schema.sql refuses at least one row. The expected limits are those of
// core-network.md 5; the list of constraints that need a case is read from SQLite itself.
namespace gstack::core {
namespace {

using Row = std::map<std::string, std::string>;  // column -> SQL literal; no entry: the default

struct CloseDb {
  void operator()(sqlite3* db) const { sqlite3_close(db); }
};
struct Outcome {
  int code = SQLITE_OK;  // extended result code
  std::string message;
};

class Database {
 public:
  Database() {
    sqlite3* raw = nullptr;
    EXPECT_EQ(sqlite3_open(":memory:", &raw), SQLITE_OK);
    db_.reset(raw);
    sqlite3_extended_result_codes(raw, 1);
    must("PRAGMA foreign_keys = ON");
    must(schema());
  }

  static const std::string& schema() {
    static const std::string text = [] {
      std::ifstream file(GSTACK_SCHEMA_FILE);
      EXPECT_TRUE(file.good());
      std::ostringstream out;
      out << file.rdbuf();
      return out.str();
    }();
    return text;
  }

  Outcome run(const std::string& sql) {
    const int code = sqlite3_exec(db_.get(), sql.c_str(), nullptr, nullptr, nullptr);
    return {code, code == SQLITE_OK ? "" : sqlite3_errmsg(db_.get())};
  }
  void must(const std::string& sql) {
    const Outcome outcome = run(sql);
    ASSERT_EQ(outcome.code, SQLITE_OK) << outcome.message << "\n" << sql;
  }

  std::vector<Row> query(const std::string& sql) {
    std::vector<Row> rows;
    const auto add = [](void* out, int columns, char** values, char** names) {
      Row row;
      for (int i = 0; i < columns; ++i) {
        row[names[i]] = values[i] == nullptr ? "NULL" : values[i];
      }
      static_cast<std::vector<Row>*>(out)->push_back(std::move(row));
      return 0;
    };
    EXPECT_EQ(sqlite3_exec(db_.get(), sql.c_str(), add, &rows, nullptr), SQLITE_OK)
        << sqlite3_errmsg(db_.get());
    return rows;
  }

 private:
  std::unique_ptr<sqlite3, CloseDb> db_;
};

const std::vector<std::string> kTables = {"meta",    "home_key",     "subscriber",         "nssai",
                                          "session", "ims_identity", "ims_public_identity"};

// A valid row per table that uses every column. The parents of nssai, session and the IMS tables
// are inserted by the fixture.
Row valid(const std::string& table) {
  static const std::map<std::string, Row> kRows = {
      {"meta", {{"key", "'other'"}, {"value", "'1'"}}},
      {"home_key", {{"key_id", "1"}, {"scheme", "1"}, {"priv_enc", "x'01'"}, {"pub", "x'02'"}}},
      {"subscriber",
       {{"supi", "'001010000000002'"},
        {"algorithm", "'tuak'"},
        {"k_enc", "x'01'"},
        {"opc_enc", "x'02'"},
        {"tuak_iterations", "2"},
        {"res_len", "16"},
        {"amf_field", "0x8001"},
        {"sqn", "33"},
        {"ue_ambr_dl", "1000000000"},
        {"ue_ambr_ul", "1000000000"},
        {"blocked", "0"}}},
      {"nssai", {{"supi", "'001010000000001'"}, {"sst", "2"}, {"sd", "5"}, {"is_default", "0"}}},
      {"session",
       {{"supi", "'001010000000001'"},
        {"sst", "1"},
        {"sd", "0xFFFFFF"},
        {"dnn", "'ims'"},
        {"pdu_type", "1"},
        {"ambr_dl", "4000000"},
        {"ambr_ul", "4000000"},
        {"five_qi", "5"},
        {"arp", "1"},
        {"arp_can_preempt", "1"},
        {"arp_preemptable", "0"},
        {"up_integrity", "2"},
        {"up_ciphering", "0"},
        {"static_ipv4", "0x0A2E0002"},
        {"is_default", "0"}}},
      {"ims_identity",
       {{"supi", "'001010000000003'"},
        {"impi", "'001010000000003@ims'"},
        {"home_domain", "'ims'"},
        {"auth_app", "'isim'"},
        {"isim_k_enc", "x'01'"},
        {"isim_opc_enc", "x'02'"},
        {"isim_sqn", "0"}}},
      {"ims_public_identity",
       {{"impu", "'tel:+901'"},
        {"supi", "'001010000000001'"},
        {"is_default", "0"},
        {"barred", "0"}}}};
  return kRows.at(table);
}

std::string insert(const std::string& table, const Row& row) {
  std::string columns;
  std::string values;
  for (const auto& [column, value] : row) {
    columns += (columns.empty() ? "" : ", ") + column;
    values += (values.empty() ? "" : ", ") + value;
  }
  return "INSERT INTO " + table + "(" + columns + ") VALUES(" + values + ")";
}

Row with(const std::string& table, const Row& changes) {
  Row row = valid(table);
  for (const auto& [column, value] : changes) {
    row[column] = value;
  }
  return row;
}

class SchemaTest : public testing::Test {
 protected:
  void SetUp() override {
    // Subscriber 1 has everything, subscriber 3 only itself.
    for (const char* supi : {"'001010000000001'", "'001010000000003'"}) {
      db_.must(insert("subscriber", {{"supi", supi},
                                     {"algorithm", "'milenage'"},
                                     {"k_enc", "x'01'"},
                                     {"opc_enc", "x'02'"},
                                     {"ue_ambr_dl", "1000"},
                                     {"ue_ambr_ul", "1000"}}));
    }
    db_.must("INSERT INTO nssai(supi, sst, is_default) VALUES('001010000000001', 1, 1)");
    db_.must(
        "INSERT INTO session(supi, sst, dnn, pdu_type, ambr_dl, ambr_ul, static_ipv4, is_default) "
        "VALUES('001010000000001', 1, 'internet', 1, 1000, 1000, 0x0A2D0002, 1)");
    db_.must(
        "INSERT INTO ims_identity(supi, impi, home_domain, auth_app) "
        "VALUES('001010000000001', '001010000000001@ims', 'ims', 'usim')");
    db_.must(
        "INSERT INTO ims_public_identity(impu, supi, is_default) "
        "VALUES('sip:+900@ims', '001010000000001', 1)");
  }

  // Runs the statement and undoes it.
  Outcome attempt(const std::string& sql) {
    db_.must("SAVEPOINT attempt");
    Outcome outcome = db_.run(sql);
    db_.must("ROLLBACK TO attempt");
    db_.must("RELEASE attempt");
    return outcome;
  }
  Outcome attempt(const std::string& table, const Row& changes) {
    return attempt(insert(table, with(table, changes)));
  }

  Database db_;
};

TEST_F(SchemaTest, ValidRowsAreAccepted) {
  for (const std::string& table : kTables) {
    const Outcome outcome = attempt(table, {});
    EXPECT_EQ(outcome.code, SQLITE_OK) << table << ": " << outcome.message;
    EXPECT_EQ(db_.query("PRAGMA table_info(" + table + ")").size(), valid(table).size())
        << table << ": the valid row does not use every column";
  }
}

TEST_F(SchemaTest, EveryNotNullColumnRefusesNull) {
  size_t columns = 0;
  for (const std::string& table : kTables) {
    for (const Row& column : db_.query("PRAGMA table_info(" + table + ")")) {
      const std::string& name = column.at("name");
      const Outcome outcome = attempt(table, {{name, "NULL"}});
      if (column.at("notnull") == "1") {
        ++columns;
        EXPECT_EQ(outcome.code, SQLITE_CONSTRAINT_NOTNULL) << table << "." << name;
        std::string expected = "NOT NULL constraint failed: ";
        expected.append(table).append(".").append(name);
        EXPECT_EQ(outcome.message, expected);
      }
    }
  }
  // All but home_key.key_id, session.up_integrity, up_ciphering and static_ipv4,
  // ims_identity.isim_k_enc and isim_opc_enc.
  EXPECT_EQ(columns, 47U - 6U);
}

TEST_F(SchemaTest, EveryColumnRefusesOtherTypes) {
  for (const std::string& table : kTables) {
    for (const Row& column : db_.query("PRAGMA table_info(" + table + ")")) {
      const std::string name = column.at("name");
      const std::string type = column.at("type");
      const Outcome outcome = attempt(table, {{name, type == "BLOB" ? "'text'" : "x'00'"}});
      // The rowid column has a code of its own.
      const bool rowid = table == "home_key" && name == "key_id";
      EXPECT_EQ(outcome.code, rowid ? SQLITE_MISMATCH : SQLITE_CONSTRAINT_DATATYPE)
          << table << "." << name << ": " << outcome.message;
    }
  }
}

// The text of every CHECK( ... ) of a table.
std::set<std::pair<std::string, std::string>> checks_of(Database& db) {
  std::set<std::pair<std::string, std::string>> found;
  for (const Row& table : db.query("SELECT name, sql FROM sqlite_schema WHERE type = 'table'")) {
    const std::string& sql = table.at("sql");
    for (size_t at = sql.find("CHECK("); at != std::string::npos; at = sql.find("CHECK(", at)) {
      at += std::string_view("CHECK(").size();
      const size_t begin = at;
      for (int depth = 1; depth > 0; ++at) {
        depth += sql.at(at) == '(' ? 1 : sql.at(at) == ')' ? -1 : 0;
      }
      found.emplace(table.at("name"), sql.substr(begin, at - 1 - begin));
    }
  }
  return found;
}

TEST_F(SchemaTest, EveryCheckRefusesValuesOutsideItsRange) {
  struct Case {
    std::string table;
    std::vector<Row> refused, accepted;
  };
  const std::string k48BitsMax = "0xFFFFFFFFFFFF";
  const std::string k48BitsOver = "0x1000000000000";
  const Row milenage = {{"algorithm", "'milenage'"}, {"res_len", "8"}, {"tuak_iterations", "1"}};
  const auto milenage_with = [&](const std::string& column, const std::string& value) {
    Row row = milenage;
    row[column] = value;
    return row;
  };
  std::vector<Case> cases = {
      {"home_key",
       {{{"key_id", "0"}}, {{"key_id", "256"}}, {{"scheme", "0"}}, {{"scheme", "3"}}},
       {{{"key_id", "255"}}, {{"scheme", "2"}}}},
      {"subscriber",
       {{{"supi", "'00101'"}},
        {{"supi", "'0010100000000020'"}},
        {{"supi", "'00101000000000a'"}},
        {{"supi", "'+01010000000002'"}},
        {{"algorithm", "'MILENAGE'"}},
        {{"algorithm", "'xor'"}},
        {{"tuak_iterations", "0"}},
        {{"tuak_iterations", "256"}},
        {{"amf_field", "0x7FFF"}},
        {{"amf_field", "0x10000"}},
        {{"sqn", "-1"}},
        {{"sqn", k48BitsOver}},
        {{"ue_ambr_dl", "999"}},
        {{"ue_ambr_dl", "4000000000001"}},
        {{"ue_ambr_ul", "999"}},
        {{"ue_ambr_ul", "4000000000001"}},
        {{"blocked", "2"}},
        {{"blocked", "-1"}},
        {{"res_len", "0"}},
        {{"res_len", "5"}},
        {{"res_len", "32"}},
        milenage_with("res_len", "4"),
        milenage_with("res_len", "16"),
        milenage_with("tuak_iterations", "2")},
       {{{"supi", "'001010'"}},
        {{"tuak_iterations", "1"}},
        {{"tuak_iterations", "255"}},
        {{"amf_field", "0x8000"}},
        {{"amf_field", "0xFFFF"}},
        {{"sqn", "0"}},
        {{"sqn", k48BitsMax}},
        {{"ue_ambr_dl", "1000"}, {"ue_ambr_ul", "1000"}},
        {{"ue_ambr_dl", "4000000000000"}, {"ue_ambr_ul", "4000000000000"}},
        {{"blocked", "1"}},
        {{"res_len", "4"}},
        {{"res_len", "8"}},
        milenage}},
      {"nssai",
       {{{"sst", "-1"}},
        {{"sst", "256"}},
        {{"sd", "-1"}},
        {{"sd", "0x1000000"}},
        {{"is_default", "2"}}},
       {{{"sst", "0"}},
        {{"sst", "255"}},
        {{"sd", "0"}},
        {{"sd", "0xFFFFFF"}},
        {{"is_default", "1"}}}},
      {"session",
       {{{"pdu_type", "0"}},
        {{"pdu_type", "2"}},
        {{"pdu_type", "3"}},
        {{"ambr_dl", "999"}},
        {{"ambr_dl", "4000000000001"}},
        {{"ambr_ul", "999"}},
        {{"ambr_ul", "4000000000001"}},
        {{"arp", "0"}},
        {{"arp", "16"}},
        {{"arp_can_preempt", "2"}},
        {{"arp_preemptable", "2"}},
        {{"up_integrity", "-1"}},
        {{"up_integrity", "3"}},
        {{"up_ciphering", "-1"}},
        {{"up_ciphering", "3"}},
        {{"static_ipv4", "0"}},
        {{"static_ipv4", "0xFFFFFFFF"}},
        {{"static_ipv4", "0x10A2E0002"}},
        {{"is_default", "2"}}},
       {{{"ambr_dl", "1000"}, {"ambr_ul", "4000000000000"}},
        {{"ambr_dl", "4000000000000"}, {"ambr_ul", "1000"}},
        {{"arp", "15"}},
        {{"arp_can_preempt", "0"}, {"arp_preemptable", "1"}},
        {{"up_integrity", "0"}, {"up_ciphering", "2"}},
        {{"up_integrity", "NULL"}, {"up_ciphering", "NULL"}, {"static_ipv4", "NULL"}},
        {{"static_ipv4", "1"}},
        {{"static_ipv4", "0xFFFFFFFE"}}}},
      {"ims_identity",
       {{{"auth_app", "'sim'"}},
        {{"isim_sqn", "-1"}},
        {{"isim_sqn", k48BitsOver}},
        {{"isim_k_enc", "NULL"}},
        {{"isim_opc_enc", "NULL"}}},
       {{{"isim_sqn", k48BitsMax}},
        {{"auth_app", "'usim'"}, {"isim_k_enc", "NULL"}, {"isim_opc_enc", "NULL"}}}},
      {"ims_public_identity",
       {{{"is_default", "2"}},
        {{"barred", "2"}},
        {{"is_default", "1"}, {"barred", "1"}, {"supi", "'001010000000003'"}}},
       {{{"barred", "1"}}}},
  };

  // Every 5QI but the non-GBR ones of core-network.md 5.
  const std::set<int> non_gbr = {5, 6, 7, 8, 9, 10, 69, 70, 79, 80};
  Case& session = cases.at(3);
  ASSERT_EQ(session.table, "session");
  for (int five_qi = 0; five_qi <= 256; ++five_qi) {
    (non_gbr.contains(five_qi) ? session.accepted : session.refused)
        .push_back({{"five_qi", std::to_string(five_qi)}});
  }

  std::set<std::pair<std::string, std::string>> refused;
  for (const Case& c : cases) {
    for (const Row& changes : c.refused) {
      const Outcome outcome = attempt(c.table, changes);
      const std::string prefix = "CHECK constraint failed: ";
      EXPECT_EQ(outcome.code, SQLITE_CONSTRAINT_CHECK) << insert(c.table, changes);
      ASSERT_TRUE(outcome.message.starts_with(prefix)) << outcome.message;
      const std::string check = outcome.message.substr(prefix.size());
      // The refusal must come from a check on a changed column.
      bool names_column = false;
      for (const auto& [column, value] : changes) {
        names_column = names_column || check.find(column) != std::string::npos;
      }
      EXPECT_TRUE(names_column) << insert(c.table, changes) << ": " << check;
      refused.emplace(c.table, check);
    }
    for (const Row& changes : c.accepted) {
      const Outcome outcome = attempt(c.table, changes);
      EXPECT_EQ(outcome.code, SQLITE_OK) << insert(c.table, changes) << ": " << outcome.message;
    }
  }
  EXPECT_EQ(refused, checks_of(db_));
  EXPECT_EQ(refused.size(), 31U);
}

TEST_F(SchemaTest, EveryUniqueKeyRefusesASecondRow) {
  struct Case {
    std::string table;
    Row first, second;  // equal in the key, different elsewhere
  };
  const std::vector<Case> cases = {
      {"meta", {}, {{"value", "'2'"}}},
      {"home_key", {}, {{"scheme", "2"}}},
      {"subscriber", {}, {{"sqn", "64"}}},
      {"nssai", {}, {{"is_default", "1"}}},
      // DNNs do not distinguish case (TS 23.003 9.1).
      {"session", {}, {{"dnn", "'IMS'"}, {"static_ipv4", "NULL"}}},
      // One default DNN per slice, one session per address.
      {"session",
       {{"sst", "2"}, {"is_default", "1"}},
       {{"sst", "2"}, {"dnn", "'x'"}, {"static_ipv4", "NULL"}, {"is_default", "1"}}},
      {"session", {}, {{"dnn", "'x'"}}},
      {"ims_identity", {}, {{"impi", "'other'"}}},
      {"ims_identity", {}, {{"supi", "'001010000000004'"}}},
      {"ims_public_identity", {}, {{"barred", "1"}}},
      // One default IMPU per subscriber.
      {"ims_public_identity",
       {{"supi", "'001010000000003'"}, {"is_default", "1"}},
       {{"supi", "'001010000000003'"}, {"is_default", "1"}, {"impu", "'tel:+902'"}}},
  };
  db_.must("INSERT INTO nssai(supi, sst, is_default) VALUES('001010000000001', 2, 0)");
  db_.must(insert("subscriber", with("subscriber", {{"supi", "'001010000000004'"}})));

  std::set<std::string> refused;
  for (const Case& c : cases) {
    db_.must("SAVEPOINT pair");
    // sd as in the row the case changes: the fixture has the slice without SD only.
    if (c.table == "ims_public_identity" && !c.first.empty()) {
      db_.must(insert("ims_identity", valid("ims_identity")));
    }
    db_.must(insert(c.table, with(c.table, c.first)));
    const Outcome outcome = attempt(c.table, c.second);
    EXPECT_TRUE(outcome.code == SQLITE_CONSTRAINT_UNIQUE ||
                outcome.code == SQLITE_CONSTRAINT_PRIMARYKEY ||
                outcome.code == SQLITE_CONSTRAINT_ROWID)
        << insert(c.table, c.second) << ": " << outcome.code << " " << outcome.message;
    refused.insert(outcome.message);
    db_.must("ROLLBACK TO pair");
    db_.must("RELEASE pair");
  }

  // home_key has no index: its key is the rowid.
  std::set<std::string> expected = {"UNIQUE constraint failed: home_key.key_id"};
  for (const std::string& table : kTables) {
    for (const Row& index : db_.query("PRAGMA index_list(" + table + ")")) {
      ASSERT_EQ(index.at("unique"), "1");
      std::string message = "UNIQUE constraint failed: ";
      for (const Row& column : db_.query("PRAGMA index_info(" + index.at("name") + ")")) {
        message += (column.at("seqno") == "0" ? "" : ", ") + table + "." + column.at("name");
      }
      expected.insert(message);
    }
  }
  EXPECT_EQ(refused, expected);
  EXPECT_EQ(refused.size(), 11U);
}

TEST_F(SchemaTest, KeysThatMayRepeatAreAccepted) {
  // Without "default" or an address the partial indexes do not count a row.
  db_.must(insert("session", with("session", {{"static_ipv4", "NULL"}})));
  db_.must(insert("session", with("session", {{"static_ipv4", "NULL"}, {"dnn", "'x'"}})));
  db_.must(insert("ims_public_identity", valid("ims_public_identity")));
  db_.must(insert("ims_public_identity", with("ims_public_identity", {{"impu", "'tel:+902'"}})));
  // The same DNN, also as default, in another slice.
  db_.must(insert("nssai", valid("nssai")));
  db_.must(insert(
      "session",
      with("session", {{"sst", "2"}, {"sd", "5"}, {"dnn", "'internet'"}, {"is_default", "1"}})));
}

TEST_F(SchemaTest, EveryForeignKeyRefusesAMissingParent) {
  const std::map<std::string, Row> cases = {
      {"nssai", {{"supi", "'999990000000009'"}}},
      {"session", {{"sst", "9"}}},  // a slice the subscriber does not have
      {"ims_identity", {{"supi", "'999990000000009'"}}},
      {"ims_public_identity", {{"supi", "'001010000000003'"}}},  // no IMS record
  };
  for (const std::string& table : kTables) {
    const bool has_parent = !db_.query("PRAGMA foreign_key_list(" + table + ")").empty();
    ASSERT_EQ(has_parent, cases.contains(table)) << table;
    if (has_parent) {
      const Outcome outcome = attempt(table, cases.at(table));
      EXPECT_EQ(outcome.code, SQLITE_CONSTRAINT_FOREIGNKEY) << table << ": " << outcome.message;
    }
  }
}

TEST_F(SchemaTest, DeletingASubscriberDeletesItsRows) {
  const auto rows = [&](const std::string& table) {
    return db_.query("SELECT 1 FROM " + table + " WHERE supi = '001010000000001'").size();
  };
  for (const char* table : {"nssai", "session", "ims_identity", "ims_public_identity"}) {
    EXPECT_EQ(rows(table), 1U) << table;
  }
  db_.must("DELETE FROM subscriber WHERE supi = '001010000000001'");
  for (const char* table : {"nssai", "session", "ims_identity", "ims_public_identity"}) {
    EXPECT_EQ(rows(table), 0U) << table;
  }
  EXPECT_EQ(db_.query("SELECT 1 FROM subscriber").size(), 1U);
}

TEST_F(SchemaTest, ANewDatabaseHasTheVersionOfTheFile) {
  const std::vector<Row> meta = db_.query("SELECT * FROM meta");
  ASSERT_EQ(meta.size(), 1U);
  EXPECT_EQ(meta[0].at("key"), "schema_version");
  EXPECT_EQ(meta[0].at("value"), "1");
}

TEST_F(SchemaTest, AMigrationKeepsTheChildRowsOnlyWithForeignKeysOff) {
  // The procedure of core-network.md 5: the order of the PRAGMA and BEGIN decides.
  const std::string rebuild =
      "CREATE TABLE subscriber_new" +
      db_.query("SELECT sql FROM sqlite_schema WHERE name = 'subscriber'")
          .at(0)
          .at("sql")
          .substr(std::string_view("CREATE TABLE subscriber").size()) +
      "; INSERT INTO subscriber_new SELECT * FROM subscriber; DROP TABLE subscriber;"
      " ALTER TABLE subscriber_new RENAME TO subscriber";
  const auto children = [&] {
    size_t rows = 0;
    for (const char* table : {"nssai", "session", "ims_identity", "ims_public_identity"}) {
      rows += db_.query(std::string("SELECT 1 FROM ") + table).size();
    }
    return rows;
  };
  ASSERT_EQ(children(), 4U);

  db_.must("PRAGMA foreign_keys = OFF");
  db_.must("BEGIN; " + rebuild);
  EXPECT_TRUE(db_.query("PRAGMA foreign_key_check").empty());
  db_.must("COMMIT; PRAGMA foreign_keys = ON");
  EXPECT_EQ(children(), 4U);
  EXPECT_EQ(attempt("nssai", {{"supi", "'999990000000009'"}}).code, SQLITE_CONSTRAINT_FOREIGNKEY);

  db_.must("BEGIN; PRAGMA foreign_keys = OFF; " + rebuild + "; COMMIT");
  EXPECT_EQ(children(), 0U);
  EXPECT_TRUE(db_.query("PRAGMA foreign_key_check").empty());  // and nothing reports the loss
}

TEST_F(SchemaTest, DefaultsAreThoseOfTheDataModel) {
  // core-network.md 4.4 and 5, in decimal
  const Row subscriber = db_.query("SELECT * FROM subscriber").at(0);
  EXPECT_EQ(subscriber.at("amf_field"), "32768");
  EXPECT_EQ(subscriber.at("res_len"), "8");
  EXPECT_EQ(subscriber.at("tuak_iterations"), "1");
  EXPECT_EQ(subscriber.at("sqn"), "0");
  EXPECT_EQ(subscriber.at("blocked"), "0");
  EXPECT_EQ(db_.query("SELECT sd FROM nssai").at(0).at("sd"), "16777215");
  const Row session = db_.query("SELECT * FROM session").at(0);
  EXPECT_EQ(session.at("sd"), "16777215");
  EXPECT_EQ(session.at("five_qi"), "9");
  EXPECT_EQ(session.at("arp"), "8");
  EXPECT_EQ(session.at("arp_can_preempt"), "0");
  EXPECT_EQ(session.at("arp_preemptable"), "0");
  EXPECT_EQ(session.at("up_integrity"), "NULL");
  EXPECT_EQ(session.at("up_ciphering"), "NULL");
  EXPECT_EQ(db_.query("SELECT isim_sqn FROM ims_identity").at(0).at("isim_sqn"), "0");
  EXPECT_EQ(db_.query("SELECT barred FROM ims_public_identity").at(0).at("barred"), "0");
}

}  // namespace
}  // namespace gstack::core
