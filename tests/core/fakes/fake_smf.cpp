#include "tests/core/fakes/fake_smf.h"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace gstack::core::fakes {
namespace {

// TS 24.007 table 11.2.3.1.1A.1, TS 24.501 table 9.7.2
constexpr uint8_t kEpd5gsm = 0x2E;
constexpr uint8_t kEstablishmentRequest = 0xC1;
constexpr uint8_t kEstablishmentAccept = 0xC2;
constexpr uint8_t kEstablishmentReject = 0xC3;
constexpr uint8_t kReleaseRequest = 0xD1;
constexpr uint8_t kReleaseCommand = 0xD3;
constexpr uint8_t kReleaseComplete = 0xD4;

constexpr Ipv4 kN3Address{0x7F000001};
constexpr uint32_t kFirstTeid = 0x1000;

// 0: no 5GSM message
uint8_t message_type(BytesView n1) { return n1.size() >= 4 && n1[0] == kEpd5gsm ? n1[3] : 0; }

Bytes make_n1(uint8_t pdu_session_id, uint8_t pti, uint8_t type) {
  return {kEpd5gsm, pdu_session_id, pti, type};
}

void remove_flow(std::vector<QosFlow>& flows, Qfi qfi) {
  flows.erase(std::remove_if(flows.begin(), flows.end(),
                             [&](const QosFlow& flow) { return flow.qfi == qfi; }),
              flows.end());
}

}  // namespace

std::optional<SmContextRef> FakeSmf::find(const PduSessionKey& key) const {
  for (const auto& [ref, context] : contexts_) {
    if (context.key == key && !context.gone) {
      return SmContextRef{ref};
    }
  }
  return std::nullopt;
}

const FakeSmf::Context& FakeSmf::context(SmContextRef ref) const {
  const auto it = contexts_.find(ref.value);
  GSTACK_ASSERT(it != contexts_.end() && "no such SM context");
  return it->second;
}

void FakeSmf::release_session(SmContextRef ref, AmfN1N2& amf) {
  const auto it = contexts_.find(ref.value);
  GSTACK_ASSERT(it != contexts_.end() && !it->second.gone && "no such SM context");
  it->second.gone = true;
  core_.post([this, ref, &amf] {
    contexts_.erase(ref.value);
    amf.sm_context_released(ref);
  });
}

N2SetupRequest FakeSmf::setup_request(const Context& context) {
  N2SetupRequest request;
  request.ul = context.ul;
  request.snssai = context.snssai;
  request.session_ambr = {1'000'000'000, 1'000'000'000};
  request.flows = context.flows;
  return request;
}

CreateSmResponse FakeSmf::create_sm_context(const CreateSmContext& request) {
  core_.record("Smf.create_sm_context");
  GSTACK_ASSERT(request.key.pdu_session_id >= 1 && request.key.pdu_session_id <= 15 &&
                "PDU session ID");
  GSTACK_ASSERT(message_type(request.n1) == kEstablishmentRequest &&
                "n1 is not a PDU SESSION ESTABLISHMENT REQUEST");
  for (const auto& [ref, context] : contexts_) {
    GSTACK_ASSERT((context.key != request.key || context.amf_released) &&
                  "release the old context of the PDU session first (replaced)");
  }
  create_calls.push_back({request.key, request.snssai, request.dnn, request.request_type,
                          Bytes(request.n1.begin(), request.n1.end())});
  const uint8_t psi = request.key.pdu_session_id;
  const uint8_t pti = request.n1[2];
  if (rejects_ > 0) {
    --rejects_;
    return {std::nullopt, {make_n1(psi, pti, kEstablishmentReject), std::nullopt, false}};
  }
  const SmContextRef ref{next_ref_++};
  Context context;
  context.key = request.key;
  context.snssai = request.snssai;
  context.dnn = request.dnn.empty() ? "internet" : request.dnn;
  context.flows = default_flows;
  context.ul = {kN3Address, kFirstTeid + ref.value};
  context.pti = pti;
  CreateSmResponse response{
      ref, {make_n1(psi, pti, kEstablishmentAccept), setup_request(context), false}};
  contexts_.emplace(ref.value, std::move(context));
  return response;
}

void FakeSmf::apply_report(Context& context, const N2SmReport& report, SmResponse& response) {
  std::visit(
      [&](const auto& r) {
        using T = std::decay_t<decltype(r)>;
        if constexpr (std::is_same_v<T, N2SetupResponse>) {
          context.dl = r.dl;
          context.established = true;
          for (const FailedFlow& flow : r.failed) {
            remove_flow(context.flows, flow.qfi);
          }
        } else if constexpr (std::is_same_v<T, N2ModifyResponse>) {
          if (r.dl) {
            context.dl = r.dl;
          }
          for (const FailedFlow& flow : r.failed) {
            remove_flow(context.flows, flow.qfi);
          }
        } else if constexpr (std::is_same_v<T, N2Notify>) {
          for (const FailedFlow& flow : r.released) {
            remove_flow(context.flows, flow.qfi);
          }
        } else if constexpr (std::is_same_v<T, N2SetupFailure>) {
          context.dl.reset();
          if (!context.established) {
            // TS 24.501 6.4.1.7 e
            response.n1 = make_n1(context.key.pdu_session_id, context.pti, kEstablishmentReject);
            response.released = true;
          }
        } else if constexpr (std::is_same_v<T, N2NotifyReleased>) {
          context.dl.reset();
        } else if constexpr (std::is_same_v<T, N2ReleaseResponse>) {
          context.dl.reset();
          context.an_released = context.releasing;
        }
      },
      report);
}

void FakeSmf::apply_n1(Context& context, BytesView n1, SmResponse& response) {
  const uint8_t type = message_type(n1);
  if (type == kReleaseRequest) {
    // TS 23.502 4.3.4.2: without an active user plane only the UE has something to release.
    context.releasing = true;
    context.an_released = !context.dl.has_value();
    context.pti = n1[2];
    response.n1 = make_n1(context.key.pdu_session_id, context.pti, kReleaseCommand);
    if (context.dl) {
      response.n2 = N2ReleaseCommand{};
    }
  } else if (type == kReleaseComplete) {
    context.ue_released = context.releasing;
  }
}

SmResponse FakeSmf::update_sm_context(SmContextRef ref, const UpdateSmContext& request) {
  core_.record("Smf.update_sm_context");
  update_calls.push_back({ref, Bytes(request.n1.begin(), request.n1.end()), request.n2, request.up,
                          request.release_cause});
  const auto it = contexts_.find(ref.value);
  GSTACK_ASSERT(it != contexts_.end() && !it->second.amf_released &&
                "the SmContextRef is not valid any more");
  Context& context = it->second;
  SmResponse response;
  if (context.gone) {
    response.released = true;
    return response;
  }
  if (request.n2) {
    apply_report(context, *request.n2, response);
  }
  if (!request.n1.empty()) {
    apply_n1(context, request.n1, response);
  }
  if (request.up == UpAction::activate) {
    response.n2 = setup_request(context);
  } else if (request.up == UpAction::deactivate) {
    context.dl.reset();
    context.last_deactivation = request.release_cause;
    if (request.release_cause == AnReleaseCause::other) {
      context.flows.erase(std::remove_if(context.flows.begin(), context.flows.end(),
                                         [](const QosFlow& flow) { return flow.gbr.has_value(); }),
                          context.flows.end());
    }
  }
  const bool ends = response.released || (context.an_released && context.ue_released);
  if (!answers_.empty()) {
    response = std::move(answers_.front());
    answers_.pop_front();
  }
  response.released = response.released || ends;
  if (response.released) {
    contexts_.erase(it);
  }
  return response;
}

void FakeSmf::release_sm_context(SmContextRef ref, SmReleaseCause cause) {
  core_.record("Smf.release_sm_context");
  release_calls.push_back({ref, cause});
  const auto it = contexts_.find(ref.value);
  GSTACK_ASSERT(it != contexts_.end() && !it->second.amf_released &&
                "the SmContextRef is not valid any more");
  if (it->second.gone) {
    it->second.amf_released = true;
  } else {
    contexts_.erase(it);
  }
}

void FakeSmf::n1n2_failed(SmContextRef ref, N1N2Failure failure) {
  // The context may be gone by now.
  core_.record_event("Smf.n1n2_failed");
  failed_calls.push_back({ref, failure});
}

}  // namespace gstack::core::fakes
