// Requirements: UR-STG-1, UR-SEG-11, UR-SEG-21, UR-RES-21
// Test-only: a slide file SlideIO opens, and a temporary directory that removes itself.
#pragma once

#include <slideio/processor/core/data_type.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace slideio::processor::testing_support {

// Writes an 8-bit, 3-sample (RGB), tiled TIFF of width x height to `file`, through
// libtiff, and returns `file`. Pixel values are a deterministic gradient. Throws
// std::runtime_error when libtiff cannot write the file.
// `dotsPerInch` > 0 also writes the resolution tags (X, Y, RESUNIT_INCH), so SlideIO reports a
// pixel size of 25400 / dotsPerInch micrometres; 0 writes none.
std::filesystem::path writeTestSlide(const std::filesystem::path& file, int32_t width, int32_t height,
                                     double dotsPerInch = 0);

// Writes the same TIFF form as writeTestSlide: a white slide with nine dark discs of
// radius 20 on a 3x3 grid, their centres at 1/6, 3/6 and 5/6 of each side. Colour
// conversion to grey, an inverted fixed threshold and connected components find
// exactly nine objects in it, given a slide large enough to hold the discs apart.
// `levels` > 1 appends reduced-resolution pages, each half the size of the one before, and an
// Aperio-style description; name the file `*.svs` and the SVS driver exposes the pages as
// pyramid levels (any other extension opens one level). `dotsPerInch` is as for writeTestSlide.
std::filesystem::path writeBlobSlide(const std::filesystem::path& file, int32_t width, int32_t height,
                                     int32_t levels = 1, double dotsPerInch = 0);

// A blob slide (one level) with three bright dots inside each of the first two discs of its top row, and
// none in the other seven. A dot is a square of 3 x 3 pixels of grey 100 on the disc's 20, so a threshold
// at 128 still takes each disc whole; the centres lie at (0, -8), (-8, 6) and (8, 6) from the disc's.
std::filesystem::path writeDottedBlobSlide(const std::filesystem::path& file, int32_t width, int32_t height);

// A blob slide whose left half (x < width / 2) is white and whose right half is light grey
// (200), with the nine discs but the middle column of them: three dark discs on the left, three
// on the right. Thresholding above 230 selects the left half alone (its discs are holes, so
// extractHoles = false), and below 128 selects all six discs.
std::filesystem::path writeHalfBlobSlide(const std::filesystem::path& file, int32_t width, int32_t height);

// The column where the white region of writeEdgeBlobSlide ends and the grey begins.
// Deliberately not a multiple of 4, so a level-2 analysis puts the region's edge past it, and chosen so
// that disc D lies inside one 64 px tile of the slide: an object that straddles a tile seam beside the
// mask edge can lose the fragment whose anchor falls outside the mask.
constexpr int64_t kEdgeX = 290;

// An edge column for writeEdgeBlobSlide that puts disc D (centred 3 px past it, radius 20) across
// the 64 px tile seam at x = 320: D spans 285 to 325. The tile beyond the seam holds no pixel of
// the region dilated by a level-2 analysis's half-step, so a restricted run skips it.
constexpr int64_t kEdgeXTruncation = 302;

// A slide with a white region (x < edgeX) beside a grey one (200), and four dark discs of
// radius 20: A centred 25 px inside the edge (150 down), B 60 px outside it, C deep
// inside the white region at (100, 450), and D centred 3 px outside the edge (300 down), in the band
// a level-2 analysis dilates the region by. Thresholding above 230 selects the white region
// (disc A is a hole in it, so extractHoles = false); below 128 selects the discs. `levels` and the
// `*.svs` naming are as for writeBlobSlide. `edgeX` moves the edge, and discs A, B and D with it.
std::filesystem::path writeEdgeBlobSlide(const std::filesystem::path& file, int32_t width, int32_t height,
                                         int32_t levels = 1, int64_t edgeX = kEdgeX);

// The same TIFF form with a grey strip two pixels high on a black slide: rows 4 and 5, x < 150, falling
// from 255 at x = 0 by one per column. Under segment.watershed it has one marker, at x = 0, and with
// a spacing of 8 and unreachedForeground Drop the strip keeps 18 pixels and drops 282 (the width must
// be at least 150 and the height at least 6).
std::filesystem::path writeStripSlide(const std::filesystem::path& file, int32_t width, int32_t height);

// The scene of the refinement tests, bright objects on black, all discs of radius 12: four
// single discs (grey 220) centred at (50 + 100 i, 50); three clumps of two such discs, centres
// 18 apart across, at (50 + 120 i, 200) and (68 + 120 i, 200); and two pale discs (grey 100) at
// (50, 330) and (150, 330). Grey conversion and connected components find nine objects: a single
// or pale disc has an area of about 450, a clump about 830, and plane.0.mean is the disc's grey.
// The width and height must be at least 400.
std::filesystem::path writeClumpSlide(const std::filesystem::path& file, int32_t width, int32_t height);

// Writes an uncompressed one-page TIFF of `channels` equal channels of `type` (an integer type,
// or Float32 or Float64) whose sample at (x, y) is value(x, y); returns `file`. Name it `*.tif`.
// Throws std::runtime_error for another type or when libtiff cannot write the file.
std::filesystem::path writeTestMask(const std::filesystem::path& file, int32_t width, int32_t height, DataType type,
                                    const std::function<int64_t(int64_t, int64_t)>& value, int32_t channels = 1);

// A unique path in the temp directory, not created; remove_all on destruction, so a
// failing test leaves nothing behind.
class TempDirectory {
public:
    TempDirectory();
    ~TempDirectory();
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    const std::filesystem::path& path() const noexcept { return path_; }
    // The path as UTF-8, as the library's `const char*` arguments take it.
    std::string utf8() const { return path_.u8string(); }

private:
    std::filesystem::path path_;
};

} // namespace slideio::processor::testing_support
