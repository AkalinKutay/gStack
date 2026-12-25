// The cell as RRC runs it: when it is on the air, whom it takes, and paging.

#include <algorithm>
#include <utility>

#include "common/log/log.h"
#include "ran/rrc/cell/paging.h"
#include "ran/rrc/codec/downlink.h"
#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/rrc.h"

namespace gstack::ran::rrc {
namespace {

constexpr uint32_t kCellRetryMs = 1000;
constexpr uint8_t kNoBackoff = 0xFF;
// 160 ms, TS 38.321 V17.15.0 Table 7.2-1: while the AMF is overloaded
constexpr uint8_t kOverloadBackoff = 8;

// ran-protocols.md 2.5: the message is with ran-slot two frames before its paging frame.
constexpr int64_t kPageLead = 2;
constexpr size_t kMaxPagedUes = 1024;

using Cause = EstablishmentCause;

// Those that are turned away last (6.8.5)
bool is_preferred(Cause cause) {
  switch (cause) {
    case Cause::Emergency:
    case Cause::HighPriorityAccess:
    case Cause::MtAccess:
    case Cause::MoVoiceCall:
    case Cause::MoVideoCall:
    case Cause::MpsPriorityAccess:
    case Cause::McsPriorityAccess:
      return true;
    case Cause::MoSignalling:
    case Cause::MoData:
    case Cause::MoSms:
      break;
  }
  return false;
}

// Traffic that the AMF does not want, TS 38.413 V17.15.0 8.7.7.2. action: the order of 9.3.1.105.
bool is_unwanted(uint8_t action, Cause cause) {
  const bool data = cause == Cause::MoData || cause == Cause::MoSms ||
                    cause == Cause::MoVideoCall || cause == Cause::MoVoiceCall;
  switch (action) {
    case 1:
      return data || cause == Cause::MoSignalling;
    case 2:
      return cause != Cause::Emergency && cause != Cause::MtAccess;
    case 3:
      return cause != Cause::HighPriorityAccess && cause != Cause::MpsPriorityAccess &&
             cause != Cause::McsPriorityAccess && cause != Cause::MtAccess;
    default:  // the mildest one, also if the AMF names none
      return data;
  }
}

}  // namespace

// --- On the air -------------------------------------------------------------------------------

// One Start or Stop at a time: the next step follows the CellState.
void Rrc::update_cell() {
  update_admission();
  if (radio_ && amf_up_ && cell_state_ == CellState::Stopped && !cell_retry_.running()) {
    send_system_information();
    write(l2_command(L2Command::Type::StartCell, kNoUe));
    cell_state_ = CellState::Starting;
  } else if (!radio_ && cell_state_ == CellState::Running) {
    write(l2_command(L2Command::Type::StopCell, kNoUe));
    cell_state_ = CellState::Stopping;
    pages_.clear();
    // ran-slot loses all HARQ states and reports nothing (2.12).
    for_each_ue([&](Ue& ue) { on_link_failure(ue, L2Event::RlfCause::RlcMaxRetx); });
  } else if (!radio_) {
    cell_retry_.stop();
  }
}

void Rrc::on_cell_state(const L2Event::Cell& cell) {
  const bool failed = cell_state_ == CellState::Starting && !cell.running;
  cell_state_ = cell.running ? CellState::Running : CellState::Stopped;
  if (failed) {
    GSTACK_LOG(rrc, error, "the cell does not start, error={}", cell.error);
    if (radio_) cell_retry_.start(kCellRetryMs);
  } else {
    GSTACK_LOG(rrc, info, "cell running={}", cell.running);
  }
  update_cell();
}

void Rrc::send_system_information() {
  L2Command mib = l2_command(L2Command::Type::SetMib, kNoUe);
  mib.mib = cell_.phy.ssb.mib;
  write(mib);
  const auto send = [&](uint8_t index, const Result<Bytes>& message) {
    GSTACK_ASSERT(message && "make_cell() has encoded it before");
    BufferPtr sdu = buffer_of(message.value());
    GSTACK_ASSERT(sdu && "pkt_cp has blocks before the cell starts");
    L2Command command = l2_command(L2Command::Type::SetSystemInfo, kNoUe);
    command.system_info = {.index = index,
                           .period_frames = options_.si.period_frames,
                           .window_slots = options_.si.window_slots,
                           .at_next_period = false,
                           .sdu = sdu.release()};
    write(command);
  };
  send(0, encode_sib1(cell_, options_.si));
  if (options_.si.sib2) send(1, encode_si(cell_));
}

// --- Admission --------------------------------------------------------------------------------

// Random access is closed only while there is no AMF: the UEs in the cell need it too (2.6).
void Rrc::update_admission() {
  const L2Command::Admission wanted{
      .ra_enabled = amf_up_, .backoff_index = overload_.active ? kOverloadBackoff : kNoBackoff};
  if (admission_sent_ && admission_sent_->ra_enabled == wanted.ra_enabled &&
      admission_sent_->backoff_index == wanted.backoff_index) {
    return;
  }
  admission_sent_ = wanted;
  L2Command command = l2_command(L2Command::Type::SetAdmission, kNoUe);
  command.admission = wanted;
  write(command);
}

// cause: nullopt is a value of a later release.
bool Rrc::overload_rejects(std::optional<EstablishmentCause> cause) {
  if (!overload_.active || !is_unwanted(overload_.action, cause.value_or(Cause::MoSignalling))) {
    return false;
  }
  if (overload_.reduction_percent == 0) return true;  // none named: all of this traffic
  overload_share_ += overload_.reduction_percent;
  if (overload_share_ < 100) return false;
  overload_share_ -= 100;
  return true;
}

bool Rrc::admits(std::optional<EstablishmentCause> cause) {
  if (!amf_serves_ || !admission_ || cell_state_ != CellState::Running) return false;
  const size_t limit = std::min<size_t>(cell_.phy.max_ue, kMaxUe);
  const size_t reserved = is_preferred(cause.value_or(Cause::MoSignalling)) ? 0 : limit / 16;
  return ue_count() + reserved < limit && !overload_rejects(cause);
}

// --- Paging -----------------------------------------------------------------------------------

int64_t Rrc::frame_now() const {
  const uint32_t slot_samples = cell_.phy.sample_rate_hz / 2000;  // 0.5 ms
  const int64_t slots = slot_count_at(ports_.clock.sample_now(), slot_samples);
  return slots >= 0 ? slots / kSlotsPerFrame : -1;
}

void Rrc::page(const PagingRequest& request) {
  size_t waiting = 0;
  bool known = false;
  for (const auto& [frame, ues] : pages_) {
    waiting += ues.size();
    known = known || std::any_of(ues.begin(), ues.end(), [&](const FiveGSTmsi& other) {
              return other.amf_set == request.tmsi.amf_set &&
                     other.amf_pointer == request.tmsi.amf_pointer &&
                     other.tmsi == request.tmsi.tmsi;
            });
  }
  if (known) return;
  if (cell_state_ != CellState::Running || waiting >= kMaxPagedUes) {
    count("rrc_paging_dropped", cell_state_ == CellState::Running ? "full" : "cell");
    return;
  }
  const PagingFrames frames = paging_frames(cell_, request.tmsi, request.cycle_frames);
  // The first frame of the UE that send_pages() still sees in time
  const int64_t earliest = frame_now() + kPageLead + 1;
  int64_t frame = earliest - earliest % frames.cycle_frames + frames.offset;
  if (frame < earliest) frame += frames.cycle_frames;
  // One message per paging occasion; the AMF repeats a request that comes to nothing.
  while (pages_[frame].size() >= kMaxPagingRecords) frame += frames.cycle_frames;
  pages_[frame].push_back(request.tmsi);
}

void Rrc::send_pages() {
  const int64_t now = frame_now();
  while (!pages_.empty() && pages_.begin()->first <= now + kPageLead) {
    const auto next = pages_.extract(pages_.begin());
    const Result<Bytes> message = encode_paging(next.mapped());
    BufferPtr pcch = message ? buffer_of(message.value()) : BufferPtr();
    if (next.key() <= now || !pcch) {
      count("rrc_paging_dropped", pcch ? "late" : "message");
      continue;
    }
    L2Command command = l2_command(L2Command::Type::Page, kNoUe);
    command.page = {.sfn = static_cast<uint16_t>(next.key() % kFrames), .pcch = pcch.release()};
    write(command);
  }
}

}  // namespace gstack::ran::rrc
