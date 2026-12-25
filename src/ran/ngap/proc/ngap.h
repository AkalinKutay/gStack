#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/sctp/transport.h"
#include "ran/api/config.h"
#include "ran/api/interfaces.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/ngap/codec/codec.h"
#include "ran/ngap/codec/messages.h"
#include "ran/ngap/proc/timer.h"
#include "ran/ngap/proc/ue_context.h"

// Clauses without a document are those of TS 38.413 V17.15.0.
namespace gstack::ran::ngap {

// For what the AMF has to answer (ran-protocols.md 7.1)
inline constexpr uint64_t kAnswerLimitUs = 10'000'000;
// The request does not fit the state of the gNB (10.4).
inline constexpr NgapCause kIncompatible =
    cause_of(ProtocolCause::MessageNotCompatibleWithReceiverState);

// N2 of the gNB (ran-protocols.md 7.1, 7.2): the association with the AMF, which it sets up again
// after every loss, the procedures, and the NGAP identifiers of the UEs. Runs in ran-cp.
class Ngap final : public INgap, private ISctpHandler {
 public:
  // `watch` gets the descriptor of every new association, for the level-triggered epoll of ran-cp.
  // A descriptor that is closed leaves the epoll set by itself.
  Ngap(const CellConfig& cell, const NgapConfig& config, std::function<void(int fd)> watch);
  Ngap(const Ngap&) = delete;
  Ngap& operator=(const Ngap&) = delete;
  ~Ngap() override = default;

  void set_rrc(IRrc* rrc) noexcept { rrc_ = rrc; }  // before the first tick()

  // On EPOLLIN, EPOLLERR and EPOLLHUP of the descriptor.
  void on_readable();
  // Connects, supervises the answers of the AMF, and tells RRC what its own calls have led to:
  // on_ngap() is never called from inside them.
  void tick(uint64_t now_us);

  void initial_ue(const InitialUeInfo& info) override;
  void uplink_nas(UeKey key, std::span<const uint8_t> nas) override;
  void nas_not_delivered(UeKey key, std::span<const uint8_t> nas, NgapCause cause) override;
  void radio_capability(UeKey key, std::span<const uint8_t> container) override;
  void capability_check_result(UeKey key, bool ims_voice_supported) override;
  void context_setup_result(const ContextSetupResult& result) override;
  void context_modification_result(const ContextModificationResult& result) override;
  void session_setup_result(const SessionSetupResult& result) override;
  void session_modify_result(const SessionModifyResult& result) override;
  void session_release_result(const SessionReleaseResult& result) override;
  void session_notify(const SessionNotify& notify) override;
  void request_release(UeKey key, NgapCause cause, std::span<const PduSessionId> active) override;
  void context_released(UeKey key, std::span<const PduSessionId> released) override;

 private:
  enum class State : uint8_t {
    Down,        // until timer_ ends
    Connecting,  // SCTP gives up by itself
    Setup,       // NG SETUP REQUEST sent; timer_ limits the wait
    Ready
  };
  struct Reset {               // NG RESET of the AMF that is not acknowledged yet
    std::vector<RanUeId> ues;  // which RRC still has to release
    NgResetAcknowledge answer;
  };
  struct Addressee {
    UeContext* ue = nullptr;         // null: the message is not about a UE that is known
    std::optional<NgapCause> error;  // AP ID error (10.6)
  };
  // Why a message is not carried out (10.4); nullopt: it is.
  using Refusal = std::optional<NgapCause>;

  // The association
  void on_connected(uint16_t streams) override;
  void on_message(uint16_t stream, uint32_t ppid, std::span<const uint8_t> pdu) override;
  void on_closed() override;
  void connect();
  // Closes the association; the next attempt is at least wait_s away.
  void lose(uint64_t wait_s = 0);
  void retry_later(uint64_t wait_s);
  void end_connections();  // of all UEs, together with the association
  // False: the message has ended the association.
  bool send(uint16_t stream, const UplinkMessage& message);
  // With the identifiers that the UE has now. A message that is not encoded ends the connection of
  // this UE only.
  void send(UeContext& ue, UplinkMessage message);
  bool transmit(uint16_t stream, const UplinkMessage& message, const Bytes& pdu);
  uint16_t stream_of(RanUeId ran) const noexcept;

  // Answers to the requests of the AMF for a UE, in the order of the requests of a procedure.
  // take() has the oldest one, for the result of RRC; answer() sends what belongs to it and then
  // the answers that have waited for it. answer_in_turn() is for an answer that needs no RRC.
  static Request take(UeContext& ue, Procedure procedure);
  void answer(UeContext& ue, Procedure procedure, UplinkMessage message);
  void answer_in_turn(UeContext& ue, Procedure procedure, UplinkMessage message);

  // To RRC, in this order. flush() must not run inside a call of RRC.
  template <class Message>
  void tell(UeKey ue, Message&& message) {
    // Made in its place: there is no other copy of K_gNB to wipe.
    NgapToRrc& entry = to_rrc_.emplace_back();
    entry.ue = ue;
    entry.msg.emplace<std::remove_cvref_t<Message>>(std::forward<Message>(message));
  }
  void flush();

  // Messages of the AMF
  void receive(Received& received);
  template <class Message>
  Refusal dispatch(UeContext* ue, Message& message);
  template <class Message>
  UplinkMessage refuse(const Message& message, NgapCause cause, const Received::Header& header);
  Addressee identify(const Received& received);
  void on_ap_id_error(const Received& received, NgapCause cause);

  void handle(const NgSetupResponse& message);
  void handle(const NgSetupFailure& message);
  void handle(const NgResetAcknowledge& message);
  void handle(const ErrorIndication& message);
  Refusal handle(const AmfConfigurationUpdate& message);
  Refusal handle(const NgReset& message);
  Refusal handle(const AmfStatusIndication& message);
  Refusal handle(const OverloadStart& message);
  Refusal handle(const OverloadStop& message);
  Refusal handle(const Paging& message);
  Refusal handle(UeContext& ue, DownlinkNasTransport& message);
  Refusal handle(UeContext& ue, InitialContextSetupRequest& message);
  Refusal handle(UeContext& ue, UeContextReleaseCommand& message);
  Refusal handle(UeContext& ue, UeContextModificationRequest& message);
  Refusal handle(UeContext& ue, PduSessionResourceSetupRequest& message);
  Refusal handle(UeContext& ue, PduSessionResourceReleaseCommand& message);
  Refusal handle(UeContext& ue, PduSessionResourceModifyRequest& message);
  Refusal handle(UeContext& ue, UeRadioCapabilityCheckRequest& message);

  bool serves_cell(const std::vector<PlmnSlices>& plmns) const;
  void tell_availability();

  // UEs
  UeContext* find(UeKey key) noexcept;
  UeContext& at(UeKey key);
  template <class Predicate>
  UeContext* find_connected(Predicate&& predicate) {
    for (std::optional<UeContext>& ue : ues_) {
      if (ue && ue->connected && predicate(*ue)) return &*ue;
    }
    return nullptr;
  }
  Location location(const UeContext& ue) const noexcept;
  // Ends the connection of the UE without the AMF and has RRC release it.
  void release_locally(UeContext& ue, NgapCause cause);
  // The same for a connection that the AMF may still have.
  void abandon(UeContext& ue, NgapCause cause);

  const std::string local_address_, amf_address_;
  const uint16_t amf_port_;
  const std::function<void(int fd)> watch_;
  IRrc* rrc_ = nullptr;

  // Of the cell
  const NgSetupRequest setup_;
  const uint64_t nr_cell_identity_;
  const uint32_t tac_;

  State state_ = State::Down;
  Timer timer_;
  uint64_t interval_s_;  // before the next attempt to connect
  std::unique_ptr<ISctpTransport> transport_;
  uint16_t streams_ = 0;

  // Of the AMF, from NG Setup on
  std::vector<Guami> guamis_;
  std::vector<PlmnSlices> plmns_;
  bool overloaded_ = false;

  std::array<std::optional<UeContext>, kMaxUe> ues_;
  uint32_t allocated_ = 0;  // RAN UE NGAP IDs
  std::deque<Reset> resets_;
  std::deque<NgapToRrc> to_rrc_;
};

}  // namespace gstack::ran::ngap
