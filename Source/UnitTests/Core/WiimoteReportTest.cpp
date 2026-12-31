// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Swap.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"
#include "Core/HW/WiimoteEmu/DesiredWiimoteState.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "UICommon/UICommon.h"

using namespace WiimoteCommon;
using WiimoteEmu::Classic;
using WiimoteEmu::DesiredWiimoteState;

namespace
{
class WiimoteReportTest : public testing::Test
{
protected:
  void SetUp() override
  {
    m_directory = File::CreateTempDir();
    ASSERT_FALSE(m_directory.empty());
    m_original_user_path = File::GetUserPath(D_USER_IDX);
    UICommon::SetUserDirectory(m_directory);
    Config::Init();

    m_wiimote = std::make_unique<WiimoteEmu::Wiimote>(0);
    m_wiimote->SetInterruptCallback([this](u8, const u8* data, u32 size) {
      m_reports.emplace_back(data, data + size);
      return m_accept;
    });
    m_wiimote->EventLinked();

    // Let the MotionPlus, attached by default, be removed before the test starts.
    Update(10);
  }

  void TearDown() override
  {
    m_wiimote.reset();
    if (!m_original_user_path.empty())
    {
      Config::Shutdown();
      File::SetUserPath(D_USER_IDX, m_original_user_path);
    }
    if (!m_directory.empty())
      File::DeleteDirRecursively(m_directory);
  }

  template <typename T>
  void Send(const T& payload)
  {
    std::vector<u8> report(1 + sizeof(T));
    report[0] = static_cast<u8>(T::REPORT_ID);
    std::memcpy(report.data() + 1, &payload, sizeof(T));
    m_wiimote->InterruptDataOutput(report.data(), static_cast<u32>(report.size()));
  }

  void SetMode(InputReportID mode, bool continuous = false)
  {
    OutputReportMode report{};
    report.continuous = continuous;
    report.mode = mode;
    Send(report);
  }

  void ReadEeprom(u16 size)
  {
    OutputReportReadData report{};
    const u16 big_endian_size = Common::swap16(size);
    std::memcpy(report.size, &big_endian_size, sizeof(big_endian_size));
    Send(report);
  }

  // Runs some updates and returns how many reports of any kind were sent during them.
  size_t Update(int count = 1)
  {
    const size_t previous_count = m_reports.size();
    for (int i = 0; i < count; ++i)
      m_wiimote->Update(m_state);
    return m_reports.size() - previous_count;
  }

  InputReportID LastReportID() const { return static_cast<InputReportID>(m_reports.back()[0]); }

  // Core buttons follow the report ID in data reports and read replies alike.
  bool IsAHeldInLastReport() const
  {
    ButtonData buttons{};
    std::memcpy(&buttons.hex, &m_reports.back()[1], sizeof(buttons.hex));
    return buttons.a != 0;
  }

  std::string m_directory;
  std::string m_original_user_path;
  std::unique_ptr<WiimoteEmu::Wiimote> m_wiimote;
  DesiredWiimoteState m_state;
  std::vector<std::vector<u8>> m_reports;
  // Whether the host takes the reports. Dropped ones are still listed in m_reports.
  bool m_accept = true;
};

TEST_F(WiimoteReportTest, OnChangeModeAtRestSendsOneReport)
{
  SetMode(InputReportID::ReportCore);
  EXPECT_EQ(Update(), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::ReportCore);
  EXPECT_EQ(Update(200), 0u);
}

TEST_F(WiimoteReportTest, ContinuousModeSendsEveryUpdate)
{
  SetMode(InputReportID::ReportCore, true);
  EXPECT_EQ(Update(200), 200u);
}

TEST_F(WiimoteReportTest, ButtonPressAndReleaseEachSendOne)
{
  SetMode(InputReportID::ReportCore);
  Update();

  m_state.buttons.a = 1;
  EXPECT_EQ(Update(10), 1u);
  EXPECT_TRUE(IsAHeldInLastReport());
  m_state.buttons.a = 0;
  EXPECT_EQ(Update(10), 1u);
  EXPECT_FALSE(IsAHeldInLastReport());
}

TEST_F(WiimoteReportTest, DroppedReleaseIsRetriedUntilAccepted)
{
  SetMode(InputReportID::ReportCore);
  Update();
  m_state.buttons.a = 1;
  Update();
  EXPECT_TRUE(IsAHeldInLastReport());

  m_accept = false;
  m_state.buttons.a = 0;
  EXPECT_EQ(Update(10), 10u);

  m_accept = true;
  EXPECT_EQ(Update(10), 1u);
  EXPECT_FALSE(IsAHeldInLastReport());
}

TEST_F(WiimoteReportTest, ReleaseIsSentAfterReadReplyCarryingItIsDropped)
{
  SetMode(InputReportID::ReportCore);
  Update();

  // Three chunks, the last two carrying the press and then the release.
  ReadEeprom(48);
  m_state.buttons.a = 1;
  Update();
  EXPECT_EQ(LastReportID(), InputReportID::ReadDataReply);
  EXPECT_TRUE(IsAHeldInLastReport());

  m_accept = false;
  m_state.buttons.a = 0;
  EXPECT_EQ(Update(), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::ReadDataReply);

  m_accept = true;
  EXPECT_EQ(Update(10), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::ReportCore);
  EXPECT_FALSE(IsAHeldInLastReport());
}

TEST_F(WiimoteReportTest, AccelerationOnlyMattersWhenReported)
{
  SetMode(InputReportID::ReportCore);
  Update();
  m_state.acceleration.value.x += 4;
  EXPECT_EQ(Update(10), 0u);

  SetMode(InputReportID::ReportCoreAccel);
  Update();
  m_state.acceleration.value.x += 4;
  EXPECT_EQ(Update(10), 1u);
}

TEST_F(WiimoteReportTest, ClassicControllerSendsOnStickChange)
{
  SetMode(InputReportID::ReportCore);
  Update();

  Classic::DataFormat classic{};
  classic.SetLeftStick({32, 32});
  m_state.extension.data = classic;

  // Plugging in sends a status report and disables data reporting until the mode is set again.
  EXPECT_EQ(Update(10), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::Status);

  SetMode(InputReportID::ReportCoreExt8);
  EXPECT_EQ(Update(), 1u);
  EXPECT_EQ(Update(200), 0u);

  classic.SetLeftStick({48, 32});
  m_state.extension.data = classic;
  EXPECT_EQ(Update(10), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::ReportCoreExt8);
}

TEST_F(WiimoteReportTest, ReleaseIsSentAfterPressSeenInReadReply)
{
  SetMode(InputReportID::ReportCore);
  Update();

  // Two chunks: the first is sent at once, the second by the next update in place of data.
  ReadEeprom(32);
  m_state.buttons.a = 1;
  EXPECT_EQ(Update(), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::ReadDataReply);
  EXPECT_TRUE(IsAHeldInLastReport());

  // The data report now equals the last one sent, but the host believes that A is held.
  m_state.buttons.a = 0;
  EXPECT_EQ(Update(10), 1u);
  EXPECT_EQ(LastReportID(), InputReportID::ReportCore);
  EXPECT_FALSE(IsAHeldInLastReport());
}

TEST_F(WiimoteReportTest, InterleavedModeAlternatesEveryUpdate)
{
  SetMode(InputReportID::ReportInterleave1);
  for (int i = 0; i < 10; ++i)
  {
    ASSERT_EQ(Update(), 1u);
    EXPECT_EQ(LastReportID(),
              i % 2 == 0 ? InputReportID::ReportInterleave1 : InputReportID::ReportInterleave2);
  }
}

TEST_F(WiimoteReportTest, SettingTheSameModeAgainSendsOne)
{
  SetMode(InputReportID::ReportCore);
  Update();
  EXPECT_EQ(Update(10), 0u);

  SetMode(InputReportID::ReportCore);
  EXPECT_EQ(Update(10), 1u);
}
}  // namespace
