// Requirements: UR-RES-12, UR-OBS-1, UR-RES-11, UR-EXE-10
#pragma once

// The shared core of an open store (rulings S2, S3, S4): its connections, the write
// mutex, the writer lock and the meta table. Every storage class owned by Store holds a
// StoreImpl&; a handle that may outlive the Store holds a ReadLease (cursors) or the
// StoreGate (writers) instead.
//
// Writes run on one write connection, serialised by the write mutex, each inside
// withWriteTransaction. Reads check a connection out of a pool, one per concurrent
// caller: withReadConnection for a call, acquireRead for a cursor's lifetime.

#include "core/detail/diagnostics.hpp"
#include "storage/detail/change_signal.hpp"
#include "storage/detail/sqlite.hpp"
#include "storage/detail/writer_lock.hpp"

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/export.hpp>
#include <slideio/processor/core/provenance.hpp>
#include <slideio/processor/storage/types.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace slideio::processor {
class Store;
} // namespace slideio::processor

namespace slideio::processor::detail {

class ConnectionPool;

// A read connection checked out of the pool; returned (or closed, once the store has
// closed) on destruction. Move-only.
class ReadLease {
public:
    ReadLease(std::shared_ptr<ConnectionPool> pool, Connection connection) noexcept;
    ReadLease(ReadLease&& other) noexcept = default;
    ReadLease& operator=(ReadLease&&) = delete;
    ReadLease(const ReadLease&) = delete;
    ReadLease& operator=(const ReadLease&) = delete;
    ~ReadLease();

    sqlite3* get() const noexcept { return connection_.get(); }

    // Throws IoError "<operation>: store is closed (<store path>)" once the store that
    // issued this lease has closed or been destroyed. Reads only state the lease itself
    // shares.
    void checkStoreOpen(const char* operation) const;

    // The path of the store that issued this lease (UTF-8, as the store was opened with).
    const std::string& storePath() const noexcept;

private:
    std::shared_ptr<ConnectionPool> pool_;
    Connection connection_;
};

// What a waiting event cursor blocks on. Shared (shared_ptr) between the store and its
// cursors, so a cursor never reaches back into a destroyed StoreImpl. It holds the
// store's wake-up signal (ruling S13), or none: signal disabled, unsupported, or failed
// to open. Without one, waits sleep and cursors poll.
class CommitWaiter {
public:
    explicit CommitWaiter(std::unique_ptr<ChangeSignal> signal = nullptr) noexcept : signal_(std::move(signal)) {}

    // Posts the wake-up after a commit that appended an event; a no-op without a signal.
    void notify() noexcept;
    // Blocks for at most timeoutMs, or until a commit in any process posts the signal.
    // Without a signal it sleeps the whole time. Never throws.
    void wait(int32_t timeoutMs) const noexcept;
    // Removes the signal's name (the writer, on close; see ChangeSignal::unlink).
    void unlinkSignal() noexcept;

private:
    std::unique_ptr<ChangeSignal> signal_;
};

class StoreImpl;

// A handle holding writes that close() must commit before the store goes (a writer's
// pending batch, SDS 03 §3.2).
class GateClient {
public:
    virtual ~GateClient() = default;
    // Commits what is pending. Called by StoreImpl::close() while the store is still
    // open, holding no store lock; it reaches the store through the gate as usual.
    virtual void flushBeforeClose() = 0;
    // When close() flushes this client: every client of phase 0 before any of phase 1.
    // Object writers are phase 0; edge and annotation writers, whose pending rows may
    // reference objects another writer still holds, are phase 1.
    virtual int flushPhase() const noexcept { return 0; }
};

// The route by which a handle that may outlive its Store (an ObjectWriterPtr) reaches
// the StoreImpl. Shared (shared_ptr) between the store and such handles. close() first
// flushes the live clients, then detaches the gate, waiting for calls already inside
// with() to return; from then on with() throws IoError "<operation>: store is closed
// (<path>)" and never touches the StoreImpl again.
class StoreGate {
public:
    StoreGate(StoreImpl* store, std::string path) : store_(store), path_(std::move(path)) {}
    StoreGate(const StoreGate&) = delete;
    StoreGate& operator=(const StoreGate&) = delete;

    // Runs fn(StoreImpl&) while the store cannot be detached, and returns its result.
    // fn must not call with() again on this gate.
    template <class Fn>
    auto with(const char* operation, Fn&& fn) -> decltype(fn(std::declval<StoreImpl&>()));

    // Remembers a client, weakly, for flushClients. Throws std::bad_alloc.
    void track(const std::shared_ptr<GateClient>& client) {
        std::lock_guard<std::mutex> guard(clientsMutex_);
        clients_.erase(std::remove_if(clients_.begin(), clients_.end(),
                                      [](const std::weak_ptr<GateClient>& c) { return c.expired(); }),
                       clients_.end());
        clients_.push_back(client);
    }

    // Calls flushBeforeClose on every live client, phase 0 before phase 1 (see
    // GateClient::flushPhase) and in registration order within a phase, and returns the
    // first exception thrown (null when none), after trying them all.
    std::exception_ptr flushClients() noexcept {
        std::vector<std::shared_ptr<GateClient>> live;
        std::exception_ptr first;
        try {
            std::lock_guard<std::mutex> guard(clientsMutex_);
            for (const std::weak_ptr<GateClient>& c : clients_) {
                if (std::shared_ptr<GateClient> client = c.lock()) live.push_back(std::move(client));
            }
        } catch (...) {
            first = std::current_exception();
        }
        for (int phase = 0; phase <= 1; ++phase) {
            for (const std::shared_ptr<GateClient>& client : live) {
                if (client->flushPhase() != phase) continue;
                try {
                    client->flushBeforeClose();
                } catch (...) {
                    if (!first) first = std::current_exception();
                }
            }
        }
        return first;
    }

    void detach() noexcept {
        std::unique_lock<std::shared_mutex> guard(mutex_);
        store_ = nullptr;
    }

    const std::string& path() const noexcept { return path_; }

private:
    std::shared_mutex mutex_;
    StoreImpl* store_;
    const std::string path_;
    std::mutex clientsMutex_;
    std::vector<std::weak_ptr<GateClient>> clients_;
};

class StoreImpl {
public:
    // Opens or creates the store per S2-S4. Throws InvalidArgumentError for a null or
    // empty path or an unknown mode; IoError when the path exists (CreateNew) or is
    // missing (otherwise), when the writer lock is held, or on a SQLite failure;
    // StoreFormatError when the file is not a store of format version 1, 2 or 3. A writable
    // open of an older store upgrades it to version 3, one durable transaction per version
    // (SDS 03 §3.12), and throws IoError when one fails, leaving the store at the version
    // that transaction started from.
    StoreImpl(const char* path, OpenMode mode, const Configuration& configuration);
    StoreImpl(const StoreImpl&) = delete;
    StoreImpl& operator=(const StoreImpl&) = delete;
    ~StoreImpl();  // closes; never throws

    const std::string& path() const noexcept { return path_; }
    OpenMode mode() const noexcept { return mode_; }
    bool isReadOnly() const noexcept { return mode_ == OpenMode::ReadOnly; }
    int32_t formatVersion() const noexcept { return formatVersion_; }
    const Configuration& configuration() const noexcept { return configuration_; }
    bool isOpen() const noexcept { return open_.load(std::memory_order_acquire); }

    // Throws IoError "<operation>: store is closed (<path>)" after close().
    void checkOpen(const char* operation) const;
    // checkOpen, then throws IoError "<operation>: the store is read-only (<path>)" on a
    // ReadOnly store.
    void checkWritable(const char* operation) const;
    // checkWritable, then throws IoError "<operation>: store is closed (<path>)" once
    // close() has begun: a new object accepted then might be queued after its writer's
    // flush and lost. For calls that start new work: ObjectWriter::emit and the like, and
    // RasterWriter::writeTile and RasterWriter::flush, so closing never starts a pyramid.
    // Commits (close's own flush among them) use checkWritable.
    void checkAcceptingObjects(const char* operation) const;

    // Runs fn(sqlite3* writeConnection) inside BEGIN IMMEDIATE ... COMMIT, holding the
    // write mutex, and returns its result. Rolls back and rethrows when fn throws; a
    // standard exception other than std::bad_alloc becomes InternalError. Throws
    // IoError when closed, read-only, or on a SQLite failure. On the thread that holds a
    // batch (beginBatch) it instead joins the batch: a SAVEPOINT, released when fn
    // returns, rolled back to and released when fn throws, so a failed write undoes
    // only itself and nothing commits until the batch does.
    template <class Fn>
    auto withWriteTransaction(const char* operation, Fn&& fn) -> decltype(fn(std::declval<sqlite3*>()));

    // As withWriteTransaction, with the commit durable before this returns: the write
    // connection runs synchronous=FULL for this transaction alone (the others keep
    // NORMAL, whose commit a power loss may roll back). For a transaction after whose
    // commit files are deleted, so a row never outlives a commit that is lost while the
    // files it superseded are already gone (SDS 03 §3.8). Costs one more sync of the WAL
    // per call. Also throws IoError when the connection refuses synchronous=FULL; a
    // failure to restore NORMAL afterwards is logged at Warning and leaves FULL.
    template <class Fn>
    auto withDurableWriteTransaction(const char* operation, Fn&& fn) -> decltype(fn(std::declval<sqlite3*>()));

    // The batch: one transaction that spans several writes of one thread (SDS 03 §3.10a).
    // beginBatch takes the write mutex and runs BEGIN IMMEDIATE, and keeps the mutex until
    // commitBatch or abortBatch, which must run on the thread that began it. Other
    // threads' writes wait on the mutex. beginBatch throws IoError when closed or
    // read-only, and InvalidArgumentError when this thread already holds a batch.
    // commitBatch throws IoError when COMMIT fails, rolling back; either way the batch
    // has ended. abortBatch rolls back and never throws. A batch must not be open on the
    // thread that calls close().
    void beginBatch(const char* operation);
    void commitBatch();
    void abortBatch() noexcept;
    // True while the calling thread holds a batch.
    bool batchOpenOnThisThread() const noexcept {
        return batchOwner_.load(std::memory_order_acquire) == std::this_thread::get_id();
    }

    // Runs fn(sqlite3* readConnection) on a pooled read connection and returns its
    // result. No transaction is opened: a single statement is its own snapshot; fn
    // opens one itself when it needs several statements to agree. A transaction still
    // open when the connection returns to the pool is rolled back. Throws IoError when
    // closed or on a SQLite failure.
    template <class Fn>
    auto withReadConnection(const char* operation, Fn&& fn) const -> decltype(fn(std::declval<sqlite3*>()));

    // Checks a read connection out for as long as the lease lives (a cursor). A
    // transaction still open when the lease ends is rolled back. Throws IoError when
    // closed or on a SQLite failure.
    ReadLease acquireRead(const char* operation) const;

    // meta accessors, on any connection, inside or outside a transaction. A missing key
    // reads as nullopt. Throw IoError.
    static std::optional<std::string> metaText(sqlite3* db, const char* key);
    static std::optional<int64_t> metaInt64(sqlite3* db, const char* key);
    // A REAL value; nullopt when the key is missing or holds another type.
    static std::optional<double> metaDouble(sqlite3* db, const char* key);
    static void setMetaText(sqlite3* db, const char* key, const std::string& value);
    static void setMetaInt64(sqlite3* db, const char* key, int64_t value);
    static void setMetaDouble(sqlite3* db, const char* key, double value);
    // Removes the row; a missing key is not an error.
    static void deleteMeta(sqlite3* db, const char* key);

    // Called after any write transaction that appended an event has committed, so that
    // subscribers waiting on the CommitWaiter wake at once. Correctness never depends
    // on it. On the thread that holds a batch it only records the call: the batch posts
    // once when it commits, and never when it rolls back.
    void notifyCommitted() noexcept;

    // The waiter event cursors share; outlives this object while a cursor holds it.
    std::shared_ptr<CommitWaiter> commitWaiter() const noexcept { return waiter_; }

    // Flushes every live writer (GateClient), then releases every connection and the
    // writer lock. Idempotent. The store is closed even when a flush fails; the first
    // flush failure is then rethrown (InvalidArgumentError for an anchor collision,
    // IoError for SQLite). Throws IoError when
    // the write connection fails to close.
    void close();

    // The gate handles that may outlive this store reach it through; detached by
    // close().
    std::shared_ptr<StoreGate> gate() const noexcept { return gate_; }

private:
    void openExisting();
    void createNew();
    // Gives waiter_ the wake-up signal named for storeUuid_ when the configuration enables
    // it and the platform supports it. Never throws: a failure logs a Warning, and
    // cursors poll.
    void openChangeSignal() noexcept;
    void openWriteConnection(int flags);
    void configureWriteConnection();
    // Returns the stored format version, 1, 2 or 3; throws StoreFormatError for any other.
    int32_t readFormatVersion(sqlite3* db) const;
    // Upgrades the version 1 store just opened for writing to version 2, durably, and sets
    // formatVersion_ to 2. The version was read before the writer lock was taken, so it
    // is read again inside the transaction; a store another writer has upgraded since is
    // left unchanged. Throws IoError, the transaction rolled back, when that fails.
    void migrateFromVersion1();
    // The same for a version 2 store and version 3.
    void migrateFromVersion2();
    // Runs one migration step, `migrate`, in one durable transaction and sets formatVersion_
    // to `to`. Throws IoError naming both versions, the transaction rolled back, when it fails.
    void runMigration(int32_t from, int32_t to, bool (*migrate)(sqlite3*));
    // Raises the write connection to synchronous=FULL for one durable transaction, and
    // restores NORMAL when it ends; does nothing for any other. Caller holds writeMutex_
    // and is outside a transaction. The constructor throws IoError when the pragma
    // fails; the destructor never throws, and logs a failed restore at Warning.
    class SynchronousScope {
    public:
        SynchronousScope(StoreImpl& store, const char* operation, bool durable);
        SynchronousScope(const SynchronousScope&) = delete;
        SynchronousScope& operator=(const SynchronousScope&) = delete;
        ~SynchronousScope();

    private:
        StoreImpl& store_;
        const bool durable_;
    };

    template <class Fn>
    auto runWriteTransaction(const char* operation, bool durable, Fn&& fn) -> decltype(fn(std::declval<sqlite3*>()));
    void beginWrite(const char* operation);
    void commitWrite(const char* operation);
    void rollbackWrite() noexcept;
    void finishBatch(bool committed) noexcept;
    void beginJoin(const char* operation);
    void releaseJoin(const char* operation);
    void rollbackJoin() noexcept;
    [[noreturn]] void throwTranslated(const char* operation, const std::exception& e) const;
    // Throws InvalidArgumentError "<operation>: <what>".
    [[noreturn]] static void throwInvalidArgument(const char* operation, const char* what);

    std::string path_;
    OpenMode mode_;
    Configuration configuration_;
    int32_t formatVersion_ = 0;
    std::string storeUuid_;  // meta.store_uuid; names the wake-up signal
    std::atomic<bool> open_{false};
    std::atomic<bool> closing_{false};  // set once close() begins; never cleared
    WriterLock writerLock_;
    mutable std::mutex writeMutex_;
    // The open batch: its thread (the default id when none), the lock it holds on
    // writeMutex_, and whether a write in it asked for notifyCommitted. The lock and the
    // flag belong to the owning thread; other threads only compare the id.
    std::atomic<std::thread::id> batchOwner_{std::thread::id()};
    std::unique_lock<std::mutex> batchLock_;
    bool batchNotifyPending_ = false;
    Connection writeConnection_;
    std::shared_ptr<ConnectionPool> pool_;
    std::shared_ptr<CommitWaiter> waiter_ = std::make_shared<CommitWaiter>();
    std::shared_ptr<StoreGate> gate_;
};

template <class Fn>
auto StoreGate::with(const char* operation, Fn&& fn) -> decltype(fn(std::declval<StoreImpl&>())) {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    if (store_ == nullptr) {
        const std::string message = withPath(std::string(operation) + ": store is closed", path_);
        throw IoError(message.c_str());
    }
    return fn(*store_);
}

#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)
// Test seam, the one function `Store` befriends: tracks `client` on the open store's gate,
// so a detail test can act inside Store::close(). Exported, as a Store lives in the
// library; nothing in the library calls it.
SLIDEIO_PROCESSOR_DATA_EXPORTS void trackForCloseTesting(Store& store, const std::shared_ptr<GateClient>& client);
#endif

// Takes the writer lock for creating a store at `path` (UTF-8), which the caller found
// free; another creator may have taken it since. Throws IoError "Store::open: the store
// already exists; CreateNew needs a new path (<path>)" when the store exists by then, whether
// its creator still holds the lock or not, and leaves that store and its lock file
// untouched; IoError "Store::open: cannot inspect the store file (<path>)" when, with the lock taken,
// the path cannot be inspected; otherwise throws as WriterLock::acquire.
WriterLock lockForCreateNew(const std::string& path);

// Returns Provenance::toJson as a string, the form meta.provenance holds. Throws
// InternalError and std::bad_alloc, as toJson does.
std::string provenanceToJson(const Provenance& provenance);

// Parses meta.provenance (Provenance::toJson) of the store at `storePath` and restores the
// stored record. Throws InternalError naming the store by its role and its path, the
// parse-error offset and the record size, but never the record's text (the slide id may
// carry a patient identifier), when it is not a provenance record.
Provenance parseProvenanceJson(const std::string& json, const std::string& storePath);

template <class Fn>
auto StoreImpl::withWriteTransaction(const char* operation, Fn&& fn) -> decltype(fn(std::declval<sqlite3*>())) {
    return runWriteTransaction(operation, false, std::forward<Fn>(fn));
}

template <class Fn>
auto StoreImpl::runWriteTransaction(const char* operation, bool durable, Fn&& fn)
    -> decltype(fn(std::declval<sqlite3*>())) {
    checkWritable(operation);
    if (batchOpenOnThisThread()) {
        // Joins this thread's batch, which holds the write mutex already. The synchronous
        // level cannot change inside a transaction, so a durable write cannot join.
        if (durable) throwInvalidArgument(operation, "a durable write cannot join a batch");
        beginJoin(operation);
        try {
            if constexpr (std::is_void_v<decltype(fn(std::declval<sqlite3*>()))>) {
                fn(writeConnection_.get());
                releaseJoin(operation);
                return;
            } else {
                auto result = fn(writeConnection_.get());
                releaseJoin(operation);
                return result;
            }
        } catch (const ProcessorError&) {
            rollbackJoin();
            throw;
        } catch (const std::bad_alloc&) {
            rollbackJoin();
            throw;
        } catch (const std::exception& e) {
            rollbackJoin();
            throwTranslated(operation, e);
        }
    }
    std::lock_guard<std::mutex> guard(writeMutex_);
    checkOpen(operation);  // close() may have run while this call waited
    // Declared after the guard, so NORMAL is back before the write mutex is released, and
    // after the COMMIT or ROLLBACK below: the level cannot change inside a transaction.
    const SynchronousScope synchronous(*this, operation, durable);
    beginWrite(operation);
    try {
        if constexpr (std::is_void_v<decltype(fn(std::declval<sqlite3*>()))>) {
            fn(writeConnection_.get());
            commitWrite(operation);
        } else {
            auto result = fn(writeConnection_.get());
            commitWrite(operation);
            return result;
        }
    } catch (const ProcessorError&) {
        rollbackWrite();
        throw;
    } catch (const std::bad_alloc&) {
        rollbackWrite();
        throw;
    } catch (const std::exception& e) {
        rollbackWrite();
        throwTranslated(operation, e);
    }
}

template <class Fn>
auto StoreImpl::withDurableWriteTransaction(const char* operation, Fn&& fn)
    -> decltype(fn(std::declval<sqlite3*>())) {
    return runWriteTransaction(operation, true, std::forward<Fn>(fn));
}

template <class Fn>
auto StoreImpl::withReadConnection(const char* operation, Fn&& fn) const -> decltype(fn(std::declval<sqlite3*>())) {
    ReadLease lease = acquireRead(operation);
    try {
        return fn(lease.get());
    } catch (const ProcessorError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        throwTranslated(operation, e);
    }
}

} // namespace slideio::processor::detail
