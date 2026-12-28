// Requirements: UR-STG-4, UR-RES-11, UR-ALG-9
#pragma once

#include "detail/bag_recorder_testing.hpp"

#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace slideio::processor::detail {

/// Reads an operation's parameter bag strictly. Each getter returns the
/// fallback when the key is absent and marks the key as read; a present key of
/// the wrong type throws InvalidArgumentError. finish() throws for any key
/// never read, so a misspelt key is refused rather than replayed as a default.
/// Every message names the operation and the key, never a value. The bag must
/// outlive the reader and stay unchanged while it is used.
class BagReader {
public:
    BagReader(const char* operationName, const OperationParameters& parameters);

    /// Whether the bag holds @p key, without reading it: for a key that is
    /// absent by default, whose value no fallback can stand for. A getter must
    /// still read it.
    bool contains(const char* key) const;

    /// A double key. An integer value of magnitude at most 2^53, which a double
    /// holds exactly, is accepted as that double; a larger one throws as a
    /// value of the wrong type does.
    double getDouble(const char* key, double fallback);
    int64_t getInt(const char* key, int64_t fallback);
    bool getBool(const char* key, bool fallback);
    /// The stored text, valid while the bag is unchanged.
    const char* getString(const char* key, const char* fallback);

    /// An array-of-double key: returns false, leaving @p out untouched, when the
    /// key is absent; otherwise fills @p out with its elements (possibly none).
    /// A key of another type throws InvalidArgumentError.
    bool getDoubleArray(const char* key, std::vector<double>& out);

    /// An array-of-string key, read as getDoubleArray() reads its own type. An
    /// empty array has no element type, so either getter accepts it.
    bool getStringArray(const char* key, std::vector<std::string>& out);

    /// A string key holding one of @p count enumerator spellings; the result is
    /// the enumerator whose index the matching spelling has. Any other text
    /// throws InvalidArgumentError.
    template <typename E>
    E getEnum(const char* key, E fallback, const char* const* spellings, int32_t count) {
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
        recordBagReadForTesting(key, spellings[static_cast<int32_t>(fallback)]);
#endif
        const char* text = readString(key, nullptr);
        if (text == nullptr) {
            return fallback;
        }
        for (int32_t i = 0; i < count; ++i) {
            if (std::strcmp(text, spellings[i]) == 0) {
                return static_cast<E>(i);
            }
        }
        throwBadValue(key, "is not one of its accepted spellings");
    }

    /// Throws InvalidArgumentError naming the first key no getter has read.
    void finish() const;

    /// Throws InvalidArgumentError "<operation>: parameter '<key>' <problem>".
    [[noreturn]] void throwBadValue(const char* key, const char* problem) const;

private:
    /// Marks @p key read; returns whether the bag holds it.
    bool markRead(const char* key);
    /// getString() without the test recording, for getEnum(), which records its own fallback.
    const char* readString(const char* key, const char* fallback);

    std::string operation_;
    const OperationParameters& parameters_;
    std::vector<std::string> keys_;
    std::vector<bool> read_;
};

} // namespace slideio::processor::detail
