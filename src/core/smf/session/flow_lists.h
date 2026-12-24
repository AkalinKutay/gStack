#pragma once

#include <algorithm>
#include <utility>
#include <vector>

#include "core/smf/api.h"
#include "core/smf/session/session.h"

namespace gstack::core::smf {

inline bool contains(const FlowList& flows, Qfi qfi) {
  return std::find(flows.begin(), flows.end(), qfi) != flows.end();
}
inline bool contains(const FailedList& flows, Qfi qfi) {
  return std::any_of(flows.begin(), flows.end(),
                     [&](const FailedFlow& flow) { return flow.qfi == qfi; });
}
inline bool contains(const std::vector<Qfi>& flows, Qfi qfi) {
  return std::find(flows.begin(), flows.end(), qfi) != flows.end();
}
inline bool contains(const std::vector<QosFlow>& flows, Qfi qfi) {
  return std::any_of(flows.begin(), flows.end(),
                     [&](const QosFlow& flow) { return flow.qfi == qfi; });
}
template <class List>
inline void remove_flows(std::vector<QosFlow>& flows, const List& removed) {
  std::erase_if(flows, [&](const QosFlow& flow) { return contains(removed, flow.qfi); });
}
inline void put_flows(std::vector<QosFlow>& flows, const std::vector<QosFlow>& changed) {
  for (const QosFlow& flow : changed) {
    const auto it = std::find_if(flows.begin(), flows.end(),
                                 [&](const QosFlow& f) { return f.qfi == flow.qfi; });
    if (it == flows.end()) {
      flows.push_back(flow);
    } else {
      *it = flow;
    }
  }
}

// Puts the operations of an older command in front of those of the next one: the UE works through
// a list in order (TS 24.501 V17.18.1 6.3.2.4). An operation that a later create or remove of the
// same identifier overrides stays out.
template <class List, class Identifier>
inline void prepend(const List& older, List& next, Identifier List::value_type::*id) {
  using Operation = decltype(next.front().operation);
  List all;
  for (const auto& item : older) {
    const bool overridden = std::any_of(next.begin(), next.end(), [&](const auto& later) {
      return later.*id == item.*id &&
             (later.operation == Operation::create || later.operation == Operation::remove);
    });
    if (!overridden) {
      all.push_back(item);
    }
  }
  all.insert(all.end(), next.begin(), next.end());
  next = std::move(all);
}
inline void prepend(const Modification& older, Modification& next) {
  prepend(older.rules, next.rules, &nas::QosRule::id);
  prepend(older.flow_descriptions, next.flow_descriptions, &nas::QosFlowDescription::qfi);
  if (next.pco.empty()) {
    next.pco = older.pco;
  }
}

inline bool concerns_gnb(const Modification& modification) {
  return !modification.add_or_modify.empty() || !modification.release.empty();
}

}  // namespace gstack::core::smf
