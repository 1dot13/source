#include "AttackBusy.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace
{
class CombatWaits : public testing::Test
{
protected:
	std::uint8_t count = 0;
	AttackBusyCount busy{count};
	int soldier = 0;
	int bullet = 0;
};

TEST_F(CombatWaits, RemovingABulletTwiceCannotFinishAnotherAction)
{
	busy.begin(AttackWait::Animation, &soldier, 3, 10);
	busy.begin(AttackWait::Bullet, &bullet, 3, 1);
	EXPECT_EQ(2, count);
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
	EXPECT_EQ(1, count);
	EXPECT_TRUE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_FALSE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_EQ(0, count);
}

TEST_F(CombatWaits, AnimationHandoffDoesNotFinishSuppression)
{
	busy.begin(AttackWait::Animation, &soldier, 3, 10);
	busy.begin(AttackWait::Suppression, &soldier, 3, 2);
	busy.begin(AttackWait::Animation, &soldier, 3, 11);
	ASSERT_EQ(2u, busy.pending().size());
	EXPECT_EQ(11, busy.pending().front().slot);
	EXPECT_EQ(2, count);
	EXPECT_FALSE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_EQ(1, count);
	EXPECT_TRUE(busy.finish(AttackWait::Suppression, &soldier));
}

TEST_F(CombatWaits, FinalizationCanStartAnotherWaitOnTheSameSoldier)
{
	busy.begin(AttackWait::Animation, &soldier, 3, 10);
	ASSERT_TRUE(busy.finish(AttackWait::Animation, &soldier));
	busy.begin(AttackWait::Suppression, &soldier, 3, 2);
	EXPECT_FALSE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_TRUE(busy.finish(AttackWait::Suppression, &soldier));
	EXPECT_EQ(0, count);
}

TEST_F(CombatWaits, DetonationTakesOverBeforeTheRippleEnds)
{
	int ripple, explosion;
	busy.begin(AttackWait::ThrownObject, &bullet, 3, 0);
	busy.begin(AttackWait::WaterDelay, &ripple, 3, 1234);
	EXPECT_FALSE(busy.finish(AttackWait::ThrownObject, &bullet));
	busy.begin(AttackWait::Explosion, &explosion, 3, 0);
	EXPECT_FALSE(busy.finish(AttackWait::WaterDelay, &ripple));
	EXPECT_FALSE(busy.finish(AttackWait::WaterDelay, &ripple));
	EXPECT_TRUE(busy.finish(AttackWait::Explosion, &explosion));
}

TEST_F(CombatWaits, ResetInvalidatesCallbacksWithoutConsumingNewWork)
{
	busy.begin(AttackWait::Bullet, &bullet, 3, 1);
	busy.reset();
	busy.begin(AttackWait::Animation, &soldier, 3, 10);
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
	EXPECT_EQ(1, count);
	EXPECT_TRUE(busy.finish(AttackWait::Animation, &soldier));
}

TEST_F(CombatWaits, LoadRestoresCompletionWithoutChargingNewWork)
{
	count = 2;
	busy.begin(AttackWait::Bullet, &bullet, 3, 1, true);
	EXPECT_EQ(2, count);
	int tile;
	busy.begin(AttackWait::Explosion, &tile, 3, 0);
	busy.resetAfterLoad();
	EXPECT_EQ(0, count);
	busy.begin(AttackWait::Animation, &soldier, 3, 10);
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
	EXPECT_EQ(1, count);
	EXPECT_TRUE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_TRUE(busy.finish(AttackWait::Explosion, &tile));
	EXPECT_FALSE(busy.finish(AttackWait::Explosion, &tile));
	EXPECT_EQ(0, count);
}

TEST_F(CombatWaits, ANewAnimationTakingOverAfterLoadOwnsItsWait)
{
	busy.begin(AttackWait::Animation, &soldier, 3, 10, true);
	EXPECT_EQ(0, count);
	busy.begin(AttackWait::Animation, &soldier, 3, 11);
	EXPECT_EQ(1, count);
	EXPECT_TRUE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_EQ(0, count);
}

TEST_F(CombatWaits, LegacyAndNamedWaitsCannotReleaseEachOther)
{
	busy.beginLegacy();
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
	busy.begin(AttackWait::Animation, &soldier, 3, 10);
	EXPECT_FALSE(busy.finishLegacy());
	EXPECT_FALSE(busy.finishLegacy());
	EXPECT_EQ(1, count);
	EXPECT_TRUE(busy.finish(AttackWait::Animation, &soldier));
	EXPECT_TRUE(busy.finishLegacy());
	EXPECT_EQ(0, count);
}

TEST_F(CombatWaits, LegacyReleaseRespectsOwnershipAtTheByteLimit)
{
	std::array<int, UINT8_MAX> slots;
	for (int& slot : slots)
		busy.begin(AttackWait::Bullet, &slot, 3, 0);

	busy.beginLegacy();
	EXPECT_FALSE(busy.finishLegacy());
	EXPECT_FALSE(busy.finishLegacy());
	EXPECT_EQ(UINT8_MAX, count);
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &slots.back()));
	EXPECT_EQ(UINT8_MAX - 1, count);
}

TEST_F(CombatWaits, AFullBulletPoolCannotWrapTheSavedByte)
{
	std::array<int, 1000> slots;
	for (int& slot : slots)
	{
		busy.begin(AttackWait::Bullet, &slot, 3, 0);
		ASSERT_NE(0, count);
	}
	EXPECT_EQ(UINT8_MAX, count);
	for (std::size_t i = 0; i < slots.size(); ++i)
	{
		const bool last = i + 1 == slots.size();
		ASSERT_EQ(last, busy.finish(AttackWait::Bullet, &slots[i]));
		ASSERT_EQ(last, count == 0);
	}
}
}
