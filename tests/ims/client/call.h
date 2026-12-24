#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/events.h"
#include "tests/ims/client/media.h"
#include "tests/ims/client/sdp.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/timers.h"
#include "tests/ims/client/user_agent.h"

namespace gstack::ims_client {

// One voice call (TS 24.229 V17.19.0, 5.1.3 to 5.1.5 and 6.1) with reliable provisional responses
// (RFC 3262) and QoS preconditions (RFC 3312). An INVITE without an SDP offer is refused.
class Call : public std::enable_shared_from_this<Call> {
 public:
  struct Context {
    const UserAgent& agent;
    TimerQueue& timers;
    const EventLog& events;
    const OpenMedia& open_media;
  };
  struct Options {
    bool video = false;  // offers a video line too, which the network is expected to refuse
    std::optional<bool> preconditions;  // default: configuration
  };

  Call(const Context& context, int64_t id);

  Result<void> dial(const std::string& uri, const Options& options);
  void receive(const SipMessage& invite);

  // What the user or the network under the UE does. An error means: not possible now.
  Result<void> answer();
  Result<void> reject(int status);
  Result<void> hang_up();
  Result<void> change_direction(Direction direction);  // hold, resume
  Result<void> report_resources();                     // the dedicated QoS flow is there
  Result<void> report_media() const;

  void abandon();  // the registration is gone; nothing can be sent any more

  bool owns(const SipMessage& request) const;  // request in this dialog, or CANCEL of the INVITE
  void on_request(const SipMessage& request);
  bool ended() const noexcept { return state_ == State::ended; }
  int64_t id() const noexcept { return id_; }

 private:
  enum class State : uint8_t {
    setup,  // until the called side rings
    ringing,
    accepted,  // called side: 200 sent, no ACK yet
    established,
    closing,  // BYE sent
    ended
  };
  // An early or confirmed dialog with its offer/answer state. A forked INVITE makes several.
  struct Leg {
    Dialog dialog;
    std::optional<SessionDescription> remote;
    ChosenCodec codec;
    std::vector<PayloadType> agreed;  // the codec and telephone-event, with the numbers in use
    bool preconditions = false;       // in use on this dialog
    bool remote_ready = false;
    uint32_t last_rseq = 0;
    bool acknowledged = false;  // the reliable 1xx with the answer has its PRACK and 200
    bool confirmed = false;     // our resources are reported to the called side
  };

  // Calling side.
  void on_invite_response(const SipMessage* response);
  void on_provisional(const SipMessage& response, Leg& leg);
  void on_accepted(const SipMessage& response);
  Leg& leg_for(const SipMessage& response);
  bool take_answer(const SipMessage& response, Leg& leg);
  void send_prack(Leg& leg, uint32_t rseq, uint32_t cseq, bool of_invite);
  void confirm_resources(Leg& leg);

  // Called side.
  void on_prack(const SipMessage& request, Leg& leg);
  void on_cancel(const SipMessage& request);
  void on_ack(const SipMessage& request);
  void alert_if_ready();
  void send_reliably(SipMessage response);
  void refuse(const SipMessage& invite, int status, std::string_view reason, bool with_codecs);
  SipMessage invite_response(int status, std::string_view reason) const;

  // Both sides, after the first offer/answer.
  void on_offer(const SipMessage& request, Leg& leg);  // UPDATE, re-INVITE or PRACK
  void on_reoffer_response(const SipMessage* response, Leg& leg, bool invite, uint32_t cseq);
  void on_bye(const SipMessage& request, const Leg& leg);

  void reserve_resources();
  void resources_ready();
  void repeat_until_confirmed(void (Call::*on_timeout)());
  void repeat_response();
  void no_prack();
  void no_ack();
  void send_reoffer(std::string_view method, Leg& leg, Direction direction);
  void send_bye(int cause, std::string_view text);
  void add_contact(SipMessage& message) const;
  SessionDescription describe(const Leg& leg, Direction direction);
  bool agree(const SessionDescription& remote, Leg& leg);
  void start_media(bool send);
  void establish();
  void end(std::string_view by, int status, const std::string& reason);
  std::vector<PayloadType> offered_types() const;
  const ClientConfig& config() const { return context_.agent.config(); }

  Context context_;
  int64_t id_;
  bool caller_ = false;
  State state_ = State::setup;
  std::deque<Leg> legs_;   // references stay valid
  Leg* active_ = nullptr;  // the leg that carries the call
  std::unique_ptr<Media> media_;
  uint64_t session_id_;
  uint64_t session_version_ = 0;
  Direction direction_ = Direction::sendrecv;  // what this side wants
  bool local_ready_ = false;

  // Calling side.
  std::string invite_branch_;
  uint32_t invite_cseq_ = 0;
  bool offered_preconditions_ = false;
  bool provisional_ = false;
  bool cancelled_ = false;

  // Called side: the INVITE or re-INVITE that is being answered.
  std::optional<SipMessage> invite_;
  bool reliable_ = false;         // the 183 with the answer
  bool always_reliable_ = false;  // the caller requires it of every 1xx
  bool awaiting_prack_ = false;   // for the response with this number
  uint32_t rseq_ = 0;

  bool offering_ = false;  // our UPDATE or re-INVITE waits for its answer
  std::optional<Direction> requested_direction_;

  std::chrono::milliseconds repeat_interval_{0};
  Timer repeat_;
  Timer give_up_;
  Timer reservation_;
  Timer pick_up_;
};

}  // namespace gstack::ims_client
