#include "tests/ims/fake_diameter/hss.h"

#include <openssl/rand.h>

#include <algorithm>
#include <utility>

namespace gstack::fake_diameter {
namespace {

constexpr std::string_view kAkaScheme = "Digest-AKAv1-MD5";  // TS 29.229 V17.3.0 6.3.9

// TS 29.229 V17.3.0 6.3.24
enum UserAuthorizationType : uint32_t { registration = 0, de_registration = 1, capabilities = 2 };

// TS 29.229 V17.3.0 6.3.15
enum AssignmentType : uint32_t {
  no_assignment = 0,
  first_registration = 1,
  re_registration = 2,
  unregistered_user = 3,
  timeout_deregistration = 4,
  user_deregistration = 5,
  timeout_deregistration_store_name = 6,
  user_deregistration_store_name = 7,
  administrative_deregistration = 8,
  authentication_failure = 9,
  authentication_timeout = 10,
  deregistration_too_much_data = 11
};

Block random_rand() {
  Block rand{};
  GSTACK_ASSERT(RAND_bytes(rand.data(), static_cast<int>(rand.size())) == 1);
  return rand;
}

std::string xml_text(std::string_view text) {
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

void clear_registration(Subscriber& subscriber) {
  subscriber.state = Subscriber::State::not_registered;
  subscriber.scscf_name.clear();
}

bool is_deregistration(uint32_t type) {
  return (type >= timeout_deregistration && type <= administrative_deregistration) ||
         type == deregistration_too_much_data;
}

// TS 29.228 V17.1.0 Table 6.1.2.1: which identities a SAR of this type needs.
std::optional<Answer> check_identities(const AvpList& request, uint32_t type) {
  const std::vector<const Avp*> identities = request.find_all(avp::kPublicIdentity);
  const bool has_user_name = request.find(avp::kUserName) != nullptr;
  if (is_deregistration(type)) {
    if (identities.empty() && !has_user_name) return Answer::missing(avp::kUserName);
    return std::nullopt;
  }
  if (identities.empty()) return Answer::missing(avp::kPublicIdentity);
  if (identities.size() > 1) return Answer::failed(result::kAvpOccursTooManyTimes, *identities[1]);
  const bool optional_user_name = type == no_assignment || type == unregistered_user;
  if (!has_user_name && !optional_user_name) return Answer::missing(avp::kUserName);
  return std::nullopt;
}

}  // namespace

std::string user_profile(const Subscriber& subscriber) {
  std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?><IMSSubscription><PrivateID>)" +
                    xml_text(subscriber.private_identity) + "</PrivateID><ServiceProfile>";
  for (const PublicIdentity& identity : subscriber.identities) {
    xml += "<PublicIdentity><BarringIndication>";
    xml += identity.barred ? '1' : '0';
    xml +=
        "</BarringIndication><Identity>" + xml_text(identity.uri) + "</Identity></PublicIdentity>";
  }
  return xml + "</ServiceProfile></IMSSubscription>";
}

Hss::Hss(std::vector<Subscriber> subscribers, RandSource rand)
    : subscribers_(std::move(subscribers)), rand_(rand ? std::move(rand) : random_rand) {}

Subscriber* Hss::find_private(std::string_view identity) {
  const auto found = std::ranges::find(subscribers_, identity, &Subscriber::private_identity);
  return found == subscribers_.end() ? nullptr : &*found;
}

Subscriber* Hss::find_public(std::string_view identity) {
  // URI parameters such as user=phone do not belong to the canonical form: TS 23.003 13.4.
  const std::string_view canonical = identity.substr(0, identity.find(';'));
  for (Subscriber& subscriber : subscribers_) {
    if (std::ranges::find(subscriber.identities, canonical, &PublicIdentity::uri) !=
        subscriber.identities.end()) {
      return &subscriber;
    }
  }
  return nullptr;
}

Subscriber* Hss::identify(const AvpList& request, Answer& error) {
  const std::optional<std::string> private_identity = request.text(avp::kUserName);
  Subscriber* subscriber = private_identity ? find_private(*private_identity) : nullptr;
  if (private_identity && subscriber == nullptr) {
    error = Answer::error(ResultValue::vendor(cx::kUserUnknown));
    return nullptr;
  }
  for (const Avp* identity : request.find_all(avp::kPublicIdentity)) {
    Subscriber* owner = find_public(identity->text());
    if (owner == nullptr) {
      error = Answer::error(ResultValue::vendor(cx::kUserUnknown));
      return nullptr;
    }
    if (subscriber != nullptr && owner != subscriber) {
      error = Answer::error(ResultValue::vendor(cx::kIdentitiesDontMatch));
      return nullptr;
    }
    subscriber = owner;
  }
  return subscriber;
}

// TS 29.228 V17.1.0 6.1.1.1
Answer Hss::user_authorization(const AvpList& request) {
  Answer answer;
  const Subscriber* subscriber = identify(request, answer);
  if (subscriber == nullptr) return answer;
  const uint32_t type = request.u32(avp::kUserAuthorizationType).value_or(registration);
  if (type == capabilities) return answer;
  const bool assigned = !subscriber->scscf_name.empty();
  if (assigned) answer.avps.add(avp::kServerName, subscriber->scscf_name);
  if (type == de_registration) {
    if (!assigned) answer.result = ResultValue::vendor(cx::kIdentityNotRegistered);
  } else {
    answer.result =
        ResultValue::vendor(assigned ? cx::kSubsequentRegistration : cx::kFirstRegistration);
  }
  return answer;
}

// TS 29.228 V17.1.0 6.3.1
Answer Hss::multimedia_auth(const AvpList& request) {
  Answer answer;
  Subscriber* subscriber = identify(request, answer);
  if (subscriber == nullptr) return answer;
  const std::string server_name = request.text(avp::kServerName).value_or("");
  const AvpList item = request.group(avp::kSipAuthDataItem).value_or(AvpList());
  if (item.text(avp::kSipAuthenticationScheme) != kAkaScheme) {
    return Answer::error(ResultValue::vendor(cx::kAuthSchemeNotSupported));
  }

  // RAND || AUTS after a synchronisation failure: TS 29.229 V17.3.0 6.3.11.
  if (const Avp* authorization = item.find(avp::kSipAuthorization)) {
    if (authorization->data.size() != 30) {
      return Answer::failed(result::kInvalidAvpLength, *authorization);
    }
    // 6.3.1, step 4: only the S-CSCF that got the vector may report the failure.
    if (server_name != subscriber->scscf_name) {
      return Answer::error(ResultValue::base(result::kUnableToComply));
    }
    const ByteView data(authorization->data);
    Block rand{};
    std::ranges::copy(data.first(16), rand.begin());
    // The counter only follows the UE if AUTS verifies and the UE is ahead: TS 33.102 6.3.5.
    const std::optional<uint64_t> sqn_ms = sqn_from_auts(subscriber->keys, rand, data.subspan(16));
    subscriber->sqn = std::max(subscriber->sqn, sqn_ms.value_or(0));
  }

  subscriber->scscf_name = server_name;
  // SEQ grows by one, IND (5 bits) stays 0: TS 33.102 Annex C.1.1 and C.3.
  constexpr uint64_t kSqnMask = (uint64_t{1} << 48U) - 1;
  subscriber->sqn = (((subscriber->sqn >> 5U) + 1) << 5U) & kSqnMask;
  const AkaVector vector = make_vector(subscriber->keys, rand_(), subscriber->sqn, subscriber->amf);
  Bytes challenge(vector.rand.begin(), vector.rand.end());
  challenge.insert(challenge.end(), vector.autn.begin(), vector.autn.end());

  AvpList vector_avps;
  vector_avps.add(avp::kSipItemNumber, 1)
      .add(avp::kSipAuthenticationScheme, kAkaScheme)
      .add(avp::kSipAuthenticate, challenge)
      .add(avp::kSipAuthorization, vector.xres)
      .add(avp::kConfidentialityKey, vector.ck)
      .add(avp::kIntegrityKey, vector.ik);
  answer.avps.add(avp::kUserName, subscriber->private_identity)
      .add(avp::kPublicIdentity, *request.text(avp::kPublicIdentity))
      .add(avp::kSipNumberAuthItems, 1)
      .add(avp::kSipAuthDataItem, vector_avps);
  return answer;
}

// TS 29.228 V17.1.0 6.1.2.1
Answer Hss::server_assignment(const AvpList& request) {
  const uint32_t type = request.u32(avp::kServerAssignmentType).value_or(no_assignment);
  const std::string server_name = request.text(avp::kServerName).value_or("");
  if (std::optional<Answer> error = check_identities(request, type)) return *std::move(error);
  Answer answer;
  Subscriber* subscriber = identify(request, answer);
  if (subscriber == nullptr) return answer;

  const bool other_server =
      !subscriber->scscf_name.empty() && subscriber->scscf_name != server_name;
  switch (type) {
    case first_registration:
    case re_registration:
    case unregistered_user:
      if (other_server) {
        answer.result = ResultValue::vendor(cx::kIdentityAlreadyRegistered);
        answer.avps.add(avp::kServerName, subscriber->scscf_name);
        return answer;
      }
      subscriber->scscf_name = server_name;
      subscriber->scscf_host = request.text(avp::kOriginHost).value_or("");
      subscriber->state = type == unregistered_user ? Subscriber::State::unregistered
                                                    : Subscriber::State::registered;
      break;
    case no_assignment:
      if (subscriber->scscf_name != server_name) {
        return Answer::error(ResultValue::base(result::kUnableToComply));
      }
      break;
    case timeout_deregistration:
    case user_deregistration:
    case administrative_deregistration:
    case deregistration_too_much_data:
      clear_registration(*subscriber);
      return answer;
    case timeout_deregistration_store_name:
    case user_deregistration_store_name:
      clear_registration(*subscriber);
      return Answer::error(ResultValue::vendor(cx::kServerNameNotStored));
    case authentication_failure:
    case authentication_timeout:
      if (subscriber->state == Subscriber::State::not_registered) subscriber->scscf_name.clear();
      return answer;
    default:
      return Answer::error(ResultValue::base(result::kUnableToComply));
  }
  // The HSS may send the profile even if User-Data-Already-Available is 1: 29.228 6.6.
  answer.avps.add(avp::kUserData, user_profile(*subscriber));
  return answer;
}

// TS 29.228 V17.1.0 6.1.4.1
Answer Hss::location_info(const AvpList& request) {
  Answer answer;
  const Subscriber* subscriber = identify(request, answer);
  if (subscriber == nullptr) return answer;
  if (subscriber->state == Subscriber::State::not_registered) {
    return Answer::error(ResultValue::vendor(cx::kIdentityNotRegistered));
  }
  answer.avps.add(avp::kServerName, subscriber->scscf_name);
  return answer;
}

// TS 29.228 V17.1.0 Table 6.1.3.1
std::optional<Hss::Deregistration> Hss::deregister(std::string_view private_identity,
                                                   uint32_t reason_code,
                                                   std::string_view reason_info) {
  Subscriber* subscriber = find_private(private_identity);
  if (subscriber == nullptr || subscriber->state != Subscriber::State::registered) {
    return std::nullopt;
  }
  Deregistration deregistration;
  deregistration.scscf_host = subscriber->scscf_host;
  deregistration.avps.add(avp::kUserName, subscriber->private_identity);
  for (const PublicIdentity& identity : subscriber->identities) {
    deregistration.avps.add(avp::kPublicIdentity, identity.uri);
  }
  AvpList reason;
  reason.add(avp::kReasonCode, reason_code);
  if (!reason_info.empty()) reason.add(avp::kReasonInfo, reason_info);
  deregistration.avps.add(avp::kDeregistrationReason, reason);
  clear_registration(*subscriber);
  return deregistration;
}

}  // namespace gstack::fake_diameter
