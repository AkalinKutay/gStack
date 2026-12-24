#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/timers.h"
#include "tests/ims/client/transport.h"

namespace gstack::ims_client {

// TS 24.229 V17.19.0, Table 7.7.1, column "value to be applied at the UE".
struct SipTimers {
  std::chrono::milliseconds t1{2000};
  std::chrono::milliseconds t2{16000};
  std::chrono::milliseconds t4{17000};
  std::chrono::milliseconds timeout() const noexcept { return 64 * t1; }  // timers B, F, H, L, M
};

// SIP transactions (RFC 3261, 17; RFC 6026 for a 2xx to INVITE).
class Transactions {
 public:
  // Every response except retransmissions of the same final one; a 2xx to INVITE comes each time,
  // because the caller must repeat its ACK. nullptr: no response, or the message cannot be sent.
  using OnResponse = std::function<void(const SipMessage* response)>;
  // A new request; the flow is the one it came from. ACK to a 2xx comes here too.
  using OnRequest = std::function<void(const SipMessage& request, const Flow& flow)>;
  // Where the response to a request with this topmost Via goes; nothing if it cannot be sent.
  using RouteResponse = std::function<std::optional<Flow>(const Flow& received, const Via& via)>;

  // The peer's address is where every message comes from.
  Transactions(TimerQueue& timers, SipTransport& transport, std::string local_address,
               std::string peer_address, const SipTimers& times, OnRequest on_request,
               RouteResponse route_response);
  ~Transactions();
  Transactions(const Transactions&) = delete;
  Transactions& operator=(const Transactions&) = delete;

  // Adds the Via header. sent_by is the port on which the response is expected with UDP. Returns
  // the branch, which cancel() takes.
  std::string send(SipMessage request, const Flow& flow, uint16_t sent_by, OnResponse on_response);
  // Reports a request that has no way out as send() reports any other failure: later.
  std::string refuse(OnResponse on_response);
  // Sends CANCEL for an INVITE that has a provisional response. Without a final response within
  // 64 * T1 the INVITE fails (RFC 3261, 9.1).
  void cancel(const std::string& invite_branch, std::string_view reason);
  // Outside of a transaction: ACK to a 2xx, one for each time that the 2xx comes.
  void send_ack(SipMessage ack, const Flow& flow, uint16_t sent_by);

  // Answers a request that on_request delivered. Repeats of the request get the last response.
  void respond(const SipMessage& request, const SipMessage& response);
  // Sends the last response again, for a 2xx or a reliable 1xx that waits for its confirmation.
  void repeat_response(const SipMessage& request);

  // Why a message cannot be handled at all, nullptr if it can.
  const char* problem(const SipMessage& message) const;
  void on_message(const SipMessage& message, const Flow& flow);
  void on_broken(const Flow& flow);  // the TCP connection failed

  // Nothing can pass between these ports any more: what waits there fails, repetitions stop.
  void abandon(uint16_t local_port, uint16_t remote_port);

  // The flow of the client transaction that the response belongs to, nullptr if there is none.
  const Flow* flow_of(const SipMessage& response) const;
  // A transaction between these ports still waits for its final message.
  bool uses(uint16_t local_port, uint16_t remote_port) const noexcept;

 private:
  struct ClientTransaction;
  struct ServerTransaction;

  void on_response(const SipMessage& response);
  void on_new_request(const SipMessage& request, const Flow& flow);
  void fail(const std::string& key);
  void retransmit(ClientTransaction& transaction);
  void transmit(ServerTransaction& transaction, const std::string& key);
  std::string via(const Flow& flow, uint16_t sent_by, std::string_view branch) const;

  TimerQueue& timers_;
  SipTransport& transport_;
  std::string local_address_;
  std::string peer_address_;
  SipTimers times_;
  OnRequest on_request_;
  RouteResponse route_response_;
  std::map<std::string, std::unique_ptr<ClientTransaction>> clients_;  // by branch and method
  std::map<std::string, std::unique_ptr<ServerTransaction>> servers_;  // RFC 3261, 17.2.3
};

}  // namespace gstack::ims_client
