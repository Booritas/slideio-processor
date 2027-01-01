// Requirements: UR-SPA-3, UR-STG-14, UR-ALG-9
#include <workspace/rules/builtin_rules.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <algorithm/detail/bag.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kName = "object.density";
// The cells of the widest and of the tallest tile handed to the raster's writer.
constexpr int64_t kTileCells = 1024;
// More than any side of a scene, which fits 32 bits: it keeps llround of a huge cell size in range.
constexpr double kMaxCellSide = 1099511627776.0;  // 2^40

enum class Statistic { Count, Density, Sum, Mean };
constexpr const char* kStatistics[] = {"Count", "Density", "Sum", "Mean"};
constexpr int32_t kStatisticCount = 4;

struct Values {
    bool micrometres = false;  // the cell side is cellSizeUm, else cellSizePx
    double cellSizeUm = 0.0;
    int64_t cellSizePx = 0;
    Statistic statistic = Statistic::Count;
    std::string measurement;
    std::string assertedBy;
};

[[noreturn]] void refuse(const char* key, const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

// Whether a statistic is of a measurement, and not of the objects alone.
bool takesMeasurement(Statistic statistic) { return statistic == Statistic::Sum || statistic == Statistic::Mean; }

// What the values may be, as far as they tell without a workspace.
void checkValues(const Values& values) {
    if (values.micrometres && (!std::isfinite(values.cellSizeUm) || values.cellSizeUm <= 0.0)) {
        refuse("cellSizeUm", "must be finite and above 0");
    }
    if (!values.micrometres && values.cellSizePx < 0) refuse("cellSizePx", "must be at least 1");
    const std::string statistic = kStatistics[static_cast<int32_t>(values.statistic)];
    if (!takesMeasurement(values.statistic)) {
        if (!values.measurement.empty()) refuse("measurement", "has no use with statistic " + statistic);
        if (!values.assertedBy.empty()) refuse("assertedBy", "has no use with statistic " + statistic);
        return;
    }
    if (values.measurement.empty()) {
        if (!values.assertedBy.empty()) refuse("assertedBy", "needs the measurement it asserted, in measurement");
        refuse("measurement", "is needed by statistic " + statistic);
    }
}

// Takes values checkValues() has passed.
class DensityRule : public ObjectRule {
public:
    explicit DensityRule(Values values) : values_(std::move(values)) {}

    const char* name() const noexcept override { return kName; }

    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        if (!values_.micrometres && values_.cellSizePx == 0) refuse("cellSizePx", "or cellSizeUm is needed");
        double pixelSize = 0.0;
        const bool known = context.pixelSizeMicrometres(pixelSize);
        if (values_.micrometres && !known) refuse("cellSizeUm", "needs the workspace's pixel size");
        if (values_.statistic == Statistic::Density && !known) {
            refuse("statistic", "Density needs the workspace's pixel size");
        }
        checkAssertingStage(context, stage);

        cell_ = values_.micrometres ? std::max<int64_t>(1, std::llround(std::min(values_.cellSizeUm / pixelSize,
                                                                                 kMaxCellSide)))
                                    : values_.cellSizePx;
        scene_ = context.sceneRect();
        // Not (side + cell - 1) / cell, which a huge cell overflows.
        columns_ = (scene_.width - 1) / cell_ + 1;
        rows_ = (scene_.height - 1) / cell_ + 1;
        checkMemory(context.memoryCeilingBytes());
        if (values_.statistic == Statistic::Density) {
            const double side = static_cast<double>(cell_) * pixelSize / 1000.0;
            squareMillimetres_ = side * side;
        }
    }

    void prepare(RuleContext& context, const ObjectQuery&) override {
        context_ = &context;
        const size_t cells = static_cast<size_t>(columns_ * rows_);
        sums_.assign(cells, 0.0);
        if (takesMeasurement(values_.statistic)) counts_.assign(cells, 0);
        if (!values_.assertedBy.empty()) assertingStage_ = context.stageNamed(values_.assertedBy.c_str());
    }

    bool apply(const ObjectView& object, AnnotationSink&) override {
        context_->cancellation().throwIfCancelled();
        const Point64 anchor = object.id().anchorPoint();
        const int64_t x = anchor.x - scene_.x;
        const int64_t y = anchor.y - scene_.y;
        if (x < 0 || x >= scene_.width || y < 0 || y >= scene_.height) return false;
        const size_t at = static_cast<size_t>(y / cell_ * columns_ + x / cell_);
        if (!takesMeasurement(values_.statistic)) {
            sums_[at] += 1.0;
            return true;
        }
        double value = 0.0;
        if (!measurementOf(object, value)) return false;
        sums_[at] += value;
        ++counts_[at];
        return true;
    }

    void finish(RuleContext& context) override {
        RasterSink* sink = context.raster();
        if (sink == nullptr) throw InternalError("object.density: the run gave no raster to write");
        std::vector<double> samples;
        for (int64_t top = 0; top < rows_; top += kTileCells) {
            const int64_t height = std::min(kTileCells, rows_ - top);
            for (int64_t left = 0; left < columns_; left += kTileCells) {
                context.cancellation().throwIfCancelled();
                const int64_t width = std::min(kTileCells, columns_ - left);
                samples.resize(static_cast<size_t>(width * height));
                for (int64_t y = 0; y < height; ++y) {
                    for (int64_t x = 0; x < width; ++x) {
                        samples[static_cast<size_t>(y * width + x)] =
                            valueOf(static_cast<size_t>((top + y) * columns_ + left + x));
                    }
                }
                const BlockPlane plane{samples.data(), DataType::Float64,
                                       width * static_cast<int64_t>(sizeof(double)), 0};
                // The tile's cells in level-0 pixels; the last ones may reach past the scene.
                const Rect64 covered{scene_.x + left * cell_, scene_.y + top * cell_, width * cell_, height * cell_};
                sink->writeTile(BlockView(width, height, covered, 0, &plane, 1));
            }
        }
    }

private:
    void checkAssertingStage(const RuleContext& context, const StageDeclarationView& stage) const {
        if (values_.assertedBy.empty()) return;
        const std::string named = "names stage \"" + values_.assertedBy + "\", which ";
        if (!context.stageNamed(values_.assertedBy.c_str()).isValid()) {
            refuse("assertedBy", named + "the workspace does not have");
        }
        if (!stage.dependsOnStage(values_.assertedBy.c_str())) {
            refuse("assertedBy", named + "the stage does not declare with dependsOn");
        }
    }

    // Refuses a grid whose bytes exceed `ceiling`: 8 a cell, and 8 more for the counts of Sum and Mean.
    void checkMemory(int64_t ceiling) const {
        const int64_t perCell = takesMeasurement(values_.statistic) ? 16 : 8;
        const int64_t most = std::numeric_limits<int64_t>::max();
        // A side of a scene fits 32 bits, so the cells fit int64; their bytes may not.
        const int64_t cells = columns_ * rows_;
        const int64_t bytes = cells > most / perCell ? most : cells * perCell;
        if (bytes <= ceiling) return;
        std::ostringstream problem;
        if (values_.micrometres) {
            problem << values_.cellSizeUm;
        } else {
            problem << values_.cellSizePx;
        }
        problem << " gives a grid of " << columns_ << " x " << rows_ << " cells, " << bytes
                << " bytes, above the memory ceiling of " << ceiling << " bytes";
        refuse(values_.micrometres ? "cellSizeUm" : "cellSizePx", problem.str());
    }

    // The value `measurement` of the object: its producer's, or the one `assertedBy` asserted.
    bool measurementOf(const ObjectView& object, double& out) const {
        const char* name = values_.measurement.c_str();
        return values_.assertedBy.empty() ? object.measurement(name, out)
                                          : object.assertedMeasurement(name, assertingStage_, out);
    }

    // What the cell at `at` holds in the raster.
    double valueOf(size_t at) const {
        if (values_.statistic == Statistic::Density) return sums_[at] / squareMillimetres_;
        if (values_.statistic != Statistic::Mean) return sums_[at];
        // A mean of nothing is not 0.
        if (counts_[at] == 0) return std::numeric_limits<double>::quiet_NaN();
        return sums_[at] / static_cast<double>(counts_[at]);
    }

    Values values_;
    // From validate(): the cell side in level-0 pixels, the scene's rectangle and the grid's size.
    int64_t cell_ = 0;
    Rect64 scene_{0, 0, 0, 0};
    int64_t columns_ = 0;
    int64_t rows_ = 0;
    double squareMillimetres_ = 0.0;  // a cell's area, for Density
    const RuleContext* context_ = nullptr;  // from prepare(); it outlives the pass
    StageId assertingStage_;                // of `assertedBy`, when given
    // Row by row. The objects of each cell for Count and Density, else the sum of their
    // measurement, with counts_ the objects that have it.
    std::vector<double> sums_;
    std::vector<int64_t> counts_;
};

class DensityFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kName; }

    // Refuses every value it can tell is wrong without a workspace; that a cell size is given, the
    // pixel size, the grid's memory and whether `assertedBy` names what the stage declares are
    // validate()'s. A cell size of 0 is one not given.
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        BagReader bag(kName, parameters);
        Values values;
        values.cellSizeUm = bag.getDouble("cellSizeUm", 0.0);
        values.cellSizePx = bag.getInt("cellSizePx", 0);
        values.micrometres = values.cellSizeUm != 0.0;
        values.statistic = bag.getEnum("statistic", Statistic::Count, kStatistics, kStatisticCount);
        values.measurement = bag.getString("measurement", "");
        values.assertedBy = bag.getString("assertedBy", "");
        bag.finish();
        if (values.micrometres && values.cellSizePx != 0) {
            refuse("cellSizePx", "and cellSizeUm are both given; give one");
        }
        checkValues(values);
        return std::make_unique<DensityRule>(std::move(values));
    }

    const char* description() const override {
        return "Bins each object, by its anchor pixel, into a grid of square cells and writes the count, the "
               "density per square millimetre, or the sum or mean of a measurement of each cell as a raster.";
    }

    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) visit(parameter, context);
    }

    const char* correctnessReference() const override { return "Analytic: hand-laid objects on a grid"; }

    bool writtenRasterFormat(DataType& type, int32_t& planeCount) const override {
        type = DataType::Float64;
        planeCount = 1;
        return true;
    }

private:
    const std::vector<ParameterDescriptor> parameters_ = {
        ParameterDescriptor::real("cellSizeUm")
            .defaultReal(0.0)
            .minimum(0.0)
            .unit("um")
            .description("The side of a cell in micrometres, 0 when not given; give this or cellSizePx. Needs the "
                         "pixel size"),
        ParameterDescriptor::integer("cellSizePx")
            .defaultInt(0)
            .minimum(0)
            .unit("px")
            .description("The side of a cell in level-0 pixels, 0 when not given; give this or cellSizeUm"),
        ParameterDescriptor::enumeration("statistic", kStatistics, kStatisticCount)
            .defaultText("Count")
            .description("What a cell holds: the number of objects, that number per square millimetre, or the "
                         "sum or mean of a measurement; a mean of no object is NaN"),
        ParameterDescriptor::text("measurement")
            .defaultText("")
            .description("The measurement Sum and Mean take; objects without it are skipped"),
        ParameterDescriptor::text("assertedBy")
            .defaultText("")
            .description("The stage that asserted the measurement, named with dependsOn too; empty for the "
                         "producer's value")};
};

} // namespace

ObjectRuleFactoryPtr makeDensityFactory() { return std::make_shared<DensityFactory>(); }

} // namespace slideio::processor::detail
