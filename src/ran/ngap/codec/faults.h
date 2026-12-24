#pragma once

#include <ngap_Criticality.h>
#include <ngap_ProtocolIE-ID.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "ran/ngap/codec/messages.h"

namespace gstack::ran::ngap {

// The abstract syntax errors of a message, or of the transfer of one PDU session, and what they
// demand: TS 38.413 V17.15.0 10.3.
class Faults {
 public:
  // `criticality` is the one the sender gave to the IE (10.3.4.2).
  void not_understood(ngap_ProtocolIE_ID_t id, ngap_Criticality_t criticality) {
    add(id, static_cast<Criticality>(criticality), IeError::NotUnderstood);
  }
  void missing(ngap_ProtocolIE_ID_t id, Criticality criticality) {
    add(id, criticality, IeError::Missing);
  }
  // Wrong order, too many occurrences, or a conditional IE without its condition (10.3.6)
  void falsely_constructed() noexcept { falsely_constructed_ = true; }

  // None of the functional requests may be executed.
  bool rejected() const noexcept { return falsely_constructed_ || reject_; }
  NgapCause cause() const noexcept {
    if (falsely_constructed_) return cause_of(ProtocolCause::FalselyConstructedMessage);
    return cause_of(rejected() ? ProtocolCause::AbstractSyntaxErrorReject
                               : ProtocolCause::AbstractSyntaxErrorIgnoreAndNotify);
  }
  const std::vector<IeDiagnostic>& reported() const noexcept { return reported_; }
  const std::vector<IeDiagnostic>& ignored() const noexcept { return ignored_; }

 private:
  void add(ngap_ProtocolIE_ID_t id, Criticality criticality, IeError error) {
    if (criticality == Criticality::Reject) reject_ = true;
    auto& list = criticality == Criticality::Ignore ? ignored_ : reported_;
    const IeDiagnostic ie{static_cast<uint16_t>(id), criticality, error};
    // The limit also bounds the search in a message of nothing but unknown IEs.
    if (list.size() < kMaxIeErrors && std::find(list.begin(), list.end(), ie) == list.end()) {
      list.push_back(ie);
    }
  }

  std::vector<IeDiagnostic> reported_, ignored_;  // reject and notify; ignore
  bool reject_ = false, falsely_constructed_ = false;
};

struct MandatoryIe {
  ngap_ProtocolIE_ID_t id;
  Criticality criticality;
};

template <class List>
auto items(const List& list) {
  return std::span(list.list.array, static_cast<size_t>(list.list.count));
}

template <class Container>
bool holds(const Container& container, ngap_ProtocolIE_ID_t id) {
  const auto ies = items(container);
  return std::any_of(ies.begin(), ies.end(), [&](const auto* ie) { return ie->id == id; });
}

// Hands the IEs of a container to `read`, which returns false for an IE that the gNB does not
// support or whose value it cannot use, and collects the errors of 10.3.1. `present` of an IE is
// its place in the object set of the message; `unknown` is that of an IE which is not in the set.
template <class Container, class Present, class Read>
void read_ies(const Container& container, Present unknown,
              const std::vector<MandatoryIe>& mandatory, Faults& faults, Read&& read) {
  std::vector<ngap_ProtocolIE_ID_t> understood;
  int last = 0;
  for (const auto* ie : items(container)) {
    if (ie->value.present != unknown) {
      // Only the IEs of this release count for the order (10.3.6).
      const int place = static_cast<int>(ie->value.present);
      if (place <= last) faults.falsely_constructed();
      last = place;
    }
    if (read(*ie)) {
      understood.push_back(ie->id);
    } else {
      faults.not_understood(ie->id, ie->criticality);
    }
  }
  for (const MandatoryIe& ie : mandatory) {
    if (std::find(understood.begin(), understood.end(), ie.id) != understood.end()) continue;
    if (!holds(container, ie.id)) {
      faults.missing(ie.id, ie.criticality);
    } else if (ie.criticality == Criticality::Reject) {
      // Left out because the sender said so, it is still one the procedure cannot do without.
      faults.not_understood(ie.id, ngap_Criticality_reject);
    }
  }
}

}  // namespace gstack::ran::ngap
