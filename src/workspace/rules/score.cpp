// Requirements: UR-CLS-2, UR-STG-14, UR-ALG-9
#include <workspace/rules/builtin_rules.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/reporting/scores.hpp>

#include <algorithm/detail/bag.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kName = "object.score";
constexpr int64_t kMaxBins = 4;
constexpr int64_t kCellsPerCancellationCheck = 4096;  // as storage's aggregate

struct Values {
    std::string cells;
    std::string classes;
    std::string classMeasurement;
    int64_t bins = 0;
    int64_t positiveFrom = 0;
    std::string prefix;
    int64_t minimumCells = 0;
};

[[noreturn]] void refuse(const char* key, const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

// What the values may be, as far as they tell without a workspace.
void checkValues(const Values& values) {
    if (values.cells.empty()) refuse("cells", "must not be empty");
    if (values.classes.empty()) refuse("classes", "must not be empty");
    if (values.classMeasurement.empty()) refuse("classMeasurement", "must not be empty");
    if (values.bins != 2 && values.bins != kMaxBins) refuse("bins", "must be 2 or 4");
    if (values.positiveFrom < 1 || values.positiveFrom >= values.bins) {
        refuse("positiveFrom", "must be at least 1 and below bins");
    }
    if (values.prefix.empty()) refuse("prefix", "must not be empty");
    if (values.prefix.back() == '.') refuse("prefix", "must not end with a dot");
    if (values.minimumCells < 0) refuse("minimumCells", "must not be negative");
    if (values.minimumCells > std::numeric_limits<int32_t>::max()) {  // ScoreSummary's type
        refuse("minimumCells", "must be at most 2147483647");
    }
}

// Takes values checkValues() has passed.
class ScoreRule : public ObjectRule {
public:
    explicit ScoreRule(Values values) : values_(std::move(values)) {}

    const char* name() const noexcept override { return kName; }

    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        const std::string layer = "names layer \"" + values_.cells + "\", which ";
        if (!stage.readsLayerNamed(values_.cells.c_str())) {
            refuse("cells", layer + "the stage does not declare with readsLayer");
        }
        const LayerId cells = context.layerNamed(values_.cells.c_str());
        if (!cells.isValid()) refuse("cells", layer + "the workspace does not have");
        if (cells == stage.selectionLayer()) refuse("cells", layer + "is the layer the stage selects");

        const std::string classifier = "names stage \"" + values_.classes + "\", which ";
        if (!stage.dependsOnStage(values_.classes.c_str())) {
            refuse("classes", classifier + "the stage does not declare with dependsOn");
        }
        const StageId classes = context.stageNamed(values_.classes.c_str());
        if (!classes.isValid()) refuse("classes", classifier + "the workspace does not have");
        checkClassifier(context, classes);
    }

    void prepare(RuleContext& context, const ObjectQuery&) override {
        context_ = &context;
        cells_ = context.layerNamed(values_.cells.c_str());
        classes_ = context.stageNamed(values_.classes.c_str());
    }

    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        context_->cancellation().throwIfCancelled();
        const ScoreSummary summary = countCells(object.record().geometry());
        const auto figure = [&](const char* name, double value) {
            sink.assertMeasurement(object.id(), (values_.prefix + "." + name).c_str(), value,
                                   MeasurementUnit::Dimensionless);
        };
        // Without a classified cell, or with two bins, some scores are no number.
        const auto score = [&](const char* name, double value) {
            if (!std::isnan(value)) figure(name, value);
        };
        figure("cells", static_cast<double>(summary.cells()));
        figure("unclassified", static_cast<double>(summary.unclassified()));
        if (!summary.scored()) return false;
        figure("positive", static_cast<double>(summary.positive()));
        score("positivity", summary.positivity());
        score("h_score", summary.hScore());
        score("allred", summary.allred());
        return true;
    }

private:
    // Refuses a `classMeasurement` or `bins` other than what the stage asserts, when it runs
    // object.threshold_classes.
    void checkClassifier(const RuleContext& context, StageId classes) const {
        const char* rule = nullptr;
        OperationParameters parameters;
        if (!context.stageRule(classes, rule, parameters)) return;
        if (std::strcmp(rule, "object.threshold_classes") != 0) return;
        if (values_.classMeasurement != "class") {
            refuse("classMeasurement", "is \"" + values_.classMeasurement + "\" but stage \"" + values_.classes +
                                           "\" asserts \"class\"");
        }
        const int64_t produced = int64_t{parameters.getDoubleArray("cutoffs", nullptr, 0)} + 1;
        if (values_.bins != produced) {
            refuse("bins", "is " + std::to_string(values_.bins) + " but stage \"" + values_.classes +
                               "\" produces " + std::to_string(produced) + " bins");
        }
    }

    // The scores of the cells whose anchor the region holds. Nothing of the stage's selection,
    // which describes regions, applies to them.
    ScoreSummary countCells(const Polygon& region) const {
        const ObjectQuery query = ObjectQuery()
                                      .layer(cells_)
                                      .withinPolygon(region, SpatialPredicate::AnchorInside)
                                      .visibility(StageVisibility::CompletedOnly);
        std::array<int64_t, kMaxBins> perBin{};
        int64_t unclassified = 0;
        const CursorPtr cursor = context_->objects().query(query);
        for (int64_t cell = 1; cursor->next(); ++cell) {
            if (cell % kCellsPerCancellationCheck == 0) context_->cancellation().throwIfCancelled();
            double value = 0.0;
            const bool found = context_->view(cursor->current())
                                   .assertedMeasurement(values_.classMeasurement.c_str(), classes_, value);
            // Bin b holds b <= value < b + 1.
            if (found && value >= 0.0 && value < static_cast<double>(values_.bins)) {
                ++perBin[static_cast<size_t>(std::floor(value))];
            } else {
                ++unclassified;
            }
        }
        return ScoreSummary::fromCounts(perBin.data(), static_cast<int32_t>(values_.bins), unclassified,
                                        static_cast<int32_t>(values_.positiveFrom),
                                        static_cast<int32_t>(values_.minimumCells));
    }

    Values values_;
    const RuleContext* context_ = nullptr;  // from prepare(); it outlives the pass
    LayerId cells_;
    StageId classes_;
};

class ScoreFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kName; }

    // Refuses every value it can tell is wrong without a workspace; whether `cells` and
    // `classes` name what the stage declares, and `bins` fits the classifier, is validate()'s.
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        BagReader bag(kName, parameters);
        const auto requiredText = [&bag](const char* key) {
            const char* const text = bag.getString(key, nullptr);
            if (text == nullptr) bag.throwBadValue(key, "is required");
            return std::string(text);
        };
        Values values;
        values.cells = requiredText("cells");
        values.classes = requiredText("classes");
        values.classMeasurement = bag.getString("classMeasurement", "class");
        if (!bag.contains("bins")) bag.throwBadValue("bins", "is required");
        values.bins = bag.getInt("bins", 0);
        values.positiveFrom = bag.getInt("positiveFrom", 1);
        values.prefix = requiredText("prefix");
        values.minimumCells = bag.getInt("minimumCells", 1);
        bag.finish();
        checkValues(values);
        return std::make_unique<ScoreRule>(std::move(values));
    }

    const char* description() const override {
        return "Scores each region from the classes a stage asserted on the cells whose anchor it holds: cell "
               "counts, positivity, H-score and Allred, as <prefix>.<figure>.";
    }

    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) visit(parameter, context);
    }

    const char* correctnessReference() const override {
        return "Allred, Harvey, Berardo and Clark 1998 (Allred); McCarty et al. 1985 (H-score); the intensity "
               "score from binned cells is this library's definition (docs/algorithms/scoring.md)";
    }

private:
    const std::vector<ParameterDescriptor> parameters_ = {
        ParameterDescriptor::text("cells").required().description("The layer of the cells, named with readsLayer too"),
        ParameterDescriptor::text("classes").required().description(
            "The stage that asserted the cells' classes, named with dependsOn too"),
        ParameterDescriptor::text("classMeasurement")
            .defaultText("class")
            .description("Name of the asserted measurement that holds a cell's bin index"),
        ParameterDescriptor::integer("bins").required().minimum(2).maximum(4).description(
            "How many bins the classifier produces, 2 or 4; the H-score and Allred need 4"),
        ParameterDescriptor::integer("positiveFrom")
            .defaultInt(1)
            .minimum(1)
            .description("The lowest bin that counts as positive, below bins"),
        ParameterDescriptor::text("prefix").required().description(
            "The start of the measurement names, <prefix>.<figure>; no dot at its end"),
        ParameterDescriptor::integer("minimumCells")
            .defaultInt(1)
            .minimum(0)
            .description("A region with fewer classified cells gets the cell counts only and counts as skipped")};
};

} // namespace

ObjectRuleFactoryPtr makeScoreFactory() { return std::make_shared<ScoreFactory>(); }

} // namespace slideio::processor::detail
