#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "phy/api/messages.h"
#include "phy/ldpc/decoder.h"
#include "phy/ldpc/ul_plan.h"
#include "phy/uplink/harq_buffer.h"
#include "phy/uplink/pusch_grant.h"

// PUSCH behind the front end, steps 11 to 14 of phy.md 3.3: rate dematching with HARQ combining in
// l1-ul, the code blocks in the LDPC decoder, and the end of the TB in l1-ul again. No function
// waits or knows a thread. Once the UCI of all PUSCHs of the slot is out, for every one that
// PuschReceiver has found Present:
//
//   slot.tbs.push_back(plan_tb(pdu, grant, harq))       then ready_ns; plan_ul()
//   HarqRecord* record = harq.record_for(pdu, grant);   nullptr: no soft buffer, NotProcessed
//   combine(grant, reception.ul_sch(), *record);
//   if (!record->tb) ...                                PoolExhausted: reception.crc as it is
//   describe_job(*record, job);                         then deadline_ns, iteration_limit,
//   decoder.submit(job);                                completion and on_done
//
//   on_done: conclude(job, *record, harq, crc, tb)      crc: a copy of reception.crc
//
// Of two PUSCHs of a slot with the same process only the first one may come here, the other one is
// an InvalidPdu: HarqBuffer::accepts() lets both through as long as the first one has no job.
// A TB that the plan has not accepted, or whose job the decoder has refused, goes to conclude()
// right after describe_job(): it ends with deadline_hit and keeps its LLRs.
namespace gstack::phy {

// What the iteration plan needs to know of a PUSCH, all but ready_ns. harq: as it is before
// record_for(). Also for a slot whose samples are still to come.
[[nodiscard]] GSTACK_RT UlPlanTb plan_tb(const PuschPdu& pdu, const PuschGrant& grant,
                                         const HarqBuffer& harq) noexcept;

// Adds a transmission to the soft buffer of its TB. ul_sch: grant.g_bits LLRs. Code blocks that are
// decoded already are left out.
GSTACK_RT void combine(const PuschGrant& grant, std::span<const int8_t> ul_sch,
                       HarqRecord& record) noexcept;

// Fills in the code blocks still to decode and their code. The rest of the job belongs to the
// caller, who calls this only for a record with a block of tb_ul. The job must stay where it is
// until conclude().
GSTACK_RT void describe_job(HarqRecord& record, LdpcJob& job) noexcept;

// The end of a job (phy.md 4.1): fills in tb_ok, pusch.state, deadline_hit, n_cb, cb_ok_mask and
// ldpc_iterations of crc, checks the CRC of a TB of more than one code block, and closes the record
// if the TB is right or if its process has gone on. Returns true if tb is the TB for an
// RxDataEntry.
[[nodiscard]] GSTACK_RT bool conclude(LdpcJob& job, HarqRecord& record, HarqBuffer& harq,
                                      CrcEntry& crc, BufferRef& tb) noexcept;

}  // namespace gstack::phy
