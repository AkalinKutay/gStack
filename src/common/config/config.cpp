#include "common/config/config.h"

#include <yaml-cpp/eventhandler.h>
#include <yaml-cpp/exceptions.h>
#include <yaml-cpp/parser.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>

namespace gstack {

struct ConfigNode::Item {
  enum class Kind : uint8_t { empty, scalar, list, section };
  enum class State : uint8_t { ok, failed, mistyped };
  struct Entry {
    std::string key;
    int line;
    Item* node;
    bool read = false;
  };
  struct Duplicate {
    std::string key;
    int line, first_line;
  };

  Kind kind = Kind::empty;
  State state = State::ok;
  bool quoted = false;
  int line = 1;
  std::string text;             // scalar
  std::string converted;        // the value that was read, in the notation of effective()
  std::vector<Item*> elements;  // list
  std::vector<Entry> entries;   // section
  std::vector<Duplicate> duplicates;
  size_t expanded = 1;                  // values in here, aliases counted as if written out
  std::vector<std::string> known_keys;  // every key a bind() asked for

  Entry* find(std::string_view key) {
    const auto it =
        std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.key == key; });
    return it == entries.end() ? nullptr : &*it;
  }

  std::string describe(const std::string& shown) const {
    switch (kind) {
      case Kind::empty:
        return "nothing";
      case Kind::scalar:
        return quoted ? "the quoted text \"" + shown + "\"" : "'" + shown + "'";
      case Kind::list:
        return "a list";
      case Kind::section:
        return "a section";
    }
    return {};
  }
};

struct ConfigNode::Problem {
  int line;
  std::string text;
};

struct ConfigNode::File {
  std::string name;
  std::deque<Item> nodes;  // stable addresses
  Item* root = nullptr;
  std::vector<Problem> problems;
  std::set<std::string, std::less<>> secrets;  // paths
  std::vector<ConfigEntry> effective;
  std::set<std::string, std::less<>> recorded;  // the paths in effective
  bool finished = false;                        // without a problem
};

namespace {

constexpr std::string_view kHidden = "***";

std::string join_path(const std::string& path, std::string_view key) {
  return path.empty() ? std::string(key) : path + "." + std::string(key);
}

std::string join_path(const std::string& path, size_t index) {
  return path + "[" + std::to_string(index) + "]";
}

// Position of the value itself: yaml-cpp marks a value at its anchor (&a) or tag (!!str), which may
// stand in any order, also on the line before.
size_t skip_properties(std::string_view yaml, size_t pos) {
  while (pos < yaml.size() && (yaml[pos] == '&' || yaml[pos] == '!')) {
    pos = yaml.find_first_of(" \t\r\n", pos);
    pos = yaml.find_first_not_of(" \t\r\n", pos);
    while (pos < yaml.size() && yaml[pos] == '#') {
      pos = yaml.find_first_not_of(" \t\r\n", yaml.find('\n', pos));
    }
  }
  return pos;
}

// yaml-cpp 0.7 takes the end of the file for a missing closing quote, which would turn the rest of
// the file into one value.
bool quote_closes(std::string_view yaml, size_t open) {
  const char quote = yaml[open];
  for (size_t i = open + 1; i < yaml.size(); ++i) {
    if (quote == '"' && yaml[i] == '\\') {
      ++i;
    } else if (yaml[i] == quote) {
      if (quote == '"' || i + 1 >= yaml.size() || yaml[i + 1] != quote) return true;
      ++i;  // '' stands for one quote
    }
  }
  return false;
}

void hide(std::string& text, const std::string& secret) {
  if (secret.empty()) return;
  for (size_t at = text.find(secret); at != std::string::npos;
       at = text.find(secret, at + kHidden.size())) {
    text.replace(at, secret.size(), kHidden);
  }
}

Error file_error(const std::string& path, const char* what) {
  const int code = errno;
  const Errc errc = code == ENOENT                    ? Errc::not_found
                    : code == EACCES || code == EPERM ? Errc::permission_denied
                                                      : Errc::io_error;
  return {errc, path + ": " + what + ": " + std::generic_category().message(code)};
}

Result<std::string> read_file(const std::string& path) {
  struct Closer {
    void operator()(std::FILE* f) const { std::fclose(f); }
  };
  const std::unique_ptr<std::FILE, Closer> file(std::fopen(path.c_str(), "rbe"));
  if (!file) return file_error(path, "cannot open");
  std::string content;
  std::array<char, 4096> chunk{};
  while (const size_t n = std::fread(chunk.data(), 1, chunk.size(), file.get())) {
    content.append(chunk.data(), n);
  }
  if (std::ferror(file.get()) != 0) return file_error(path, "cannot read");
  return content;
}

template <class T>
std::string format_number(T value) {
  std::array<char, 64> buffer{};
  const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value).ptr;
  return {buffer.data(), end};
}

template <class T>
std::string format_range(T min, T max) {
  using Limits = std::numeric_limits<T>;
  if constexpr (std::is_floating_point_v<T>) {
    if (min == Limits::lowest()) return "must be at most " + format_number(max);
    if (max == Limits::max()) return "must be at least " + format_number(min);
  }
  return "must be from " + format_number(min) + " to " + format_number(max);
}

}  // namespace

// Turns the events of yaml-cpp into nodes that remember their line.
class ConfigNode::Builder final : public YAML::EventHandler {
 public:
  Builder(File& file, std::string_view yaml) : file_(file), yaml_(yaml) {}

  // yaml-cpp announces a wrong structure before it notices a missing bracket, which is the better
  // message. Problems of the structure therefore wait until the whole file is parsed.
  void check() const {
    if (deferred_) throw YAML::ParserException(*deferred_);
  }

  // Start of the innermost [ or { that is still open.
  const YAML::Mark* open_bracket() const {
    const auto it = std::find_if(collections_.rbegin(), collections_.rend(),
                                 [](const Collection& c) { return c.bracket; });
    return it == collections_.rend() ? nullptr : &it->mark;
  }

  void OnDocumentStart(const YAML::Mark& mark) override {
    if (file_.root != nullptr) throw YAML::ParserException(mark, "the file has a second document");
  }
  void OnDocumentEnd() override {}
  void OnAnchor(const YAML::Mark&, const std::string&) override {}

  void OnNull(const YAML::Mark& mark, YAML::anchor_t anchor) override {
    if (deferred_) return;
    if (expects_key()) return defer(mark, "a key is missing before ':'");
    remember(anchor, &add(mark, Item::Kind::empty));
    count(mark, 1);
  }

  void OnScalar(const YAML::Mark& mark, const std::string& tag, YAML::anchor_t anchor,
                const std::string& value) override {
    const size_t pos = skip_properties(yaml_, static_cast<size_t>(mark.pos));
    if (pos < yaml_.size() && (yaml_[pos] == '"' || yaml_[pos] == '\'') &&
        !quote_closes(yaml_, pos)) {
      throw YAML::ParserException(mark, "the closing quote is missing");
    }
    if (deferred_) return;
    if (expects_key()) {
      parents_.back().key = value;
      parents_.back().key_line = mark.line + 1;
      parents_.back().has_key = true;
      return;
    }
    Item& node = add(mark, Item::Kind::scalar);
    node.text = value;
    node.quoted = tag == "!" || tag == "tag:yaml.org,2002:str";
    remember(anchor, &node);
    count(mark, 1);
  }

  void OnAlias(const YAML::Mark& mark, YAML::anchor_t anchor) override {
    if (deferred_) return;
    if (expects_key()) return defer(mark, "a key must be plain text");
    const auto it = anchors_.find(anchor);
    if (it == anchors_.end())
      return defer(mark, "the alias needs a complete value given before it");
    attach(it->second);
    count(mark, it->second->expanded);
  }

  void OnSequenceStart(const YAML::Mark& mark, const std::string&, YAML::anchor_t anchor,
                       YAML::EmitterStyle::value style) override {
    open(mark, Item::Kind::list, anchor, style);
  }
  void OnSequenceEnd() override { close(); }

  void OnMapStart(const YAML::Mark& mark, const std::string&, YAML::anchor_t anchor,
                  YAML::EmitterStyle::value style) override {
    open(mark, Item::Kind::section, anchor, style);
  }
  void OnMapEnd() override { close(); }

 private:
  struct Parent {
    Item* node;
    YAML::anchor_t anchor;
    bool has_key = false;
    std::string key{};
    int key_line = 0;
  };
  struct Collection {
    YAML::Mark mark;
    bool bracket;
  };

  // Far above any real file. Without a limit a few lines of nested aliases stand for billions of
  // values, and every pass over them would never end.
  static constexpr size_t kMaxExpanded = 10'000;

  void defer(const YAML::Mark& mark, const char* what) { deferred_.emplace(mark, what); }

  // A complete value was added to the collection that is open.
  void count(const YAML::Mark& mark, size_t expanded) {
    if (parents_.empty()) return;
    parents_.back().node->expanded += expanded;
    if (parents_.back().node->expanded > kMaxExpanded) {
      defer(mark, "too many values: more than 10000, counting what each alias stands for");
    }
  }

  bool expects_key() const {
    return !parents_.empty() && parents_.back().node->kind == Item::Kind::section &&
           !parents_.back().has_key;
  }

  Item& add(const YAML::Mark& mark, Item::Kind kind) {
    Item& node = file_.nodes.emplace_back();
    node.kind = kind;
    node.line = mark.line + 1;
    // yaml-cpp places empty nodes at the next token and sections at their first key.
    if (kind != Item::Kind::scalar && !parents_.empty()) {
      const Parent& parent = parents_.back();
      if (parent.has_key) {
        node.line = parent.key_line;
      } else if (kind == Item::Kind::empty) {
        node.line = parent.node->line;
      }
    }
    attach(&node);
    return node;
  }

  void attach(Item* node) {
    if (parents_.empty()) {
      file_.root = node;
      return;
    }
    Parent& parent = parents_.back();
    if (parent.node->kind == Item::Kind::list) {
      parent.node->elements.push_back(node);
      return;
    }
    if (const Item::Entry* first = parent.node->find(parent.key)) {
      parent.node->duplicates.push_back({parent.key, parent.key_line, first->line});
    } else {
      parent.node->entries.push_back({parent.key, parent.key_line, node});
    }
    parent.has_key = false;
  }

  void open(const YAML::Mark& mark, Item::Kind kind, YAML::anchor_t anchor,
            YAML::EmitterStyle::value style) {
    collections_.push_back({mark, style == YAML::EmitterStyle::Flow});
    if (deferred_) return;
    if (expects_key()) return defer(mark, "a key must be plain text");
    Item& node = add(mark, kind);
    parents_.push_back({&node, anchor});
  }

  void close() {
    const YAML::Mark mark = collections_.back().mark;
    collections_.pop_back();
    if (deferred_) return;
    const Parent closed = std::move(parents_.back());
    parents_.pop_back();
    remember(closed.anchor, closed.node);
    count(mark, closed.node->expanded);
  }

  // Only complete nodes, so that an alias cannot create a cycle.
  void remember(YAML::anchor_t anchor, Item* node) {
    if (anchor != 0) anchors_[anchor] = node;
  }

  File& file_;
  std::string_view yaml_;
  std::vector<Parent> parents_;
  std::vector<Collection> collections_;
  std::optional<YAML::ParserException> deferred_;
  std::map<YAML::anchor_t, Item*> anchors_;
};

ConfigNode::ConfigNode(std::shared_ptr<File> file, Item* node, std::string path, int line,
                       bool muted)
    : file_(std::move(file)), node_(node), path_(std::move(path)), line_(line), muted_(muted) {}

Result<ConfigNode> ConfigNode::load(const std::string& path) {
  Result<std::string> content = read_file(path);
  if (!content) return content.error();
  std::string yaml = std::move(content).value();
  if (yaml.starts_with("\xEF\xBB\xBF")) yaml.erase(0, 3);  // yaml-cpp does not count it in marks

  auto file = std::make_shared<File>();
  file->name = path;
  Builder builder(*file, yaml);
  try {
    std::istringstream stream(yaml);
    YAML::Parser parser(stream);
    while (parser.HandleNextDocument(builder)) {
    }
    builder.check();
  } catch (const YAML::Exception& e) {
    YAML::Mark mark = e.mark;
    std::string what = e.msg;
    const YAML::Mark* bracket = builder.open_bracket();
    if (what == YAML::ErrorMsg::MAP_VALUE) {
      what = "unexpected ':'; check the indentation and the ': ' after each key up to here";
    } else if (bracket != nullptr && (what == YAML::ErrorMsg::END_OF_SEQ_FLOW ||
                                      what == YAML::ErrorMsg::END_OF_MAP_FLOW)) {
      mark = *bracket;  // the parser only notices at a later line
      what = "this bracket is not closed";
    }
    return Error{Errc::parse_error, path + ":" + std::to_string(mark.line + 1) +
                                        ": YAML error at column " +
                                        std::to_string(mark.column + 1) + ": " + what};
  }
  if (file->root == nullptr) file->root = &file->nodes.emplace_back();
  if (file->root->kind == Item::Kind::scalar || file->root->kind == Item::Kind::list) {
    return Error{Errc::parse_error,
                 path + ":" + std::to_string(file->root->line) +
                     ": expected 'key: value' lines, got " +
                     // Not the value: it may be a key file by mistake.
                     (file->root->kind == Item::Kind::list ? "a list" : "a single value")};
  }
  Item* root = file->root;
  return ConfigNode(std::move(file), root, {}, 1, false);
}

ConfigNode ConfigNode::child(std::string_view key) {
  std::string path = join_path(path_, key);
  if (node_ == nullptr) return {file_, nullptr, std::move(path), line_, muted_};
  if (node_->kind == Item::Kind::scalar || node_->kind == Item::Kind::list) {
    mistyped("a section with 'key: value' lines");
    return {file_, nullptr, std::move(path), line_, true};
  }
  if (std::find(node_->known_keys.begin(), node_->known_keys.end(), key) ==
      node_->known_keys.end()) {
    node_->known_keys.emplace_back(key);
  }
  Item::Entry* entry = node_->find(key);
  if (entry == nullptr) return {file_, nullptr, std::move(path), line_, muted_};
  entry->read = true;
  return {file_, entry->node, std::move(path), entry->node->line, false};
}

bool ConfigNode::has(std::string_view key) const {
  return node_ != nullptr && node_->find(key) != nullptr;
}

std::vector<ConfigNode> ConfigNode::items() {
  std::vector<ConfigNode> nodes;
  if (node_ == nullptr) return nodes;
  if (node_->kind != Item::Kind::list) {
    mistyped("a list");
    return nodes;
  }
  nodes.reserve(node_->elements.size());
  for (size_t i = 0; i < node_->elements.size(); ++i) {
    Item* element = node_->elements[i];
    nodes.push_back(ConfigNode(file_, element, join_path(path_, i), element->line, false));
  }
  return nodes;
}

void ConfigNode::fail(std::string_view reason) {
  std::string text(reason);
  if (node_ != nullptr && is_secret()) {
    // The module may have put the value into its reason.
    hide(text, node_->text);
    hide(text, node_->converted);
  }
  report(text);
}

void ConfigNode::report(std::string_view reason) {
  if (muted_) return;
  if (node_ == nullptr) {
    muted_ = true;
  } else {
    if (node_->state != Item::State::ok) return;
    node_->state = Item::State::failed;
  }
  std::string text = path_.empty() ? std::string() : path_ + ": ";
  text.append(reason);
  // A missing key has no node that remembers the report when a second module asks for it.
  const auto same = [&](const Problem& p) { return p.line == line_ && p.text == text; };
  if (std::none_of(file_->problems.begin(), file_->problems.end(), same)) {
    file_->problems.push_back({line_, std::move(text)});
  }
}

void ConfigNode::mistyped(std::string_view expected) {
  report("expected " + std::string(expected) + ", got " + describe());
  node_->state = Item::State::mistyped;
}

Result<void> ConfigNode::finish() {
  GSTACK_ASSERT(node_ != nullptr && node_ == file_->root);
  std::vector<Problem> problems = file_->problems;
  find_unread(*node_, path_, problems);
  file_->finished = problems.empty();
  if (problems.empty()) return {};
  std::stable_sort(problems.begin(), problems.end(),
                   [](const Problem& a, const Problem& b) { return a.line < b.line; });
  std::string message;
  for (const Problem& problem : problems) {
    if (!message.empty()) message += '\n';
    message += file_->name + ":" + std::to_string(problem.line) + ": " + problem.text;
  }
  return Error{Errc::invalid_argument, std::move(message)};
}

void ConfigNode::secret(std::string_view key) { file_->secrets.insert(join_path(path_, key)); }

std::vector<ConfigEntry> ConfigNode::effective() const {
  GSTACK_ASSERT(node_ != nullptr && node_ == file_->root && file_->finished);
  return file_->effective;
}

// A secret key hides what is below it: keys.k and keys[0] are secret if keys is.
bool ConfigNode::is_secret() const {
  const auto& secrets = file_->secrets;
  for (size_t end = path_.find_first_of(".["); end != std::string::npos;
       end = path_.find_first_of(".[", end + 1)) {
    if (secrets.contains(std::string_view(path_).substr(0, end))) return true;
  }
  return secrets.contains(path_);
}

std::string ConfigNode::shown() const { return is_secret() ? std::string(kHidden) : node_->text; }

std::string ConfigNode::describe() const { return node_->describe(shown()); }

void ConfigNode::record_text(std::string value) {
  if (node_ != nullptr) node_->converted = value;
  if (!file_->recorded.insert(path_).second) return;
  if (is_secret()) value = kHidden;
  file_->effective.push_back({path_, std::move(value), node_ != nullptr});
}

std::string ConfigNode::format_real(float value) { return format_number(value); }
std::string ConfigNode::format_real(double value) { return format_number(value); }
std::string ConfigNode::format_real(long double value) { return format_number(value); }

void ConfigNode::find_unread(const Item& node, const std::string& path, std::vector<Problem>& out) {
  if (node.state == Item::State::mistyped) return;  // nobody could read its keys
  for (const Item::Duplicate& duplicate : node.duplicates) {
    out.push_back({duplicate.line, join_path(path, duplicate.key) +
                                       ": the key is already given on line " +
                                       std::to_string(duplicate.first_line)});
  }
  for (const Item::Entry& entry : node.entries) {
    const std::string entry_path = join_path(path, entry.key);
    if (entry.read) {
      find_unread(*entry.node, entry_path, out);
      continue;
    }
    std::string text = entry_path + ": unknown key";
    bool first = true;
    for (const std::string& key : node.known_keys) {
      text.append(first ? "; known keys here: " : ", ").append(key);
      first = false;
    }
    out.push_back({entry.line, std::move(text)});
  }
  for (size_t i = 0; i < node.elements.size(); ++i) {
    find_unread(*node.elements[i], join_path(path, i), out);
  }
}

const std::string* ConfigNode::text() {
  if (node_ == nullptr) {
    report("required key is missing");
    return nullptr;
  }
  if (node_->kind == Item::Kind::empty) {
    report("the value is empty");
    return nullptr;
  }
  if (node_->kind != Item::Kind::scalar) {
    mistyped("a single value");
    return nullptr;
  }
  return &node_->text;
}

// Text that may hold a number: not quoted and without a leading zero, which YAML 1.1 readers such
// as python3-yaml in rt.sh take for octal.
const std::string* ConfigNode::number_text(std::string_view expected) {
  const std::string* value = text();
  if (value == nullptr) return nullptr;
  if (node_->quoted) {
    report("expected " + std::string(expected) + ", got " + describe() + "; remove the quotes");
    return nullptr;
  }
  const size_t first = value->find_first_not_of("+-");
  if (first != std::string::npos && first + 1 < value->size() && (*value)[first] == '0' &&
      (*value)[first + 1] >= '0' && (*value)[first + 1] <= '9') {
    report("a number must not start with 0, got " + describe());
    return nullptr;
  }
  return value;
}

void ConfigNode::read(std::string& out) {
  if (const std::string* value = text()) out = *value;
}

void ConfigNode::read(bool& out) {
  const std::string* value = text();
  if (value == nullptr) return;
  if (node_->quoted || (*value != "true" && *value != "false")) {
    report("expected true or false, got " + describe());
    return;
  }
  out = *value == "true";
}

template <class T>
bool ConfigNode::read_integer(T& out, T min, T max) {
  GSTACK_ASSERT(min <= max);
  const std::string* value = number_text("an integer");
  if (value == nullptr) return false;
  std::string_view digits = *value;
  bool negative = false;
  if (digits.starts_with('+') || digits.starts_with('-')) {
    negative = digits.front() == '-';
    digits.remove_prefix(1);
  }
  int base = 10;
  if (digits.starts_with("0x")) {
    digits.remove_prefix(2);
    base = 16;
  }
  uint64_t magnitude = 0;
  const char* const end = digits.data() + digits.size();
  const auto [stop, status] = std::from_chars(digits.data(), end, magnitude, base);
  if (digits.empty() || stop != end || status == std::errc::invalid_argument) {
    report("expected an integer, got " + describe());
    return false;
  }
  // The largest magnitude T can hold with this sign.
  uint64_t limit = static_cast<uint64_t>(std::numeric_limits<T>::max());
  if (negative) limit = std::is_signed_v<T> ? limit + 1 : 0;
  const T result = static_cast<T>(negative ? uint64_t{0} - magnitude : magnitude);
  if (status == std::errc::result_out_of_range || magnitude > limit || result < min ||
      result > max) {
    report(shown() + " is out of range; " + format_range(min, max));
    return false;
  }
  out = result;
  return true;
}

template <class T>
bool ConfigNode::read_real(T& out, T min, T max) {
  GSTACK_ASSERT(min <= max);
  const std::string* value = number_text("a number");
  if (value == nullptr) return false;
  std::string_view digits = *value;
  // from_chars takes "inf" and "nan" but no '+'.
  const size_t sign = digits.starts_with('+') || digits.starts_with('-') ? 1 : 0;
  const bool numeric =
      sign < digits.size() && ((digits[sign] >= '0' && digits[sign] <= '9') || digits[sign] == '.');
  if (digits.starts_with('+')) digits.remove_prefix(1);
  T result = 0;
  const char* const end = digits.data() + digits.size();
  const auto [stop, status] = std::from_chars(digits.data(), end, result);
  if (!numeric || stop != end || status == std::errc::invalid_argument) {
    report("expected a number, got " + describe());
    return false;
  }
  if (status == std::errc::result_out_of_range) {  // from_chars does not say on which side
    report(shown() + " is too large or too close to 0 to be stored");
    return false;
  }
  if (result < min || result > max) {
    report(shown() + " is out of range; " + format_range(min, max));
    return false;
  }
  out = result;
  return true;
}

bool ConfigNode::read(int64_t& out, int64_t min, int64_t max) {
  return read_integer(out, min, max);
}
bool ConfigNode::read(uint64_t& out, uint64_t min, uint64_t max) {
  return read_integer(out, min, max);
}
bool ConfigNode::read(float& out, float min, float max) { return read_real(out, min, max); }
bool ConfigNode::read(double& out, double min, double max) { return read_real(out, min, max); }
bool ConfigNode::read(long double& out, long double min, long double max) {
  return read_real(out, min, max);
}

}  // namespace gstack
