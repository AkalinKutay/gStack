#include "phy/processor/control_chain.h"

namespace gstack::phy {

using Request = PhyControlRequest::Type;

bool ControlChain::serve() noexcept {
  bool has_worked = false;
  for (L1Control::Type type{}; rings_.l1_ack.try_pop(type);) {
    finish(type);
    has_worked = true;
  }
  PhyControlRequest request{};
  if (!is_busy_ && ports_.phy_ctl.try_pop(request)) {
    begin(request);
    has_worked = true;
  }
  return has_worked;
}

void ControlChain::begin(const PhyControlRequest& request) noexcept {
  switch (request.type) {
    case Request::Config:
      configure(request.config);
      return;
    case Request::Start:
      start();
      return;
    case Request::Stop:
      stop();
      return;
  }
}

void ControlChain::configure(const ConfigRequest& cell) noexcept {
  if (state_ == State::Running) {
    indications_.respond(MessageId::Config, ErrorCode::InvalidState);
    return;
  }
  if (const uint32_t field = find_invalid_field(cell, options_); field != 0) {
    indications_.error({}, {.message = MessageId::Config,
                            .code = ErrorCode::InvalidConfig,
                            .pdu_type = PduType::ConfigField,
                            .rnti = 0,
                            .pdu = field});
    indications_.respond(MessageId::Config, ErrorCode::InvalidConfig);
    return;
  }
  next_cell_ = &contexts_.build(cell);
  pass({.type = L1Control::Type::Config, .context = next_cell_});
}

void ControlChain::start() noexcept {
  if (state_ != State::Configured) {
    indications_.respond(MessageId::Start, ErrorCode::InvalidState);
    return;
  }
  state_ = State::Running;
  // The ticks begin last: whoever sees a message that they have caused can also see the Start.
  transmitter_.start();
  pass({.type = L1Control::Type::Start, .context = nullptr});
  ports_.running.store(true, std::memory_order_release);
}

void ControlChain::stop() noexcept {
  if (state_ != State::Running) {
    indications_.respond(MessageId::Stop, ErrorCode::InvalidState);
    return;
  }
  state_ = State::Configured;
  ports_.running.store(false, std::memory_order_release);
  transmitter_.stop();
  pass({.type = L1Control::Type::Stop, .context = nullptr});
}

void ControlChain::pass(const L1Control& control) noexcept {
  GSTACK_ASSERT(!is_busy_ && rings_.l1_ctl.try_push(control));
  is_busy_ = true;
  rings_.rx.notify();
}

void ControlChain::finish(L1Control::Type type) noexcept {
  is_busy_ = false;
  switch (type) {
    case L1Control::Type::Config:
      transmitter_.configure(*next_cell_);
      contexts_.commit();
      state_ = State::Configured;
      dl_budget_us_.store(next_cell_->dl_budget_us, std::memory_order_release);
      indications_.respond(MessageId::Config, ErrorCode::Ok);
      return;
    case L1Control::Type::Start:
      indications_.respond(MessageId::Start, ErrorCode::Ok);
      return;
    case L1Control::Type::Stop:
      indications_.respond(MessageId::Stop, ErrorCode::Ok);
      return;
    case L1Control::Type::Step:
      return;
  }
}

}  // namespace gstack::phy
