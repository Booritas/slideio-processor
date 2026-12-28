// Requirements: UR-RES-22
#include <slideio/processor/storage/aggregate_query.hpp>

#include "storage/detail/aggregate_builder.hpp"
#include "storage/detail/errors.hpp"
#include "storage/detail/object_lookup.hpp"
#include "storage/detail/store_impl.hpp"

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr size_t kMaxHistogramEdges = 1024;
constexpr int64_t kRowsPerCancellationCheck = 4096;
constexpr int32_t kStatisticCount = static_cast<int32_t>(Statistic::AreaFraction) + 1;

// The statistics that read values, with their names for the refusal.
constexpr std::pair<Statistic, const char*> kValueStatistics[] = {
    {Statistic::Sum, "Sum"},           {Statistic::Mean, "Mean"},
    {Statistic::StdDev, "StdDev"},     {Statistic::Min, "Min"},
    {Statistic::Max, "Max"},           {Statistic::Percentile, "Percentile"},
    {Statistic::Histogram, "Histogram"}};

uint32_t bit(Statistic statistic) {
    return uint32_t{1} << static_cast<int32_t>(statistic);
}

bool isKnown(Statistic statistic) {
    const int32_t value = static_cast<int32_t>(statistic);
    return value >= 0 && value < kStatisticCount;
}

[[noreturn]] void refuse(const std::string& what) {
    const std::string message = "AggregateQuery: " + what;
    throw InvalidArgumentError(message.c_str());
}

template <class T>
const T& elementAt(const std::vector<T>& elements, int32_t index, const char* message) {
    if (index < 0 || static_cast<size_t>(index) >= elements.size()) {
        throw InvalidArgumentError(message);
    }
    return elements[static_cast<size_t>(index)];
}

} // namespace

class AggregateQuery::Impl {
public:
    bool hasSelection = false;
    ObjectQuery selection;
    std::string measurement;
    uint32_t statistics = bit(Statistic::Count);
    bool unknownStatistic = false;
    std::vector<double> percentiles;
    std::vector<double> edges;
    GroupBy groupBy = GroupBy::None;
    StageId groupStage;
    LayerId groupLayer;
    ObjectQuery regions;
    bool includeUngrouped = true;
    bool hasPixelSize = false;
    double pixelSize = 0.0;

    // A grouping replaces the previous one with everything it carried.
    void setGrouping(GroupBy by, StageId stage, LayerId layer, ObjectQuery regionQuery) {
        groupBy = by;
        groupStage = stage;
        groupLayer = layer;
        regions = std::move(regionQuery);
    }
};

class AggregateGroup::Impl {
public:
    GroupBy kind = GroupBy::None;
    LabelId label;
    std::string labelName;
    ObjectId object;
    int64_t count = 0;
    int64_t measured = 0;
    double sum = 0.0;
    double mean = kNaN;
    double stdDev = kNaN;
    double min = kNaN;
    double max = kNaN;
    std::vector<double> percentiles;
    std::vector<int64_t> bins;
    int64_t below = 0;
    int64_t above = 0;
    double areaSquareMicrometres = kNaN;
    double density = kNaN;
    double areaFraction = kNaN;
};

class AggregateResult::Impl {
public:
    std::vector<AggregateGroup> groups;
};

// The way aggregate() fills a group and a result.
struct detail::AggregateAccess {
    static AggregateGroup::Impl& of(AggregateGroup& group) { return *group.impl_; }
    static std::vector<AggregateGroup>& groupsOf(AggregateResult& result) { return result.impl_->groups; }
};

namespace {

// Reduces the rows of one group at a time. Values must arrive in ascending order.
class GroupAccumulator {
public:
    explicit GroupAccumulator(const AggregateQuery& query) {
        for (int32_t i = 0; i < query.percentileCount(); ++i) percentiles_.push_back(query.percentileAt(i));
        for (int32_t i = 0; i < query.histogramEdgeCount(); ++i) edges_.push_back(query.histogramEdgeAt(i));
        clear();
    }

    void clear() {
        count_ = measured_ = below_ = above_ = 0;
        sum_ = sumsq_ = areaSum_ = 0.0;
        min_ = max_ = kNaN;
        values_.clear();
        bins_.assign(edges_.empty() ? 0 : edges_.size() - 1, 0);
    }

    void addObject() { ++count_; }
    void addArea(double area) { areaSum_ += area; }
    void addValue(double v) {
        if (std::isnan(v)) return;  // not measured
        min_ = measured_ == 0 ? v : std::min(min_, v);
        max_ = measured_ == 0 ? v : std::max(max_, v);
        ++measured_;
        sum_ += v;
        sumsq_ += v * v;
        if (!percentiles_.empty()) values_.push_back(v);
        if (!edges_.empty()) {
            const auto above = std::upper_bound(edges_.begin(), edges_.end(), v);
            if (above == edges_.begin()) {
                ++below_;
            } else if (above == edges_.end()) {
                ++above_;
            } else {
                ++bins_[static_cast<size_t>(above - edges_.begin()) - 1];
            }
        }
    }

    // Writes the figures into `out`, an AggregateGroup::Impl, leaving its key alone.
    template <class GroupImpl>
    void writeTo(GroupImpl& out) const {
        out.count = count_;
        out.measured = measured_;
        out.sum = sum_;
        if (measured_ > 0) {
            const double n = static_cast<double>(measured_);
            out.mean = sum_ / n;
            out.stdDev = std::sqrt(std::max(0.0, sumsq_ / n - out.mean * out.mean));
            out.min = min_;
            out.max = max_;
        }
        for (const double p : percentiles_) out.percentiles.push_back(percentile(p));
        out.bins = bins_;
        out.below = below_;
        out.above = above_;
    }

private:
    // The nearest-rank percentile; p = 0 gives the minimum.
    double percentile(double p) const {
        if (values_.empty()) return kNaN;
        // Multiplied first: p / 100 is inexact and could lift a whole rank to the next one.
        const double rank = std::ceil(p * static_cast<double>(values_.size()) / 100.0);
        const size_t index = rank < 1.0 ? 0 : static_cast<size_t>(rank) - 1;
        return values_[std::min(index, values_.size() - 1)];
    }

    std::vector<double> percentiles_;
    std::vector<double> edges_;
    int64_t count_ = 0;
    int64_t measured_ = 0;
    double sum_ = 0.0;
    double sumsq_ = 0.0;
    double min_ = kNaN;
    double max_ = kNaN;
    double areaSum_ = 0.0;  // of the producer's area measurements, in square pixels
    std::vector<double> values_;  // only when percentiles are asked for
    std::vector<int64_t> bins_;
    int64_t below_ = 0;
    int64_t above_ = 0;
};

// The key columns of one row.
struct GroupKey {
    bool grouped = false;  // false for a NULL key
    int64_t key = 0;       // the label id, or the parent's layer id
    int64_t anchor = 0;    // the parent's packed anchor

    bool operator==(const GroupKey& other) const noexcept {
        return grouped == other.grouped && key == other.key && anchor == other.anchor;
    }
};

GroupKey keyOf(const detail::Statement& row) {
    GroupKey key;
    key.grouped = !row.columnIsNull(detail::kAggregateKey);
    if (key.grouped) {
        key.key = row.columnInt64(detail::kAggregateKey);
        key.anchor = row.columnInt64(detail::kAggregateKeyAnchor);  // 0 when NULL
    }
    return key;
}

// Runs the statement of `query` and appends its groups to `groups`, the label names aside.
void reduceRows(sqlite3* db, const detail::BuiltAggregate& built, const AggregateQuery& query,
                const CancellationToken& token, std::vector<AggregateGroup>& groups) {
    const GroupBy groupBy = query.groupBy();
    GroupAccumulator accumulator(query);
    GroupKey current;
    const auto finish = [&] {
        // The whole selection is a group whatever includeUngrouped() says.
        if (!current.grouped && groupBy != GroupBy::None && !query.includesUngrouped()) return;
        AggregateGroup group;
        auto& impl = detail::AggregateAccess::of(group);
        impl.kind = groupBy;
        if (current.grouped && groupBy == GroupBy::Parent) {
            impl.object = detail::objectIdOf(current.key, current.anchor);
        } else if (current.grouped) {
            impl.label = LabelId(static_cast<int32_t>(current.key));
        }
        accumulator.writeTo(impl);
        groups.push_back(std::move(group));
    };

    detail::Statement select(db, built.rowsSql.c_str());
    detail::bindValues(select, built.values);
    Polygon geometry;
    bool open = groupBy == GroupBy::None;  // that group exists even without a row
    for (int64_t row = 1; select.step(); ++row) {
        if (row % kRowsPerCancellationCheck == 0) token.throwIfCancelled();
        if (built.selection.hasPolygon) {
            detail::decodeRowGeometry(select, geometry, detail::kAggregateGeometry);
            if (!detail::matchesPolygon(built.selection, geometry)) continue;
        }
        const GroupKey key = keyOf(select);
        if (!open || !(key == current)) {
            if (open) finish();
            accumulator.clear();
            current = key;
            open = true;
        }
        accumulator.addObject();
        if (!select.columnIsNull(detail::kAggregateValue)) {
            accumulator.addValue(select.columnDouble(detail::kAggregateValue));
        }
        if (!select.columnIsNull(detail::kAggregateArea)) {
            accumulator.addArea(select.columnDouble(detail::kAggregateArea));
        }
    }
    if (open) finish();
}

} // namespace

// --- AggregateQuery ---

AggregateQuery::AggregateQuery() : impl_(std::make_unique<Impl>()) {}

AggregateQuery::AggregateQuery(const AggregateQuery& other)
    : impl_(std::make_unique<Impl>(other.view())) {}

AggregateQuery::AggregateQuery(AggregateQuery&& other) noexcept
    : impl_(std::move(other.impl_)) {}

AggregateQuery& AggregateQuery::operator=(const AggregateQuery& other) {
    if (this != &other) {
        impl_ = std::make_unique<Impl>(other.view());
    }
    return *this;
}

AggregateQuery& AggregateQuery::operator=(AggregateQuery&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

AggregateQuery::~AggregateQuery() = default;

AggregateQuery::Impl& AggregateQuery::ensure() {
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    return *impl_;
}

// A moved-from query reads as a default query.
const AggregateQuery::Impl& AggregateQuery::view() const noexcept {
    static const Impl defaults;
    return impl_ ? *impl_ : defaults;
}

AggregateQuery& AggregateQuery::selection(const ObjectQuery& query) {
    Impl& i = ensure();
    ObjectQuery copy(query); // may throw before any state changes
    i.selection = std::move(copy);
    i.hasSelection = true;
    return *this;
}

AggregateQuery& AggregateQuery::measurement(const char* name) {
    ensure().measurement = name ? name : "";
    return *this;
}

AggregateQuery& AggregateQuery::statistic(Statistic statistic) {
    Impl& i = ensure();
    if (isKnown(statistic)) {
        i.statistics |= bit(statistic);
    } else {
        i.unknownStatistic = true;
    }
    return *this;
}

AggregateQuery& AggregateQuery::percentile(double p) {
    Impl& i = ensure();
    i.percentiles.push_back(p);
    i.statistics |= bit(Statistic::Percentile);
    return *this;
}

AggregateQuery& AggregateQuery::histogram(const double* edges, int32_t count) {
    Impl& i = ensure();
    std::vector<double> copy;
    if (edges != nullptr && count > 0) {
        copy.assign(edges, edges + count);
    }
    i.edges = std::move(copy);
    i.statistics |= bit(Statistic::Histogram);
    return *this;
}

AggregateQuery& AggregateQuery::groupByProducerLabel() {
    ensure().setGrouping(GroupBy::ProducerLabel, StageId(), LayerId(), ObjectQuery());
    return *this;
}

AggregateQuery& AggregateQuery::groupByLabelsOf(StageId stage) {
    ensure().setGrouping(GroupBy::LabelsOfStage, stage, LayerId(), ObjectQuery());
    return *this;
}

AggregateQuery& AggregateQuery::groupByParent() {
    ensure().setGrouping(GroupBy::Parent, StageId(), LayerId(), ObjectQuery());
    return *this;
}

AggregateQuery& AggregateQuery::groupByRegionsOf(LayerId layer, const ObjectQuery& regions) {
    Impl& i = ensure();
    ObjectQuery copy(regions); // may throw before any state changes
    i.setGrouping(GroupBy::RegionsOf, StageId(), layer, std::move(copy));
    return *this;
}

AggregateQuery& AggregateQuery::includeUngrouped(bool include) {
    ensure().includeUngrouped = include;
    return *this;
}

AggregateQuery& AggregateQuery::pixelSizeMicrometres(double size) {
    Impl& i = ensure();
    i.hasPixelSize = true;
    i.pixelSize = size;
    return *this;
}

bool AggregateQuery::hasSelection() const noexcept { return view().hasSelection; }
const ObjectQuery& AggregateQuery::selectionValue() const noexcept { return view().selection; }
const char* AggregateQuery::measurementName() const noexcept { return view().measurement.c_str(); }

bool AggregateQuery::hasStatistic(Statistic statistic) const noexcept {
    return isKnown(statistic) && (view().statistics & bit(statistic)) != 0;
}

int32_t AggregateQuery::percentileCount() const noexcept {
    return static_cast<int32_t>(view().percentiles.size());
}

double AggregateQuery::percentileAt(int32_t index) const {
    return elementAt(view().percentiles, index, "percentile index out of range");
}

int32_t AggregateQuery::histogramEdgeCount() const noexcept {
    return static_cast<int32_t>(view().edges.size());
}

double AggregateQuery::histogramEdgeAt(int32_t index) const {
    return elementAt(view().edges, index, "histogram edge index out of range");
}

GroupBy AggregateQuery::groupBy() const noexcept { return view().groupBy; }
StageId AggregateQuery::groupStage() const noexcept { return view().groupStage; }
LayerId AggregateQuery::groupLayer() const noexcept { return view().groupLayer; }
const ObjectQuery& AggregateQuery::regionsValue() const noexcept { return view().regions; }
bool AggregateQuery::includesUngrouped() const noexcept { return view().includeUngrouped; }
bool AggregateQuery::hasPixelSize() const noexcept { return view().hasPixelSize; }
double AggregateQuery::pixelSizeValue() const noexcept { return view().pixelSize; }

void AggregateQuery::validate() const {
    const Impl& i = view();
    if (!i.hasSelection) {
        refuse("no selection");
    }
    if (i.unknownStatistic) {
        refuse("unknown statistic");
    }
    if (i.measurement.empty()) {
        for (const auto& [statistic, name] : kValueStatistics) {
            if ((i.statistics & bit(statistic)) != 0) {
                refuse(std::string("statistic ") + name + " needs a measurement");
            }
        }
    }
    for (double p : i.percentiles) {
        if (!(p >= 0.0 && p <= 100.0)) { // false for NaN too
            refuse("percentile must be a number from 0 to 100");
        }
    }
    if ((i.statistics & bit(Statistic::Percentile)) != 0 && i.percentiles.empty()) {
        refuse("statistic Percentile needs at least one percentile");
    }
    if ((i.statistics & bit(Statistic::Histogram)) != 0) {
        if (i.edges.empty()) {
            refuse("statistic Histogram needs histogram edges");
        }
        if (i.edges.size() < 2) {
            refuse("histogram needs at least 2 edges");
        }
        if (i.edges.size() > kMaxHistogramEdges) {
            refuse("histogram has more than 1024 edges");
        }
        for (size_t k = 0; k < i.edges.size(); ++k) {
            if (!std::isfinite(i.edges[k])) {
                refuse("histogram edges must be finite");
            }
            if (k > 0 && !(i.edges[k] > i.edges[k - 1])) {
                refuse("histogram edges must be strictly ascending");
            }
        }
    }
    if (i.selection.hasLimit()) {
        refuse("the selection has a limit, which an aggregate cannot honour");
    }
    if (i.groupBy == GroupBy::RegionsOf && i.selection.hasWithinPolygon()) {
        refuse("RegionsOf and a selection polygon cannot be combined; filter the regions "
               "through the regions argument");
    }
    if (i.hasPixelSize && !(std::isfinite(i.pixelSize) && i.pixelSize > 0.0)) {
        refuse("pixelSizeMicrometres must be finite and positive");
    }
    if (i.groupBy == GroupBy::RegionsOf && i.regions.hasLayer() &&
        i.regions.layerValue() != i.groupLayer) {
        refuse("the regions query names another layer");
    }
}

// --- AggregateGroup ---

AggregateGroup::AggregateGroup() : impl_(std::make_unique<Impl>()) {}

AggregateGroup::AggregateGroup(const AggregateGroup& other)
    : impl_(std::make_unique<Impl>(other.view())) {}

AggregateGroup::AggregateGroup(AggregateGroup&& other) noexcept
    : impl_(std::move(other.impl_)) {}

AggregateGroup& AggregateGroup::operator=(const AggregateGroup& other) {
    if (this != &other) {
        impl_ = std::make_unique<Impl>(other.view());
    }
    return *this;
}

AggregateGroup& AggregateGroup::operator=(AggregateGroup&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

AggregateGroup::~AggregateGroup() = default;

const AggregateGroup::Impl& AggregateGroup::view() const noexcept {
    static const Impl defaults;
    return impl_ ? *impl_ : defaults;
}

GroupBy AggregateGroup::kind() const noexcept { return view().kind; }
LabelId AggregateGroup::label() const noexcept { return view().label; }
const char* AggregateGroup::labelName() const noexcept { return view().labelName.c_str(); }
ObjectId AggregateGroup::object() const noexcept { return view().object; }
int64_t AggregateGroup::count() const noexcept { return view().count; }
int64_t AggregateGroup::measured() const noexcept { return view().measured; }
double AggregateGroup::sum() const noexcept { return view().sum; }
double AggregateGroup::mean() const noexcept { return view().mean; }
double AggregateGroup::stdDev() const noexcept { return view().stdDev; }
double AggregateGroup::min() const noexcept { return view().min; }
double AggregateGroup::max() const noexcept { return view().max; }

int32_t AggregateGroup::percentileCount() const noexcept {
    return static_cast<int32_t>(view().percentiles.size());
}

double AggregateGroup::percentileAt(int32_t index) const {
    return elementAt(view().percentiles, index, "percentile index out of range");
}

int32_t AggregateGroup::binCount() const noexcept {
    return static_cast<int32_t>(view().bins.size());
}

int64_t AggregateGroup::binAt(int32_t index) const {
    return elementAt(view().bins, index, "histogram bin index out of range");
}

int64_t AggregateGroup::belowFirstEdge() const noexcept { return view().below; }
int64_t AggregateGroup::aboveLastEdge() const noexcept { return view().above; }

double AggregateGroup::areaSquareMicrometres() const noexcept {
    return view().areaSquareMicrometres;
}

double AggregateGroup::densityPerSquareMillimetre() const noexcept { return view().density; }
double AggregateGroup::areaFraction() const noexcept { return view().areaFraction; }

// --- AggregateResult ---

AggregateResult::AggregateResult() : impl_(std::make_unique<Impl>()) {}

AggregateResult::AggregateResult(const AggregateResult& other)
    : impl_(std::make_unique<Impl>(other.view())) {}

AggregateResult::AggregateResult(AggregateResult&& other) noexcept
    : impl_(std::move(other.impl_)) {}

AggregateResult& AggregateResult::operator=(const AggregateResult& other) {
    if (this != &other) {
        impl_ = std::make_unique<Impl>(other.view());
    }
    return *this;
}

AggregateResult& AggregateResult::operator=(AggregateResult&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

AggregateResult::~AggregateResult() = default;

const AggregateResult::Impl& AggregateResult::view() const noexcept {
    static const Impl defaults;
    return impl_ ? *impl_ : defaults;
}

int32_t AggregateResult::groupCount() const noexcept {
    return static_cast<int32_t>(view().groups.size());
}

const AggregateGroup& AggregateResult::groupAt(int32_t index) const {
    return elementAt(view().groups, index, "aggregate group index out of range");
}

// --- aggregate ---

AggregateResult aggregate(Store& store, const AggregateQuery& query, const CancellationToken& token) {
    constexpr const char* kOperation = "aggregate";
    query.validate();
    if (query.groupBy() == GroupBy::RegionsOf) {
        throw InternalError("aggregate: RegionsOf is not implemented yet");
    }
    const detail::BuiltAggregate built = detail::buildAggregate(query, kOperation);
    token.throwIfCancelled();

    AggregateResult result;
    std::vector<AggregateGroup>& groups = detail::AggregateAccess::groupsOf(result);
    detail::storeImplOf(store).withReadConnection(kOperation, [&](sqlite3* db) {
        // The stage check and the rows from one snapshot; the pool rolls the transaction
        // back if anything below throws.
        detail::exec(db, "BEGIN");
        if (query.groupBy() == GroupBy::LabelsOfStage && !detail::stageExists(db, query.groupStage())) {
            detail::throwInvalid(kOperation,
                                 "stage " + std::to_string(query.groupStage().value()) + " is not declared");
        }
        reduceRows(db, built, query, token, groups);
        detail::exec(db, "COMMIT");
    });
    for (AggregateGroup& group : groups) {
        auto& impl = detail::AggregateAccess::of(group);
        if (impl.label.isValid()) impl.labelName = store.vocabulary().name(impl.label);
    }
    return result;
}

} // namespace slideio::processor
