#include "AttackBusy.h"

#include <gtest/gtest.h>

#include <algorithm>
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

TEST_F(CombatWaits, RestoredShotFinishesOnceInEitherOrder)
{
	for (bool bulletFirst : { false, true })
	{
		count = 2;
		busy.begin(AttackWait::Animation, &soldier, 3, 10, true);
		busy.begin(AttackWait::Bullet, &bullet, 3, 1, true);
		EXPECT_TRUE(busy.needsLockAfterLoad());
		busy.resetAfterLoad();
		EXPECT_EQ(0, count);

		if (bulletFirst)
		{
			EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
			EXPECT_TRUE(busy.finish(AttackWait::Animation, &soldier));
		}
		else
		{
			EXPECT_FALSE(busy.finish(AttackWait::Animation, &soldier));
			EXPECT_TRUE(busy.finish(AttackWait::Bullet, &bullet));
		}
		EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullet));
		EXPECT_FALSE(busy.needsLockAfterLoad());
		EXPECT_EQ(0, count);
	}
}

TEST_F(CombatWaits, LoadedBurstWaitsForItsLastProjectile)
{
	std::array<int, 3> bullets;
	for (int& shot : bullets)
		busy.begin(AttackWait::Bullet, &shot, 3, 0, true);
	busy.resetAfterLoad();
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullets[0]));
	EXPECT_FALSE(busy.finish(AttackWait::Bullet, &bullets[2]));
	EXPECT_TRUE(busy.needsLockAfterLoad());
	EXPECT_EQ(0, count);
	EXPECT_TRUE(busy.finish(AttackWait::Bullet, &bullets[1]));
}

TEST_F(CombatWaits, AResumedBurstFinishesOnceInEveryOrder)
{
	std::array<int, 3> rounds{};
	std::array<unsigned, 4> order{ 0, 1, 2, 3 };
	do
	{
		// Save just after firing the first round. The later two rounds
		// can land before it or before the original animation ends.
		count = 2;
		busy.begin(AttackWait::Animation, &soldier, 3, 10, true);
		busy.begin(AttackWait::Bullet, &rounds[0], 3, 0, true);
		busy.resetAfterLoad();
		busy.begin(AttackWait::Bullet, &rounds[1], 3, 1);
		busy.begin(AttackWait::Bullet, &rounds[2], 3, 2);
		EXPECT_EQ(2, count);

		for (unsigned event : order)
		{
			const bool finished = event == rounds.size()
				? busy.finish(AttackWait::Animation, &soldier)
				: busy.finish(AttackWait::Bullet, &rounds[event]);
			EXPECT_EQ(event == order.back(), finished);
			EXPECT_EQ(finished, busy.canFinalize());
		}
		EXPECT_EQ(0, count);
		EXPECT_FALSE(busy.finish(AttackWait::Bullet, &rounds[0]));
	} while (std::next_permutation(order.begin(), order.end()));
}

TEST_F(CombatWaits, LegacyReleaseCannotEndARestoredShot)
{
	busy.begin(AttackWait::Bullet, &bullet, 3, 0, true);
	busy.resetAfterLoad();
	busy.beginLegacy();
	EXPECT_FALSE(busy.finishLegacy());
	EXPECT_EQ(0, count);
	EXPECT_FALSE(busy.finishLegacy());
	EXPECT_TRUE(busy.finish(AttackWait::Bullet, &bullet));
	EXPECT_TRUE(busy.finishLegacy());
}

TEST_F(CombatWaits, LoadedInputLockRequiresALiveEffect)
{
	count = 2;
	EXPECT_FALSE(busy.needsLockAfterLoad());
	count = 1;
	busy.begin(AttackWait::Bullet, &bullet, 3, 1, true);
	EXPECT_TRUE(busy.needsLockAfterLoad());
	busy.resetAfterLoad();
	EXPECT_TRUE(busy.needsLockAfterLoad());
	EXPECT_TRUE(busy.finish(AttackWait::Bullet, &bullet));
	EXPECT_FALSE(busy.needsLockAfterLoad());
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
