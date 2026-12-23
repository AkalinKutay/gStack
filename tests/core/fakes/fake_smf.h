#pragma once

#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/amf/api.h"
#include "core/smf/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

// SMF for tests of the AMF: contexts with user plane state and the release handshake. Its N1
// messages have the 5GSM header only: EPD, PDU session ID, PTI, message type (TS 24.501 8.3).
class FakeSmf final : public Smf {
 public:
  struct Context {
    PduSessionKey key;
    SNssai snssai;
    std::string dnn;
    std::vector<QosFlow> flows;
    GtpTunnel ul;
    std::optional<GtpTunnel> dl;  // set: the user plane is active
    std::optional<AnReleaseCause> last_deactivation;
    uint8_t pti = 0;
    bool established = false;  // the gNB set the resources up once: the ACCEPT reached the UE
    bool releasing = false;
    bool an_released = false, ue_released = false;  // both parts of the release handshake
    bool gone = false;          // released by the SMF; the event for the AMF is in the queue
    bool amf_released = false;  // and meanwhile released by the AMF as well
  };
  struct CreateCall {
    PduSessionKey key;
    SNssai snssai;
    std::string dnn;
    RequestType request_type = RequestType::initial;
    Bytes n1;
  };
  struct UpdateCall {
    SmContextRef ref;
    Bytes n1;
    std::optional<N2SmReport> n2;
    UpAction up = UpAction::none;
    AnReleaseCause release_cause = AnReleaseCause::other;
  };
  struct ReleaseCall {
    SmContextRef ref;
    SmReleaseCause cause = SmReleaseCause::ue_deregistered;
  };
  struct FailedCall {
    SmContextRef ref;
    N1N2Failure failure = N1N2Failure::paging_no_response;
  };

  explicit FakeSmf(FakeCore& core) : core_(core) {}
  // The next `count` creations are answered with a PDU SESSION ESTABLISHMENT REJECT.
  void reject_next(size_t count = 1) { rejects_ += count; }
  // Replaces the answer to one coming update; the state of the context changes as usual.
  void answer_next_update(SmResponse response) { answers_.push_back(std::move(response)); }
  // The SMF releases a session on its own; the AMF learns it from the event queue.
  void release_session(SmContextRef ref, AmfN1N2& amf);
  // Empty if there is no such context.
  std::optional<SmContextRef> find(const PduSessionKey& key) const;
  const Context& context(SmContextRef ref) const;
  size_t context_count() const noexcept { return contexts_.size(); }

  CreateSmResponse create_sm_context(const CreateSmContext& request) override;
  SmResponse update_sm_context(SmContextRef ref, const UpdateSmContext& request) override;
  void release_sm_context(SmContextRef ref, SmReleaseCause cause) override;
  void n1n2_failed(SmContextRef ref, N1N2Failure failure) override;

  // Flows of new sessions; the default is QFI 1, 5QI 9.
  std::vector<QosFlow> default_flows = {{1, 9, {8, false, false}, std::nullopt}};
  std::vector<CreateCall> create_calls;
  std::vector<UpdateCall> update_calls;
  std::vector<ReleaseCall> release_calls;
  std::vector<FailedCall> failed_calls;

 private:
  static N2SetupRequest setup_request(const Context& context);
  static void apply_report(Context& context, const N2SmReport& report, SmResponse& response);
  static void apply_n1(Context& context, BytesView n1, SmResponse& response);

  FakeCore& core_;
  std::map<uint32_t, Context> contexts_;
  std::deque<SmResponse> answers_;
  size_t rejects_ = 0;
  uint32_t next_ref_ = 1;
};

}  // namespace gstack::core::fakes
