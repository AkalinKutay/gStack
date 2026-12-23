#include "tests/ims/fake_diameter/control.h"

#include <charconv>
#include <optional>

namespace gstack::fake_diameter {
namespace {

// Splits off the first word; rest keeps what follows the space.
std::string_view next_word(std::string_view& rest) {
  const size_t end = rest.find(' ');
  const std::string_view word = rest.substr(0, end);
  rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
  return word;
}

std::optional<uint32_t> number(std::string_view word) {
  uint32_t value = 0;
  const char* end = word.data() + word.size();
  const auto [parsed, error] = std::from_chars(word.data(), end, value);
  if (word.empty() || error != std::errc() || parsed != end) return std::nullopt;
  return value;
}

// A missing number is 0.
std::optional<uint32_t> optional_number(std::string_view word) {
  return word.empty() ? std::optional<uint32_t>(0) : number(word);
}

Error usage(std::string_view text) {
  return {Errc::invalid_argument, "usage: " + std::string(text)};
}

Result<void> abort_session(Node& node, std::string_view arguments) {
  const std::string_view session = next_word(arguments);
  const std::optional<uint32_t> cause = optional_number(arguments);
  if (session.empty() || !cause) return usage("asr <session-id> [<abort-cause>]");
  return node.abort_session(session, *cause);
}

Result<void> deregister(Node& node, std::string_view arguments) {
  const std::string_view identity = next_word(arguments);
  const std::optional<uint32_t> reason = optional_number(next_word(arguments));
  if (identity.empty() || !reason) return usage("rtr <private-identity> [<reason-code> [<text>]]");
  return node.deregister(identity, *reason, arguments);
}

Result<void> set_answer(Node& node, std::string_view arguments) {
  const CommandDef* def = find_command(next_word(arguments));
  const std::string_view kind = next_word(arguments);
  const bool answered = def != nullptr && def->application != kBaseApplication &&
                        def->command != Command::abort_session &&
                        def->command != Command::registration_termination;
  if (answered && kind == "normal" && arguments.empty()) {
    node.clear_override(def->command);
    return {};
  }
  const std::optional<uint32_t> code = number(arguments);
  if (!answered || !code || (kind != "experimental" && kind != "result")) {
    return usage("answer <AAR|STR|UAR|MAR|SAR|LIR> experimental|result <code> | normal");
  }
  node.override_answer(def->command,
                       kind == "result" ? ResultValue::base(*code) : ResultValue::vendor(*code));
  return {};
}

Result<void> disconnect(Node& node, std::string_view arguments) {
  const std::string_view peer = next_word(arguments);
  const std::optional<uint32_t> cause = optional_number(arguments);
  if (peer.empty() || !cause) return usage("dpr <peer> [<disconnect-cause>]");
  return node.disconnect(peer, *cause);
}

std::string peers_json(const Node& node) {
  std::string list;
  for (const std::string& peer : node.open_peers()) {
    if (!list.empty()) list += ',';
    list += JsonObject().add("host", peer).text();
  }
  return "[" + list + "]";
}

std::string sessions_json(const Node& node) {
  std::string list;
  for (const auto& [id, session] : node.pcf().sessions()) {
    if (!list.empty()) list += ',';
    list += JsonObject().add("id", id).add("framed_ip", session.framed_ip).text();
  }
  return "[" + list + "]";
}

}  // namespace

std::string run_command(Node& node, std::string_view line) {
  std::string_view arguments = line;
  const std::string_view name = next_word(arguments);
  JsonObject reply;
  Result<void> done;
  if (name == "peers") {
    reply.add_json("ok", "true").add_json("peers", peers_json(node));
    return reply.text();
  }
  if (name == "sessions") {
    reply.add_json("ok", "true").add_json("sessions", sessions_json(node));
    return reply.text();
  }
  if (name == "asr") {
    done = abort_session(node, arguments);
  } else if (name == "rtr") {
    done = deregister(node, arguments);
  } else if (name == "answer") {
    done = set_answer(node, arguments);
  } else if (name == "dpr") {
    done = disconnect(node, arguments);
  } else if (name == "drop") {
    done = node.drop(arguments);
  } else {
    done = Error{Errc::invalid_argument, "unknown command: " + std::string(name)};
  }
  if (done) return reply.add_json("ok", "true").text();
  return reply.add_json("ok", "false").add("error", done.error().message).text();
}

}  // namespace gstack::fake_diameter
