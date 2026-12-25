#pragma once

#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/ngap/codec/messages.h"
#include "ran/ngap/proc/timer.h"

namespace gstack::ran::ngap {

// A request of the AMF that is not answered yet: what its answer needs besides the result of RRC.
struct Request {
  Findings findings;
  std::vector<PduSessionId> sessions;  // of an initial context setup or a release
  // Of a modification
  std::vector<std::pair<PduSessionId, Qfi>> without_qos, released;
  std::vector<PduSessionId> unchanged;  // asked for nothing but flows without QoS parameters
  // Known without RRC, and sent when the requests before this one are answered
  std::optional<UplinkMessage> answer;
};

inline SessionResult failed_session(PduSessionId id, NgapCause cause) {
  SessionResult result{};
  result.id = id;
  result.cause = cause;
  return result;
}

// What NGAP keeps of a UE between INgap::initial_ue() and context_released().
struct UeContext {
  UeKey key = kNoUe;
  RanUeId ran = 0;
  std::optional<AmfUeId> amf;  // from the first message of the AMF on (8.6.2.2)
  Plmn selected_plmn{};

  // The UE-associated logical NG-connection. Once it has ended nothing is sent for the UE, and RRC
  // has been told to release it.
  bool connected = false;
  bool context = false;  // the AMF has asked for a UE context, and RRC has not refused it

  std::vector<Bytes> early_nas;  // from the UE, while the AMF UE NGAP ID is unknown
  // UE radio capability that came with a DOWNLINK NAS TRANSPORT, until RRC gets it with the context
  // or the UE reports a newer one
  Bytes amf_capability;
  Bytes ue_capability;  // the last one from the UE
  std::map<PduSessionId, std::set<Qfi>> sessions;

  // NGAP has no transaction ID: the AMF takes an answer for that of its oldest request of the
  // procedure. RRC works on them in their order, too, so the first one is always RRC's.
  std::map<Procedure, std::deque<Request>> requests;
  std::optional<Findings> release;  // of the UE CONTEXT RELEASE COMMAND
  Timer release_answer;             // for the UE CONTEXT RELEASE REQUEST of the gNB

  bool waits_for(Procedure procedure) const {
    const auto it = requests.find(procedure);
    return it != requests.end() && !it->second.empty();
  }

  UeIds ids() const noexcept { return {amf.value_or(0), ran}; }  // only with amf
};

}  // namespace gstack::ran::ngap
