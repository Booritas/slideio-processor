// Requirements: UR-SEG-11, UR-SEG-18, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/block_chain.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/exact_distance.hpp"
#include "detail/measurement_finish.hpp"
#include "detail/refine_merge.hpp"
#include "detail/refine_pieces.hpp"
#include "detail/region_emit.hpp"
#include "detail/region_label.hpp"
#include "detail/region_trace.hpp"
#include "detail/sample_codec.hpp"
#include "segment/detail/refine_groups.hpp"

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values RefineAction holds.
struct RefineActionValues {
    std::string select;
    std::vector<std::pair<std::string, OperationParameters>> operations;
    int64_t minimumPieceAreaPx = 0;
    double maximumNeckRatio = 1.0;
    int32_t mergeDistancePx = -1; // -1: no merging
    double minimumBridgeIntensityFraction = 0.0;
};

// The values RefineObjectsParameters holds.
struct RefineObjectsValues {
    std::string auxiliaryName;
    int32_t maximumObjectSizePx = 64;
    OversizeObjects oversize = OversizeObjects::Keep;
    std::vector<RefineActionValues> actions;
    bool derivedFromEdges = true;
    MeasurementSelection measurements = MeasurementSelection::standard();
    int64_t minimumAreaPx = 0;
    std::string targetLayer; // empty: the run's only bound layer
};

struct RefineObjectsParametersAccess {
    // Null for moved-from parameters.
    static const RefineObjectsValues* values(const RefineObjectsParameters& parameters) noexcept;
    // Null for a moved-from action.
    static const RefineActionValues* values(const RefineAction& action) noexcept;
};

} // namespace detail

class RefineAction::Impl : public detail::RefineActionValues {};
class RefineObjectsParameters::Impl : public detail::RefineObjectsValues {};

namespace detail {

const RefineObjectsValues* RefineObjectsParametersAccess::values(const RefineObjectsParameters& parameters) noexcept {
    return parameters.impl_.get();
}

const RefineActionValues* RefineObjectsParametersAccess::values(const RefineAction& action) noexcept {
    return action.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "segment.refine_objects";
constexpr const char* const kOversizeSpellings[] = {"Keep", "Drop", "Fail"};
constexpr int64_t kMaximumObjectSizePx = 4096;
// The input planes are measured from plane 0, so at most kMaxMeasuredPlanes.
constexpr int32_t kMaximumPlanes = detail::kMaxMeasuredPlanes;
// The widest sample, which the per-tile block is declared for.
constexpr int64_t kWidestSampleBytes = 8;
// The data types a chain is checked against at construction, as the support
// matrix enumerates them: every enumerator before Unknown, the last.
constexpr int32_t kDataTypeCount = static_cast<int32_t>(DataType::Unknown);

// What one apply() call allocates beyond the input and output blocks, per
// pixel of the halo'd tile, objects emitted included (the run's tile filter
// and finishing sink handle each inside apply()). Every tile pixel can be an
// emitted region of its own, regions of different anchors side by side (the
// pieces of neighbouring objects), so the tracer is declared as for
// segment.watershed, whose basins touch likewise. In bytes per pixel:
// - Grouping: the raw objects' parts, one int32 per halo'd pixel (4), and
//   while they are labelled the union-find parents (4), freed on return; per
//   part its anchor and index (16) and its object (4); per object, at most one
//   per pixel, its anchor and bounding box (32, 96 while the vector grows).
//   While the objects are related the map of them, in the parts' place (4),
//   the objects (64 with slack), their anchors (8), owners (4), groups (4) and
//   flags (1), the bridges (4), the candidates twice (16 with growth), one
//   nearest pair's distances (4) and the related pairs (8 each, at most two per
//   pixel, 48 while the vector grows) are held: at most 157. While the groups
//   are refined the map, the objects, their anchors, owners, groups and members
//   (20), the groups (28), the bridges, each tile pixel's emission entry (4)
//   and the emitted entries (32 each, at most one per tile pixel, 96 while the
//   vector grows, and a tag of 8 each) are held: at most 228. All but the
//   entries, their slack and their tags are freed before tracing.
// - Tracing and emission: as segment.watershed declares, 288, which holds the
//   traced arrays (112), the join keys (8), the visited flags and cursors (5),
//   one IntensityPartial per region and measured plane (144) and a per-pixel
//   int32 (4, here the emission entry, freed before the regions are emitted);
//   beside it the regions' tag lists (24 and a tag of 8 each): 320. While the
//   lists are made from the emitted entries (72 with slack and tags), the
//   partials are not held yet. Declared is 328. A group leaving through several
//   regions of a tile repeats its tags in each, which this does not count.
// The meter, which sees the core library's allocations too, measures at most
// 287 per halo'd pixel (302 per tile pixel, MSVC) on the adversarial inputs of
// test_working_set_segment.cpp at maximumObjectSizePx 3: every pixel its own
// object with three measured planes, each replaced by itself or left
// unchanged, at a 257-pixel tile; while grouping alone (every object
// removed) at most 100.
constexpr int64_t kBytesPerPixel = 288 + 32 + 8;
// What PlaneMean adds when selected: one IntensityPartial (48) per region and
// input plane, up to four, beside the measured planes' own, every tile pixel
// its own region at worst: 192, as for segment.watershed. The meter measures
// at most 425 per halo'd pixel (MSVC) with "Area,PlaneMean" on the same
// inputs, under 328 + 192 = 520.
constexpr int64_t kPlaneMeanBytesPerPixel = 192;
// What does not scale with the tile: one object being emitted, its record and
// the finishing sink's copy, as for segment.connected_components.
constexpr int64_t kBytesPerTile = 16384;
// Per pixel of one block: the input planes at the widest type, the chain's
// label plane (4) and the pieces' labels (4), and the larger of what the
// absorption of small pieces and the neck test add, each freed before the
// other runs. The absorption holds per piece its area, first pixel, parent and
// number (24), its neighbour list's header (24) and at most two queue entries
// (48, 96 with the queue's growth); per pair of 4-adjacent pixels of two pieces
// (at most two per pixel) a pair while they are counted (16) and two neighbour
// entries (64, 128 with growth): 24 + 24 + 96 + 16 + 128 = 288 when every
// pixel is a piece of its own. The neck test holds the padded Byte mask (1),
// the distance (4), the distance transform's column distances (2), per piece
// its width (4), and per pixel at most four (piece, touching piece) entries
// (32, 64 with growth) beside their per-pair counts (at most four, 16 each:
// 64, 128 with growth): 203, beneath the absorption's figure even with the
// mask's border at the smallest block. On the two-disc clumps of
// test_working_set_segment.cpp, split by a distance-transform watershed chain
// at the default size of 64 (a declared 65.8 MB per tile), the meter measures
// a whole apply() at most 8.6 MB (MSVC, three planes, a 257-pixel tile).
constexpr int64_t kPiecesBytesPerPixel = 288;
constexpr int64_t kBlockBytesPerPixel = kMaximumPlanes * kWidestSampleBytes + 4 + 4 + kPiecesBytesPerPixel;
// Per pixel of the one bridge being marked (detail::markBridge()), when an
// action merges across a gap: its block is the two objects' boxes, at most S =
// maximumObjectSizePx together, grown by D + 2 on every side, so at most
// (S + 2 D + 4)^2 pixels, D the largest merge distance. First the flags of the
// open pixels (1), two float distances (8), one Byte mask (1) and the distance
// transform's column distances (2) and rows (10 per column, at most 2 per pixel
// as a side is at least 5 pixels): 14. Then, all but the flags freed, a stack of
// at most one Point64 (16) per bridge pixel, 48 while the vector grows: 49, the
// larger of the two.
constexpr int64_t kBridgeBytesPerPixel = 1 + 48;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void failAction(size_t index, const std::string& problem) {
    fail("parameter 'actions': action " + std::to_string(index) + ": " + problem);
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

int64_t multiplySaturating(int64_t a, int64_t b) {
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    if (a <= 0 || b <= 0) {
        return 0;
    }
    return a > kMax / b ? kMax : a * b;
}

int64_t addSaturating(int64_t a, int64_t b) {
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    return a > kMax - b ? kMax : a + b;
}

int64_t loadInt64(const BlockView& view, int64_t x, int64_t y) {
    int64_t value = 0;
    std::memcpy(&value,
                static_cast<const uint8_t*>(view.planeData(0)) + y * view.planeRowStrideBytes(0) +
                    x * static_cast<int64_t>(sizeof(int64_t)),
                sizeof(value));
    return value;
}

int64_t packedAnchor(Point64 point) { return (point.y << 31) | point.x; }

// Set in the join key of an oversize object kept. A pixel-corner key is a
// packed level-0 point, (y << 31) | x; ObjectId packs y up to 2^32, but the
// level-0 rows of real slides stay below 2^31, so pixel-corner keys never reach
// bit 62 and oversize keys are disjoint from them. A raw anchor already
// carrying bit 62 is refused (oversizeKey()).
constexpr int64_t kOversizeKeyBit = int64_t(1) << 62;

// One action as the operation applies it.
struct Action {
    std::string select;
    BlockChain chain;
    // Read by the absorption of small pieces and the neck test.
    int64_t minimumPieceAreaPx = 0;
    double maximumNeckRatio = 1.0;
    // The largest gap between merged objects, level pixels; -1 merges nothing.
    int32_t mergeDistancePx = -1;
    // The continuity criterion of a merge across a gap; 0 switches it off.
    double minimumBridgeIntensityFraction = 0.0;

    bool merges() const { return mergeDistancePx >= 0; }
};

// Builds the chain of a typed action, naming the action in a refusal.
BlockChain chainOf(size_t index, const detail::RefineActionValues& values) {
    BlockChain chain;
    for (const auto& step : values.operations) {
        try {
            chain.add(step.first.c_str(), step.second);
        } catch (const InvalidArgumentError& e) {
            failAction(index, e.what());
        }
    }
    return chain;
}

// The actions of the `actions` parameter: a JSON array of objects with the keys
// "select", "operations", "minimumPieceAreaPx", "maximumNeckRatio",
// "mergeDistancePx" and "minimumBridgeIntensityFraction".
std::vector<Action> parseActions(const char* text) {
    rapidjson::Document doc;
    // Full precision, as BlockChain::fromJson and PipelineSpec::fromJson parse: the
    // text is what writeActions() wrote at full precision, and an operation created
    // by name from parameters() must equal the one that wrote them.
    doc.Parse<rapidjson::kParseFullPrecisionFlag | rapidjson::kParseIterativeFlag>(text);
    if (doc.HasParseError()) {
        fail("parameter 'actions' is not valid JSON");
    }
    if (!doc.IsArray()) {
        fail("parameter 'actions' is not a JSON array");
    }
    std::vector<Action> actions;
    size_t index = 0;
    for (const rapidjson::Value& element : doc.GetArray()) {
        if (!element.IsObject()) {
            failAction(index, "is not a JSON object");
        }
        Action action;
        bool hasSelect = false;
        std::vector<std::string> seen;
        for (const auto& member : element.GetObject()) {
            const std::string key(member.name.GetString(), member.name.GetStringLength());
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
                failAction(index, "key '" + key + "' appears twice");
            }
            seen.push_back(key);
            const rapidjson::Value& value = member.value;
            if (key == "select") {
                if (!value.IsString() || std::strlen(value.GetString()) != value.GetStringLength()) {
                    failAction(index, "key 'select' is not a string free of NUL");
                }
                action.select.assign(value.GetString(), value.GetStringLength());
                hasSelect = true;
            } else if (key == "operations") {
                if (!value.IsArray()) {
                    failAction(index, "key 'operations' is not a JSON array");
                }
                if (!value.Empty()) {
                    rapidjson::StringBuffer buffer;
                    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
                    value.Accept(writer);
                    try {
                        action.chain = BlockChain::fromJson(buffer.GetString());
                    } catch (const InvalidArgumentError& e) {
                        failAction(index, e.what());
                    }
                }
            } else if (key == "minimumPieceAreaPx") {
                if (!value.IsInt64()) {
                    failAction(index, "key 'minimumPieceAreaPx' is not an integer");
                }
                action.minimumPieceAreaPx = value.GetInt64();
            } else if (key == "maximumNeckRatio") {
                if (!value.IsNumber()) {
                    failAction(index, "key 'maximumNeckRatio' is not a number");
                }
                action.maximumNeckRatio = value.GetDouble();
            } else if (key == "mergeDistancePx") {
                if (!value.IsInt64()) {
                    failAction(index, "key 'mergeDistancePx' is not an integer");
                }
                // Clamped, not truncated: a value beyond int32 stays out of
                // range for checkAction() to refuse.
                action.mergeDistancePx = static_cast<int32_t>(std::clamp<int64_t>(
                    value.GetInt64(), std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
            } else if (key == "minimumBridgeIntensityFraction") {
                if (!value.IsNumber()) {
                    failAction(index, "key 'minimumBridgeIntensityFraction' is not a number");
                }
                action.minimumBridgeIntensityFraction = value.GetDouble();
            } else {
                failAction(index, "key '" + key + "' is not an action key");
            }
        }
        if (!hasSelect) {
            failAction(index, "key 'select' is missing");
        }
        actions.push_back(std::move(action));
        ++index;
    }
    return actions;
}

// The `actions` parameter spelling of @p actions: the keys in a fixed order,
// each chain as BlockChain::toJson(buffer, capacity) writes it. The two merge
// keys are written only when set, so an action that merges nothing is spelt
// without them.
std::string writeActions(const std::vector<Action>& actions) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartArray();
    for (const Action& action : actions) {
        writer.StartObject();
        writer.Key("select");
        writer.String(action.select.c_str(), static_cast<rapidjson::SizeType>(action.select.size()));
        writer.Key("operations");
        std::string chain(static_cast<size_t>(action.chain.toJson(nullptr, 0)) + 1, ' ');
        chain.resize(static_cast<size_t>(action.chain.toJson(&chain[0], static_cast<int32_t>(chain.size()))));
        writer.RawValue(chain.c_str(), chain.size(), rapidjson::kArrayType);
        writer.Key("minimumPieceAreaPx");
        writer.Int64(action.minimumPieceAreaPx);
        writer.Key("maximumNeckRatio");
        writer.Double(action.maximumNeckRatio);
        if (action.merges()) {
            writer.Key("mergeDistancePx");
            writer.Int(action.mergeDistancePx);
        }
        if (action.minimumBridgeIntensityFraction > 0.0) {
            writer.Key("minimumBridgeIntensityFraction");
            writer.Double(action.minimumBridgeIntensityFraction);
        }
        writer.EndObject();
    }
    writer.EndArray();
    return std::string(buffer.GetString(), buffer.GetSize());
}

// Refuses an action a run could never apply. A chain is checked against every
// type and plane count the operation takes. When none passes, the refusal for
// Float32 and one plane is reported. BlockChain::validate() refuses what is
// wrong with the chain itself before what is wrong with its input, so that
// refusal names the chain's own fault when it has one; otherwise it is a
// refusal of one input among all of them, and the message says so.
void checkAction(size_t index, const Action& action, int32_t maximumObjectSizePx) {
    if (action.select.empty()) {
        failAction(index, "key 'select' must not be empty");
    }
    if (action.minimumPieceAreaPx < 0) {
        failAction(index, "key 'minimumPieceAreaPx' must not be negative");
    }
    if (!(action.maximumNeckRatio >= 0.0 && action.maximumNeckRatio <= 1.0)) {
        failAction(index, "key 'maximumNeckRatio' must be from 0 to 1");
    }
    if (action.mergeDistancePx < -1 || action.mergeDistancePx > maximumObjectSizePx) {
        failAction(index, "key 'mergeDistancePx' must be from -1 to maximumObjectSizePx (" +
                              std::to_string(maximumObjectSizePx) + ")");
    }
    if (!(action.minimumBridgeIntensityFraction >= 0.0 && action.minimumBridgeIntensityFraction <= 1.0)) {
        failAction(index, "key 'minimumBridgeIntensityFraction' must be from 0 to 1");
    }
    // Touching objects have no gap to test.
    if (action.minimumBridgeIntensityFraction > 0.0 && action.mergeDistancePx < 1) {
        failAction(index, "key 'minimumBridgeIntensityFraction' needs 'mergeDistancePx' of at least 1");
    }
    if (action.chain.empty()) {
        return;
    }
    Halo halo = Halo::none();
    try {
        halo = action.chain.halo();
    } catch (const InvalidArgumentError& e) {
        failAction(index, e.what());
    }
    if (halo.top != halo.left || halo.right != halo.left || halo.bottom != halo.left) {
        failAction(index, "the chain's halo is not the same on every side");
    }
    for (int32_t t = 0; t < kDataTypeCount; ++t) {
        for (int32_t planes = 1; planes <= kMaximumPlanes; ++planes) {
            try {
                action.chain.validate(static_cast<DataType>(t), planes);
                return;
            } catch (const InvalidArgumentError&) {
                // Another type or plane count may pass.
            }
        }
    }
    try {
        action.chain.validate(DataType::Float32, 1);
    } catch (const InvalidArgumentError& e) {
        failAction(index, std::string("the chain takes no input type or plane count; for Float32 and one plane: ") +
                              e.what());
    }
}

// The largest BlockChain::workingSetBytesPerPixel() over the types and plane
// counts the chain accepts.
int64_t chainBytesPerPixel(const BlockChain& chain) {
    int64_t largest = 0;
    for (int32_t t = 0; t < kDataTypeCount; ++t) {
        for (int32_t planes = 1; planes <= kMaximumPlanes; ++planes) {
            try {
                chain.validate(static_cast<DataType>(t), planes);
                largest = std::max(largest, chain.workingSetBytesPerPixel(static_cast<DataType>(t), planes));
            } catch (const InvalidArgumentError&) {
                // Not an input the chain takes.
            }
        }
    }
    return largest;
}

// What refining a group's mask came to.
enum class Refined {
    Pieces,  // its pieces were marked
    Whole,   // it is emitted as one object: pieces absorbed into one, or the neck test failed
    Nothing, // the chain labelled none of its pixels: removed
};

// What one emitted region is: its join key and its tags, the anchors of the
// raw objects it derives from, ascending.
struct Emitted {
    int64_t key;
    std::vector<int64_t> provenance;
};

using detail::ObjectGroup;
using detail::RawObject;

class RefineObjectsOperation : public Operation {
public:
    RefineObjectsOperation(const detail::RefineObjectsValues& p, std::vector<Action> actions)
        : auxiliaryName_(p.auxiliaryName),
          size_(p.maximumObjectSizePx),
          oversize_(p.oversize),
          actions_(std::move(actions)),
          derivedFromEdges_(p.derivedFromEdges),
          plan_(p.measurements, static_cast<double>(p.minimumAreaPx), 0.0, true) {
        int64_t chainHalo = 0;
        int64_t chainPixelBytes = 0;
        int64_t chainCallBytes = 0;
        bool anyChain = false;
        int64_t mergeDistance = -1; // the largest over the merging actions
        for (const Action& action : actions_) {
            anyChain = anyChain || !action.chain.empty();
            chainHalo = std::max<int64_t>(chainHalo, action.chain.halo().left);
            chainPixelBytes = std::max(chainPixelBytes, chainBytesPerPixel(action.chain));
            chainCallBytes = std::max(chainCallBytes, action.chain.workingSetBytesPerCall());
            if (action.merges()) {
                mergeDistance = std::max<int64_t>(mergeDistance, action.mergeDistancePx);
            }
        }
        // A merge reaches 2 D + 4 pixels beyond the size, D the merge distance: a
        // pixel between two members lies within D + 2 of a member, and the
        // nearest-object test around it looks another D + 2 out.
        const int64_t mergeReach = mergeDistance < 0 ? 0 : 2 * mergeDistance + 4;
        const int64_t haloPx = size_ + mergeReach + chainHalo;
        if (haloPx > std::numeric_limits<int32_t>::max()) {
            fail("the halo, maximumObjectSizePx and the merge reach plus the largest action chain's halo, "
                 "does not fit int32");
        }
        halo_ = static_cast<int32_t>(haloPx);
        // One block at a time: the object's box grown by the chain's halo, which
        // the chain grows by its halo again.
        const int64_t blockSide = size_ + 2 * chainHalo;
        const int64_t chainSide = size_ + 4 * chainHalo;
        int64_t perTile = kBytesPerTile;
        if (anyChain) {
            perTile = addSaturating(perTile, multiplySaturating(blockSide * blockSide, kBlockBytesPerPixel));
            perTile = addSaturating(perTile, multiplySaturating(multiplySaturating(chainSide, chainSide), chainPixelBytes));
            perTile = addSaturating(perTile, chainCallBytes);
        }
        // One bridge at a time, over two boxes that together fit the size, beside
        // no block: added all the same, as a bound of either.
        if (mergeDistance > 0) {
            const int64_t bridgeSide = size_ + mergeReach;
            perTile = addSaturating(perTile, multiplySaturating(bridgeSide * bridgeSide, kBridgeBytesPerPixel));
        }
        bytesPerTile_ = perTile;

        parameters_.setString("auxiliaryName", p.auxiliaryName.c_str())
            .setInt("maximumObjectSizePx", p.maximumObjectSizePx)
            .setString("oversizeObjects", kOversizeSpellings[static_cast<int32_t>(p.oversize)])
            .setString("actions", writeActions(actions_).c_str())
            .setBool("derivedFromEdges", p.derivedFromEdges)
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str())
            .setInt("minimumAreaPx", p.minimumAreaPx);
        if (!p.targetLayer.empty()) {
            parameters_.setString("targetLayer", p.targetLayer.c_str());
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // An action's chain receives every input plane, and BlockChain checks a
    // chain against one type.
    bool requiresUniformTypes() const override { return true; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    // Every pixel of an object within the size lies within size - 1 of a tile
    // pixel it covers, and its block within the chain's halo more. A merging
    // action adds 2 D + 4, D the largest merge distance.
    Halo halo() const override { return Halo::uniform(halo_); }
    DataType outputType(DataType) const override { return DataType::Int32; }
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override {
        if (inputPlaneCount < 1 || inputPlaneCount > kMaximumPlanes) {
            fail("takes one to three planes, each a measured channel; the input has " +
                 std::to_string(inputPlaneCount));
        }
        return 1;
    }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return true; }
    bool objectsAreEightConnected() const override { return false; }
    bool finishObject(ObjectRecord& record, const ObjectFinishContext& context) const override {
        return plan_.finish(record, context);
    }
    int64_t workingSetBytesPerLevelPixel() const override {
        return kBytesPerPixel + (plan_.planeMean() ? kPlaneMeanBytesPerPixel : 0);
    }
    int64_t workingSetBytesPerTile() const override { return bytesPerTile_; }
    const char* provenanceBinding() const override { return derivedFromEdges_ ? auxiliaryName_.c_str() : nullptr; }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        if (in.planeCount() < 1) {
            internal("the input has no plane");
        }
        outputPlaneCount(in.planeCount());
        if (out.planeCount() != 1 || out.planeType(0) != DataType::Int32 || out.width() != tile.width ||
            out.height() != tile.height || out.planeRowStrideBytes(0) % 4 != 0) {
            internal("the output is not one Int32 plane of the tile");
        }
        if (in.width() != halo.width || in.height() != halo.height) {
            internal("the input does not cover the halo rect");
        }
        // Everything a run could refuse is checked before anything is emitted.
        const BlockView* anchors = boundRaster(context, auxiliaryName_, "parameter 'auxiliaryName'");
        std::vector<const BlockView*> selections;
        const LayerId rawLayer = context.auxiliaryLayer(auxiliaryName_.c_str());
        for (size_t k = 0; k < actions_.size(); ++k) {
            const Action& action = actions_[k];
            const std::string where = "action " + std::to_string(k) + ": selection";
            selections.push_back(boundRaster(context, action.select, where));
            const LayerId layer = context.auxiliaryLayer(action.select.c_str());
            if (rawLayer.isValid() && layer.isValid() && !(layer == rawLayer)) {
                fail("action " + std::to_string(k) + ": selection '" + action.select +
                     "' draws another layer than auxiliaryName '" + auxiliaryName_ + "'");
            }
            if (!action.chain.empty()) {
                try {
                    action.chain.validate(in.planeType(0), in.planeCount());
                } catch (const InvalidArgumentError& e) {
                    fail("action " + std::to_string(k) + ": " + e.what());
                }
                if (action.chain.outputPlaneCount(in.planeCount()) != 1 ||
                    action.chain.outputType(in.planeType(0), in.planeCount()) != DataType::Int32) {
                    internal("an action's chain does not end in one Int32 label plane");
                }
            }
        }

        const int64_t width = halo.width;
        const int64_t height = halo.height;
        if (width * height >= std::numeric_limits<int32_t>::max()) {
            fail("the tile has too many pixels to label");
        }
        const Rect64 level = context.levelRectAtLevel();
        const bool levelKnown = level.width > 0 && level.height > 0;
        // Whether context pixel (x, y), possibly beyond the context, lies inside
        // the level; an unknown level holds every pixel.
        const auto insideLevel = [&](int64_t x, int64_t y) {
            const int64_t lx = halo.x + x;
            const int64_t ly = halo.y + y;
            return !levelKnown ||
                   (lx >= level.x && ly >= level.y && lx < level.x + level.width && ly < level.y + level.height);
        };
        const auto anchorAt = [&](int64_t x, int64_t y) { return loadInt64(*anchors, x, y); };

        // The raw objects' 4-connected parts, then the parts grouped by anchor.
        std::vector<int32_t> parts(static_cast<size_t>(width * height));
        detail::labelRegions(
            parts.data(), width, width, height, false, width * height, kName,
            [&](int64_t x, int64_t y) { return insideLevel(x, y) && anchorAt(x, y) != -1; },
            [&](int64_t x, int64_t y, int64_t nx, int64_t ny) { return anchorAt(x, y) == anchorAt(nx, ny); });
        std::vector<RawObject> objects;
        {
            std::vector<int32_t> objectOfPart;
            groupParts(parts, width, height, anchorAt, objectOfPart, objects);
            // From here on the map holds each pixel's object, -1 for background.
            for (int32_t& entry : parts) {
                entry = entry == 0 ? -1 : objectOfPart[static_cast<size_t>(entry)];
            }
        }
        std::vector<int32_t> objectMap = std::move(parts);
        const auto objectAt = [&](int64_t x, int64_t y) { return objectMap[static_cast<size_t>(y * width + x)]; };
        std::vector<int64_t> anchorOf(objects.size());
        std::transform(objects.begin(), objects.end(), anchorOf.begin(),
                       [](const RawObject& object) { return object.anchor; });
        const detail::ObjectMap map{objectMap.data(), width, height, anchorOf.data(), insideLevel};
        const int64_t offsetX = tile.x - halo.x;
        const int64_t offsetY = tile.y - halo.y;
        const Rect64 tileInContext{offsetX, offsetY, tile.width, tile.height};
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const int32_t index = objectAt(x, y);
                if (index < 0) {
                    continue;
                }
                RawObject& object = objects[static_cast<size_t>(index)];
                object.minX = std::min(object.minX, static_cast<int32_t>(x));
                object.minY = std::min(object.minY, static_cast<int32_t>(y));
                object.maxX = std::max(object.maxX, static_cast<int32_t>(x));
                object.maxY = std::max(object.maxY, static_cast<int32_t>(y));
                object.onBorder = object.onBorder || detail::onMapBorder(map, x, y);
                object.inTile = object.inTile || tileInContext.contains(Point64{x, y});
            }
        }

        // Each object's action, every object of the context: a group may reach
        // objects with no pixel in the tile. Then the groups of the merging actions.
        const std::vector<int32_t> ownerOf = ownersOf(objectMap, width, height, objects, selections);
        std::vector<detail::MergeRule> rules;
        for (const Action& action : actions_) {
            rules.push_back(detail::MergeRule{action.mergeDistancePx, action.minimumBridgeIntensityFraction});
        }
        detail::ObjectGrouping grouping =
            detail::groupObjects(map, objects, ownerOf, rules, size_, tileInContext, [&in](int64_t x, int64_t y) {
                return detail::sampleAsDouble(detail::readSample(
                    static_cast<const uint8_t*>(in.planeData(0)) + y * in.planeRowStrideBytes(0), x, in.planeType(0)));
            });
        // The id of the group whose mask, its members' pixels and its bridges,
        // holds a context pixel; -1 for none.
        const auto groupAt = [&](int64_t x, int64_t y) {
            const int32_t index = objectAt(x, y);
            if (index >= 0) {
                return grouping.groupOf[static_cast<size_t>(index)];
            }
            return grouping.bridge.empty() ? -1 : grouping.bridge[static_cast<size_t>(y * width + x)] - 1;
        };

        // Each tile pixel's emitted region, 1-based into `emitted`; 0 for none.
        std::vector<int32_t> emission(static_cast<size_t>(tile.width * tile.height), 0);
        std::vector<Emitted> emitted;
        // Marks the tile pixels of context box [x0, x1] x [y0, y1] for which
        // entryAt(x, y) is positive with that entry.
        const auto mark = [&](int64_t x0, int64_t y0, int64_t x1, int64_t y1, const auto& entryAt) {
            for (int64_t y = std::max(y0, offsetY); y <= std::min(y1, offsetY + tile.height - 1); ++y) {
                for (int64_t x = std::max(x0, offsetX); x <= std::min(x1, offsetX + tile.width - 1); ++x) {
                    const int32_t entry = entryAt(x, y);
                    if (entry > 0) {
                        emission[static_cast<size_t>((y - offsetY) * tile.width + (x - offsetX))] = entry;
                    }
                }
            }
        };
        // The first pixel, in row-major order at this level, of the mask of a
        // group the context holds whole, which every tile computes alike.
        const auto firstPixel = [&](int32_t id, const ObjectGroup& group) -> Point64 {
            for (int64_t x = group.minX; x <= group.maxX; ++x) {
                if (groupAt(x, group.minY) == id) {
                    return Point64{halo.x + x, halo.y + group.minY};
                }
            }
            internal("a group has no pixel in its top row");
        };
        // The counts (countRemovedObjects() and the three beside it): a group
        // is counted by the tile that would keep an object anchored at the
        // level-0 corner of its mask's first pixel (an oversize one, which no
        // tile need hold whole, member by member at the raw anchors):
        // admitsAnchor(), the tile, then the ROI exactly, then the mask, so the
        // totals do not depend on the tile size and agree with what the run keeps.
        const auto countsHere = [&](Point64 levelPixel) { return context.admitsAnchor(context.toLevel0(levelPixel)); };
        const auto countsAtAnchor = [&](int64_t anchor) {
            return context.admitsAnchor(Point64{anchor & ((int64_t(1) << 31) - 1), anchor >> 31});
        };
        int64_t removed = 0;
        int64_t keptWhole = 0;
        int64_t oversize = 0;
        int64_t merged = 0;

        for (const ObjectGroup& group : grouping.groups) {
            if (!group.inTile) {
                continue;
            }
            const int32_t* members = grouping.members.data() + group.first;
            const int32_t id = members[0];
            const int64_t boxWidth = static_cast<int64_t>(group.maxX) - group.minX + 1;
            const int64_t boxHeight = static_cast<int64_t>(group.maxY) - group.minY + 1;
            if (group.onBorder || group.beyond || boxWidth > size_ || boxHeight > size_) {
                if (oversize_ == OversizeObjects::Fail) {
                    failOversize(objects[static_cast<size_t>(id)].anchor, group.count, boxWidth, boxHeight);
                }
                for (int32_t m = 0; m < group.count; ++m) {
                    const int32_t index = members[m];
                    const RawObject& object = objects[static_cast<size_t>(index)];
                    oversize += countsAtAnchor(object.anchor) ? 1 : 0;
                    if (oversize_ == OversizeObjects::Keep && object.inTile) {
                        // No tile need hold the group whole: each member leaves
                        // unchanged, keyed by its raw anchor, in a key range no
                        // pixel corner reaches.
                        emitted.push_back(Emitted{oversizeKey(object.anchor), {object.anchor}});
                        const auto entry = static_cast<int32_t>(emitted.size());
                        mark(object.minX, object.minY, object.maxX, object.maxY,
                             [&](int64_t x, int64_t y) { return objectAt(x, y) == index ? entry : 0; });
                    }
                }
                continue;
            }

            // The join key of a group leaving as one object: the packed level-0
            // corner of its mask's first pixel, which no other region shares.
            const Point64 first = firstPixel(id, group);
            const auto inMask = [&](int64_t x, int64_t y) { return groupAt(x, y) == id; };
            std::vector<int64_t> groupAnchors;
            groupAnchors.reserve(static_cast<size_t>(group.count));
            for (int32_t m = 0; m < group.count; ++m) {
                groupAnchors.push_back(anchorOf[static_cast<size_t>(members[m])]);
            }
            const auto emitWhole = [&] {
                emitted.push_back(Emitted{packedAnchor(context.toLevel0(first)), groupAnchors});
                const auto entry = static_cast<int32_t>(emitted.size());
                mark(group.minX, group.minY, group.maxX, group.maxY,
                     [&](int64_t x, int64_t y) { return inMask(x, y) ? entry : 0; });
            };
            const int32_t owner = ownerOf[static_cast<size_t>(id)];
            const int64_t counted = owner >= 0 && countsHere(first) ? 1 : 0;
            merged += counted * (group.count - 1);
            if (owner < 0) {
                emitWhole();
                continue;
            }
            const Action& action = actions_[static_cast<size_t>(owner)];
            if (action.chain.empty()) {
                // Merging is then all the action does; without it, it removes.
                if (action.merges()) {
                    emitWhole();
                } else {
                    removed += counted;
                }
                continue;
            }
            switch (refine(context, action, group, inMask, objectAt, anchorOf, groupAnchors, mark, emitted)) {
                case Refined::Pieces:
                    break;
                case Refined::Whole:
                    keptWhole += counted;
                    emitWhole();
                    break;
                case Refined::Nothing:
                    removed += counted;
                    break;
            }
        }
        if (removed > 0) {
            context.countRemovedObjects(removed);
        }
        if (keptWhole > 0) {
            context.countKeptWholeObjects(keptWhole);
        }
        if (oversize > 0) {
            context.countOversizeObjects(oversize);
        }
        if (merged > 0) {
            context.countMergedObjects(merged);
        }
        // The objects and groups are no longer needed: free them before tracing.
        std::vector<int32_t>().swap(objectMap);
        std::vector<RawObject>().swap(objects);
        std::vector<int64_t>().swap(anchorOf);
        grouping = detail::ObjectGrouping();

        // Each emitted region's 4-connected parts within the tile, labelled
        // 1..K, as the tracer requires; regions may touch side by side.
        auto* labels = static_cast<int32_t*>(out.planeData(0));
        const int64_t stride = out.planeRowStrideBytes(0) / 4;
        const auto entryAt = [&](int64_t x, int64_t y) {
            return emission[static_cast<size_t>(y * tile.width + x)];
        };
        detail::labelRegions(
            labels, stride, tile.width, tile.height, false, tile.width * tile.height, kName,
            [&](int64_t x, int64_t y) { return entryAt(x, y) > 0; },
            [&](int64_t x, int64_t y, int64_t nx, int64_t ny) { return entryAt(x, y) == entryAt(nx, ny); });
        const detail::TracedRegions traced = detail::traceRegions(labels, tile.width, tile.height, stride, false);
        // A region's first outer ring starts at the top-left corner of its
        // first pixel, so that pixel gives its entry.
        std::vector<int64_t> keys(traced.regions.size());
        std::vector<std::vector<int64_t>> tags(derivedFromEdges_ ? traced.regions.size() : 0);
        for (size_t r = 0; r < keys.size(); ++r) {
            const Point64 first = *traced.ringPoints(traced.ring(static_cast<int32_t>(r), 0));
            if (labels[first.y * stride + first.x] != traced.regions[r].label) {
                internal("a traced ring does not start at its region");
            }
            const Emitted& entry = emitted[static_cast<size_t>(entryAt(first.x, first.y) - 1)];
            keys[r] = entry.key;
            if (derivedFromEdges_) {
                tags[r] = entry.provenance;
            }
        }
        std::vector<Emitted>().swap(emitted);
        std::vector<int32_t>().swap(emission);
        detail::emitRegions(context, labels, stride, traced, detail::measuredPlanes(context, 0, kName), 0,
                            keys.data(), plan_.planeMean() ? &in : nullptr,
                            derivedFromEdges_ ? tags.data() : nullptr, nullptr,
                            plan_.integratedScale(context.levelScale()));
    }

private:
    // The raster bound under @p binding, checked to be one Int64 plane over the
    // halo rect.
    static const BlockView* boundRaster(const OperationContext& context, const std::string& binding,
                                        const std::string& where) {
        const BlockView* raster = context.auxiliary(binding.c_str());
        if (raster == nullptr) {
            fail(where + ": no raster is bound under '" + binding + "'");
        }
        if (raster->planeCount() != 1 || raster->planeType(0) != DataType::Int64) {
            fail(where + ": the raster bound under '" + binding + "' is not one Int64 plane");
        }
        const Rect64 halo = context.haloRectAtLevel();
        if (raster->width() != halo.width || raster->height() != halo.height) {
            internal("the raster bound under '" + binding + "' does not cover the halo rect");
        }
        return raster;
    }

    // Groups the parts 1..P of @p parts by anchor: objectOfPart[p] is the
    // object of part p (index 0 unused), objects are in increasing anchor order.
    template <typename AnchorAt>
    static void groupParts(const std::vector<int32_t>& parts, int64_t width, int64_t height, const AnchorAt& anchorAt,
                           std::vector<int32_t>& objectOfPart, std::vector<RawObject>& objects) {
        int32_t partCount = 0;
        for (const int32_t part : parts) {
            partCount = std::max(partCount, part);
        }
        // Each part's anchor, read at its first pixel.
        std::vector<std::pair<int64_t, int32_t>> anchorOfPart(static_cast<size_t>(partCount),
                                                               std::pair<int64_t, int32_t>(-1, 0));
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const int32_t part = parts[static_cast<size_t>(y * width + x)];
                if (part > 0 && anchorOfPart[static_cast<size_t>(part - 1)].first == -1) {
                    anchorOfPart[static_cast<size_t>(part - 1)] = {anchorAt(x, y), part};
                }
            }
        }
        std::sort(anchorOfPart.begin(), anchorOfPart.end());
        objectOfPart.assign(static_cast<size_t>(partCount) + 1, -1);
        for (const auto& entry : anchorOfPart) {
            if (objects.empty() || objects.back().anchor != entry.first) {
                RawObject object;
                object.anchor = entry.first;
                objects.push_back(object);
            }
            objectOfPart[static_cast<size_t>(entry.second)] = static_cast<int32_t>(objects.size()) - 1;
        }
    }

    // The join key of an oversize object kept: its raw anchor with bit 62 set.
    // InternalError for an anchor that already has it, whose key could meet a
    // pixel corner's.
    static int64_t oversizeKey(int64_t anchor) {
        if ((anchor & kOversizeKeyBit) != 0) {
            internal("the raw anchor " + std::to_string(anchor) + " (level-0 pixel (" +
                     std::to_string(anchor & ((int64_t(1) << 31) - 1)) + ", " + std::to_string(anchor >> 31) +
                     ")) already has bit 62 set, which marks an oversize object's join key");
        }
        return anchor | kOversizeKeyBit;
    }

    // @p anchor is the object's, or of a group of @p count its first member's.
    [[noreturn]] void failOversize(int64_t anchor, int32_t count, int64_t boxWidth, int64_t boxHeight) const {
        const int64_t x = anchor & ((int64_t(1) << 31) - 1);
        const int64_t y = anchor >> 31;
        const std::string what =
            count == 1 ? "the object" : "the group of " + std::to_string(count) + " objects whose first is";
        fail(what + " anchored at level-0 pixel (" + std::to_string(x) + ", " + std::to_string(y) +
             ") is wider or higher than maximumObjectSizePx (" + std::to_string(size_) +
             "): its bounding box spans at least " + std::to_string(boxWidth) + " x " + std::to_string(boxHeight) +
             " level pixels");
    }

    // Per object of @p objectMap (an object index per context pixel, -1 for
    // none), the index of the first action whose selection holds the object's
    // anchor at any of its pixels in the context; -1 for none.
    std::vector<int32_t> ownersOf(const std::vector<int32_t>& objectMap, int64_t width, int64_t height,
                                  const std::vector<RawObject>& objects,
                                  const std::vector<const BlockView*>& selections) const {
        std::vector<int32_t> ownerOf(objects.size(), -1);
        for (size_t k = 0; k < selections.size(); ++k) {
            for (int64_t y = 0; y < height; ++y) {
                for (int64_t x = 0; x < width; ++x) {
                    const int32_t index = objectMap[static_cast<size_t>(y * width + x)];
                    if (index >= 0 && ownerOf[static_cast<size_t>(index)] == -1 &&
                        loadInt64(*selections[k], x, y) == objects[static_cast<size_t>(index)].anchor) {
                        ownerOf[static_cast<size_t>(index)] = static_cast<int32_t>(k);
                    }
                }
            }
        }
        return ownerOf;
    }

    // Evaluates @p action's chain on the block of @p group, whose mask inMask(x,
    // y) tells in context pixels, and marks its pieces (Pieces), each tagged
    // with the anchors of the members it shares a pixel with, or with all of
    // @p groupAnchors when it lies in a bridge. Marks nothing and returns Whole
    // when the mask is to be emitted as one object instead, its pieces absorbed
    // into one or the split failing the neck test, and Nothing when the chain
    // labelled none of its pixels, so the group is removed. objectAt(x, y) is a
    // context pixel's object, -1 for none, and @p anchorOf the objects' anchors.
    template <typename InMask, typename ObjectAt, typename Mark>
    Refined refine(const OperationContext& context, const Action& action, const ObjectGroup& group,
                   const InMask& inMask, const ObjectAt& objectAt, const std::vector<int64_t>& anchorOf,
                   const std::vector<int64_t>& groupAnchors, const Mark& mark, std::vector<Emitted>& emitted) const {
        const BlockView& in = context.input();
        const Rect64 halo = context.haloRectAtLevel();
        const int64_t grow = action.chain.halo().left;
        const int64_t blockWidth = static_cast<int64_t>(group.maxX) - group.minX + 1 + 2 * grow;
        const int64_t blockHeight = static_cast<int64_t>(group.maxY) - group.minY + 1 + 2 * grow;
        // Block pixel (0, 0) is context pixel (originX, originY).
        const int64_t originX = group.minX - grow;
        const int64_t originY = group.minY - grow;
        const auto inBlockMask = [&](int64_t bx, int64_t by) {
            const int64_t x = bx + originX;
            const int64_t y = by + originY;
            return x >= group.minX && x <= group.maxX && y >= group.minY && y <= group.maxY && inMask(x, y);
        };

        // The input planes under the mask's pixels, zero elsewhere.
        const DataType type = in.planeType(0);
        const int64_t sampleBytes = dataTypeSizeBytes(type);
        const int32_t planeCount = in.planeCount();
        const int64_t rowBytes = blockWidth * sampleBytes;
        std::vector<uint8_t> samples(static_cast<size_t>(rowBytes * blockHeight * planeCount), 0);
        std::vector<BlockPlane> planes;
        for (int32_t p = 0; p < planeCount; ++p) {
            uint8_t* plane = samples.data() + static_cast<size_t>(p) * static_cast<size_t>(rowBytes * blockHeight);
            const auto* source = static_cast<const uint8_t*>(in.planeData(p));
            for (int64_t by = grow; by < blockHeight - grow; ++by) {
                for (int64_t bx = grow; bx < blockWidth - grow; ++bx) {
                    if (inBlockMask(bx, by)) {
                        std::memcpy(plane + by * rowBytes + bx * sampleBytes,
                                    source + (by + originY) * in.planeRowStrideBytes(p) + (bx + originX) * sampleBytes,
                                    static_cast<size_t>(sampleBytes));
                    }
                }
            }
            planes.push_back(BlockPlane{plane, type, rowBytes, in.planeSourceChannel(p)});
        }
        const Rect64 blockRect{halo.x + originX, halo.y + originY, blockWidth, blockHeight};
        const Point64 topLeft = context.toLevel0(Point64{blockRect.x, blockRect.y});
        const Point64 bottomRight =
            context.toLevel0(Point64{blockRect.x + blockRect.width, blockRect.y + blockRect.height});
        const Rect64 slideRect{topLeft.x, topLeft.y, std::max<int64_t>(bottomRight.x - topLeft.x, 1),
                               std::max<int64_t>(bottomRight.y - topLeft.y, 1)};
        const BlockView input(blockWidth, blockHeight, slideRect, context.level(), planes.data(), planeCount);
        std::vector<int32_t> chainLabels(static_cast<size_t>(blockWidth * blockHeight), 0);
        const BlockPlane labelPlane{chainLabels.data(), DataType::Int32, blockWidth * 4, in.planeSourceChannel(0)};
        BlockView labelView(blockWidth, blockHeight, slideRect, context.level(), &labelPlane, 1);
        BlockInputs block;
        block.input = &input;
        block.rectAtLevel = blockRect;
        block.level = context.level();
        block.levelScale = context.levelScale();
        block.pixelSizeMicrons = context.pixelSizeMicrons();
        action.chain.evaluate(block, labelView, context.cancellation());
        std::vector<uint8_t>().swap(samples);

        // The pieces: the 4-connected parts of the mask's labelled pixels,
        // two labels meeting being two pieces.
        std::vector<int32_t> pieces(static_cast<size_t>(blockWidth * blockHeight), 0);
        const auto chainLabel = [&](int64_t bx, int64_t by) {
            return chainLabels[static_cast<size_t>(by * blockWidth + bx)];
        };
        detail::labelRegions(
            pieces.data(), blockWidth, blockWidth, blockHeight, false, blockWidth * blockHeight, kName,
            [&](int64_t bx, int64_t by) { return chainLabel(bx, by) > 0 && inBlockMask(bx, by); },
            [&](int64_t bx, int64_t by, int64_t nx, int64_t ny) { return chainLabel(bx, by) == chainLabel(nx, ny); });
        std::vector<int32_t>().swap(chainLabels);

        // Small pieces are absorbed; a split absorbed into one piece, or
        // failing the neck test, leaves the mask whole.
        const int32_t found = pieces.empty() ? 0 : *std::max_element(pieces.begin(), pieces.end());
        const int32_t pieceCount =
            detail::absorbSmallPieces(pieces.data(), blockWidth, blockHeight, action.minimumPieceAreaPx);
        if (found >= 2 && pieceCount == 1) {
            return Refined::Whole;
        }
        if (pieceCount >= 2 && action.maximumNeckRatio < 1.0) {
            const std::vector<float> distance = maskDistance(blockWidth, blockHeight, slideRect, context.level(),
                                                               in.planeSourceChannel(0), inBlockMask);
            if (!detail::neckTestPasses(pieces.data(), distance.data(), blockWidth, blockHeight,
                                        action.maximumNeckRatio)) {
                return Refined::Whole;
            }
        }

        // Each piece's key: the packed level-0 corner of its first pixel; the
        // labels are numbered in the order their first pixel is met.
        const auto base = static_cast<int32_t>(emitted.size());
        for (int64_t by = 0; by < blockHeight; ++by) {
            for (int64_t bx = 0; bx < blockWidth; ++bx) {
                const int32_t piece = pieces[static_cast<size_t>(by * blockWidth + bx)];
                if (piece > static_cast<int32_t>(emitted.size()) - base) {
                    const Point64 corner = context.toLevel0(Point64{blockRect.x + bx, blockRect.y + by});
                    emitted.push_back(Emitted{packedAnchor(corner), {}});
                }
            }
        }
        // Each (piece, object) sharing a pixel once, ascending: objects are
        // numbered in anchor order, so each piece's tags come out ascending.
        std::vector<std::pair<int32_t, int32_t>> shared;
        for (int64_t by = 0; by < blockHeight; ++by) {
            for (int64_t bx = 0; bx < blockWidth; ++bx) {
                const int32_t piece = pieces[static_cast<size_t>(by * blockWidth + bx)];
                if (piece == 0) {
                    continue;
                }
                const std::pair<int32_t, int32_t> entry(piece, objectAt(bx + originX, by + originY));
                if (entry.second >= 0 && (shared.empty() || shared.back() != entry)) {
                    shared.push_back(entry);
                }
            }
        }
        std::sort(shared.begin(), shared.end());
        shared.erase(std::unique(shared.begin(), shared.end()), shared.end());
        for (const auto& entry : shared) {
            emitted[static_cast<size_t>(base + entry.first - 1)].provenance.push_back(
                anchorOf[static_cast<size_t>(entry.second)]);
        }
        for (size_t e = static_cast<size_t>(base); e < emitted.size(); ++e) {
            if (emitted[e].provenance.empty()) {
                emitted[e].provenance = groupAnchors;
            }
        }
        mark(group.minX, group.minY, group.maxX, group.maxY, [&](int64_t x, int64_t y) {
            const int32_t piece = pieces[static_cast<size_t>((y - originY) * blockWidth + (x - originX))];
            return piece > 0 ? base + piece : 0;
        });
        return pieceCount > 0 ? Refined::Pieces : Refined::Nothing;
    }

    // The exact Euclidean distance transform of a group's mask over its block
    // of @p width x @p height pixels, inMask(bx, by) telling the mask's pixels:
    // per block pixel, the distance to the nearest pixel outside the mask, at
    // most maximumObjectSizePx. It is laid out with a background pixel around
    // the block, so that the block's edge bounds the mask as background does.
    template <typename InMask>
    std::vector<float> maskDistance(int64_t width, int64_t height, const Rect64& slideRect, int32_t level,
                                    int32_t sourceChannel, const InMask& inMask) const {
        const int64_t maskWidth = width + 2;
        std::vector<uint8_t> mask(static_cast<size_t>(maskWidth * (height + 2)), 0);
        for (int64_t by = 0; by < height; ++by) {
            for (int64_t bx = 0; bx < width; ++bx) {
                mask[static_cast<size_t>((by + 1) * maskWidth + bx + 1)] = inMask(bx, by) ? 1 : 0;
            }
        }
        const BlockPlane plane{mask.data(), DataType::Byte, maskWidth, sourceChannel};
        const BlockView view(maskWidth, height + 2, slideRect, level, &plane, 1);
        std::vector<float> distance(static_cast<size_t>(width * height), 0.0f);
        detail::exactDistance(name(), view, 0, size_, 1, 1, width, height,
                              reinterpret_cast<unsigned char*>(distance.data()),
                              width * static_cast<int64_t>(sizeof(float)));
        return distance;
    }

    std::string auxiliaryName_;
    int32_t size_;
    OversizeObjects oversize_;
    std::vector<Action> actions_;
    bool derivedFromEdges_;
    detail::MeasurementPlan plan_;
    int32_t halo_ = 0;
    int64_t bytesPerTile_ = 0;
    OperationParameters parameters_;
};

// Checks the values and creates the operation from them and @p actions.
OperationPtr makeFrom(const detail::RefineObjectsValues& p, std::vector<Action> actions) {
    if (p.auxiliaryName.empty()) {
        fail("parameter 'auxiliaryName' must not be empty");
    }
    if (p.maximumObjectSizePx < 1 || p.maximumObjectSizePx > kMaximumObjectSizePx) {
        fail("parameter 'maximumObjectSizePx' must be from 1 to 4096");
    }
    if (p.oversize != OversizeObjects::Keep && p.oversize != OversizeObjects::Drop &&
        p.oversize != OversizeObjects::Fail) {
        fail("parameter 'oversizeObjects' is not an OversizeObjects");
    }
    if (p.minimumAreaPx < 0) {
        fail("parameter 'minimumAreaPx' must not be negative");
    }
    for (size_t k = 0; k < actions.size(); ++k) {
        checkAction(k, actions[k], p.maximumObjectSizePx);
    }
    return std::make_shared<RefineObjectsOperation>(p, std::move(actions));
}

OperationPtr refineObjectsFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    detail::RefineObjectsValues p;
    p.auxiliaryName = bag.getString("auxiliaryName", "");
    const int64_t size = bag.getInt("maximumObjectSizePx", 64);
    if (size < 1 || size > kMaximumObjectSizePx) {
        bag.throwBadValue("maximumObjectSizePx", "must be from 1 to 4096");
    }
    p.maximumObjectSizePx = static_cast<int32_t>(size);
    p.oversize = bag.getEnum("oversizeObjects", OversizeObjects::Keep, kOversizeSpellings, 3);
    const std::string actions = bag.getString("actions", "[]");
    p.derivedFromEdges = bag.getBool("derivedFromEdges", true);
    const char* measurements = bag.getString("measurements", nullptr);
    if (measurements != nullptr) {
        MeasurementSelection selection;
        if (!detail::parseMeasurementSelection(measurements, selection)) {
            bag.throwBadValue("measurements", "is not a comma-separated list of MeasurementKind spellings");
        }
        p.measurements = selection;
    }
    p.minimumAreaPx = bag.getInt("minimumAreaPx", 0);
    p.targetLayer = bag.getString("targetLayer", "");
    bag.finish();
    return makeFrom(p, parseActions(actions.c_str()));
}

void checkNotMovedFrom(const void* impl, const char* what) {
    if (impl == nullptr) {
        throw InvalidArgumentError((std::string(what) + ": the parameters were moved from").c_str());
    }
}

void checkNotNull(const char* value, const char* what, const char* key) {
    if (value == nullptr) {
        throw InvalidArgumentError((std::string(what) + ": parameter '" + key + "' must not be null").c_str());
    }
}

constexpr const char* kAction = "RefineAction";
constexpr const char* kParameters = "RefineObjectsParameters";

} // namespace

RefineAction::RefineAction() : impl_(std::make_unique<Impl>()) {}

RefineAction::RefineAction(const RefineAction& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

RefineAction::RefineAction(RefineAction&& other) noexcept = default;

RefineAction& RefineAction::operator=(const RefineAction& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

RefineAction& RefineAction::operator=(RefineAction&& other) noexcept = default;

RefineAction::~RefineAction() = default;

RefineAction& RefineAction::select(const char* binding) {
    checkNotMovedFrom(impl_.get(), kAction);
    checkNotNull(binding, kAction, "select");
    impl_->select = binding;
    return *this;
}

RefineAction& RefineAction::addOperation(const char* name, const OperationParameters& parameters) {
    checkNotMovedFrom(impl_.get(), kAction);
    checkNotNull(name, kAction, "name");
    impl_->operations.emplace_back(name, parameters);
    return *this;
}

RefineAction& RefineAction::minimumPieceAreaPx(int64_t areaPx) {
    checkNotMovedFrom(impl_.get(), kAction);
    impl_->minimumPieceAreaPx = areaPx;
    return *this;
}

RefineAction& RefineAction::maximumNeckRatio(double ratio) {
    checkNotMovedFrom(impl_.get(), kAction);
    impl_->maximumNeckRatio = ratio;
    return *this;
}

RefineAction& RefineAction::mergeDistancePx(int32_t distancePx) {
    checkNotMovedFrom(impl_.get(), kAction);
    impl_->mergeDistancePx = distancePx;
    return *this;
}

RefineAction& RefineAction::minimumBridgeIntensityFraction(double fraction) {
    checkNotMovedFrom(impl_.get(), kAction);
    impl_->minimumBridgeIntensityFraction = fraction;
    return *this;
}

RefineObjectsParameters::RefineObjectsParameters() : impl_(std::make_unique<Impl>()) {}

RefineObjectsParameters::RefineObjectsParameters(const RefineObjectsParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

RefineObjectsParameters::RefineObjectsParameters(RefineObjectsParameters&& other) noexcept = default;

RefineObjectsParameters& RefineObjectsParameters::operator=(const RefineObjectsParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::operator=(RefineObjectsParameters&& other) noexcept = default;

RefineObjectsParameters::~RefineObjectsParameters() = default;

RefineObjectsParameters& RefineObjectsParameters::auxiliaryName(const char* bindingName) {
    checkNotMovedFrom(impl_.get(), kParameters);
    checkNotNull(bindingName, kParameters, "auxiliaryName");
    impl_->auxiliaryName = bindingName;
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::maximumObjectSizePx(int32_t sizePx) {
    checkNotMovedFrom(impl_.get(), kParameters);
    impl_->maximumObjectSizePx = sizePx;
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::oversizeObjects(OversizeObjects behaviour) {
    checkNotMovedFrom(impl_.get(), kParameters);
    impl_->oversize = behaviour;
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::addAction(const RefineAction& action) {
    checkNotMovedFrom(impl_.get(), kParameters);
    const detail::RefineActionValues* values = detail::RefineObjectsParametersAccess::values(action);
    if (values == nullptr) {
        throw InvalidArgumentError("RefineObjectsParameters: parameter 'action' was moved from");
    }
    impl_->actions.push_back(*values);
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::derivedFromEdges(bool tagged) {
    checkNotMovedFrom(impl_.get(), kParameters);
    impl_->derivedFromEdges = tagged;
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get(), kParameters);
    impl_->measurements = selection;
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::minimumAreaPx(int64_t areaPx) {
    checkNotMovedFrom(impl_.get(), kParameters);
    impl_->minimumAreaPx = areaPx;
    return *this;
}

RefineObjectsParameters& RefineObjectsParameters::targetLayer(const char* layerName) {
    checkNotMovedFrom(impl_.get(), kParameters);
    checkNotNull(layerName, kParameters, "targetLayer");
    impl_->targetLayer = layerName;
    return *this;
}

OperationPtr makeRefineObjects(const RefineObjectsParameters& parameters) {
    const detail::RefineObjectsValues* p = detail::RefineObjectsParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    std::vector<Action> actions;
    for (size_t k = 0; k < p->actions.size(); ++k) {
        const detail::RefineActionValues& values = p->actions[k];
        Action action;
        action.select = values.select;
        action.chain = chainOf(k, values);
        action.minimumPieceAreaPx = values.minimumPieceAreaPx;
        action.maximumNeckRatio = values.maximumNeckRatio;
        action.mergeDistancePx = values.mergeDistancePx;
        action.minimumBridgeIntensityFraction = values.minimumBridgeIntensityFraction;
        actions.push_back(std::move(action));
    }
    return makeFrom(*p, std::move(actions));
}

namespace detail {

OperationFactoryPtr makeRefineObjectsFactory() {
    // The default bag names no raw binding, which the operation refuses; the
    // declarations are those of the defaults with one named.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Merges, splits, reshapes or removes the selected objects of a layer and passes the others on.",
            {ParameterDescriptor::rasterBinding("auxiliaryName")
                 .required()
                 .description("The anchor raster of the objects to refine; not empty"),
             ParameterDescriptor::integer("maximumObjectSizePx")
                 .defaultInt(64)
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumObjectSizePx))
                 .unit("px")
                 .description("Largest width and height of an object that is refined; a larger one is oversize"),
             ParameterDescriptor::enumeration("oversizeObjects", kOversizeSpellings, 3)
                 .defaultText("Keep")
                 .description("What happens to an object larger than maximumObjectSizePx: it is kept unchanged, is "
                              "dropped or fails the run"),
             ParameterDescriptor::text("actions")
                 .defaultText("[]")
                 .description("The actions, as the text of a JSON array of objects with the keys select (required: "
                              "the binding of the selection raster), operations (array of {name, parameters}, "
                              "default []: remove the object, or with mergeDistancePx emit each merged group "
                              "whole), minimumPieceAreaPx (integer of at least 0, default 0, in level pixels), "
                              "maximumNeckRatio (0 to 1, default 1), mergeDistancePx "
                              "(integer, in level pixels, 0 to maximumObjectSizePx; -1 or absent: no merging) and "
                              "minimumBridgeIntensityFraction (0 to 1, default 0; above 0 needs a mergeDistancePx "
                              "of at least 1); the first action whose selection holds an object applies to it"),
             ParameterDescriptor::boolean("derivedFromEdges")
                 .defaultBool(true)
                 .description("Whether each object is linked to the object it was derived from"),
             measurementsParameter(formatMeasurementSelection(MeasurementSelection::standard()).c_str()),
             ParameterDescriptor::integer("minimumAreaPx")
                 .defaultInt(0)
                 .minimum(0)
                 .unit("px^2")
                 .description("Smallest area of an object that is kept, in level-0 pixels; 0: no lower bound"),
             targetLayerParameter()}},
        &refineObjectsFromParameters, makeRefineObjects(RefineObjectsParameters().auxiliaryName("raw")),
        "Analytic: an object in no selection leaves as the 4-connected component of the anchor mask, keyed by its "
        "anchor; a selected two-disc clump split by a distance-transform watershed chain gives two objects whose "
        "areas are within 5% of each disc's share; a chain labelling nothing removes the object; a chain labelling "
        "part replaces it; the first matching action applies; oversize objects are kept, dropped or fail the run; "
        "selected objects touching or within mergeDistancePx leave as one object holding their pixels and the "
        "bridges between them, linked to each",
        "O(n) in the pixels of the halo'd tile for labelling and grouping, plus for a merging action the pair search, "
        "O(m log m + m q) for the m objects it owns, q the most of them within mergeDistancePx of one object's rows, "
        "and for each pair whose boxes are that near the pixels of the rectangle holding both, grown by "
        "mergeDistancePx + 2, and O(mergeDistancePx^3) for its path, plus per selected object or merged group its "
        "chain's cost on a block of at most (maximumObjectSizePx + 2h)^2 pixels, plus O(v) in the vertices of the "
        "traced rings");
}

} // namespace detail

} // namespace slideio::processor
