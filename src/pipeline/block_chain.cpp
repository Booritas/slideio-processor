// Requirements: UR-SEG-11, UR-EXT-3, UR-ALG-4
#include <slideio/processor/pipeline/block_chain.hpp>

#include <core/detail/level_mapping.hpp>
#include <pipeline/detail/chain_step.hpp>
#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/detail/plane_buffers.hpp>
#include <pipeline/detail/type_contract.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

// The operations that produce objects and write the region label plane, each
// pixel's 1-based region index: the only producers a chain may end in.
// segment.multiresolution writes it too but needs global context, which
// validate() refuses first, so it is not listed.
constexpr const char* kLabelWriters[] = {"segment.connected_components", "segment.watershed"};
constexpr const char* kLabelWriterList = "segment.connected_components or segment.watershed";

constexpr int64_t kInt64Max = std::numeric_limits<int64_t>::max();

int64_t addSat(int64_t a, int64_t b) noexcept { return a > kInt64Max - b ? kInt64Max : a + b; }

[[noreturn]] void fail(const std::string& message) {
    throw InvalidArgumentError(("BlockChain: " + message).c_str());
}

// A refusal of step `k`, naming its index and operation.
[[noreturn]] void refuse(size_t k, const char* name, const std::string& reason) {
    ErrorContext context;
    context.operationName = name;
    const std::string message = "BlockChain: step " + std::to_string(k) + " (" + name + "): " + reason;
    throw InvalidArgumentError(message.c_str(), context);
}

bool writesLabels(const char* name) {
    return std::any_of(std::begin(kLabelWriters), std::end(kLabelWriters),
                       [name](const char* writer) { return std::strcmp(writer, name) == 0; });
}

// Refuses an object of `value` repeating a member name, naming `where`.
void rejectRepeatedMembers(const rapidjson::Value& value, const std::string& where) {
    if (!value.IsObject()) {
        return;
    }
    std::set<std::string> names;
    for (auto it = value.MemberBegin(); it != value.MemberEnd(); ++it) {
        std::string name(it->name.GetString(), it->name.GetStringLength());
        if (!names.insert(name).second) {
            throw InvalidArgumentError((where + ": an object repeats the member '" + name + "'").c_str());
        }
    }
}

// The bytes one pixel of `types` takes, saturating.
int64_t planeBytes(const std::vector<DataType>& types) {
    int64_t total = 0;
    for (DataType type : types) {
        total = addSat(total, std::max<int64_t>(0, dataTypeSizeBytes(type)));
    }
    return total;
}

// Copies `view`, over `viewRect`, into `buffers`, over `bufferRect` holding it.
void copyInto(detail::PlaneBuffers& buffers, const Rect64& bufferRect, const BlockView& view, const Rect64& viewRect) {
    for (int32_t plane = 0; plane < view.planeCount(); ++plane) {
        const int64_t size = dataTypeSizeBytes(view.planeType(plane));
        const int64_t stride = buffers.rowStrideBytes(plane);
        uint8_t* first =
            buffers.planeData(plane) + (viewRect.y - bufferRect.y) * stride + (viewRect.x - bufferRect.x) * size;
        const auto* from = static_cast<const uint8_t*>(view.planeData(plane));
        for (int64_t y = 0; y < viewRect.height; ++y) {
            std::memcpy(first + y * stride, from + y * view.planeRowStrideBytes(plane),
                        static_cast<size_t>(viewRect.width * size));
        }
    }
}

// `view`'s planes, as `rect` grown to `grownRect`, zero beyond `rect`.
detail::PlaneBuffers padded(const BlockView& view, const Rect64& rect, const Rect64& grownRect) {
    std::vector<DataType> types;
    std::vector<int32_t> channels;
    for (int32_t plane = 0; plane < view.planeCount(); ++plane) {
        types.push_back(view.planeType(plane));
        channels.push_back(view.planeSourceChannel(plane));
    }
    detail::PlaneBuffers buffers(grownRect.width, grownRect.height, types, channels);
    copyInto(buffers, grownRect, view, rect);
    return buffers;
}

// "w x h" of a size.
std::string sizeText(int64_t width, int64_t height) {
    return std::to_string(width) + " x " + std::to_string(height);
}

// The plane types of `types`, comma-separated.
std::string typesText(const std::vector<DataType>& types) {
    std::string text;
    for (size_t i = 0; i < types.size(); ++i) {
        text += (i == 0 ? "" : ", ") + std::string(dataTypeName(types[i]));
    }
    return text;
}

// A view's size, plane count and plane types, for a message.
std::string viewText(const BlockView& view) {
    std::vector<DataType> types;
    for (int32_t plane = 0; plane < view.planeCount(); ++plane) {
        types.push_back(view.planeType(plane));
    }
    return sizeText(view.width(), view.height()) + " with " + std::to_string(view.planeCount()) + " planes (" +
           typesText(types) + ")";
}

// Objects a step emits on a block: counted and dropped. An operation may emit
// from threads of its own, so the count is atomic.
class DiscardingObjectSink : public ObjectSink {
public:
    void emit(const ObjectRecord&) override { ++count_; }
    void flush() override {}
    int64_t emittedCount() const override { return count_.load(); }

private:
    std::atomic<int64_t> count_{0};
};

} // namespace

class BlockChain::Impl {
public:
    struct Step {
        std::string name;
        OperationParameters parameters;
        OperationPtr operation;
    };
    std::vector<Step> steps;

    // The plane types each step reads, and after the last the types it writes:
    // steps.size() + 1 entries, the first `input`.
    std::vector<std::vector<DataType>> walk(const std::vector<DataType>& input) const {
        std::vector<std::vector<DataType>> types{input};
        for (const Step& step : steps) {
            const Operation& op = *step.operation;
            const std::vector<DataType>& in = types.back();
            std::vector<DataType> out;
            if (op.arity() == ChannelArity::Joint) {
                const int32_t count = op.outputPlaneCount(static_cast<int32_t>(in.size()));
                out.assign(static_cast<size_t>(std::max(count, 0)), op.outputType(in.front()));
            } else {
                for (DataType type : in) {
                    out.push_back(op.outputType(type));
                }
            }
            types.push_back(std::move(out));
        }
        return types;
    }
};

BlockChain BlockChain::fromJson(const char* operationsJson) {
    if (operationsJson == nullptr) {
        fail("the JSON text is null");
    }
    rapidjson::Document doc;
    // As PipelineSpec::fromJson: full precision, iterative.
    doc.Parse<rapidjson::kParseFullPrecisionFlag | rapidjson::kParseIterativeFlag>(operationsJson);
    if (doc.HasParseError()) {
        fail(std::string("the JSON does not parse: ") + rapidjson::GetParseError_En(doc.GetParseError()) +
             " (offset " + std::to_string(doc.GetErrorOffset()) + ")");
    }
    if (!doc.IsArray()) {
        fail("the operations must be a JSON array");
    }
    if (doc.Empty()) {
        fail("a chain needs at least one step");
    }
    BlockChain chain;
    rapidjson::SizeType index = 0;
    for (const rapidjson::Value& element : doc.GetArray()) {
        const std::string where = "BlockChain: operations[" + std::to_string(index++) + "]";
        if (!element.IsObject()) {
            throw InvalidArgumentError((where + " must be an object").c_str());
        }
        rejectRepeatedMembers(element, where);
        const auto name = element.FindMember("name");
        if (name == element.MemberEnd() || !name->value.IsString() || name->value.GetStringLength() == 0 ||
            std::strlen(name->value.GetString()) != name->value.GetStringLength()) {
            throw InvalidArgumentError((where + ": member 'name' must be a non-empty string free of NUL").c_str());
        }
        const auto parameters = element.FindMember("parameters");
        if (parameters == element.MemberEnd()) {
            throw InvalidArgumentError((where + ": missing member 'parameters'").c_str());
        }
        rejectRepeatedMembers(parameters->value, where);
        // The pipeline spec's own parameter reading, so the spelling is the same.
        const OperationParameters bag = detail::parametersFromJson(parameters->value, where.c_str());
        const std::string nameText(name->value.GetString(), name->value.GetStringLength());
        try {
            chain.add(nameText.c_str(), bag);
        } catch (const InvalidArgumentError& e) {
            ErrorContext context;
            context.operationName = nameText.c_str();
            throw InvalidArgumentError((where + ": " + e.what()).c_str(), context);
        }
    }
    return chain;
}

BlockChain::BlockChain() : impl_(std::make_unique<Impl>()) {}

BlockChain::BlockChain(const BlockChain& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : std::make_unique<Impl>()) {}

BlockChain::BlockChain(BlockChain&& other) noexcept : impl_(std::move(other.impl_)) {}

BlockChain& BlockChain::operator=(const BlockChain& other) {
    if (this != &other) {
        BlockChain copy(other);
        impl_ = std::move(copy.impl_);
    }
    return *this;
}

BlockChain& BlockChain::operator=(BlockChain&& other) noexcept {
    impl_ = std::move(other.impl_);
    return *this;
}

BlockChain::~BlockChain() = default;

BlockChain& BlockChain::add(const char* name, const OperationParameters& parameters) {
    OperationPtr operation = OperationCatalog::instance().create(name, parameters);
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    impl_->steps.push_back(Impl::Step{name, parameters, std::move(operation)});
    return *this;
}

void BlockChain::validate(DataType inputType, int32_t planeCount) const {
    if (planeCount < 1) {
        fail("the input needs at least one plane, not " + std::to_string(planeCount));
    }
    if (empty()) {
        return;
    }
    const OperationCatalog& catalog = OperationCatalog::instance();
    const std::vector<Impl::Step>& steps = impl_->steps;
    // What the chain is made of comes first: these refusals hold for every input,
    // so a chain that fits no input is refused for what is wrong with it rather
    // than for the input it was tried with.
    for (size_t k = 0; k < steps.size(); ++k) {
        const Operation& op = *steps[k].operation;
        const char* name = steps[k].name.c_str();
        if (op.needsGlobalContext()) {
            refuse(k, name, "the operation needs global context, which a block evaluated on its own does not give");
        }
        if (!catalog.isDeterministic(name)) {
            refuse(k, name, "the operation is not deterministic");
        }
        if (op.producesObjects()) {
            if (k + 1 != steps.size()) {
                refuse(k, name, "the operation produces objects, so it must be the last step");
            }
            if (!writesLabels(name)) {
                refuse(k, name,
                       std::string("the operation produces objects but does not write the region label plane; "
                                   "a chain ends in ") + kLabelWriterList);
            }
        }
        const Halo h = op.halo();
        if (h.left < 0 || h.top < 0 || h.right < 0 || h.bottom < 0) {
            refuse(k, name, "the operation declares a negative halo");
        }
    }
    const Impl::Step& last = steps.back();
    if (!last.operation->producesObjects()) {
        refuse(steps.size() - 1, last.name.c_str(),
               std::string("a chain must end in a segmenter that writes the region label plane: ") + kLabelWriterList);
    }
    halo();  // The sum must fit int32.
    // Then the input, step by step.
    std::vector<DataType> in(static_cast<size_t>(planeCount), inputType);
    for (size_t k = 0; k < steps.size(); ++k) {
        const Operation& op = *steps[k].operation;
        const char* name = steps[k].name.c_str();
        const DataTypeSet supported = catalog.supportedTypes(name);
        for (DataType type : in) {
            if (!detail::operationAccepts(supported, type)) {
                refuse(k, name, std::string("the operation does not accept ") + dataTypeName(type) + " input");
            }
        }
        std::vector<DataType> out;
        if (catalog.arity(name) == ChannelArity::Joint) {
            if (op.requiresUniformTypes() &&
                std::any_of(in.begin(), in.end(), [&in](DataType t) { return t != in.front(); })) {
                refuse(k, name, "the operation requires one type across its planes");
            }
            int32_t count = 0;
            try {
                count = op.outputPlaneCount(static_cast<int32_t>(in.size()));
            } catch (const InvalidArgumentError& e) {
                refuse(k, name, e.what());
            }
            if (count < 1) {
                refuse(k, name, "the operation declares " + std::to_string(count) + " output planes");
            }
            out.assign(static_cast<size_t>(count), op.outputType(in.front()));
        } else {
            for (DataType type : in) {
                out.push_back(op.outputType(type));
            }
        }
        for (DataType type : out) {
            if (dataTypeSizeBytes(type) <= 0) {
                refuse(k, name, "the operation declares no output type for its input");
            }
        }
        in = std::move(out);
    }
}

bool BlockChain::empty() const noexcept { return !impl_ || impl_->steps.empty(); }

int32_t BlockChain::size() const noexcept { return impl_ ? static_cast<int32_t>(impl_->steps.size()) : 0; }

Halo BlockChain::halo() const {
    if (empty()) {
        return Halo::none();
    }
    int64_t left = 0, top = 0, right = 0, bottom = 0;
    for (size_t k = 0; k < impl_->steps.size(); ++k) {
        const Halo h = impl_->steps[k].operation->halo();
        if (h.left < 0 || h.top < 0 || h.right < 0 || h.bottom < 0) {
            refuse(k, impl_->steps[k].name.c_str(), "the operation declares a negative halo");
        }
        left += h.left;
        top += h.top;
        right += h.right;
        bottom += h.bottom;
    }
    constexpr int64_t kMax = std::numeric_limits<int32_t>::max();
    if (left > kMax || top > kMax || right > kMax || bottom > kMax) {
        fail("the chain's halo does not fit int32");
    }
    return Halo{static_cast<int32_t>(left), static_cast<int32_t>(top), static_cast<int32_t>(right),
                static_cast<int32_t>(bottom)};
}

DataType BlockChain::outputType(DataType inputType, int32_t planeCount) const {
    if (planeCount < 1) {
        fail("the input needs at least one plane, not " + std::to_string(planeCount));
    }
    if (empty()) {
        return inputType;
    }
    const std::vector<DataType> out =
        impl_->walk(std::vector<DataType>(static_cast<size_t>(planeCount), inputType)).back();
    return out.empty() ? DataType::Unknown : out.front();
}

int32_t BlockChain::outputPlaneCount(int32_t planeCount) const {
    if (empty()) {
        return planeCount;
    }
    // A plane count does not depend on the types: a PerChannel step keeps it, a
    // Joint one declares its own.
    int32_t count = planeCount;
    for (const Impl::Step& step : impl_->steps) {
        if (step.operation->arity() == ChannelArity::Joint) {
            count = step.operation->outputPlaneCount(count);
        }
    }
    return count;
}

bool BlockChain::producesObjects() const noexcept {
    return !empty() && impl_->steps.back().operation->producesObjects();
}

int64_t BlockChain::workingSetBytesPerPixel(DataType inputType, int32_t planeCount) const {
    if (empty() || planeCount < 1) {
        return 0;
    }
    const std::vector<std::vector<DataType>> types =
        impl_->walk(std::vector<DataType>(static_cast<size_t>(planeCount), inputType));
    // The input's copy lives through the chain; step 0 reads it, later steps the
    // previous step's planes.
    int64_t largest = 0;
    for (size_t k = 0; k < impl_->steps.size(); ++k) {
        int64_t step = std::max<int64_t>(0, impl_->steps[k].operation->workingSetBytesPerLevelPixel());
        if (k > 0) {
            step = addSat(step, planeBytes(types[k]));
        }
        step = addSat(step, planeBytes(types[k + 1]));
        largest = std::max(largest, step);
    }
    return addSat(planeBytes(types.front()), largest);
}

int64_t BlockChain::workingSetBytesPerCall() const {
    int64_t largest = 0;
    if (impl_) {
        for (const Impl::Step& step : impl_->steps) {
            largest = std::max(largest, std::max<int64_t>(0, step.operation->workingSetBytesPerTile()));
        }
    }
    return largest;
}

void BlockChain::evaluate(const BlockInputs& in, BlockView& out, const CancellationToken& token) const {
    if (empty()) {
        return;
    }
    if (in.input == nullptr) {
        throw InvalidArgumentError("BlockChain::evaluate: the input is null");
    }
    if (in.input->planeCount() < 1) {
        throw InvalidArgumentError(
            ("BlockChain::evaluate: the input has no plane: it is " + viewText(*in.input)).c_str());
    }
    const BlockView& input = *in.input;
    const bool ownSource = in.sourceInput != nullptr && in.sourceInput != in.input;
    const BlockView& source = ownSource ? *in.sourceInput : input;
    const Rect64 block = in.rectAtLevel;
    if (block.isEmpty() || input.width() != block.width || input.height() != block.height ||
        source.width() != block.width || source.height() != block.height || source.planeCount() < 1) {
        throw InvalidArgumentError(("BlockChain::evaluate: the block is " + sizeText(block.width, block.height) +
                                    " but the input is " + viewText(input) +
                                    (ownSource ? " and the source input " + viewText(source) : std::string()))
                                       .c_str());
    }

    std::vector<DataType> inputTypes;
    for (int32_t plane = 0; plane < input.planeCount(); ++plane) {
        inputTypes.push_back(input.planeType(plane));
    }
    const std::vector<std::vector<DataType>> types = impl_->walk(inputTypes);
    const std::vector<DataType>& last = types.back();
    bool outputMatches = out.width() == block.width && out.height() == block.height &&
                         out.planeCount() == static_cast<int32_t>(last.size());
    for (int32_t plane = 0; outputMatches && plane < out.planeCount(); ++plane) {
        outputMatches = out.planeType(plane) == last[static_cast<size_t>(plane)];
    }
    if (!outputMatches) {
        throw InvalidArgumentError(("BlockChain::evaluate: the output must be " + sizeText(block.width, block.height) +
                                    " with " + std::to_string(last.size()) + " planes (" + typesText(last) +
                                    "), not " + viewText(out))
                                       .c_str());
    }

    // As the tile evaluator on a tile covering the whole level: step k writes the
    // block grown by the halos of the steps after it and reads that grown by its own.
    const std::vector<Impl::Step>& steps = impl_->steps;
    std::vector<Rect64> outputRects(steps.size());
    Rect64 sourceRect = block;
    for (size_t k = steps.size(); k-- > 0;) {
        outputRects[k] = sourceRect;
        sourceRect = detail::growByHalo(sourceRect, steps[k].operation->halo());
    }

    // The samples grown by the chain's halo, zero beyond the block, live through
    // the chain: each step sees them over its own input rect as sourceInput().
    detail::PlaneBuffers grownInput = padded(input, block, sourceRect);
    std::optional<detail::PlaneBuffers> grownSource;
    if (ownSource) {
        grownSource.emplace(padded(source, block, sourceRect));
    }
    detail::PlaneBuffers& sourceBuffers = ownSource ? *grownSource : grownInput;
    std::optional<detail::PlaneBuffers> transformed;
    detail::PlaneBuffers* current = &grownInput;
    Rect64 currentRect = sourceRect;

    DiscardingObjectSink objects;
    const detail::SeamFragmentCallback dropFragment = [](const Polygon&, LayerId, const IntensityPartial*, int32_t,
                                                         int64_t, int64_t, const detail::ProvenanceTags&, bool) {};

    for (size_t k = 0; k < steps.size(); ++k) {
        token.throwIfCancelled();
        Operation& op = *steps[k].operation;
        const bool isLast = k + 1 == steps.size();
        const Rect64& outputRect = outputRects[k];
        const BlockView inputView = current->view(in.level, currentRect, in.levelScale);
        const BlockView sourceView = detail::subView(sourceBuffers, sourceRect, currentRect, in.level, in.levelScale);
        // The last step writes straight into `out`, which covers the block.
        std::optional<detail::PlaneBuffers> output;
        BlockView outputView;
        if (isLast) {
            outputView = out;
        } else {
            const std::vector<DataType>& outputTypes = types[k + 1];
            output.emplace(outputRect.width, outputRect.height, outputTypes,
                           detail::outputChannels(*current, outputTypes.size()));
            outputView = output->view(in.level, outputRect, in.levelScale);
        }

        detail::OperationContextState state;
        state.objectSink = op.producesObjects() ? &objects : nullptr;
        state.seamFragment = dropFragment;
        state.sourceInput = &sourceView;
        state.level = in.level;
        state.tileRectAtLevel = outputRect;
        state.haloRectAtLevel = currentRect;
        state.levelRectAtLevel = block;
        state.tileRect = detail::rectToLevel0(outputRect, in.levelScale);
        state.haloRect = detail::rectToLevel0(currentRect, in.levelScale);
        state.levelScale = in.levelScale;
        state.pixelSizeMicrons = in.pixelSizeMicrons;
        state.cancellation = &token;
        state.tileIndex = 0;
        detail::applyStep(op.arity(), std::move(state), inputView, &outputView,
                          [&op](OperationContext& context) { op.apply(context); });

        if (!isLast) {
            detail::zeroOutside(*output, outputRect, block);
            transformed = std::move(output);
            current = &*transformed;
            currentRect = outputRect;
        }
    }
}

int32_t BlockChain::toJson(char* buffer, int32_t capacity) const {
    rapidjson::StringBuffer text;
    rapidjson::Writer<rapidjson::StringBuffer> writer(text);
    writer.StartArray();
    if (impl_) {
        for (const Impl::Step& step : impl_->steps) {
            writer.StartObject();
            writer.Key("name");
            writer.String(step.name.c_str(), static_cast<rapidjson::SizeType>(step.name.size()));
            writer.Key("parameters");
            detail::parametersToJson(step.parameters, writer);
            writer.EndObject();
        }
    }
    writer.EndArray();
    if (text.GetSize() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        throw InternalError("BlockChain::toJson: the text does not fit int32");
    }
    // As OperationParameters::toJson: the length, and a terminated, possibly truncated copy.
    const auto length = static_cast<int32_t>(text.GetSize());
    if (buffer != nullptr && capacity > 0) {
        const int32_t n = length < capacity - 1 ? length : capacity - 1;
        std::memcpy(buffer, text.GetString(), static_cast<size_t>(n));
        buffer[n] = '\0';
    }
    return length;
}

} // namespace slideio::processor
