/*
  ==============================================================================

	VideoRouteId.h
	Stable runtime IDs for exclusive video destinations (Video monitor out,
	NDI Output, OMT out, …). Cue.outputId and CompositionSurface.outputFilter
	share this allocator so destinations never collide.

  ==============================================================================
*/

#pragma once

#include <atomic>
#include <cstdint>

namespace VideoRouteId
{
	inline uint64_t allocate()
	{
		static std::atomic<uint64_t> next { 1 };
		return next.fetch_add(1, std::memory_order_relaxed);
	}
}
