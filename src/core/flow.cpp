// Requirements: UR-RES-2, UR-RES-5, UR-RES-6, UR-EXT-4, UR-SEG-11, UR-SEG-18
#include <slideio/processor/core/flow.hpp>

#include <utility>

namespace slideio::processor {

ObjectSink::~ObjectSink() = default;

bool ObjectSink::emitKept(const ObjectRecord& record) {
    emit(record);
    return true;
}

bool ObjectSink::emitOwned(ObjectRecord&& record) { return emitKept(record); }

bool ObjectSink::emitTagged(const ObjectRecord& record, int64_t, int64_t) { return emitKept(record); }

bool ObjectSink::emitTaggedOwned(ObjectRecord&& record, int64_t provenance, int64_t joinKey) {
    return emitTagged(record, provenance, joinKey);
}

bool ObjectSink::emitTagged(const ObjectRecord& record, const int64_t* provenance, int32_t provenanceCount,
                            int64_t joinKey) {
    return provenanceCount == 1 ? emitTagged(record, provenance[0], joinKey) : emitKept(record);
}

bool ObjectSink::emitTaggedOwned(ObjectRecord&& record, const int64_t* provenance, int32_t provenanceCount,
                                 int64_t joinKey) {
    return provenanceCount == 1 ? emitTaggedOwned(std::move(record), provenance[0], joinKey)
                                : emitOwned(std::move(record));
}

EdgeSink::~EdgeSink() = default;
RasterSink::~RasterSink() = default;
AnnotationSink::~AnnotationSink() = default;
Cursor::~Cursor() = default;
ObjectSource::~ObjectSource() = default;
TileMaskSource::~TileMaskSource() = default;
TileRasterSource::~TileRasterSource() = default;

} // namespace slideio::processor
