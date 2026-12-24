#include "tests/ims/client/reg_event.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

constexpr uint32_t kRequestedExpiry_s = 600000;  // TS 24.229, 5.1.1.3 e)

std::string decode_entities(std::string_view text) {
  constexpr std::array<std::pair<std::string_view, char>, 5> kEntities{
      {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}}};
  std::string out;
  while (!text.empty()) {
    const auto* entity = std::ranges::find_if(
        kEntities, [&](const auto& entry) { return text.starts_with(entry.first); });
    out += entity != kEntities.end() ? entity->second : text.front();
    text.remove_prefix(entity != kEntities.end() ? entity->first.size() : 1);
  }
  return out;
}

// One tag with the text in front of it.
struct Tag {
  std::string_view text;
  std::string_view name{};  // without namespace prefix
  std::string_view attributes{};
  bool closing = false;
  bool empty = false;  // <a/>
};

// Takes the next tag; comments and declarations are skipped.
Result<std::optional<Tag>> next_tag(std::string_view& xml) {
  const std::string_view text = xml.substr(0, xml.find('<'));
  xml.remove_prefix(text.size());
  while (xml.starts_with("<?") || xml.starts_with("<!")) {
    const std::string_view end = xml.starts_with("<!--") ? "-->" : ">";
    const size_t close = xml.find(end);
    if (close == std::string_view::npos) return Error{Errc::parse_error, "unclosed XML tag"};
    xml.remove_prefix(close + end.size());
    xml.remove_prefix(std::min(xml.find('<'), xml.size()));
  }
  if (xml.empty()) return std::optional<Tag>{};

  // '>' may appear in an attribute value.
  size_t close = 1;
  char quote = 0;
  for (; close < xml.size() && (quote != 0 || xml[close] != '>'); ++close) {
    const char c = xml[close];
    if (quote == 0 && (c == '"' || c == '\'')) {
      quote = c;
    } else if (c == quote) {
      quote = 0;
    }
  }
  if (close >= xml.size()) return Error{Errc::parse_error, "unclosed XML tag"};
  std::string_view inside = xml.substr(1, close - 1);
  xml.remove_prefix(close + 1);
  Tag tag{.text = trim(text)};
  if (inside.starts_with('/')) {
    tag.closing = true;
    inside.remove_prefix(1);
  } else if (inside.ends_with('/')) {
    tag.empty = true;
    inside.remove_suffix(1);
  }
  const size_t space = inside.find_first_of(" \t\r\n");
  tag.name = inside.substr(0, space);
  if (space != std::string_view::npos) tag.attributes = inside.substr(space);
  if (const size_t colon = tag.name.find(':'); colon != std::string_view::npos) {
    tag.name.remove_prefix(colon + 1);
  }
  return std::optional(tag);
}

std::string attribute(std::string_view attributes, std::string_view name) {
  while (!attributes.empty()) {
    const std::string_view key = trim(take_until(attributes, '='));
    const size_t open = attributes.find_first_of("\"'");
    if (open == std::string_view::npos) break;
    const size_t close = attributes.find(attributes[open], open + 1);
    if (close == std::string_view::npos) break;
    if (key == name) return decode_entities(attributes.substr(open + 1, close - open - 1));
    attributes.remove_prefix(close + 1);
  }
  return {};
}

}  // namespace

Result<RegInfo> parse_reg_info(std::string_view xml) {
  RegInfo info;
  bool found_root = false;
  bool in_contact = false;
  while (true) {
    const Result<std::optional<Tag>> next = next_tag(xml);
    if (!next) return next.error();
    if (!next.value()) break;
    const Tag& tag = *next.value();
    if (!tag.closing && tag.name == "reginfo") {
      const auto version = parse_number<uint32_t>(attribute(tag.attributes, "version"));
      const std::string state = attribute(tag.attributes, "state");
      if (!version) return Error{Errc::parse_error, "no version in reginfo"};
      if (state != "full" && state != "partial") {
        return Error{Errc::parse_error, "neither full nor partial state in reginfo"};
      }
      found_root = true;
      info.version = *version;
      info.full = state == "full";
    } else if (!tag.closing && tag.name == "registration") {
      in_contact = false;  // also if the contact before it was never closed
      info.records.push_back({.id = attribute(tag.attributes, "id"),
                              .aor = attribute(tag.attributes, "aor"),
                              .state = attribute(tag.attributes, "state"),
                              .contacts = {}});
      const RegInfo::Record& record = info.records.back();
      if (record.id.empty() || record.aor.empty() || record.state.empty()) {
        return Error{Errc::parse_error, "registration without id, aor or state"};
      }
    } else if (!tag.closing && tag.name == "contact" && !info.records.empty()) {
      info.records.back().contacts.push_back({.id = attribute(tag.attributes, "id"),
                                              .uri = {},
                                              .state = attribute(tag.attributes, "state"),
                                              .event = attribute(tag.attributes, "event")});
      const RegInfo::Contact& contact = info.records.back().contacts.back();
      if (contact.id.empty() || contact.state.empty() || contact.event.empty()) {
        return Error{Errc::parse_error, "contact without id, state or event"};
      }
      in_contact = !tag.empty;
    } else if (tag.closing && tag.name == "contact") {
      in_contact = false;
    } else if (tag.closing && tag.name == "uri" && in_contact) {
      info.records.back().contacts.back().uri = decode_entities(tag.text);
    }
  }
  if (!found_root) return Error{Errc::parse_error, "no reginfo element"};
  return info;
}

RegState::Outcome RegState::apply(const RegInfo& info) {
  // The RFC says nothing about the same version again; each document has to raise it.
  if (version_ && info.version <= *version_) return Outcome::stale;
  const bool gap = version_ ? info.version - *version_ > 1 : !info.full;
  version_ = info.version;
  if (info.full) {
    records_ = info.records;
    complete_ = true;
    return Outcome::applied;
  }
  for (const RegInfo::Record& changed : info.records) {
    auto record = std::ranges::find(records_, changed.id, &RegInfo::Record::id);
    if (record == records_.end()) {
      records_.push_back(changed);
      continue;
    }
    record->state = changed.state;
    for (const RegInfo::Contact& contact : changed.contacts) {
      const auto row = std::ranges::find(record->contacts, contact.id, &RegInfo::Contact::id);
      if (row == record->contacts.end()) {
        record->contacts.push_back(contact);
      } else {
        *row = contact;
      }
    }
  }
  return gap ? Outcome::incomplete : Outcome::applied;
}

RegState::End RegState::ended_for(std::string_view contact_uri) const {
  End end{.ended = complete_ && !records_.empty()};
  for (const RegInfo::Record& record : records_) {
    const auto contact = std::ranges::find_if(record.contacts, [&](const RegInfo::Contact& c) {
      return std::string_view(c.uri).substr(0, c.uri.find(';')) == contact_uri;
    });
    const bool removed = contact != record.contacts.end() && contact->state == "terminated";
    end.ended = end.ended && (record.state == "terminated" || removed);
    end.register_again = end.register_again || (removed && contact->event == "deactivated");
  }
  return end;
}

void RegSubscription::start() {
  const Outbound out = agent_.registration().outbound();
  dialog_ = Dialog::outgoing(out.public_id, out.public_id, out.route, agent_.config().address);
  confirmed_ = false;
  state_.clear();  // versions count per subscription
  send();
}

void RegSubscription::stop() {
  dialog_.reset();
  refresh_.stop();
  notify_wait_.stop();
  end_.stop();
}

void RegSubscription::send() {
  SipMessage request = agent_.request("SUBSCRIBE", *dialog_);
  request.add("Contact", fmt::format("<{}>", agent_.registration().outbound().contact));
  request.add("Event", "reg");
  request.add("Accept", "application/reginfo+xml");
  request.add("Expires", fmt::format("{}", kRequestedExpiry_s));
  agent_.send(std::move(request), [this, call_id = dialog_->call_id](const SipMessage* response) {
    if (dialog_ && dialog_->call_id == call_id) on_response(response);
  });
  // Every accepted SUBSCRIBE brings a NOTIFY (RFC 6665, 4.1.2.2, 4.1.2.4).
  notify_wait_.start(agent_.config().timers.timeout(), [this] { on_no_notify(); });
}

void RegSubscription::on_no_notify() {
  const bool refresh = confirmed_;
  events_.emit("subscription_failed",
               {{"status", 0}, {"refresh", refresh}, {"reason", std::string("no NOTIFY")}});
  if (refresh) return start();
  stop();
}

void RegSubscription::on_response(const SipMessage* response) {
  const int status = response != nullptr ? response->status() : 0;
  if (status >= 100 && status < 200) return;
  if (status < 200 || status >= 300) {
    const bool refresh = confirmed_;
    events_.emit("subscription_failed",
                 {{"status", status},
                  {"refresh", refresh},
                  {"reason", response != nullptr ? response->reason() : "no response"}});
    // Any other answer leaves a confirmed subscription valid until it expires (5.1.1.3).
    if (!refresh) return stop();
    if (status == 481) start();
    return;
  }
  // A NOTIFY that came first has already set up the dialog (RFC 6665, 4.4.1).
  if (dialog_->remote_tag.empty()) dialog_->establish(*response);
  if (const auto expires = parse_number<uint32_t>(response->header_or("Expires", ""))) {
    schedule(*expires);
  }
}

void RegSubscription::schedule(uint32_t expires_s) {
  const uint32_t delay = expires_s > 1200 ? expires_s - 600 : expires_s / 2;
  refresh_.start(std::chrono::seconds(delay), [this] { send(); });
}

bool RegSubscription::on_notify(const SipMessage& request) {
  if (!dialog_ || !dialog_->matches(request)) return false;
  const std::string event = request.header_or("Event", "");
  if (!iequals(trim(std::string_view(event).substr(0, event.find(';'))), "reg")) {
    agent_.respond(request, 489, "Bad Event");
    return true;
  }
  if (dialog_->remote_tag.empty()) {
    dialog_->remote_tag = tag_of(request.header_or("From", ""));
    dialog_->route = request.list("Record-Route");
    dialog_->refresh_target(request);
  }
  agent_.respond(request, 200, "OK");
  notify_wait_.stop();
  if (!std::exchange(confirmed_, true)) events_.emit("subscribed");

  const std::vector<Param> state = parse_params(request.header_or("Subscription-State", ""), ';');
  const bool terminated = !state.empty() && iequals(state.front().name, "terminated");
  if (const std::string* expires = find_param(state, "expires"); expires != nullptr) {
    if (const auto time = parse_number<uint32_t>(*expires)) schedule(*time);
  }
  const Result<RegInfo> info = parse_reg_info(request.body());
  if (info) {
    take_over(info.value(), terminated);
  } else {
    events_.emit("notify_invalid", {{"reason", info.error().message}});
  }
  if (terminated) {
    events_.emit("subscription_ended");
    stop();
  }
  // The SAs must still carry the answer to this NOTIFY, also if it has to be repeated.
  const RegState::End end = state_.ended_for(agent_.registration().outbound().contact);
  if (end.ended) {
    end_.start(agent_.config().timers.t1, [this, again = end.register_again] { on_end_(again); });
  }
  return true;
}

void RegSubscription::take_over(const RegInfo& info, bool terminated) {
  const RegState::Outcome outcome = state_.apply(info);
  if (outcome == RegState::Outcome::stale) {
    events_.emit("notify_invalid", {{"reason", std::string("version is not newer")}});
    return;
  }
  for (const RegInfo::Record& record : info.records) {
    std::vector<std::string> contacts;
    for (const RegInfo::Contact& contact : record.contacts) {
      contacts.push_back(fmt::format("{} {} {}", contact.uri, contact.state, contact.event));
    }
    events_.emit("reg_state",
                 {{"aor", record.aor}, {"state", record.state}, {"contacts", contacts}});
  }
  if (outcome == RegState::Outcome::incomplete) {
    events_.emit("notify_missed", {{"version", info.version}});
    if (!terminated) send();  // a refresh brings the full state (RFC 3680, 5.2)
  }
}

}  // namespace gstack::ims_client
