// Requirements: UR-STG-2, UR-STG-3, UR-STG-4, UR-STG-10, UR-STG-13, UR-STG-14, UR-IMG-5, UR-RES-20, UR-SEG-11
#include <slideio/processor/workspace/stage_definition.hpp>

#include <workspace/detail/stage_record.hpp>

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

[[noreturn]] void fail(const std::string& what) { throw InvalidArgumentError(("StageDefinition: " + what).c_str()); }

void requireText(const char* text, const char* what) {
    if (text == nullptr || text[0] == '\0') {
        fail(std::string(what) + " is null or empty");
    }
}

void requireIndex(int32_t index, size_t count, const char* method) {
    if (index < 0 || static_cast<size_t>(index) >= count) {
        fail(std::string(method) + ": index " + std::to_string(index) + " is out of range [0, " +
             std::to_string(count) + ")");
    }
}

template <typename T>
void addOnce(std::vector<T>& list, const T& value) {
    if (std::find(list.begin(), list.end(), value) == list.end()) {
        list.push_back(value);
    }
}

// Why a query cannot select the objects of a declaration; empty when it can. The stage record
// holds neither a limit nor a visibility, and cannot spell a non-finite bound.
std::string queryObjection(const ObjectQuery& query) {
    if (query.hasLimit()) return "a limit is not allowed";
    if (query.visibilityValue() == StageVisibility::IncludeInFlight) return "IncludeInFlight is not allowed";
    for (int32_t i = 0; i < query.measurementBoundCount(); ++i) {
        const MeasurementBound bound = query.measurementBoundAt(i);
        if (!std::isfinite(bound.value)) return std::string("bound '") + bound.name + "' is not finite";
    }
    return std::string();
}

} // namespace

class StageDefinition::Impl {
public:
    struct LayerRaster {
        std::string binding;
        ObjectQuery query; // names the layer; the other filters select among its objects
        LayerRasterContent content = LayerRasterContent::Label;
        LayerId layer() const { return query.layerValue(); }
        bool operator==(const LayerRaster& o) const {
            return binding == o.binding && content == o.content && layer() == o.layer() &&
                   detail::canonicalQueryText(query) == detail::canonicalQueryText(o.query);
        }
    };
    struct RasterRead {
        std::string binding;
        RasterId raster;
        bool operator==(const RasterRead& o) const { return binding == o.binding && raster == o.raster; }
    };

    struct LabelValue {
        int64_t value;
        std::string label;
    };

    void requireImport(const char* method) const {
        if (!hasImport) fail(std::string(method) + ": stage '" + name + "' imports no file");
    }

    void requireObjectRule(const char* method) const {
        if (!hasRule) fail(std::string(method) + ": stage '" + name + "' runs no object rule");
    }

    // Drops a layer from the reads once nothing declares it any more. Called after the
    // replaced restriction or selection is gone.
    void dropReadUnlessDeclared(LayerId layer) {
        const bool stillRead =
            std::find(explicitReads.begin(), explicitReads.end(), layer) != explicitReads.end() ||
            std::find(annotates.begin(), annotates.end(), layer) != annotates.end() ||
            std::any_of(layerRasters.begin(), layerRasters.end(),
                        [layer](const LayerRaster& r) { return r.layer() == layer; }) ||
            (hasRestriction && restriction == layer);
        if (!stillRead) {
            allReads.erase(std::remove(allReads.begin(), allReads.end(), layer), allReads.end());
        }
    }

    // Adds to the union of everything read, which keeps first-declaration order.
    void noteRead(LayerId layer) { addOnce(allReads, layer); }

    // A binding name names one input across both raster lists, since a runner resolves
    // bindings by name. Repeating an entry exactly is a no-op; reusing its name for
    // another target throws, naming the stage and the binding.
    template <typename T>
    void addBinding(std::vector<T>& list, const T& entry) {
        const bool rasterTaken = std::any_of(rasterReads.begin(), rasterReads.end(),
                                             [&](const RasterRead& r) { return r.binding == entry.binding; });
        const bool layerTaken = std::any_of(layerRasters.begin(), layerRasters.end(),
                                            [&](const LayerRaster& r) { return r.binding == entry.binding; });
        if ((rasterTaken || layerTaken) && std::find(list.begin(), list.end(), entry) == list.end()) {
            fail("stage '" + name + "' already binds '" + entry.binding + "' to another input");
        }
        addOnce(list, entry);
    }

    std::string name;
    PipelineSpec spec;
    std::vector<LayerId> explicitReads;
    std::vector<LayerId> allReads;
    std::vector<LayerId> writes;
    std::vector<LayerId> annotates;
    std::vector<LayerRaster> layerRasters;
    std::vector<RasterRead> rasterReads;
    std::vector<std::string> dependencies;
    bool hasRestriction = false;
    LayerId restriction;
    bool hasWrittenRaster = false;
    RasterId writtenRaster;
    bool hasImport = false;
    ImportKind importKind = ImportKind::GeoJson;
    std::string importPath;
    ImportPolicy importPolicy = ImportPolicy::Strict;
    std::vector<LabelValue> labelValues; // ascending by value, each value once
    bool hasSelection = false;
    ObjectQuery selection;
    bool annotatesBySelection = false; // the selection alone put its layer in `annotates`
    bool hasRule = false;
    std::string ruleName;
    OperationParameters ruleParameters;
};

StageDefinition::StageDefinition(const char* name) : impl_(new Impl) {
    requireText(name, "the stage name");
    impl_->name = name;
}

StageDefinition::StageDefinition(const StageDefinition& other) : impl_(new Impl(*other.impl_)) {}

StageDefinition& StageDefinition::operator=(const StageDefinition& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy(new Impl(*other.impl_));
        impl_ = std::move(copy);
    }
    return *this;
}

StageDefinition::~StageDefinition() = default;

StageDefinition& StageDefinition::readsLayer(LayerId layer) {
    addOnce(impl_->explicitReads, layer);
    impl_->noteRead(layer);
    return *this;
}

StageDefinition& StageDefinition::writesLayer(LayerId layer) {
    addOnce(impl_->writes, layer);
    return *this;
}

StageDefinition& StageDefinition::annotatesLayer(LayerId layer) {
    addOnce(impl_->annotates, layer);
    if (impl_->hasSelection && impl_->selection.layerValue() == layer) impl_->annotatesBySelection = false;
    impl_->noteRead(layer);
    return *this;
}

StageDefinition& StageDefinition::dependsOn(const char* stageName) {
    requireText(stageName, "a dependency name");
    addOnce(impl_->dependencies, std::string(stageName));
    return *this;
}

StageDefinition& StageDefinition::pipeline(const PipelineSpec& spec) {
    impl_->spec = spec;
    return *this;
}

StageDefinition& StageDefinition::writesRaster(RasterId raster) {
    if (impl_->hasWrittenRaster) {
        fail("stage '" + impl_->name + "' already declares a written raster; a stage writes at most one");
    }
    impl_->hasWrittenRaster = true;
    impl_->writtenRaster = raster;
    return *this;
}

StageDefinition& StageDefinition::readsRaster(const char* bindingName, RasterId raster) {
    requireText(bindingName, "a raster binding name");
    impl_->addBinding(impl_->rasterReads, Impl::RasterRead{bindingName, raster});
    return *this;
}

StageDefinition& StageDefinition::readsLayerAsRaster(const char* bindingName, LayerId layer,
                                                     LayerRasterContent content) {
    return readsLayerAsRaster(bindingName, ObjectQuery().layer(layer), content);
}

StageDefinition& StageDefinition::readsLayerAsRaster(const char* bindingName, const ObjectQuery& query,
                                                     LayerRasterContent content) {
    requireText(bindingName, "a layer-raster binding name");
    const auto refuse = [&](const std::string& why) {
        fail(std::string("readsLayerAsRaster: binding '") + bindingName + "': " + why);
    };
    if (!query.hasLayer()) {
        refuse("the query has no layer");
    }
    const std::string objection = queryObjection(query);
    if (!objection.empty()) {
        refuse(objection);
    }
    impl_->addBinding(impl_->layerRasters, Impl::LayerRaster{bindingName, query, content});
    impl_->noteRead(query.layerValue());
    return *this;
}

StageDefinition& StageDefinition::restrictToLayer(LayerId layer) {
    Impl& i = *impl_;
    const bool replaces = i.hasRestriction && i.restriction != layer;
    const LayerId old = i.restriction;
    i.hasRestriction = true;
    i.restriction = layer;
    // The replaced restriction stops being read unless another declaration still reads it.
    if (replaces) i.dropReadUnlessDeclared(old);
    i.noteRead(layer);
    return *this;
}

StageDefinition& StageDefinition::importsFile(ImportKind kind, const char* path) {
    if (path == nullptr) {
        fail("importsFile: stage '" + impl_->name + "': the path is null");
    }
    if (kind != ImportKind::GeoJson && kind != ImportKind::LabelMask) {
        fail("importsFile: stage '" + impl_->name + "': " + std::to_string(static_cast<int32_t>(kind)) +
             " is not an ImportKind");
    }
    impl_->importPath = path; // may throw: assigned before the rest changes
    impl_->importKind = kind;
    impl_->hasImport = true;
    return *this;
}

StageDefinition& StageDefinition::importPolicy(ImportPolicy policy) {
    if (policy != ImportPolicy::Strict && policy != ImportPolicy::Permissive) {
        fail("importPolicy: stage '" + impl_->name + "': " + std::to_string(static_cast<int32_t>(policy)) +
             " is not an ImportPolicy");
    }
    impl_->importPolicy = policy;
    return *this;
}

StageDefinition& StageDefinition::labelValue(int64_t value, const char* label) {
    requireText(label, "a label name");
    std::vector<Impl::LabelValue>& values = impl_->labelValues;
    const auto at = std::lower_bound(values.begin(), values.end(), value,
                                     [](const Impl::LabelValue& entry, int64_t v) { return entry.value < v; });
    if (at != values.end() && at->value == value) {
        at->label = label;
    } else {
        values.insert(at, Impl::LabelValue{value, label});
    }
    return *this;
}

StageDefinition& StageDefinition::selectsObjects(const ObjectQuery& selection) {
    Impl& i = *impl_;
    const auto refuse = [&](const std::string& why) { fail("selectsObjects: stage '" + i.name + "': " + why); };
    if (!selection.hasLayer()) {
        refuse("the selection must name a layer");
    }
    const std::string objection = queryObjection(selection);
    if (!objection.empty()) {
        refuse(objection);
    }
    const LayerId layer = selection.layerValue();
    const LayerId old = i.selection.layerValue();
    const bool replaces = i.hasSelection && old != layer;
    i.selection = selection;
    i.hasSelection = true;
    if (replaces && i.annotatesBySelection) {
        // The replaced selection's layer stops being annotated, and read unless another
        // declaration still reads it.
        i.annotates.erase(std::remove(i.annotates.begin(), i.annotates.end(), old), i.annotates.end());
        i.dropReadUnlessDeclared(old);
        i.annotatesBySelection = false;
    }
    if (std::find(i.annotates.begin(), i.annotates.end(), layer) == i.annotates.end()) {
        i.annotates.push_back(layer);
        i.annotatesBySelection = true;
    }
    i.noteRead(layer);
    return *this;
}

StageDefinition& StageDefinition::objectRule(const char* name, const OperationParameters& parameters) {
    requireText(name, "an object rule name");
    std::string ruleName = name; // the copies may throw: made before anything changes
    OperationParameters ruleParameters = parameters;
    impl_->ruleName = std::move(ruleName);
    impl_->ruleParameters = std::move(ruleParameters);
    impl_->hasRule = true;
    return *this;
}

const char* StageDefinition::name() const noexcept { return impl_->name.c_str(); }

const PipelineSpec& StageDefinition::pipeline() const noexcept { return impl_->spec; }

int32_t StageDefinition::readLayerCount() const noexcept { return static_cast<int32_t>(impl_->allReads.size()); }

LayerId StageDefinition::readLayerAt(int32_t index) const {
    requireIndex(index, impl_->allReads.size(), "readLayerAt");
    return impl_->allReads[static_cast<size_t>(index)];
}

int32_t StageDefinition::writtenLayerCount() const noexcept { return static_cast<int32_t>(impl_->writes.size()); }

LayerId StageDefinition::writtenLayerAt(int32_t index) const {
    requireIndex(index, impl_->writes.size(), "writtenLayerAt");
    return impl_->writes[static_cast<size_t>(index)];
}

int32_t StageDefinition::annotatedLayerCount() const noexcept {
    return static_cast<int32_t>(impl_->annotates.size());
}

LayerId StageDefinition::annotatedLayerAt(int32_t index) const {
    requireIndex(index, impl_->annotates.size(), "annotatedLayerAt");
    return impl_->annotates[static_cast<size_t>(index)];
}

bool StageDefinition::writesAnyRaster() const noexcept { return impl_->hasWrittenRaster; }

RasterId StageDefinition::writtenRaster() const noexcept { return impl_->writtenRaster; }

int32_t StageDefinition::readRasterCount() const noexcept { return static_cast<int32_t>(impl_->rasterReads.size()); }

const char* StageDefinition::readRasterBindingAt(int32_t index) const {
    requireIndex(index, impl_->rasterReads.size(), "readRasterBindingAt");
    return impl_->rasterReads[static_cast<size_t>(index)].binding.c_str();
}

RasterId StageDefinition::readRasterAt(int32_t index) const {
    requireIndex(index, impl_->rasterReads.size(), "readRasterAt");
    return impl_->rasterReads[static_cast<size_t>(index)].raster;
}

int32_t StageDefinition::rasterLayerCount() const noexcept { return static_cast<int32_t>(impl_->layerRasters.size()); }

const char* StageDefinition::rasterBindingAt(int32_t index) const {
    requireIndex(index, impl_->layerRasters.size(), "rasterBindingAt");
    return impl_->layerRasters[static_cast<size_t>(index)].binding.c_str();
}

LayerId StageDefinition::rasterLayerAt(int32_t index) const {
    requireIndex(index, impl_->layerRasters.size(), "rasterLayerAt");
    return impl_->layerRasters[static_cast<size_t>(index)].layer();
}

const ObjectQuery& StageDefinition::rasterQueryAt(int32_t index) const {
    requireIndex(index, impl_->layerRasters.size(), "rasterQueryAt");
    return impl_->layerRasters[static_cast<size_t>(index)].query;
}

LayerRasterContent StageDefinition::rasterContentAt(int32_t index) const {
    requireIndex(index, impl_->layerRasters.size(), "rasterContentAt");
    return impl_->layerRasters[static_cast<size_t>(index)].content;
}

int32_t StageDefinition::explicitDependencyCount() const noexcept {
    return static_cast<int32_t>(impl_->dependencies.size());
}

const char* StageDefinition::explicitDependencyAt(int32_t index) const {
    requireIndex(index, impl_->dependencies.size(), "explicitDependencyAt");
    return impl_->dependencies[static_cast<size_t>(index)].c_str();
}

bool StageDefinition::hasLayerRestriction() const noexcept { return impl_->hasRestriction; }

LayerId StageDefinition::layerRestriction() const noexcept { return impl_->restriction; }

bool StageDefinition::hasImport() const noexcept { return impl_->hasImport; }

ImportKind StageDefinition::importKind() const {
    impl_->requireImport("importKind");
    return impl_->importKind;
}

const char* StageDefinition::importPath() const {
    impl_->requireImport("importPath");
    return impl_->importPath.c_str();
}

ImportPolicy StageDefinition::importPolicyValue() const noexcept { return impl_->importPolicy; }

int32_t StageDefinition::labelValueCount() const noexcept { return static_cast<int32_t>(impl_->labelValues.size()); }

int64_t StageDefinition::labelValueAt(int32_t index) const {
    requireIndex(index, impl_->labelValues.size(), "labelValueAt");
    return impl_->labelValues[static_cast<size_t>(index)].value;
}

const char* StageDefinition::labelNameAt(int32_t index) const {
    requireIndex(index, impl_->labelValues.size(), "labelNameAt");
    return impl_->labelValues[static_cast<size_t>(index)].label.c_str();
}

bool StageDefinition::hasObjectRule() const noexcept { return impl_->hasRule; }

const ObjectQuery& StageDefinition::selection() const {
    impl_->requireObjectRule("selection");
    if (!impl_->hasSelection) {
        fail("selection: stage '" + impl_->name + "' selects no objects");
    }
    return impl_->selection;
}

const char* StageDefinition::objectRuleName() const {
    impl_->requireObjectRule("objectRuleName");
    return impl_->ruleName.c_str();
}

const OperationParameters& StageDefinition::objectRuleParameters() const {
    impl_->requireObjectRule("objectRuleParameters");
    return impl_->ruleParameters;
}

namespace detail {

bool StageDefinitionAccess::hasSelection(const StageDefinition& definition) noexcept {
    return definition.impl_->hasSelection;
}

int32_t StageDefinitionAccess::explicitReadCount(const StageDefinition& definition) noexcept {
    return static_cast<int32_t>(definition.impl_->explicitReads.size());
}

LayerId StageDefinitionAccess::explicitReadAt(const StageDefinition& definition, int32_t index) {
    requireIndex(index, definition.impl_->explicitReads.size(), "explicitReadAt");
    return definition.impl_->explicitReads[static_cast<size_t>(index)];
}

} // namespace detail

} // namespace slideio::processor
