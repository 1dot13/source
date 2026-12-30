#pragma once

#include <cstdint>
#include <vector>

// Runtime only. BULLET, REAL_OBJECT, SOLDIERTYPE and TacticalStatusType are
// saved by the game. Do not put an owner pointer or a ticket in those records.
enum class AttackWait
{
	Bullet,
	Animation,
	Suppression,
	ThrownObject,
	Explosion,
	WaterDelay,
};

class AttackBusyCount
{
public:
	struct Wait
	{
		AttackWait kind;
		const void* owner;
		unsigned actor;
		int slot;
		bool counted;
	};

	explicit AttackBusyCount(std::uint8_t& visibleCount) : count(visibleCount) {}

	// One live wait per (kind, owner). An attack-to-attack transition
	// transfers the soldier's wait without briefly reaching zero.
	void begin(AttackWait kind, const void* owner, unsigned actor, int slot, bool restored = false)
	{
		for (Wait& wait : active)
		{
			if (wait.kind == kind && wait.owner == owner)
			{
				wait.actor = actor;
				wait.slot = slot;
				if (!restored && !wait.counted)
				{
					// A new action has taken over from a saved action.
					wait.counted = true;
					++owned;
					increment();
				}
				return;
			}
		}

		active.push_back({kind, owner, actor, slot, !restored});
		if (!restored)
		{
			++owned;
			increment();
		}
	}

	// Remove the owner before the caller runs any callbacks. Finalizing an
	// attack can start a new one, including suppression on the same soldier.
	bool finish(AttackWait kind, const void* owner)
	{
		for (Wait& wait : active)
		{
			if (wait.kind == kind && wait.owner == owner)
			{
				const bool counted = wait.counted;
				wait = active.back();
				active.pop_back();
				if (counted)
				{
					--owned;
					decrement();
				}
				// New rounds can finish before the first, restored round.
				// Restored callbacks also wait for one another.
				return (counted || active.empty()) && canFinalize();
			}
		}
		return false;
	}

	// Air raids and multiplayer still use the legacy protocol. A request
	// without an owner must never consume a named wait.
	void beginLegacy() { increment(); }

	bool finishLegacy()
	{
		if (count + overflow > owned)
			decrement();
		return canFinalize();
	}

	// Loading clears the byte while a shot or its animation can still be active.
	// An abort or the last new round must respect the same turn lock.
	bool canFinalize() const
	{
		return count == 0 && !hasPendingAttack();
	}

	// A real-time item use can abandon legacy counts, but live effects
	// still need their own completion callbacks.
	void resetLegacy()
	{
		count = static_cast<std::uint8_t>(owned > UINT8_MAX ? UINT8_MAX : owned);
		overflow = owned - count;
	}

	void reset()
	{
		active.clear();
		count = 0;
		owned = overflow = 0;
	}

	// A saved count can include impact tiles that do not survive loading.
	// Conversely, a bullet can still be in flight after its firing animation
	// ended, or after a previous load cleared the count.
	bool needsLockAfterLoad() const
	{
		return count > 1 ? !active.empty() : hasPendingAttack();
	}

	// Restored effects retain their callbacks without charging new work.
	void resetAfterLoad()
	{
		for (Wait& wait : active)
			wait.counted = false;
		count = 0;
		owned = overflow = 0;
	}

	const std::vector<Wait>& pending() const { return active; }

private:
	bool hasPendingAttack() const
	{
		for (const Wait& wait : active)
		{
			if (wait.kind == AttackWait::Bullet || wait.kind == AttackWait::Animation)
				return true;
		}
		return false;
	}

	// Keep the serialized byte and its zero/nonzero meaning even when
	// more than 255 effects overlap.
	void increment()
	{
		if (count == UINT8_MAX)
			++overflow;
		else
			++count;
	}

	void decrement()
	{
		if (overflow)
			--overflow;
		else if (count)
			--count;
	}

	std::uint8_t& count;
	unsigned owned = 0;
	unsigned overflow = 0;
	std::vector<Wait> active;
};
