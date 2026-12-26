// Requirements: UR-ALG-9
//
// The recorder is apart from bag.cpp because the algorithm tests compile bag.cpp into
// their executable too: both copies then record into the one sink the engine holds.
#include "detail/bag_recorder_testing.hpp"

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace slideio::processor::detail {

namespace {

using JsonWriter = rapidjson::Writer<rapidjson::StringBuffer>;

thread_local std::vector<BagRead>* tSink = nullptr;

template <typename Write>
void append(const char* key, Write&& write) {
    if (tSink == nullptr) {
        return;
    }
    rapidjson::StringBuffer text;
    JsonWriter writer(text);
    write(writer);
    tSink->push_back(BagRead{key, std::string(text.GetString(), text.GetSize())});
}

} // namespace

void setBagRecorderForTesting(std::vector<BagRead>* sink) noexcept { tSink = sink; }

void recordBagReadForTesting(const char* key, double fallback) {
    append(key, [fallback](JsonWriter& writer) { writer.Double(fallback); });
}

void recordBagReadForTesting(const char* key, int64_t fallback) {
    append(key, [fallback](JsonWriter& writer) { writer.Int64(fallback); });
}

void recordBagReadForTesting(const char* key, bool fallback) {
    append(key, [fallback](JsonWriter& writer) { writer.Bool(fallback); });
}

void recordBagReadForTesting(const char* key, const char* fallback) {
    append(key, [fallback](JsonWriter& writer) {
        if (fallback != nullptr) {
            writer.String(fallback);
        } else {
            writer.Null();
        }
    });
}

void recordBagPresenceCheckForTesting(const char* key) {
    append(key, [](JsonWriter&) {});
}

} // namespace slideio::processor::detail

#endif  // SLIDEIO_PROCESSOR_TEST_SEAMS
