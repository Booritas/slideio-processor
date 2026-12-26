#include "storage/detail/store_impl.hpp"

#include "core/detail/diagnostics.hpp"
#include "storage/detail/schema.hpp"

#include <slideio/processor/core/log.hpp>
#include <slideio/processor/storage/store_format.hpp>

#include <rapidjson/document.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include <system_error>
#include <thread>
#include <vector>

namespace slideio::processor::detail {

// Idle read connections, opened on demand and kept for reuse until the store closes.
class ConnectionPool {
public:
    explicit ConnectionPool(std::string path) : path_(std::move(path)) {}

    Connection acquire(const char* operation) {
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (closed_) throwClosed(operation);
            if (!idle_.empty()) {
                Connection c = std::move(idle_.back());
                idle_.pop_back();
                return c;
            }
        }
        return Connection::open(path_, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX);
    }

    // Keeps the connection for reuse, or closes it once the pool has closed. A read
    // transaction left open (a caller that threw, a cursor that ended early) is rolled
    // back first: pooled, it would freeze every later read on an old snapshot and pin
    // the WAL against checkpoints. When the rollback fails the connection is closed.
    void release(Connection&& connection) noexcept {
        Connection c = std::move(connection);
        if (c && sqlite3_get_autocommit(c.get()) == 0 &&
            (sqlite3_exec(c.get(), "ROLLBACK", nullptr, nullptr, nullptr) != SQLITE_OK ||
             sqlite3_get_autocommit(c.get()) == 0)) {
            return;  // c closes here
        }
        std::lock_guard<std::mutex> guard(mutex_);
        if (closed_) return;
        try {
            idle_.push_back(std::move(c));
        } catch (...) {
            // Out of memory: c still owns the connection and closes it.
        }
    }

    bool isClosed() {
        std::lock_guard<std::mutex> guard(mutex_);
        return closed_;
    }

    void close() noexcept {
        std::vector<Connection> idle;
        std::lock_guard<std::mutex> guard(mutex_);
        closed_ = true;
        idle.swap(idle_);
    }

    // Throws IoError "<operation>: store is closed (<path>)".
    [[noreturn]] void throwClosed(const char* operation) const {
        const std::string message = withPath(std::string(operation) + ": store is closed", path_);
        throw IoError(message.c_str());
    }

    const std::string& path() const noexcept { return path_; }

private:
    std::string path_;
    std::mutex mutex_;
    std::vector<Connection> idle_;
    bool closed_ = false;
};

ReadLease::ReadLease(std::shared_ptr<ConnectionPool> pool, Connection connection) noexcept
    : pool_(std::move(pool)), connection_(std::move(connection)) {}

ReadLease::~ReadLease() {
    if (pool_ && connection_) pool_->release(std::move(connection_));
}

void ReadLease::checkStoreOpen(const char* operation) const {
    if (pool_->isClosed()) pool_->throwClosed(operation);
}

const std::string& ReadLease::storePath() const noexcept { return pool_->path(); }

namespace {

std::string newStoreUuid() {
    std::random_device device;
    std::string uuid;
    for (int i = 0; i < 4; ++i) {
        char word[9];
        std::snprintf(word, sizeof(word), "%08x", static_cast<unsigned>(device()));
        uuid += word;
    }
    return uuid;
}

[[noreturn]] void throwIo(const std::string& message, const char* cause = nullptr) {
    ErrorContext context;
    context.cause = cause;
    throw IoError(message.c_str(), context);
}

void removeStoreFiles(const std::string& path) noexcept {
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::u8path(path);
    std::filesystem::remove(base, ec);
    for (const char* suffix : {"-wal", "-shm", "-journal"}) {
        std::filesystem::path side = base;
        side += suffix;
        std::filesystem::remove(side, ec);
    }
}

} // namespace

std::string provenanceToJson(const Provenance& provenance) {
    const int32_t length = provenance.toJson(nullptr, 0);
    std::vector<char> buffer(static_cast<size_t>(length) + 1);
    provenance.toJson(buffer.data(), length + 1);
    return std::string(buffer.data(), static_cast<size_t>(length));
}

StoreImpl::StoreImpl(const char* path, OpenMode mode, const Configuration& configuration)
    : mode_(mode), configuration_(configuration) {
    if (path == nullptr || *path == '\0') {
        throw InvalidArgumentError("Store::open: the path must not be null or empty");
    }
    path_ = path;
    if (mode != OpenMode::ReadOnly && mode != OpenMode::ReadWrite && mode != OpenMode::CreateNew) {
        const std::string message = "Store::open: unknown open mode " +
                                    std::to_string(static_cast<int32_t>(mode));
        throw InvalidArgumentError(message.c_str());
    }
    pool_ = std::make_shared<ConnectionPool>(path_);
    gate_ = std::make_shared<StoreGate>(this, path_);

    std::error_code ec;
    const bool exists = std::filesystem::exists(std::filesystem::u8path(path_), ec);
    if (ec) throwIo(withPath("Store::open: cannot inspect the store file", path_), ec.message().c_str());
    if (mode == OpenMode::CreateNew) {
        if (exists) throwIo(withPath("Store::open: the store already exists; CreateNew needs a new path", path_));
        createNew();
    } else {
        if (!exists) throwIo(withPath("Store::open: there is no store at the given path", path_));
        openExisting();
    }
    openChangeSignal();
    open_.store(true, std::memory_order_release);
}

StoreImpl::~StoreImpl() {
    try {
        close();
    } catch (...) {
        // The owner reports close() failures; destruction never throws.
    }
}

void StoreImpl::openWriteConnection(int flags) {
    writeConnection_ = Connection::open(path_, flags | SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX);
}

void StoreImpl::configureWriteConnection() {
    sqlite3* db = writeConnection_.get();
    Statement journal(db, "PRAGMA journal_mode=WAL");
    if (!journal.step() || journal.columnText(0) != "wal") {
        throwIo(withPath("Store::open: cannot switch the store to WAL mode", path_), sqlite3_errmsg(db));
    }
    exec(db, "PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON");
}

void StoreImpl::openExisting() {
    if (mode_ == OpenMode::ReadOnly) {
        ReadLease probe(pool_, pool_->acquire("Store::open"));
        formatVersion_ = readFormatVersion(probe.get());
        storeUuid_ = metaText(probe.get(), kMetaStoreUuid).value_or(std::string());
        return;
    }
    // Read the version before anything touches the file, then take the lock.
    openWriteConnection(0);
    formatVersion_ = readFormatVersion(writeConnection_.get());
    storeUuid_ = metaText(writeConnection_.get(), kMetaStoreUuid).value_or(std::string());
    writerLock_ = WriterLock::acquire(path_);
    configureWriteConnection();
    if (formatVersion_ == 1) migrateFromVersion1();
    if (formatVersion_ == 2) migrateFromVersion2();
}

void StoreImpl::migrateFromVersion1() { runMigration(1, 2, migrateSchemaFromVersion1); }

void StoreImpl::migrateFromVersion2() { runMigration(2, 3, migrateSchemaFromVersion2); }

void StoreImpl::runMigration(int32_t from, int32_t to, bool (*migrate)(sqlite3*)) {
    constexpr const char* kOperation = "Store::open";
    try {
        // No other handle can reach the store yet: the write mutex is not needed.
        const SynchronousScope synchronous(*this, kOperation, true);
        beginWrite(kOperation);
        try {
            // Re-reads the version under the lock: a store upgraded since it was read above
            // is left unchanged, and the empty transaction commits.
            migrate(writeConnection_.get());
            commitWrite(kOperation);
        } catch (...) {
            rollbackWrite();
            throw;
        }
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        // The transaction rolled back: the file is still version `from`. The connection and the
        // writer lock are released as the constructor unwinds.
        throwIo(withPath("Store::open: cannot upgrade the store from store format version " +
                             std::to_string(from) + " to " + std::to_string(to),
                         path_),
                detail::diagnosticText(e).c_str());
    }
    formatVersion_ = to;
}

WriterLock lockForCreateNew(const std::string& path) {
    const auto throwExists = [&path] {
        throwIo(withPath("Store::open: the store already exists; CreateNew needs a new path", path));
    };
    WriterLock lock;
    try {
        lock = WriterLock::acquire(path);
    } catch (const IoError&) {
        // A creator that won the race may still hold the lock: its store is the answer.
        // A path that cannot be inspected counts as taken too.
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::u8path(path), ec) || ec) throwExists();
        throw;
    }
    std::error_code ec;
    const bool exists = std::filesystem::exists(std::filesystem::u8path(path), ec);
    if (ec) {
        // Unknown whether another creator's store is there: creating, or cleaning up after
        // a failed create, could destroy it.
        lock.release();
        throwIo(withPath("Store::open: cannot inspect the store file", path), ec.message().c_str());
    }
    if (exists) {
        // A creator that won the race has made the store and released the lock. The lock
        // file now belongs to that store, so it is released and left in place (never
        // removeFileAndRelease), and the store's files are never removed: they are the
        // other creator's store.
        lock.release();
        throwExists();
    }
    return lock;
}

void StoreImpl::createNew() {
    writerLock_ = lockForCreateNew(path_);
    try {
        openWriteConnection(SQLITE_OPEN_CREATE);
        configureWriteConnection();
        const std::string provenance = provenanceToJson(Provenance());
        const std::string uuid = newStoreUuid();
        beginWrite("Store::open");
        try {
            createSchema(writeConnection_.get(), provenance.c_str(), uuid.c_str());
            commitWrite("Store::open");
        } catch (...) {
            rollbackWrite();
            throw;
        }
        formatVersion_ = storeFormatVersion();
        storeUuid_ = uuid;
    } catch (...) {
        // Leave no half-made store behind: the file is the one created above. The lock
        // file goes too, while the lock is still held.
        writeConnection_.close();
        removeStoreFiles(path_);
        writerLock_.removeFileAndRelease(path_);
        throw;
    }
}

int32_t StoreImpl::readFormatVersion(sqlite3* db) const {
    const int32_t library = storeFormatVersion();
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key = 'format_version'", -1, &raw, nullptr);
    sqlite3_finalize(raw);
    if (rc == SQLITE_NOTADB || rc == SQLITE_ERROR) {
        // Not a SQLite database, or one without a meta table.
        const std::string message =
            withPath("Store::open: the file is not a slideio-processor store (store format version 0; this library "
                     "reads version " + std::to_string(library) + " and upgrades versions 1 and 2)",
                     path_);
        ErrorContext context;
        context.cause = sqlite3_errmsg(db);
        throw StoreFormatError(message.c_str(), 0, library, context);
    }
    if (rc != SQLITE_OK) throwSqliteError(db, rc, "Store::open");

    const std::optional<int64_t> stored = metaInt64(db, kMetaFormatVersion);
    const int32_t version =
        stored && *stored > 0 && *stored <= INT32_MAX ? static_cast<int32_t>(*stored) : 0;
    // Versions 1 and 2 are read as they are, and upgraded by a writable open (openExisting).
    if (version < 1 || version > library) {
        const std::string message = withPath("Store::open: the file has store format version " +
                                                 std::to_string(version) + "; this library reads version " +
                                                 std::to_string(library) + " and upgrades versions 1 and 2",
                                             path_);
        throw StoreFormatError(message.c_str(), version, library);
    }
    return version;
}

void StoreImpl::checkOpen(const char* operation) const {
    if (!isOpen()) pool_->throwClosed(operation);
}

void StoreImpl::checkWritable(const char* operation) const {
    checkOpen(operation);
    if (isReadOnly()) throwIo(withPath(std::string(operation) + ": the store is read-only", path_));
}

void StoreImpl::checkAcceptingObjects(const char* operation) const {
    checkWritable(operation);
    if (closing_.load(std::memory_order_acquire)) pool_->throwClosed(operation);
}

ReadLease StoreImpl::acquireRead(const char* operation) const {
    checkOpen(operation);
    return ReadLease(pool_, pool_->acquire(operation));
}

StoreImpl::SynchronousScope::SynchronousScope(StoreImpl& store, const char* operation, bool durable)
    : store_(store), durable_(durable) {
    if (!durable_) return;
    sqlite3* db = store_.writeConnection_.get();
    const int rc = sqlite3_exec(db, "PRAGMA synchronous=FULL", nullptr, nullptr, nullptr);
    if (rc != SQLITE_OK) throwSqliteError(db, rc, operation);
}

StoreImpl::SynchronousScope::~SynchronousScope() {
    if (!durable_) return;
    // The transaction has committed or rolled back: a failure here must not make the
    // caller believe otherwise. The connection then stays at FULL, which is safe.
    sqlite3* db = store_.writeConnection_.get();
    if (sqlite3_exec(db, "PRAGMA synchronous=NORMAL", nullptr, nullptr, nullptr) != SQLITE_OK) {
        // printf-style, no std::string: this destructor must not throw (bad_alloc).
        logMessage(LogLevel::Warning, "Store: cannot restore synchronous=NORMAL (%s): %s", store_.path_.c_str(),
                   sqlite3_errmsg(db));
    }
}

void StoreImpl::beginWrite(const char* operation) {
    sqlite3* db = writeConnection_.get();
    const int rc = sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    if (rc != SQLITE_OK) throwSqliteError(db, rc, operation);
}

void StoreImpl::commitWrite(const char* operation) {
    sqlite3* db = writeConnection_.get();
    const int rc = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
    if (rc != SQLITE_OK) throwSqliteError(db, rc, operation);
}

void StoreImpl::rollbackWrite() noexcept {
    sqlite3* db = writeConnection_.get();
    if (db != nullptr && sqlite3_get_autocommit(db) == 0) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
}

// A join is a savepoint inside the batch's transaction. The name is fixed: a join runs a
// single write, and a write never starts another.
void StoreImpl::beginJoin(const char* operation) {
    sqlite3* db = writeConnection_.get();
    // SQLite rolls the whole transaction back on some errors (SQLITE_FULL, IOERR, NOMEM,
    // BUSY, INTERRUPT). A SAVEPOINT now would start a transaction of its own and its
    // RELEASE would commit it, so later writes of the batch would be stored alone.
    if (sqlite3_get_autocommit(db) != 0) {
        throwIo(withPath(std::string(operation) + ": the batch's transaction was rolled back", path_));
    }
    const int rc = sqlite3_exec(db, "SAVEPOINT slideio_join", nullptr, nullptr, nullptr);
    if (rc != SQLITE_OK) throwSqliteError(db, rc, operation);
}

void StoreImpl::releaseJoin(const char* operation) {
    sqlite3* db = writeConnection_.get();
    const int rc = sqlite3_exec(db, "RELEASE slideio_join", nullptr, nullptr, nullptr);
    if (rc != SQLITE_OK) throwSqliteError(db, rc, operation);
}

void StoreImpl::rollbackJoin() noexcept {
    sqlite3* db = writeConnection_.get();
    // ROLLBACK TO keeps the savepoint open; RELEASE then closes it.
    sqlite3_exec(db, "ROLLBACK TO slideio_join", nullptr, nullptr, nullptr);
    sqlite3_exec(db, "RELEASE slideio_join", nullptr, nullptr, nullptr);
}

void StoreImpl::beginBatch(const char* operation) {
    checkWritable(operation);
    if (batchOpenOnThisThread()) throwInvalidArgument(operation, "a batch is already open on this thread");
    std::unique_lock<std::mutex> lock(writeMutex_);
    checkOpen(operation);  // close() may have run while this call waited
    beginWrite(operation);
    batchLock_ = std::move(lock);
    batchNotifyPending_ = false;
    batchOwner_.store(std::this_thread::get_id(), std::memory_order_release);
}

void StoreImpl::commitBatch() {
    const char* operation = "StageStateWriter::Batch::commit";
    if (!batchOpenOnThisThread()) throwInvalidArgument(operation, "the batch is not open on this thread");
    try {
        if (sqlite3_get_autocommit(writeConnection_.get()) != 0) {
            throwIo(withPath(std::string(operation) + ": the batch's transaction was rolled back", path_));
        }
        commitWrite(operation);
    } catch (...) {
        rollbackWrite();
        finishBatch(false);
        throw;
    }
    finishBatch(true);
}

void StoreImpl::abortBatch() noexcept {
    if (!batchOpenOnThisThread()) return;
    rollbackWrite();
    finishBatch(false);
}

void StoreImpl::finishBatch(bool committed) noexcept {
    const bool notify = committed && batchNotifyPending_;
    batchNotifyPending_ = false;
    batchOwner_.store(std::thread::id(), std::memory_order_release);
    batchLock_.unlock();
    if (notify) notifyCommitted();
}

void StoreImpl::throwInvalidArgument(const char* operation, const char* what) {
    const std::string message = std::string(operation) + ": " + what;
    throw InvalidArgumentError(message.c_str());
}

void StoreImpl::throwTranslated(const char* operation, const std::exception& e) const {
    const std::string message = std::string(operation) + ": unexpected failure";
    ErrorContext context;
    const std::string cause = detail::diagnosticText(e);
    context.cause = cause.c_str();
    throw InternalError(message.c_str(), context);
}

std::optional<std::string> StoreImpl::metaText(sqlite3* db, const char* key) {
    Statement select(db, "SELECT value FROM meta WHERE key = ?");
    select.bindText(1, key);
    if (!select.step() || select.columnIsNull(0)) return std::nullopt;
    return select.columnText(0);
}

std::optional<int64_t> StoreImpl::metaInt64(sqlite3* db, const char* key) {
    Statement select(db, "SELECT value FROM meta WHERE key = ?");
    select.bindText(1, key);
    if (!select.step() || sqlite3_column_type(select.get(), 0) != SQLITE_INTEGER) return std::nullopt;
    return select.columnInt64(0);
}

std::optional<double> StoreImpl::metaDouble(sqlite3* db, const char* key) {
    Statement select(db, "SELECT value FROM meta WHERE key = ?");
    select.bindText(1, key);
    if (!select.step() || sqlite3_column_type(select.get(), 0) != SQLITE_FLOAT) return std::nullopt;
    return select.columnDouble(0);
}

void StoreImpl::setMetaText(sqlite3* db, const char* key, const std::string& value) {
    Statement upsert(db, "INSERT OR REPLACE INTO meta(key, value) VALUES (?, ?)");
    upsert.bindText(1, key);
    upsert.bindText(2, value);
    upsert.run();
}

void StoreImpl::setMetaInt64(sqlite3* db, const char* key, int64_t value) {
    Statement upsert(db, "INSERT OR REPLACE INTO meta(key, value) VALUES (?, ?)");
    upsert.bindText(1, key);
    upsert.bindInt64(2, value);
    upsert.run();
}

void StoreImpl::setMetaDouble(sqlite3* db, const char* key, double value) {
    Statement upsert(db, "INSERT OR REPLACE INTO meta(key, value) VALUES (?, ?)");
    upsert.bindText(1, key);
    upsert.bindDouble(2, value);
    upsert.run();
}

void StoreImpl::deleteMeta(sqlite3* db, const char* key) {
    Statement remove(db, "DELETE FROM meta WHERE key = ?");
    remove.bindText(1, key);
    remove.run();
}

void CommitWaiter::notify() noexcept {
    if (signal_) signal_->post();
}

void CommitWaiter::wait(int32_t timeoutMs) const noexcept {
    if (signal_) {
        signal_->wait(timeoutMs);
    } else if (timeoutMs > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
    }
}

void CommitWaiter::unlinkSignal() noexcept {
    if (signal_) signal_->unlink();
}

void StoreImpl::openChangeSignal() noexcept {
    if (!configuration_.eventSignalEnabled() || !ChangeSignal::isSupported()) return;
    if (storeUuid_.empty()) {
        // printf-style, no std::string: this function is noexcept (bad_alloc).
        logMessage(LogLevel::Warning, "Store::open: the store has no store_uuid; event cursors poll (%s)",
                   path_.c_str());
        return;
    }
    try {
        // Kept even when not open yet: a Linux reader opens the name once a writer makes it.
        const ChangeSignal::Role role = isReadOnly() ? ChangeSignal::Role::Reader : ChangeSignal::Role::Writer;
        waiter_ = std::make_shared<CommitWaiter>(std::make_unique<ChangeSignal>(storeUuid_, role));
    } catch (const std::bad_alloc&) {
        // No signal: cursors poll, which is always correct (UR-OBS-6).
    }
}

void StoreImpl::notifyCommitted() noexcept {
    if (batchOpenOnThisThread()) {
        batchNotifyPending_ = true;
        return;
    }
    waiter_->notify();
}

void StoreImpl::close() {
    if (!isOpen()) return;
    // From here every emit() is refused (checkAcceptingObjects), so none can queue an
    // object behind its writer's flush below.
    closing_.store(true, std::memory_order_release);
    // Live writers commit what they hold pending while the store is still open; the
    // first failure is reported once the store is closed all the same.
    const std::exception_ptr flushError = gate_->flushClients();
    if (!open_.exchange(false, std::memory_order_acq_rel)) return;  // another close() won
    gate_->detach();  // waits for writer calls in flight; they then fail "store is closed"
    pool_->close();
    {
        std::lock_guard<std::mutex> guard(writeMutex_);
        writeConnection_.close();
    }
    // The writer removes the signal's name (Linux) while it still holds the lock, so it
    // never removes the name a later writer has opened.
    if (!isReadOnly()) waiter_->unlinkSignal();
    writerLock_.release();
    if (flushError) std::rethrow_exception(flushError);
}

Provenance parseProvenanceJson(const std::string& json, const std::string& storePath) {
    rapidjson::Document doc;
    doc.Parse(json.c_str(), json.size());
    const auto member = [&doc](const char* name) -> const rapidjson::Value* {
        const auto it = doc.FindMember(name);
        return it != doc.MemberEnd() ? &it->value : nullptr;
    };
    if (!doc.HasParseError() && doc.IsObject()) {
        const rapidjson::Value* slideId = member("slideId");
        const rapidjson::Value* sceneIndex = member("sceneIndex");
        const rapidjson::Value* libraryVersion = member("libraryVersion");
        const rapidjson::Value* createdAt = member("createdAtUnixMs");
        if (slideId != nullptr && slideId->IsString() && sceneIndex != nullptr && sceneIndex->IsInt() &&
            libraryVersion != nullptr && libraryVersion->IsString() && createdAt != nullptr &&
            createdAt->IsInt64()) {
            const std::string id(slideId->GetString(), slideId->GetStringLength());
            return Provenance::restored(id.c_str(), sceneIndex->GetInt(), libraryVersion->GetString(),
                                        createdAt->GetInt64());
        }
    }
    // The record holds the slide id, which may carry a patient identifier (HIPAA, GDPR
    // data minimisation): report where and how it is malformed, never its text.
    std::string cause = doc.HasParseError()
                            ? "JSON parse error at offset " + std::to_string(doc.GetErrorOffset())
                            : std::string("missing or mistyped field");
    cause += " in a record of " + std::to_string(json.size()) + " bytes";
    const std::string message =
        withPath("Store::provenance: meta.provenance of the store is not a provenance record (" + cause + ")",
                 storePath);
    throw InternalError(message.c_str());
}

} // namespace slideio::processor::detail
