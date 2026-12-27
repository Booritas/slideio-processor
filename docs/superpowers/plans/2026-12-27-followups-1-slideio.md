# Follow-ups plan 1: SlideIO SamplesPerPixel default

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** SlideIO reads a TIFF directory that lacks the `SamplesPerPixel` tag as one sample per pixel, so a greyscale TIFF written by Pillow with its defaults opens with one channel.

**Architecture:** One line in SlideIO's TIFF directory scanner changes from a plain tag read to libtiff's defaulted read; one regression test writes such a TIFF, scans it and opens it through the public API.

**Tech Stack:** C++17, libtiff (namespaced `libtiff::` inside SlideIO), gtest, `install.py` (Conan + CMake), MSVC locally.

**Spec:** `D:/Projects/slideio/slideio-processor/docs/superpowers/specs/2026-12-27-phase0-followups-design.md`, Part A.

## Global Constraints

- Repository: `D:/Projects/slideio/slideio` (SlideIO, `origin` = `git@github.com-personal:Booritas/slideio.git`). Branch `fix/tiff-samples-per-pixel-default` from `master` (1ddadb4c).
- Build: `python install.py -a build-only -c release` (the `build/` tree with Conan already configured exists; if CMake complains, run `python install.py -a configure-only -c release` first, and `-a conan -c release` before that only if the Conan generators are missing). Test: `./run-tests.sh release` from the repository root. One build or test run at a time; never alongside the processor's or the bindings' suites.
- The test executable is `slideio_tests` (`src/tests/main/CMakeLists.txt`); `SLIDEIO_IMAGES_PATH=d:\Projects\slideio\images\images` for tests that need images (this plan's test needs none).
- No behaviour change for a TIFF that carries the tag. `drivers/ndpi/ndpitifftools.cpp` keeps its own fallback and is not touched.
- Commit messages in SlideIO's style: imperative, one line, no prefix convention required (recent: "ImageDriverManager: guard initialize() with call_once").

## Review Focus

1. A TIFF without `SamplesPerPixel` but with `PlanarConfig` separate and 3 bits-per-sample entries: the defaulted read still returns 1; the scanner must not divide by or index with 0 anywhere else (`dir.channels` is used at `tifftools.cpp` ~677, 719, 744-760). Test: the regression test reads the raster back (`readStripedDir`) and checks its size and type.
2. A TIFF with the tag set to 0 explicitly: unchanged (still 0, still refused downstream). No test; out of scope.
3. A multi-directory TIFF where only a later directory lacks the tag: `scanTiffDir` is per directory, so each gets the default. Covered by the regression test's single directory; no extra test.
4. The processor's label-mask import opens the mask through `openSlide(path, "")`, which routes a plain `.tif` to the GDAL-named driver and `SmallTiffWrapper`: the test opens the file that way too and asserts one channel (Task 1, Step 1, second assertion).
5. SlideIO's CI runs only a filtered subset of `slideio_tests` (`FileReader.*`, `ContextPool.*`, `GDALTiffPyramid.*`), so the new test runs locally only; the step that runs it must show its own PASS line.

---

### Task 1: Default SamplesPerPixel to 1

**Files:**
- Modify: `src/slideio/imagetools/tifftools.cpp:517-521` (the `dirchnls` read in `scanTiffDirTags`/`scanTiffDir`)
- Test: `src/tests/main/test_tifftools.cpp` (append after the last `TEST(TiffTools, ...)`)

**Interfaces:**
- Consumes: `slideio::TiffTools::scanTiffDir(libtiff::TIFF*, int dirIndex, int64 dirOffset, TiffDirectory& dir)`, `slideio::TIFFKeeper(const std::string& path, bool readOnly = true)`, `slideio::TempFile("tif")` with `getPath()`, `slideio::openSlide(const std::string& path, const std::string& driver)` → `std::shared_ptr<slideio::Slide>` with `getScene(0)->getNumChannels()`.
- Produces: nothing new; `TiffDirectory::channels == 1` for a directory without the tag.

- [ ] **Step 1: Write the failing test**

Append to `src/tests/main/test_tifftools.cpp` (it already includes `tifftools.hpp`, `tiffkeeper.hpp`, `tempfile.hpp`, `libtiff.hpp`; add `#include "slideio/slideio/slide.hpp"` and `#include "slideio/slideio/slideio.hpp"` if `openSlide` is not yet visible there):

```cpp
TEST(TiffTools, missingSamplesPerPixelReadsAsOneChannel)
{
    // A greyscale TIFF written without the SamplesPerPixel tag (Pillow's default):
    // the TIFF specification's default is 1.
    const int width = 32, height = 16;
    slideio::TempFile tempFile("tif");
    const std::string path = tempFile.getPath().string();
    {
        slideio::TIFFKeeper tiff(path, false);
        libtiff::TIFF* hFile = tiff.getHandle();
        libtiff::TIFFSetField(hFile, TIFFTAG_IMAGEWIDTH, width);
        libtiff::TIFFSetField(hFile, TIFFTAG_IMAGELENGTH, height);
        libtiff::TIFFSetField(hFile, TIFFTAG_BITSPERSAMPLE, 8);
        libtiff::TIFFSetField(hFile, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        libtiff::TIFFSetField(hFile, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        libtiff::TIFFSetField(hFile, TIFFTAG_ROWSPERSTRIP, height);
        libtiff::TIFFSetField(hFile, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        std::vector<uint8_t> row(width);
        for (int y = 0; y < height; ++y) {
            std::fill(row.begin(), row.end(), static_cast<uint8_t>(y));
            ASSERT_EQ(1, libtiff::TIFFWriteScanline(hFile, row.data(), y, 0));
        }
        ASSERT_EQ(1, libtiff::TIFFWriteDirectory(hFile));
    }
    {
        slideio::TIFFKeeper check(path);
        uint16_t samples = 99;
        ASSERT_EQ(0, libtiff::TIFFGetField(check.getHandle(), TIFFTAG_SAMPLESPERPIXEL, &samples))
            << "the fixture must not carry the tag";
    }

    slideio::TIFFKeeper tiff(path);
    slideio::TiffDirectory dir;
    slideio::TiffTools::scanTiffDir(tiff.getHandle(), 0, 0, dir);
    EXPECT_EQ(1, dir.channels);
    EXPECT_EQ(width, dir.width);
    EXPECT_EQ(height, dir.height);
    cv::Mat raster;
    ASSERT_NO_THROW(slideio::TiffTools::readStripedDir(tiff.getHandle(), dir, raster));
    EXPECT_EQ(cv::Size(width, height), raster.size());
    EXPECT_EQ(CV_8UC1, raster.type());
    EXPECT_EQ(5, raster.at<uint8_t>(5, 0));

    std::shared_ptr<slideio::Slide> slide = slideio::openSlide(path, "");
    ASSERT_TRUE(slide);
    EXPECT_EQ(1, slide->getScene(0)->getNumChannels());
}
```

If `TIFFWriteDirectory` after scanline writes fails on this libtiff, write the strip with `TIFFWriteEncodedStrip(hFile, 0, data, width * height)` instead; the assertions stay.

- [ ] **Step 2: Build and run the test to verify it fails**

Run (from `D:/Projects/slideio/slideio`, Git Bash):
```bash
python install.py -a build-only -c release 2>&1 | tail -3
./build/bin/Release/slideio_tests.exe --gtest_filter='TiffTools.missingSamplesPerPixelReadsAsOneChannel'
```
Expected: FAIL at `EXPECT_EQ(1, dir.channels)` with `dir.channels` = 0 (the later `openSlide` assertion may also fail or throw; either way the test fails). If the executable lives elsewhere, `./run-tests.sh release` prints the paths it runs.

- [ ] **Step 3: Read the tag with the specification's default**

In `src/slideio/imagetools/tifftools.cpp` around line 521, replace
`libtiff::TIFFGetField(tiff, TIFFTAG_SAMPLESPERPIXEL, &dirchnls);` with
`libtiff::TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &dirchnls);`
and add a one-line comment above it: `// Absent in some writers (Pillow's greyscale TIFFs); the TIFF default is 1.` Leave `dirchnls(0)` at line 517 as it is (the defaulted read assigns 1 when the tag is absent). `libtiff::TIFFGetFieldDefaulted` is already used in the same file (line ~540, `TIFFTAG_RESOLUTIONUNIT`).

- [ ] **Step 4: Run the test to verify it passes**

Run the same two commands as Step 2.
Expected: `[  PASSED  ] 1 test.`

- [ ] **Step 5: Run the whole SlideIO suite**

Run: `./run-tests.sh release 2>&1 | tail -15`
Expected: every executable reports `PASSED` with no failures. Tests that need `SLIDEIO_IMAGES_PATH` images are skipped or pass as before; a failure that also occurs on a clean `master` build (check with `git stash` only if in doubt, then `git stash pop`) is pre-existing and is reported, not fixed.

- [ ] **Step 6: Commit**

```bash
git add src/slideio/imagetools/tifftools.cpp src/tests/main/test_tifftools.cpp
git commit -m "TiffTools: a directory without SamplesPerPixel has one sample per pixel, the TIFF default"
```

Report the commit SHA: the processor's follow-ups plan 2 pins it.
