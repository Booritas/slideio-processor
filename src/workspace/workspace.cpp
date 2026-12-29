// Requirements: UR-STG-1, UR-STG-9, UR-EXE-2, UR-SEG-6, UR-STG-8, UR-CLS-2
#include "core/detail/diagnostics.hpp"
#include <slideio/processor/workspace/workspace.hpp>

#include <pipeline/detail/pixel_size.hpp>
#include <workspace/detail/classifier_check.hpp>
#include <workspace/detail/create_fault.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/log.hpp>
#include <slideio/processor/core/provenance.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/storage/stage_state_reader.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>

#include <slideio/slideio/scene.hpp>
#include <slideio/slideio/slide.hpp>
#include <slideio/slideio/slideio.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace fs = std::filesystem;

namespace {

// The definition of a stage scoreSummary() is given. The registry answers from memory, so a
// closed workspace is left for the store to refuse.
const StageDefinition& classifierOf(const StageRegistry& stages, StageId classes) {
    constexpr const char* kUndeclared = "Workspace::scoreSummary: classes is not a declared stage";
    if (!classes.isValid()) throw InvalidArgumentError(kUndeclared);
    try {
        return stages.definition(classes);
    } catch (const InvalidArgumentError&) {  // thrown for an unknown stage only
        throw InvalidArgumentError(kUndeclared);
    }
}

constexpr const char* kStoreName = "workspace.store";
constexpr const char* kScratchName = "scratch";

void requirePath(const char* path, const char* operation, const char* what) {
    if (path == nullptr || path[0] == '\0') {
        throw InvalidArgumentError((std::string(operation) + ": the " + what + " path is null or empty").c_str());
    }
}

// An IoError with `message` (role wording and path) as its message and `cause`, third-party
// text unaltered, as its cause() (empty for none).
[[noreturn]] void throwIo(const std::string& message, const std::string& cause) {
    ErrorContext context;
    context.cause = cause.c_str();
    throw IoError(message.c_str(), context);
}

// Opens the slide through SlideIO's driver lookup. Any failure is an IoError naming the slide
// by its role and its path; SlideIO's own text, unaltered (it may name the path too), is its cause().
std::shared_ptr<slideio::Slide> openSlide(const std::string& slidePath, const char* operation) {
    const std::string message = detail::withPath(std::string(operation) + ": cannot open the slide", slidePath);
    std::shared_ptr<slideio::Slide> slide;
    try {
        slide = slideio::openSlide(slidePath, "");
    } catch (const std::exception& e) {
        throwIo(message, detail::diagnosticText(e));
    }
    if (!slide) {
        throwIo(message, "");
    }
    return slide;
}

int32_t sceneCount(const slideio::Slide& slide, const std::string& slidePath, const char* operation) {
    try {
        return slide.getNumScenes();
    } catch (const std::exception& e) {
        throwIo(detail::withPath(std::string(operation) + ": cannot read the scenes of the slide", slidePath),
                detail::diagnosticText(e));
    }
}

std::shared_ptr<slideio::Scene> sceneOf(const slideio::Slide& slide, const std::string& slidePath, int32_t index,
                                        const char* operation) {
    const std::string message =
        detail::withPath(std::string(operation) + ": cannot open a scene of the slide", slidePath);
    std::shared_ptr<slideio::Scene> scene;
    try {
        scene = slide.getScene(index);
    } catch (const std::exception& e) {
        throwIo(message, detail::diagnosticText(e));
    }
    if (!scene) {
        throwIo(message, "");
    }
    return scene;
}

// Leaves `scratch` an existing, empty directory.
void resetScratch(const fs::path& scratch, const char* operation) {
    std::error_code error;
    fs::remove_all(scratch, error);
    if (error) {
        throwIo(detail::withPath(std::string(operation) + ": cannot clear the scratch directory", scratch.u8string()),
                error.message());
    }
    fs::create_directories(scratch, error);
    if (error) {
        throwIo(detail::withPath(std::string(operation) + ": cannot create the scratch directory", scratch.u8string()),
                error.message());
    }
}

// The slide path as the binding stores it: absolute and lexically normalised, so the
// workspace reopens the slide whatever the working directory of a later process.
std::string absoluteSlidePath(const char* slidePath, const char* operation) {
    std::error_code error;
    const fs::path absolute = fs::absolute(fs::u8path(slidePath), error);
    if (error) {
        throwIo(detail::withPath(std::string(operation) + ": cannot make the slide path absolute", slidePath),
                error.message());
    }
    return absolute.lexically_normal().u8string();
}

// Tells whether `scene` belongs to the file `path`. A scene that cannot name its file, or a
// file that is missing, is a mismatch: this never throws.
bool sceneIsOfFile(const slideio::Scene& scene, const std::string& path) noexcept {
    try {
        const std::string sceneFile = scene.getFilePath();
        if (sceneFile.empty()) return false;
        std::error_code error;
        const bool same = fs::equivalent(fs::u8path(sceneFile), fs::u8path(path), error);
        return !error && same;
    } catch (...) {
        return false;
    }
}

// The checks the scene overloads make first. They are about no file, so they name none.
void requireScene(const std::shared_ptr<slideio::Scene>& scene, int32_t sceneIndex, const char* operation) {
    if (!scene) {
        throw InvalidArgumentError((std::string(operation) + ": the scene is null").c_str());
    }
    if (sceneIndex < 0) {
        throw InvalidArgumentError((std::string(operation) + ": the scene index is negative").c_str());
    }
}

// Refuses an override that is not a finite number above 0, naming it. A null value is no request.
void requirePixelSize(const std::optional<double>& pixelSize, const char* operation) {
    if (!pixelSize) return;
    const double value = *pixelSize;
    if (!std::isfinite(value) || !(value > 0.0)) {
        char text[40];
        std::snprintf(text, sizeof text, "%.17g", value);
        throw InvalidArgumentError((std::string(operation) + ": the pixel size must be a finite number above 0, got " +
                                    text)
                                       .c_str());
    }
}

// What a new store records for a requested override: nothing when none was requested or when
// it restates the slide's own value.
std::optional<double> overrideToStore(const std::optional<double>& requested, const slideio::Scene& scene) {
    if (!requested || *requested == detail::levelZeroPixelSizeMicrons(scene)) return std::nullopt;
    return requested;
}

// The stored override, if any.
std::optional<double> readOverride(const Store& store) {
    double value = 0.0;
    if (!store.pixelSizeOverrideMicrons(value)) return std::nullopt;
    return value;
}

// The option a `const double*` argument stands for (the public headers carry no std::optional).
std::optional<double> optionalOf(const double* value) {
    return value != nullptr ? std::optional<double>(*value) : std::nullopt;
}

// The stored override as the workspace holds it: 0 for none. A stored value that is not above 0
// (a store edited by hand) counts as none, as the validation refuses to write one; a row of
// another type reads as absent. With `operation`, a row that is there but unusable is logged.
double storedOverride(Store& store, const char* operation = nullptr) {
    const std::optional<double> stored = readOverride(store);
    if (stored && std::isfinite(*stored) && *stored > 0.0) return *stored;
    if (stored && operation != nullptr) {
        logMessage(LogLevel::Warning,
                   "%s: the stored pixel size override (%.17g) is not a finite number above 0; it is ignored",
                   operation, *stored);
    }
    return 0.0;
}

// Marks every declared stage stale and removes or replaces the override, in one transaction,
// so a failure leaves both unchanged. The stages are read before the batch begins.
void storeOverrideAndMarkStale(Store& store, std::optional<double> overrideMicrons) {
    std::vector<StageId> stages;
    const StageStateReader& reader = store.stageStates();
    const int32_t count = reader.count();
    for (int32_t i = 0; i < count; ++i) stages.push_back(reader.at(i));
    StageStateWriter& writer = store.stageStateWriter();
    StageStateWriter::Batch batch(writer);
    if (overrideMicrons) {
        store.setPixelSizeOverrideMicrons(*overrideMicrons);
    } else {
        store.clearPixelSizeOverride();
    }
    for (const StageId stage : stages) writer.setStale(stage, true);
    batch.commit();
}

// Applies the change table of a writable open (design §4.3) to the stored override. An unusable
// stored value counts as no override and is left as found unless the change replaces it.
void applyPixelSize(Store& store, const slideio::Scene& scene, const std::optional<double>& requested,
                    const char* operation) {
    const double stored = storedOverride(store, operation);
    if (!requested) return;
    const double current = stored > 0.0 ? stored : detail::levelZeroPixelSizeMicrons(scene);
    if (*requested == current) return;
    storeOverrideAndMarkStale(store, requested);
}

// Refuses an occupied workspace path before anything else, so a mistyped path never touches
// another directory's files. Returns whether the path exists, as an empty directory.
bool requireFreePath(const fs::path& directory, const char* operation) {
    std::error_code error;
    const fs::file_status status = fs::status(directory, error);
    if (error && status.type() != fs::file_type::not_found) {
        throwIo(detail::withPath(std::string(operation) + ": cannot inspect the workspace directory",
                                 directory.u8string()),
                error.message());
    }
    const bool existed = fs::exists(status);
    if (existed) {
        const bool emptyDirectory = fs::is_directory(status) && fs::is_empty(directory, error) && !error;
        if (!emptyDirectory) {
            throwIo(detail::withPath(std::string(operation) + ": the workspace directory exists and is not empty",
                                     directory.u8string()),
                    "");
        }
    }
    return existed;
}

// Undoes a create that failed, removing only what that call made: with `madeStore`
// the store, its sidecars, its raster directory and scratch, which no one else can
// own, since CreateNew refuses an existing store; with `madeDirectory` the directory
// itself, and only when it is then empty, so another creator's files keep it alive.
// Nothing is removed recursively above what this call owns. A failure here is logged,
// naming the workspace directory, never thrown, so the create's own error reaches the caller.
void undoCreate(const fs::path& directory, bool madeDirectory, bool madeStore, const char* operation) noexcept {
    std::string where;  // the directory, once formed; empty if forming it failed
    try {
        where = directory.u8string();
        std::error_code error;
        auto record = [&error](const std::error_code& e) {
            if (e && !error) error = e;
        };
        if (madeStore) {
            const std::string store = (directory / kStoreName).u8string();
            // The lock file too: Store::close releases the lock but leaves its file.
            for (const char* suffix : {"", "-wal", "-shm", "-journal", "-writer.lock"}) {
                std::error_code e;
                fs::remove(fs::u8path(store + suffix), e);
                record(e);
            }
            std::error_code e;
            fs::remove_all(fs::u8path(store + "-rasters"), e);
            record(e);
            fs::remove_all(directory / kScratchName, e);
            record(e);
        }
        if (madeDirectory) {
            std::error_code e;
            if (fs::is_empty(directory, e) && !e) {
                fs::remove(directory, e);
            }
            record(e);
        }
        if (error) {
            logMessage(LogLevel::Warning, "%s: cannot remove what the failed create left (%s): %s", operation,
                       where.c_str(), error.message().c_str());
        }
    } catch (const std::exception& e) {
        logMessage(LogLevel::Warning, "%s: cannot remove what the failed create left (%s): %s", operation,
                   where.c_str(), e.what());
    }
}

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
std::atomic<bool> gFailNextCreate{false};

std::mutex gHookMutex;
void (*gHook)(void*) = nullptr;
void* gHookContext = nullptr;

// Runs and clears the hook set by hookNextWorkspaceCreateForTesting, if any.
void runCreateHook() {
    void (*hook)(void*) = nullptr;
    void* context = nullptr;
    {
        std::lock_guard<std::mutex> guard(gHookMutex);
        hook = std::exchange(gHook, nullptr);
        context = std::exchange(gHookContext, nullptr);
    }
    if (hook != nullptr) hook(context);
}
#endif

} // namespace

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
void detail::failNextWorkspaceCreateForTesting() noexcept { gFailNextCreate.store(true); }

void detail::hookNextWorkspaceCreateForTesting(void (*hook)(void*), void* context) noexcept {
    std::lock_guard<std::mutex> guard(gHookMutex);
    gHook = hook;
    gHookContext = context;
}
#endif

class Workspace::Impl {
public:
    Impl(const fs::path& directory, std::string slidePathIn, int32_t sceneIndexIn, bool readOnlyIn,
         const Configuration& configurationIn, StorePtr storeIn, std::shared_ptr<slideio::Slide> slideIn,
         std::shared_ptr<slideio::Scene> sceneIn)
        : path(directory.u8string()),
          slidePath(std::move(slidePathIn)),
          sceneIndex(sceneIndexIn),
          readOnly(readOnlyIn),
          configuration(configurationIn),
          scratchConfiguration(ConfigurationBuilder(configurationIn)
                                   .scratchDirectory((directory / kScratchName).u8string().c_str())
                                   .build()),
          budget(makeMemoryBudget(configurationIn.memoryCeilingBytes())),
          store(std::move(storeIn)),
          lifecycle(store->layers()),
          registry(*store),
          slideMicrons(detail::levelZeroPixelSizeMicrons(*sceneIn)),
          overrideMicrons(storedOverride(*store)),
          slide(std::move(slideIn)),
          scene(std::move(sceneIn)) {}

    const std::string path;
    const std::string slidePath;
    const int32_t sceneIndex;
    const bool readOnly;
    const Configuration configuration;
    const Configuration scratchConfiguration;
    const MemoryBudgetPtr budget;
    // Never reset: store() and layers() answer after close() with the closed store.
    const StorePtr store;
    LayerLifecycle lifecycle;
    StageRegistry registry;
    // The slide's own level-0 pixel size, read once; and the stored override, 0 for none (a valid
    // override is above 0). Kept in memory so the queries never touch the store and answer after close().
    const double slideMicrons;
    std::atomic<double> overrideMicrons;

    // Guards the slide, the scene and `closed` against close() on another thread.
    std::mutex mutex;
    std::shared_ptr<slideio::Slide> slide;
    std::shared_ptr<slideio::Scene> scene;
    bool closed = false;

    // Taken by the StageRunner inside run(): one runner at a time per workspace.
    std::atomic<bool> runSlotTaken{false};
};

Workspace::Workspace(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

namespace {

// What create() does once the slide and scene are in hand: makes the directory, the store
// with its provenance and the scratch directory, then has `make` build the workspace from
// the store. A failure from here removes what this call made, and only that, which it
// tracks rather than infers: a racing create on the same path may own everything else there.
template <typename Make>
WorkspacePtr createBound(const fs::path& directory, bool existed, const std::string& slideText, int32_t sceneIndex,
                         const Configuration& configuration, const char* kOperation,
                         const std::optional<double>& overrideMicrons, Make make) {
    std::error_code error;
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
    runCreateHook();
#endif
    bool madeDirectory = false;
    if (!existed) {
        // Not create_directories: the parent must exist, so a mistyped path makes nothing.
        madeDirectory = fs::create_directory(directory, error);
        if (error) {
            throwIo(detail::withPath(std::string(kOperation) + ": cannot create the workspace directory",
                                     directory.u8string()),
                    error.message());
        }
        if (!madeDirectory) {
            throwIo(detail::withPath(std::string(kOperation) +
                                         ": the workspace directory was created by someone else while this create ran",
                                     directory.u8string()),
                    "");
        }
    }
    bool madeStore = false;
    StorePtr store;
    try {
        store = Store::open((directory / kStoreName).u8string().c_str(), OpenMode::CreateNew, configuration);
        madeStore = true;
        Provenance provenance = store->provenance();
        provenance.setSlideId(slideText.c_str());
        provenance.setSceneIndex(sceneIndex);
        store->setProvenance(provenance);
        if (overrideMicrons) store->setPixelSizeOverrideMicrons(*overrideMicrons);
#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
        if (gFailNextCreate.exchange(false)) {
            throwIo(std::string(kOperation) + ": injected failure", "");
        }
#endif
        resetScratch(directory / kScratchName, kOperation);
        return make(std::move(store));
    } catch (...) {
        // The store's files are held open, and its writer lock held, until it is released.
        store.reset();
        undoCreate(directory, madeDirectory, madeStore, kOperation);
        throw;
    }
}

} // namespace

WorkspacePtr Workspace::createWith(const char* workspacePath, const char* slidePath, int32_t sceneIndex,
                                   const Configuration& configuration, const double* pixelSizeMicronsArg) {
    constexpr const char* kOperation = "Workspace::create";
    const std::optional<double> pixelSizeMicrons = optionalOf(pixelSizeMicronsArg);
    requirePixelSize(pixelSizeMicrons, kOperation);
    requirePath(workspacePath, kOperation, "workspace");
    requirePath(slidePath, kOperation, "slide");
    const fs::path directory = fs::u8path(workspacePath);
    const std::string slideText = absoluteSlidePath(slidePath, kOperation);
    const bool existed = requireFreePath(directory, kOperation);

    // The slide and scene are checked before the directory is made, so a bad binding
    // leaves nothing behind.
    std::shared_ptr<slideio::Slide> slide = openSlide(slideText, kOperation);
    const int32_t scenes = sceneCount(*slide, slideText, kOperation);
    if (sceneIndex < 0 || sceneIndex >= scenes) {
        throw InvalidArgumentError(
            detail::withPath(std::string(kOperation) + ": the scene index is out of range for the slide", slideText)
                .c_str());
    }
    std::shared_ptr<slideio::Scene> scene = sceneOf(*slide, slideText, sceneIndex, kOperation);
    return createBound(directory, existed, slideText, sceneIndex, configuration, kOperation,
                       overrideToStore(pixelSizeMicrons, *scene),
                       [&](StorePtr store) {
                           return WorkspacePtr(new Workspace(std::make_unique<Impl>(
                               directory, slideText, sceneIndex, false, configuration, std::move(store),
                               std::move(slide), std::move(scene))));
                       });
}

WorkspacePtr Workspace::createWith(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                                   const char* slidePath, int32_t sceneIndex, const Configuration& configuration,
                                   const double* pixelSizeMicronsArg) {
    constexpr const char* kOperation = "Workspace::create";
    const std::optional<double> pixelSizeMicrons = optionalOf(pixelSizeMicronsArg);
    requirePixelSize(pixelSizeMicrons, kOperation);
    requirePath(workspacePath, kOperation, "workspace");
    requirePath(slidePath, kOperation, "slide");
    requireScene(scene, sceneIndex, kOperation);
    const std::string slideText = absoluteSlidePath(slidePath, kOperation);
    if (!sceneIsOfFile(*scene, slideText)) {
        throw InvalidArgumentError(
            detail::withPath(std::string(kOperation) + ": the scene does not belong to the slide", slideText).c_str());
    }
    const fs::path directory = fs::u8path(workspacePath);
    const bool existed = requireFreePath(directory, kOperation);
    return createBound(directory, existed, slideText, sceneIndex, configuration, kOperation,
                       overrideToStore(pixelSizeMicrons, *scene),
                       [&](StorePtr store) {
                           return WorkspacePtr(new Workspace(std::make_unique<Impl>(
                               directory, slideText, sceneIndex, false, configuration, std::move(store), nullptr,
                               std::move(scene))));
                       });
}

namespace {

// The part the open functions share: the store, and the slide scene its provenance names.
struct Opened {
    StorePtr store;
    std::string slidePath;
    int32_t sceneIndex = 0;
    std::shared_ptr<slideio::Slide> slide;
    std::shared_ptr<slideio::Scene> scene;
};

// A scene the caller already holds, and the index it claims for it.
struct GivenScene {
    std::shared_ptr<slideio::Scene> scene;
    int32_t sceneIndex;
};

// Refuses a given scene that is not the workspace's, from the provenance alone. A scene of
// another file is refused naming the workspace's slide by its path.
void requireGivenSceneMatches(const GivenScene& given, const Provenance& provenance, const char* operation) {
    if (!sceneIsOfFile(*given.scene, provenance.slideId())) {
        const std::string message = detail::withPath(
            std::string(operation) + ": the scene does not belong to the workspace's slide", provenance.slideId());
        throw InvalidArgumentError(message.c_str());
    }
    if (given.sceneIndex != provenance.sceneIndex()) {
        throw InvalidArgumentError((std::string(operation) + ": the scene index differs from the workspace's").c_str());
    }
}

// Opens the store and finds the scene: the given one, checked against the provenance and
// leaving the slide file unopened, or else the one the provenance names, opened through
// SlideIO. A given scene is checked through a read-only open first, so a refusal makes no
// writable open: it migrates nothing, takes no writer lock and creates no lock file. The
// check is repeated once the store is open for writing, in case it changed in between.
Opened openExisting(const fs::path& directory, OpenMode mode, const Configuration& configuration,
                    const char* operation, const GivenScene* given = nullptr) {
    const fs::path storePath = directory / kStoreName;
    std::error_code error;
    if (!fs::is_regular_file(storePath, error)) {
        throwIo(detail::withPath(std::string(operation) + ": the workspace directory holds no workspace store",
                                 directory.u8string()),
                "");
    }
    if (given != nullptr && mode != OpenMode::ReadOnly) {
        StorePtr probe = Store::open(storePath.u8string().c_str(), OpenMode::ReadOnly, configuration);
        requireGivenSceneMatches(*given, probe->provenance(), operation);
        probe->close();
    }
    Opened opened;
    opened.store = Store::open(storePath.u8string().c_str(), mode, configuration);
    const Provenance provenance = opened.store->provenance();
    opened.slidePath = provenance.slideId();
    opened.sceneIndex = provenance.sceneIndex();
    if (given != nullptr) {
        requireGivenSceneMatches(*given, provenance, operation);
        opened.scene = given->scene;
        return opened;
    }
    opened.slide = openSlide(opened.slidePath, operation);
    if (opened.sceneIndex >= sceneCount(*opened.slide, opened.slidePath, operation)) {
        throwIo(detail::withPath(std::string(operation) + ": the slide no longer has the workspace's scene",
                                 opened.slidePath),
                "");
    }
    opened.scene = sceneOf(*opened.slide, opened.slidePath, opened.sceneIndex, operation);
    return opened;
}

// The writer lock is held, so nothing live owns scratch or an unreferenced raster
// file: what is there was left by a process that died mid-stage.
void reclaimAfterCrash(const fs::path& directory, Store& store, const char* operation) {
    resetScratch(directory / kScratchName, operation);
    const int64_t reclaimed = store.rasters().removeUnreferencedFiles();
    logMessage(LogLevel::Info, "%s: reclaimed %lld bytes of unreferenced raster files (%s)", operation,
               static_cast<long long>(reclaimed), store.rasters().directory());
}

} // namespace

WorkspacePtr Workspace::openWith(const char* workspacePath, const Configuration& configuration,
                                 const double* pixelSizeMicronsArg) {
    constexpr const char* kOperation = "Workspace::open";
    const std::optional<double> pixelSizeMicrons = optionalOf(pixelSizeMicronsArg);
    requirePixelSize(pixelSizeMicrons, kOperation);
    requirePath(workspacePath, kOperation, "workspace");
    const fs::path directory = fs::u8path(workspacePath);
    Opened opened = openExisting(directory, OpenMode::ReadWrite, configuration, kOperation);
    reclaimAfterCrash(directory, *opened.store, kOperation);
    WorkspacePtr workspace(new Workspace(std::make_unique<Impl>(directory, std::move(opened.slidePath),
                                                                opened.sceneIndex, false, configuration,
                                                                std::move(opened.store), std::move(opened.slide),
                                                                std::move(opened.scene))));
    // Last, so an open that fails above leaves no committed change; a failure here changes nothing.
    applyPixelSize(*workspace->impl_->store, *workspace->impl_->scene, pixelSizeMicrons, kOperation);
    workspace->impl_->overrideMicrons.store(storedOverride(*workspace->impl_->store));
    return workspace;
}

WorkspacePtr Workspace::openWith(const char* workspacePath, std::shared_ptr<slideio::Scene> scene, int32_t sceneIndex,
                                 const Configuration& configuration, const double* pixelSizeMicronsArg) {
    constexpr const char* kOperation = "Workspace::open";
    const std::optional<double> pixelSizeMicrons = optionalOf(pixelSizeMicronsArg);
    requirePixelSize(pixelSizeMicrons, kOperation);
    requirePath(workspacePath, kOperation, "workspace");
    requireScene(scene, sceneIndex, kOperation);
    const fs::path directory = fs::u8path(workspacePath);
    const GivenScene given{std::move(scene), sceneIndex};
    Opened opened = openExisting(directory, OpenMode::ReadWrite, configuration, kOperation, &given);
    reclaimAfterCrash(directory, *opened.store, kOperation);
    WorkspacePtr workspace(new Workspace(std::make_unique<Impl>(directory, std::move(opened.slidePath),
                                                                opened.sceneIndex, false, configuration,
                                                                std::move(opened.store), nullptr,
                                                                std::move(opened.scene))));
    // Last, so an open that fails above leaves no committed change; a failure here changes nothing.
    applyPixelSize(*workspace->impl_->store, *workspace->impl_->scene, pixelSizeMicrons, kOperation);
    workspace->impl_->overrideMicrons.store(storedOverride(*workspace->impl_->store));
    return workspace;
}

WorkspacePtr Workspace::openReadOnly(const char* workspacePath, const Configuration& configuration) {
    constexpr const char* kOperation = "Workspace::openReadOnly";
    requirePath(workspacePath, kOperation, "workspace");
    const fs::path directory = fs::u8path(workspacePath);
    Opened opened = openExisting(directory, OpenMode::ReadOnly, configuration, kOperation);
    return WorkspacePtr(new Workspace(std::make_unique<Impl>(directory, std::move(opened.slidePath),
                                                             opened.sceneIndex, true, configuration,
                                                             std::move(opened.store), std::move(opened.slide),
                                                             std::move(opened.scene))));
}

WorkspacePtr Workspace::create(const char* workspacePath, const char* slidePath, int32_t sceneIndex,
                               const Configuration& configuration) {
    return createWith(workspacePath, slidePath, sceneIndex, configuration, nullptr);
}

WorkspacePtr Workspace::create(const char* workspacePath, const char* slidePath, int32_t sceneIndex,
                               const Configuration& configuration, double pixelSizeMicrons) {
    return createWith(workspacePath, slidePath, sceneIndex, configuration, &pixelSizeMicrons);
}

WorkspacePtr Workspace::create(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                               const char* slidePath, int32_t sceneIndex, const Configuration& configuration) {
    return createWith(workspacePath, std::move(scene), slidePath, sceneIndex, configuration, nullptr);
}

WorkspacePtr Workspace::create(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                                   const char* slidePath, int32_t sceneIndex, const Configuration& configuration,
                               double pixelSizeMicrons) {
    return createWith(workspacePath, std::move(scene), slidePath, sceneIndex, configuration, &pixelSizeMicrons);
}

WorkspacePtr Workspace::open(const char* workspacePath, const Configuration& configuration) {
    return openWith(workspacePath, configuration, nullptr);
}

WorkspacePtr Workspace::open(const char* workspacePath, const Configuration& configuration, double pixelSizeMicrons) {
    return openWith(workspacePath, configuration, &pixelSizeMicrons);
}

WorkspacePtr Workspace::open(const char* workspacePath, std::shared_ptr<slideio::Scene> scene, int32_t sceneIndex,
                             const Configuration& configuration) {
    return openWith(workspacePath, std::move(scene), sceneIndex, configuration, nullptr);
}

WorkspacePtr Workspace::open(const char* workspacePath, std::shared_ptr<slideio::Scene> scene, int32_t sceneIndex,
                             const Configuration& configuration, double pixelSizeMicrons) {
    return openWith(workspacePath, std::move(scene), sceneIndex, configuration, &pixelSizeMicrons);
}

Workspace::~Workspace() {
    try {
        close();
    } catch (const std::exception& e) {
        logMessage(LogLevel::Error, "Workspace: closing the workspace failed (%s): %s", impl_->path.c_str(), e.what());
    } catch (...) {
        logMessage(LogLevel::Error, "Workspace: closing the workspace failed (%s)", impl_->path.c_str());
    }
}

const char* Workspace::path() const noexcept { return impl_->path.c_str(); }

const char* Workspace::slidePath() const noexcept { return impl_->slidePath.c_str(); }

int32_t Workspace::sceneIndex() const noexcept { return impl_->sceneIndex; }

bool Workspace::isReadOnly() const noexcept { return impl_->readOnly; }

double Workspace::pixelSizeMicrons() const noexcept {
    const double stored = impl_->overrideMicrons.load();
    return stored > 0.0 ? stored : impl_->slideMicrons;
}

bool Workspace::pixelSizeOverridden() const noexcept { return impl_->overrideMicrons.load() > 0.0; }

AggregateResult Workspace::aggregate(const AggregateQuery& query, const CancellationToken& token) {
    AggregateQuery sized(query);
    const double pixelSize = pixelSizeMicrons();
    if (!sized.hasPixelSize() && std::isfinite(pixelSize) && pixelSize > 0.0) {
        sized.pixelSizeMicrometres(pixelSize);
    }
    // Qualified: the member hides the free function. A closed store refuses with IoError.
    return slideio::processor::aggregate(*impl_->store, sized, token);
}

ScoreSummary Workspace::scoreSummary(const ObjectQuery& cells, StageId classes, int32_t bins, int32_t positiveFrom,
                                     const char* classMeasurement, const CancellationToken& token) {
    const StageDefinition& classifier = classifierOf(impl_->registry, classes);
    // A bins other than 2 or 4, or an empty classMeasurement, is the free function's to refuse.
    const bool comparable = (bins == 2 || bins == 4) && classMeasurement != nullptr && *classMeasurement != '\0';
    if (comparable && classifier.hasObjectRule()) {
        const detail::ClassifierMismatch mismatch =
            detail::classifierMismatch(classifier.objectRuleName(), classifier.objectRuleParameters(),
                                       classifier.name(), classMeasurement, bins);
        if (mismatch.parameter != nullptr) {
            throw InvalidArgumentError(
                ("Workspace::scoreSummary: " + std::string(mismatch.parameter) + " " + mismatch.problem).c_str());
        }
    }
    // Qualified: the member hides the free function. A closed store refuses with IoError.
    return slideio::processor::scoreSummary(*impl_->store, cells, classes, bins, positiveFrom, classMeasurement,
                                            token);
}

void Workspace::clearPixelSize() {
    constexpr const char* kOperation = "Workspace::clearPixelSize";
    if (impl_->readOnly) {
        throwIo(detail::withPath(std::string(kOperation) + ": the workspace is read-only", impl_->path), "");
    }
    if (!impl_->store->isOpen()) {
        throwIo(detail::withPath(std::string(kOperation) + ": the workspace is closed", impl_->path), "");
    }
    // The run slot keeps a stage run from starting while the stages are being marked.
    if (!detail::takeRunSlot(*this)) {
        throw InvalidArgumentError("Workspace::clearPixelSize: a stage is running in this workspace");
    }
    struct Release {
        Workspace& workspace;
        ~Release() { detail::releaseRunSlot(workspace); }
    } release{*this};
    // Read from the store, as applyPixelSize() does. A row that is there but unusable (not a
    // finite number above 0, or not a REAL) was never in effect, so it is deleted without marking
    // any stage stale: that stops the Warning every writable open logs for it. No warning here,
    // as removing the row is what the caller asked for.
    if (storedOverride(*impl_->store) == 0.0) {
        impl_->store->clearPixelSizeOverride();  // nothing to do when no row is stored
        return;
    }
    storeOverrideAndMarkStale(*impl_->store, std::nullopt);
    impl_->overrideMicrons.store(0.0);
}

StorePtr Workspace::store() noexcept { return impl_->store; }

std::shared_ptr<slideio::Scene> Workspace::scene() noexcept {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    return impl_->scene;
}

const Configuration& Workspace::configuration() const noexcept { return impl_->configuration; }

const Configuration& Workspace::scratchConfiguration() const noexcept { return impl_->scratchConfiguration; }

MemoryBudgetPtr Workspace::memoryBudget() noexcept { return impl_->budget; }

LayerRegistry& Workspace::layers() noexcept { return impl_->store->layers(); }

LayerLifecycle& Workspace::layerLifecycle() noexcept { return impl_->lifecycle; }

StageRegistry& Workspace::stages() noexcept { return impl_->registry; }

bool detail::takeRunSlot(Workspace& workspace) noexcept { return !workspace.impl_->runSlotTaken.exchange(true); }

void detail::releaseRunSlot(Workspace& workspace) noexcept { workspace.impl_->runSlotTaken.store(false); }

void Workspace::close() {
    std::shared_ptr<slideio::Scene> scene;
    std::shared_ptr<slideio::Slide> slide;
    {
        std::lock_guard<std::mutex> guard(impl_->mutex);
        if (impl_->closed) return;
        impl_->closed = true;
        scene = std::move(impl_->scene);
        slide = std::move(impl_->slide);
    }
    // The scene goes before the slide that owns it; the store last, releasing the lock.
    scene.reset();
    slide.reset();
    impl_->store->close();
}

} // namespace slideio::processor
