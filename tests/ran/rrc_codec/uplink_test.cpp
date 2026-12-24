#include "ran/rrc/codec/uplink.h"

#include <gtest/gtest.h>

#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "tests/ran/rrc_codec/support.h"

// Messages of a UE, encoded by pycrate (gen_vectors.py has the values).
namespace gstack::ran::rrc::test {
namespace {

constexpr uint64_t kTmsi = uint64_t{362} << 38 | uint64_t{5} << 32 | 0xDEADBEEF;

template <class Message>
Message ccch(const std::string& name) {
  const Result<UlCcchMessage> decoded = decode_ul_ccch(uplink(name));
  if (!decoded) throw std::runtime_error(name + ": " + decoded.error().message);
  return std::get<Message>(decoded.value());
}
template <class Message>
Message dcch(const std::string& name) {
  const Result<UlDcchMessage> decoded = decode_ul_dcch(uplink(name));
  if (!decoded) throw std::runtime_error(name + ": " + decoded.error().message);
  return std::get<Message>(decoded.value());
}
Bytes nas() {
  Bytes octets(30);
  std::iota(octets.begin(), octets.end(), 0);
  return octets;
}

TEST(RrcUplink, SetupRequest) {
  // 48 bits: the MAC SDU that Msg3 is dimensioned for (2.6)
  EXPECT_EQ(uplink("setup_request_tmsi").size(), 6U);
  const auto tmsi = ccch<SetupRequest>("setup_request_tmsi");
  EXPECT_TRUE(tmsi.has_s_tmsi_part);
  EXPECT_EQ(tmsi.identity, kTmsi & ((uint64_t{1} << 39) - 1));
  EXPECT_EQ(tmsi.cause, EstablishmentCause::MoVoiceCall);
  const auto random = ccch<SetupRequest>("setup_request_random");
  EXPECT_FALSE(random.has_s_tmsi_part);
  EXPECT_EQ(random.identity, 0x7123456789U);
  EXPECT_EQ(random.cause, EstablishmentCause::McsPriorityAccess);
  EXPECT_EQ(ccch<SetupRequest>("setup_request_spare_cause").cause, std::nullopt);
}

TEST(RrcUplink, ReestablishmentRequest) {
  using Cause = ReestablishmentRequest::Cause;
  for (const auto& [name, cause] :
       {std::pair{"reconfigurationFailure", Cause::ReconfigurationFailure},
        std::pair{"handoverFailure", Cause::HandoverFailure},
        std::pair{"otherFailure", Cause::OtherFailure}, std::pair{"spare1", Cause::OtherFailure}}) {
    const auto request =
        ccch<ReestablishmentRequest>(std::string("reestablishment_request_") + name);
    EXPECT_EQ(request.cause, cause) << name;
    EXPECT_EQ(request.c_rnti, 0x4601);
    EXPECT_EQ(request.phys_cell_id, 1007);
    EXPECT_EQ(request.short_mac_i, 0xBEEF);
  }
}

TEST(RrcUplink, ResumeRequest) {
  EXPECT_EQ(ccch<ResumeRequest>("resume_request_mt-Access").cause, EstablishmentCause::MtAccess);
  EXPECT_EQ(ccch<ResumeRequest>("resume_request_mps-PriorityAccess").cause,
            EstablishmentCause::MpsPriorityAccess);
  EXPECT_EQ(ccch<ResumeRequest>("resume_request_rna-Update").cause, std::nullopt);
  EXPECT_EQ(ccch<ResumeRequest>("resume_request_spare1").cause, std::nullopt);
}

TEST(RrcUplink, SetupComplete) {
  const auto minimal = dcch<SetupComplete>("setup_complete_minimal");
  EXPECT_EQ(minimal.transaction, 1);
  EXPECT_EQ(minimal.selected_plmn, 1);
  EXPECT_FALSE(minimal.registered_amf);
  EXPECT_FALSE(minimal.mapped_guami);
  EXPECT_TRUE(minimal.slices.empty());
  EXPECT_EQ(minimal.nas, nas());
  EXPECT_EQ(s_tmsi_of(ccch<SetupRequest>("setup_request_tmsi"), minimal), std::nullopt);

  const auto known = dcch<SetupComplete>("setup_complete_part2");
  ASSERT_TRUE(known.registered_amf);
  EXPECT_FALSE(known.registered_amf->plmn);
  EXPECT_EQ(known.registered_amf->region, 0xAB);
  EXPECT_EQ(known.registered_amf->set, 362);
  EXPECT_EQ(known.registered_amf->pointer, 5);
  EXPECT_FALSE(known.mapped_guami);
  ASSERT_EQ(known.slices.size(), 2U);
  EXPECT_EQ(known.slices[0].sst, 1);
  EXPECT_FALSE(known.slices[0].has_sd);
  EXPECT_EQ(known.slices[1].sst, 2);
  EXPECT_TRUE(known.slices[1].has_sd);
  EXPECT_EQ(known.slices[1].sd, 0xABCDEFU);

  const auto foreign = dcch<SetupComplete>("setup_complete_foreign_amf");
  EXPECT_EQ(foreign.selected_plmn, 2);
  ASSERT_TRUE(foreign.registered_amf && foreign.registered_amf->plmn);
  EXPECT_EQ(foreign.registered_amf->plmn->mcc, 310);
  EXPECT_EQ(foreign.registered_amf->plmn->mnc, 12);
  EXPECT_EQ(foreign.registered_amf->plmn->mnc_digits, 3);
  EXPECT_EQ(foreign.registered_amf->region, 0xFF);
  EXPECT_EQ(foreign.registered_amf->set, 1023);
  EXPECT_EQ(foreign.registered_amf->pointer, 63);
  EXPECT_TRUE(foreign.mapped_guami);

  // The 5G-S-TMSI from two parts, and as a whole whatever the request had
  for (const auto& [request, complete] :
       {std::pair{"setup_request_tmsi", &known}, std::pair{"setup_request_random", &foreign}}) {
    const auto tmsi = s_tmsi_of(ccch<SetupRequest>(request), *complete);
    ASSERT_TRUE(tmsi) << request;
    EXPECT_EQ(tmsi->amf_set, 362);
    EXPECT_EQ(tmsi->amf_pointer, 5);
    EXPECT_EQ(tmsi->tmsi, 0xDEADBEEFU);
  }
  EXPECT_EQ(s_tmsi_of(ccch<SetupRequest>("setup_request_random"), known), std::nullopt);
}

TEST(RrcUplink, Answers) {
  EXPECT_EQ(dcch<ReconfigurationComplete>("rrcReconfigurationComplete").transaction, 0);
  EXPECT_EQ(dcch<ReestablishmentComplete>("rrcReestablishmentComplete").transaction, 1);
  EXPECT_EQ(dcch<SecurityModeComplete>("securityModeComplete").transaction, 2);
  EXPECT_EQ(dcch<SecurityModeFailure>("securityModeFailure").transaction, 3);
  EXPECT_EQ(dcch<ReconfigurationComplete>("reconfiguration_complete_extended").transaction, 3);
  EXPECT_EQ(dcch<UlInformationTransfer>("ul_information_transfer").nas, nas());

  const auto segment = dcch<UlMessageSegment>("message_segment");
  EXPECT_EQ(segment.number, 15);
  EXPECT_TRUE(segment.last);
  EXPECT_EQ(segment.container.size(), 200U);
  EXPECT_EQ(segment.container.back(), 199);
}

TEST(RrcUplink, MessagesTheGnbDoesNotUse) {
  for (const char* name : {"measurement_report", "counter_check_response",
                           "ul_information_transfer_empty", "setup_complete_future"}) {
    const auto decoded = decode_ul_dcch(uplink(name));
    ASSERT_FALSE(decoded) << name;
    EXPECT_EQ(decoded.error().code, Errc::unsupported) << name;
    EXPECT_FALSE(decoded.error().message.empty());
  }
  const auto decoded = decode_ul_ccch(uplink("system_info_request"));
  ASSERT_FALSE(decoded);
  EXPECT_EQ(decoded.error().code, Errc::unsupported);
}

TEST(RrcUplink, BrokenMessages) {
  EXPECT_EQ(decode_ul_ccch({}).error().code, Errc::parse_error);
  EXPECT_EQ(decode_ul_dcch({}).error().code, Errc::parse_error);
  const Bytes whole = uplink("setup_complete_foreign_amf");
  for (size_t size = 1; size < whole.size(); ++size) {
    const auto decoded = decode_ul_dcch(std::span(whole).first(size));
    ASSERT_FALSE(decoded) << size;
    EXPECT_EQ(decoded.error().code, Errc::parse_error) << size;
  }
}

}  // namespace
}  // namespace gstack::ran::rrc::test
