// Requirements: UR-API-2, UR-STG-4, UR-STG-13, UR-STG-14, UR-EXE-10, UR-RES-9
#include <slideio/processor/run/slide_run_result.hpp>

#include <slideio/processor/core/error.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

class SlideRunResult::Impl {
public:
    struct Stage {
        std::string name;
        bool ran = false;
        int64_t objectsWritten = 0;
        int64_t truncatedObjects = 0;
        int64_t droppedPixels = 0;
        int64_t removedObjects = 0;
        int64_t keptWholeObjects = 0;
        int64_t oversizeObjects = 0;
        int64_t mergedObjects = 0;
        int64_t objectsImported = 0;
        int64_t labelsRegistered = 0;
        int64_t featuresSkipped = 0;
        int64_t objectsAnnotated = 0;
        int64_t objectsSkipped = 0;
    };
    struct Export {
        std::string file;
        int64_t bytes = 0;
    };
    std::vector<Stage> stages;
    std::vector<Export> exports;
};

namespace {

// Checks an index against a count; a moved-from result has count 0.
size_t checked(int32_t index, int32_t count, const char* what) {
    if (index < 0 || index >= count) {
        throw InvalidArgumentError((std::string("SlideRunResult: the ") + what + " index is out of range").c_str());
    }
    return static_cast<size_t>(index);
}

} // namespace

SlideRunResult::SlideRunResult() : impl_(std::make_unique<Impl>()) {}

SlideRunResult::SlideRunResult(const SlideRunResult& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : std::make_unique<Impl>()) {}

SlideRunResult::SlideRunResult(SlideRunResult&& other) noexcept = default;

SlideRunResult& SlideRunResult::operator=(const SlideRunResult& other) {
    if (this != &other) {
        SlideRunResult copy(other);
        impl_ = std::move(copy.impl_);
    }
    return *this;
}

SlideRunResult& SlideRunResult::operator=(SlideRunResult&& other) noexcept = default;

SlideRunResult::~SlideRunResult() = default;

int32_t SlideRunResult::stageCount() const noexcept {
    return impl_ ? static_cast<int32_t>(impl_->stages.size()) : 0;
}

const char* SlideRunResult::stageName(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].name.c_str();
}

bool SlideRunResult::stageRan(int32_t index) const { return impl_->stages[checked(index, stageCount(), "stage")].ran; }

int64_t SlideRunResult::stageObjectsWritten(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].objectsWritten;
}

int64_t SlideRunResult::stageTruncatedObjects(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].truncatedObjects;
}

int64_t SlideRunResult::stageDroppedPixels(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].droppedPixels;
}

int64_t SlideRunResult::stageRemovedObjects(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].removedObjects;
}

int64_t SlideRunResult::stageKeptWholeObjects(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].keptWholeObjects;
}

int64_t SlideRunResult::stageOversizeObjects(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].oversizeObjects;
}

int64_t SlideRunResult::stageMergedObjects(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].mergedObjects;
}

int64_t SlideRunResult::stageObjectsImported(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].objectsImported;
}

int64_t SlideRunResult::stageLabelsRegistered(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].labelsRegistered;
}

int64_t SlideRunResult::stageFeaturesSkipped(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].featuresSkipped;
}

int64_t SlideRunResult::stageObjectsAnnotated(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].objectsAnnotated;
}

int64_t SlideRunResult::stageObjectsSkipped(int32_t index) const {
    return impl_->stages[checked(index, stageCount(), "stage")].objectsSkipped;
}

int32_t SlideRunResult::exportCount() const noexcept {
    return impl_ ? static_cast<int32_t>(impl_->exports.size()) : 0;
}

const char* SlideRunResult::exportFile(int32_t index) const {
    return impl_->exports[checked(index, exportCount(), "export")].file.c_str();
}

int64_t SlideRunResult::exportBytes(int32_t index) const {
    return impl_->exports[checked(index, exportCount(), "export")].bytes;
}

void SlideRunResult::addStage(const char* name, bool ran, int64_t objectsWritten, int64_t truncatedObjects,
                              int64_t droppedPixels, int64_t removedObjects, int64_t keptWholeObjects,
                              int64_t oversizeObjects, int64_t mergedObjects, int64_t objectsImported,
                              int64_t labelsRegistered,
                              int64_t featuresSkipped, int64_t objectsAnnotated, int64_t objectsSkipped) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->stages.push_back(Impl::Stage{name, ran, objectsWritten, truncatedObjects, droppedPixels, removedObjects,
                                        keptWholeObjects, oversizeObjects, mergedObjects, objectsImported,
                                        labelsRegistered, featuresSkipped, objectsAnnotated, objectsSkipped});
}

void SlideRunResult::addExport(const char* file, int64_t bytes) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->exports.push_back(Impl::Export{file, bytes});
}

} // namespace slideio::processor
