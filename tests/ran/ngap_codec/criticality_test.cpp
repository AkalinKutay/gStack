#include <gtest/gtest.h>

#include <algorithm>
#include <sstream>

#include "tests/ran/ngap_codec/support.h"

// TS 38.413 V17.15.0 10 for faulty messages; tests/vectors/ngap/gen_vectors.py derives what it
// demands from the object sets of the standard.
namespace gstack::ran::ngap {
namespace {

using test::parse_hex;
using test::read_lines;

std::string text(const std::vector<IeDiagnostic>& ies) {
  std::string out;
  for (const IeDiagnostic& ie : ies) {
    out += (out.empty() ? "" : ",") + std::to_string(ie.id) + ":" +
           std::to_string(static_cast<int>(ie.criticality)) + ":" +
           std::to_string(static_cast<int>(ie.error));
  }
  return out.empty() ? "-" : out;
}

struct Outcome {
  bool executed;
  std::string report, cause, ies;
  friend bool operator==(const Outcome&, const Outcome&) = default;
};
std::ostream& operator<<(std::ostream& out, const Outcome& outcome) {
  return out << outcome.executed << " " << outcome.report << " " << outcome.cause << " "
             << outcome.ies;
}

std::string text(const NgapCause& cause) {
  if (cause.group != NgapCause::Group::Protocol) return "not a protocol cause";
  return std::to_string(cause.value);
}

template <class Message>
concept HasFindings = requires(const Message& message) {
  message.findings;
};

// The answer that the message leaves to its procedure
template <class Message>
void describe_answer(const Message& message, Outcome& outcome) {
  if constexpr (HasFindings<Message> && !std::is_same_v<Message, NgResetAcknowledge>) {
    if (!message.findings.ies.empty()) {
      outcome.report = "answer";
      outcome.ies = text(message.findings.ies);
    }
    for (const Findings::Session& session : message.findings.sessions) {
      outcome.report = "session";
      outcome.cause = text(session.cause);
      outcome.ies = text(session.ies);
      // The other one of the two is not touched.
      if constexpr (requires { message.request.sessions; }) {
        ASSERT_EQ(message.request.sessions.size(), 1U);
        EXPECT_NE(message.request.sessions.front().id, session.id);
      }
    }
  }
}

// What the reply says. Its codes must be those of the message it is about.
struct DescribeReply {
  const Received& received;
  Outcome& outcome;

  void operator()(const ErrorIndication& reply) const {
    outcome.report = "error";
    ASSERT_TRUE(reply.cause && reply.diagnostics);
    outcome.cause = text(*reply.cause);
    outcome.ies = text(reply.diagnostics->ies);
    EXPECT_EQ(reply.amf, received.amf_ue_id);
    EXPECT_EQ(reply.ran, received.ran_ue_id);
    EXPECT_EQ(reply.diagnostics->procedure, received.header->procedure);
    EXPECT_EQ(reply.diagnostics->triggering_message, received.header->type);
    EXPECT_EQ(reply.diagnostics->procedure_criticality, received.header->criticality);
  }
  void operator()(const AmfConfigurationUpdateFailure& reply) const { failure(reply); }
  void operator()(const InitialContextSetupFailure& reply) const { failure(reply); }
  void operator()(const UeContextModificationFailure& reply) const { failure(reply); }
  template <class Other>
  void operator()(const Other&) const {
    outcome.report = "not a reply";
  }

  template <class Failure>
  void failure(const Failure& reply) const {
    outcome.report = "failure";
    outcome.cause = text(reply.cause);
    outcome.ies = text(reply.findings.ies);
    if constexpr (requires { reply.ue; }) {
      EXPECT_EQ(reply.ue, (UeIds{*received.amf_ue_id, *received.ran_ue_id}));
    }
  }
};

Outcome outcome_of(const Received& received) {
  Outcome outcome{received.message.has_value(), "none", "-", "-"};
  if (received.message) {
    std::visit([&](const auto& message) { describe_answer(message, outcome); }, *received.message);
  }
  if (received.reply) std::visit(DescribeReply{received, outcome}, *received.reply);
  return outcome;
}

TEST(NgapCriticality, FollowsClause10) {
  const auto lines = read_lines("criticality.txt");
  for (const auto& fields : lines) {
    SCOPED_TRACE(fields.at(0));
    const Received received = decode(parse_hex(fields.at(5)));
    ASSERT_TRUE(received.header);
    EXPECT_EQ(outcome_of(received),
              (Outcome{fields.at(1) == "1", fields.at(2), fields.at(3), fields.at(4)}));
    // Whatever is to be sent can be encoded.
    if (received.reply) {
      const auto octets = encode(*received.reply);
      EXPECT_TRUE(octets) << octets.error().message;
    }
  }
  EXPECT_GE(lines.size(), 800U);
}

}  // namespace
}  // namespace gstack::ran::ngap
