// Requirements: UR-ALG-9
#pragma once

// Test seam, not API: exported from the engine but declared only here, under src/, so no
// public header carries it. It lets a test see which keys an operation's parser reads,
// and with which fallbacks, to compare them with the parameters the operation declares.

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)

#include <slideio/processor/pipeline/export.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace slideio::processor::detail {

// One read of a BagReader getter: the key and the fallback it was given, as JSON text.
// The fallback is null for getString(key, nullptr) and for the array getters, and the
// spelling, as a JSON string, for getEnum. An empty fallback, which is no JSON text,
// marks a presence check: contains() was asked for the key.
struct BagRead {
    std::string key;
    std::string fallbackJson;
};

// While a sink is set, every BagReader getter and contains() called on this thread
// append their read to it, whether or not the bag holds the key. Null stops the
// recording. The sink must outlive it.
SLIDEIO_PROCESSOR_ENGINE_EXPORTS void setBagRecorderForTesting(std::vector<BagRead>* sink) noexcept;

// Called by the BagReader getters: append a read to the sink, if one is set. A null
// text is the null fallback.
SLIDEIO_PROCESSOR_ENGINE_EXPORTS void recordBagReadForTesting(const char* key, double fallback);
SLIDEIO_PROCESSOR_ENGINE_EXPORTS void recordBagReadForTesting(const char* key, int64_t fallback);
SLIDEIO_PROCESSOR_ENGINE_EXPORTS void recordBagReadForTesting(const char* key, bool fallback);
SLIDEIO_PROCESSOR_ENGINE_EXPORTS void recordBagReadForTesting(const char* key, const char* fallback);

// Called by BagReader::contains(): appends a presence check to the sink, if one is set.
SLIDEIO_PROCESSOR_ENGINE_EXPORTS void recordBagPresenceCheckForTesting(const char* key);

} // namespace slideio::processor::detail

#endif  // SLIDEIO_PROCESSOR_TEST_SEAMS
