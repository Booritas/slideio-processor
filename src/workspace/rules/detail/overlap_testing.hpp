// Requirements: UR-SPA-4
#pragma once

// A test seam, not API: exported from the engine but declared only here, under src/, so no public
// header carries it. It shows that object.overlap scans an outline of the other layer once for
// many objects, which its results do not tell.

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)

#include <slideio/processor/pipeline/export.hpp>

#include <cstdint>

namespace slideio::processor::detail {

// How many outlines of the other layer the object.overlap rule that compared an object last in this
// process has scanned so far; an outline scanned again counts again.
SLIDEIO_PROCESSOR_ENGINE_EXPORTS int64_t overlapCandidateScansForTesting() noexcept;

} // namespace slideio::processor::detail

#endif  // SLIDEIO_PROCESSOR_TEST_SEAMS
