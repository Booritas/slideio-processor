// Requirements: UR-RES-5, UR-STG-14
#pragma once

// An edge sink over no store, for a RuleContext of a test's own: it counts what is asserted.

#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/ids.hpp>

#include <cstdint>

namespace slideio::processor::testing_support {

class NullEdgeSink : public EdgeSink {
public:
    void assertParent(ObjectId, ObjectId) override { ++count_; }
    void assertDerivedFrom(ObjectId, ObjectId) override { ++count_; }
    void flush() override {}
    int64_t assertedCount() const override { return count_; }

private:
    int64_t count_ = 0;
};

} // namespace slideio::processor::testing_support
