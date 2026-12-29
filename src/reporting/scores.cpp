// Requirements: UR-CLS-2
#include <slideio/processor/reporting/scores.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/storage/aggregate_query.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/store.hpp>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace slideio::processor {

namespace {

constexpr int32_t kMaxBins = 4;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

[[noreturn]] void refuse(const char* message) {
    throw InvalidArgumentError(message);
}

// The Allred proportion score, by integers so that no rounding decides a boundary. The bands
// end at 1/100, 1/10, 1/3 and 2/3.
int64_t proportionScore(int64_t positive, int64_t cells) {
    if (positive == 0) return 0;
    if (100 * positive < cells) return 1;
    if (10 * positive <= cells) return 2;
    if (3 * positive <= cells) return 3;
    if (3 * positive <= 2 * cells) return 4;
    return 5;
}

} // namespace

class ScoreSummary::Impl {
public:
    std::array<int64_t, kMaxBins> counts{};
    int32_t bins = 0;
    int32_t positiveFrom = 0;
    int32_t minimumCells = 0;
    int64_t cells = 0;
    int64_t unclassified = 0;
    int64_t positive = 0;
    bool scored = false;
    double positivity = kNaN;
    double hScore = kNaN;
    double allred = kNaN;
    std::string classifier;
    std::string classMeasurement;
};

namespace detail {

struct ScoreSummaryAccess {
    static void set(ScoreSummary& summary, const char* classifier, const char* classMeasurement) {
        summary.impl_->classifier = classifier;
        summary.impl_->classMeasurement = classMeasurement;
    }
};

} // namespace detail

ScoreSummary::ScoreSummary() : impl_(std::make_unique<Impl>()) {}

ScoreSummary::ScoreSummary(const ScoreSummary& other) : impl_(std::make_unique<Impl>(other.view())) {}

ScoreSummary::ScoreSummary(ScoreSummary&& other) noexcept : impl_(std::move(other.impl_)) {}

ScoreSummary& ScoreSummary::operator=(const ScoreSummary& other) {
    if (this != &other) {
        impl_ = std::make_unique<Impl>(other.view());
    }
    return *this;
}

ScoreSummary& ScoreSummary::operator=(ScoreSummary&& other) noexcept {
    if (this != &other) {
        impl_ = std::move(other.impl_);
    }
    return *this;
}

ScoreSummary::~ScoreSummary() = default;

// A moved-from summary holds no Impl and reads as a default one.
const ScoreSummary::Impl& ScoreSummary::view() const noexcept {
    static const Impl kEmpty;
    return impl_ ? *impl_ : kEmpty;
}

ScoreSummary ScoreSummary::fromCounts(const int64_t* perBin, int32_t bins, int64_t unclassified,
                                      int32_t positiveFrom, int32_t minimumCells) {
    if (bins != 2 && bins != kMaxBins) refuse("ScoreSummary::fromCounts: bins must be 2 or 4");
    if (perBin == nullptr) refuse("ScoreSummary::fromCounts: perBin must not be null");
    if (unclassified < 0 || std::any_of(perBin, perBin + bins, [](int64_t n) { return n < 0; }))
        refuse("ScoreSummary::fromCounts: counts must not be negative");
    if (positiveFrom < 1 || positiveFrom >= bins)
        refuse("ScoreSummary::fromCounts: positiveFrom must be at least 1 and below bins");
    if (minimumCells < 0) refuse("ScoreSummary::fromCounts: minimumCells must not be negative");

    ScoreSummary summary;
    Impl& s = *summary.impl_;
    s.bins = bins;
    s.positiveFrom = positiveFrom;
    s.minimumCells = minimumCells;
    s.unclassified = unclassified;
    int64_t weighted = 0;          // sum of b x n_b over every bin
    int64_t positiveWeighted = 0;  // the same over the positive bins
    for (int32_t b = 0; b < bins; ++b) {
        const int64_t n = perBin[b];
        s.counts[static_cast<size_t>(b)] = n;
        s.cells += n;
        weighted += b * n;
        if (b >= positiveFrom) {
            s.positive += n;
            positiveWeighted += b * n;
        }
    }
    s.scored = s.cells >= minimumCells;
    if (!s.scored || s.cells == 0) return summary;

    const double cells = static_cast<double>(s.cells);
    s.positivity = static_cast<double>(s.positive) / cells;
    if (bins == kMaxBins) {
        s.hScore = 100.0 * static_cast<double>(weighted) / cells;
        // The mean positive bin rounded half up, floor(mean + 1/2), in integers.
        const int64_t intensity =
            s.positive == 0 ? 0
                            : std::clamp<int64_t>((2 * positiveWeighted + s.positive) / (2 * s.positive), 1, 3);
        s.allred = static_cast<double>(proportionScore(s.positive, s.cells) + intensity);
    }
    return summary;
}

int32_t ScoreSummary::bins() const noexcept { return view().bins; }
int32_t ScoreSummary::positiveFrom() const noexcept { return view().positiveFrom; }
int32_t ScoreSummary::minimumCells() const noexcept { return view().minimumCells; }

int64_t ScoreSummary::binCount(int32_t bin) const {
    if (bin < 0 || bin >= view().bins) refuse("ScoreSummary: bin index out of range");
    return view().counts[static_cast<size_t>(bin)];
}

int64_t ScoreSummary::cells() const noexcept { return view().cells; }
int64_t ScoreSummary::unclassified() const noexcept { return view().unclassified; }
int64_t ScoreSummary::positive() const noexcept { return view().positive; }
bool ScoreSummary::scored() const noexcept { return view().scored; }
double ScoreSummary::positivity() const noexcept { return view().positivity; }
double ScoreSummary::hScore() const noexcept { return view().hScore; }
double ScoreSummary::allred() const noexcept { return view().allred; }
const char* ScoreSummary::classifier() const noexcept { return view().classifier.c_str(); }
const char* ScoreSummary::classMeasurement() const noexcept { return view().classMeasurement.c_str(); }

int32_t ScoreSummary::toJson(char* buffer, int32_t capacity) const {
    const Impl& s = view();
    rapidjson::StringBuffer text;
    rapidjson::Writer<rapidjson::StringBuffer> json(text);
    const auto integer = [&json](const char* name, int64_t value) {
        json.Key(name);
        json.Int64(value);
    };
    // Writes the member, or nothing: JSON has no NaN.
    const auto number = [&json](const char* name, double value) {
        if (!std::isfinite(value)) return;
        json.Key(name);
        json.Double(value);
    };
    // Writes the member, or nothing when there is no name.
    const auto string = [&json](const char* name, const std::string& value) {
        if (value.empty()) return;
        json.Key(name);
        json.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
    };
    json.StartObject();
    integer("bins", s.bins);
    integer("positiveFrom", s.positiveFrom);
    integer("minimumCells", s.minimumCells);
    integer("cells", s.cells);
    integer("unclassified", s.unclassified);
    json.Key("counts");
    json.StartArray();
    for (int32_t b = 0; b < s.bins; ++b) json.Int64(s.counts[static_cast<size_t>(b)]);
    json.EndArray();
    integer("positive", s.positive);
    number("positivity", s.positivity);
    number("hScore", s.hScore);
    number("allred", s.allred);
    string("classifier", s.classifier);
    string("classMeasurement", s.classMeasurement);
    json.EndObject();

    const int32_t length = static_cast<int32_t>(text.GetSize());
    if (buffer != nullptr && capacity > 0) {
        const int32_t n = std::min(length, capacity - 1);
        std::memcpy(buffer, text.GetString(), static_cast<size_t>(n));
        buffer[n] = '\0';
    }
    return length;
}

ScoreSummary scoreSummary(Store& store, const ObjectQuery& cells, StageId classes, int32_t bins,
                          int32_t positiveFrom, const char* classMeasurement,
                          const CancellationToken& token) {
    if (bins != 2 && bins != kMaxBins) refuse("scoreSummary: bins must be 2 or 4");
    if (positiveFrom < 1 || positiveFrom >= bins)
        refuse("scoreSummary: positiveFrom must be at least 1 and below bins");
    if (classMeasurement == nullptr || *classMeasurement == '\0')
        refuse("scoreSummary: classMeasurement must not be empty");
    // AggregateQuery::assertedBy() reads an invalid id as unset, which would score
    // another stage's values.
    if (!classes.isValid()) refuse("scoreSummary: classes must be a valid stage");

    std::array<double, kMaxBins + 1> edges{};
    for (int32_t b = 0; b <= bins; ++b) edges[static_cast<size_t>(b)] = b;
    AggregateQuery query;
    query.selection(cells)
        .measurement(classMeasurement)
        .assertedBy(classes)
        .statistic(Statistic::Count)
        .statistic(Statistic::Histogram)
        .histogram(edges.data(), bins + 1);
    const AggregateResult result = aggregate(store, query, token);

    // One group, since the query is not grouped. What no bin took is unclassified:
    // a cell without a value, or with one outside [0, bins).
    const AggregateGroup& group = result.groupAt(0);
    std::array<int64_t, kMaxBins> perBin{};
    int64_t unclassified = group.count();
    for (int32_t b = 0; b < bins; ++b) {
        perBin[static_cast<size_t>(b)] = group.binAt(b);
        unclassified -= group.binAt(b);
    }
    ScoreSummary summary = ScoreSummary::fromCounts(perBin.data(), bins, unclassified, positiveFrom, 1);
    // aggregate() has refused an undeclared stage. The name is the store's, so it is copied.
    detail::ScoreSummaryAccess::set(summary, store.stageStates().name(classes), classMeasurement);
    return summary;
}

} // namespace slideio::processor
