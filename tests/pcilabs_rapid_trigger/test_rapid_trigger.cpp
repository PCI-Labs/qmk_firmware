// SPDX-License-Identifier: GPL-2.0-or-later
#include <gtest/gtest.h>

extern "C" {
#include "keyboards/pcilabs/pcilabs_common/rapid_trigger.h"
}

namespace {

constexpr uint16_t depth(uint16_t hundredths) {
    return hundredths * RT_DEPTH_SCALE;
}

class RapidTrigger {
public:
    RapidTrigger(bool continuous, uint16_t range = 400, uint16_t actuation = 120, uint8_t press = 32,
                 uint8_t release = 32, uint8_t deadzone = 0)
        : config{actuation, press, release, deadzone, continuous}, range(range) {
        rapid_trigger_normalize(&config, range);
    }

    bool sample(uint16_t hundredths) {
        return sample_scaled(depth(hundredths));
    }

    bool sample_scaled(uint16_t sample) {
        return rapid_trigger_step(&state, &config, sample, range);
    }

    rapid_trigger_config_t config;
    rapid_trigger_state_t state{};
    uint16_t range;
};

TEST(PcilabsRapidTrigger, FirstPressUsesAbsolutePointForSlowAndFastStrokes) {
    for (const bool continuous : {false, true}) {
        RapidTrigger slow(continuous);
        for (const uint16_t sample : {0, 119}) EXPECT_FALSE(slow.sample(sample));
        EXPECT_TRUE(slow.sample(120));
        EXPECT_TRUE(slow.sample(120));

        RapidTrigger fast(continuous);
        EXPECT_FALSE(fast.sample(0));
        EXPECT_TRUE(fast.sample(120));
    }
}

TEST(PcilabsRapidTrigger, ContinuousStartsWithARegisteredPress) {
    RapidTrigger key(true);
    EXPECT_FALSE(key.sample(119));
    EXPECT_FALSE(key.sample(50));
    EXPECT_FALSE(key.sample(82));
    EXPECT_TRUE(key.sample(121));
    EXPECT_FALSE(key.sample(50));
    EXPECT_FALSE(key.sample(81));
    EXPECT_TRUE(key.sample(82));
}

TEST(PcilabsRapidTrigger, OrdinaryModeStartsFreshAfterLeavingItsZone) {
    RapidTrigger key(false);
    EXPECT_TRUE(key.sample(120));
    EXPECT_TRUE(key.sample(250));
    EXPECT_FALSE(key.sample(119));
    EXPECT_EQ(key.state.extremum, 0);
    EXPECT_TRUE(key.sample(120));
    EXPECT_TRUE(key.sample(120));
}

TEST(PcilabsRapidTrigger, ContinuousCycleSurvivesTheShallowPairRoutingBand) {
    RapidTrigger key(true, 400, 120, 2, 5);
    EXPECT_TRUE(key.sample(120));
    EXPECT_FALSE(key.sample(15));
    EXPECT_EQ(key.state.phase, RT_RELEASED);
    EXPECT_FALSE(key.sample(11));
    EXPECT_TRUE(key.sample(13));
    EXPECT_FALSE(key.sample(10));
    EXPECT_EQ(key.state.phase, RT_IDLE);
    EXPECT_EQ(key.state.extremum, 0);
    EXPECT_FALSE(key.sample(13));
}

TEST(PcilabsRapidTrigger, OldZeroSettingsCannotRepeatOnAConstantSample) {
    for (const bool continuous : {false, true}) {
        RapidTrigger key(continuous, 400, 0, 0, 0);
        EXPECT_EQ(key.config.actuation, continuous ? 11 : 1);
        EXPECT_EQ(key.config.press, 1);
        EXPECT_EQ(key.config.release, 1);
        EXPECT_FALSE(key.sample(key.config.actuation - 1));
        for (int i = 0; i < 8; ++i) EXPECT_TRUE(key.sample(150));
        EXPECT_FALSE(key.sample(149));
        for (int i = 0; i < 8; ++i) EXPECT_FALSE(key.sample(149));
    }
}

TEST(PcilabsRapidTrigger, AllowsFirstPressAtNominalEndOfEitherSwitch) {
    for (const uint16_t range : {400, 410}) {
        for (const bool continuous : {false, true}) {
            RapidTrigger key(continuous, range, 1023);
            EXPECT_EQ(key.config.actuation, range);
            EXPECT_FALSE(key.sample(range - 1));
            EXPECT_TRUE(key.sample(range));
        }
    }
}

TEST(PcilabsRapidTrigger, BottomOutDoesNotShortenTheRepressDistance) {
    for (const bool continuous : {false, true}) {
        RapidTrigger key(continuous, 400, 120, 30, 5);
        EXPECT_TRUE(key.sample(400));
        EXPECT_FALSE(key.sample(395));
        EXPECT_FALSE(key.sample(400));
        EXPECT_FALSE(key.sample(370));
        EXPECT_FALSE(key.sample(399));
        EXPECT_TRUE(key.sample(400));
    }
}

TEST(PcilabsRapidTrigger, BottomReleaseDistanceRampsThroughTheLastSeventyHundredths) {
    for (const bool continuous : {false, true}) {
        for (const uint16_t range : {400, 410}) {
            for (const uint16_t offset : {0, 35, 70}) {
                RapidTrigger key(continuous, range, 120, 5, 5, 33);
                const uint16_t peak = range - 70 + offset;
                const uint16_t release = depth(5) + depth(28) * offset / 70;
                EXPECT_TRUE(key.sample(peak));
                EXPECT_TRUE(key.sample_scaled(depth(peak) - release + 1));
                EXPECT_FALSE(key.sample_scaled(depth(peak) - release));
            }
        }
    }
}

TEST(PcilabsRapidTrigger, FractionalSamplesAreKeptUntilTheExactMovementThreshold) {
    RapidTrigger key(true, 400, 120, 1, 1);
    EXPECT_FALSE(key.sample_scaled(depth(120) - 1));
    EXPECT_TRUE(key.sample_scaled(depth(120)));
    EXPECT_TRUE(key.sample_scaled(depth(125) + 3));
    EXPECT_TRUE(key.sample_scaled(depth(124) + 4));
    EXPECT_FALSE(key.sample_scaled(depth(124) + 3));
    EXPECT_FALSE(key.sample_scaled(depth(125) + 2));
    EXPECT_TRUE(key.sample_scaled(depth(125) + 3));
}

TEST(PcilabsRapidTrigger, RecoveryDoesNotArmWhileAnEarlyActuationIsHeld) {
    EXPECT_FALSE(rapid_trigger_can_rearm(depth(8), 5));
    EXPECT_FALSE(rapid_trigger_can_rearm(depth(5), 5));
    EXPECT_TRUE(rapid_trigger_can_rearm(depth(5) - 1, 5));
    EXPECT_FALSE(rapid_trigger_can_rearm(depth(11), 120));
    EXPECT_TRUE(rapid_trigger_can_rearm(depth(10), 120));
}

} // namespace
