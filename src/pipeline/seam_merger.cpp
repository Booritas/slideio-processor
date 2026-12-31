// Requirements: UR-SEG-3, UR-QA-2, UR-QA-3, UR-SEG-11
#include <slideio/processor/pipeline/seam_merger.hpp>

#include <pipeline/detail/combine_partials.hpp>
#include <pipeline/detail/fragment_merge.hpp>
#include <pipeline/detail/packed_anchor.hpp>
#include <pipeline/detail/seam_merger_access.hpp>

#include "core/detail/diagnostics.hpp"
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/standard_measurements.hpp>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <map>
#include <new>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

std::string layerText(LayerId layer) { return "layer " + std::to_string(layer.value()); }

// The tags, comma-separated; "none" when there are none.
std::string tagText(const detail::ProvenanceTags& tags) {
    std::string text;
    for (int32_t i = 0; i < tags.count(); ++i) {
        text += (i == 0 ? "" : ",") + std::to_string(tags.data()[i]);
    }
    return text.empty() ? "none" : text;
}

void checkTile(const TileGrid& grid, int64_t tileIndex, const char* where) {
    if (tileIndex < 0 || tileIndex >= grid.tileCount()) {
        throw InvalidArgumentError((std::string("SeamMerger::") + where + ": tile index " +
                                    std::to_string(tileIndex) + " is outside the grid of " +
                                    std::to_string(grid.tileCount()) + " tiles")
                                       .c_str());
    }
}

} // namespace

SeamMerger::Impl::Impl(const TileGrid& grid_, MemoryBudgetPtr budget_, std::string scratchDirectory_)
    : grid(grid_), budget(std::move(budget_)), scratchDirectory(std::move(scratchDirectory_)),
      tiles_(static_cast<size_t>(grid_.tileCount()), TileState::Pending) {}

SeamMerger::Impl::~Impl() {
    int64_t held = 0;
    for (const detail::FragmentSlot& slot : fragments_) {
        held += slot.reservedBytes;
    }
    if (held > 0) {
        try {
            budget->release(held);
        } catch (...) {
            // A failing budget lock cannot be reported from a destructor.
        }
    }
}

int64_t SeamMerger::Impl::neighbourAcross(int64_t tileIndex, const detail::SeamContact& contact) const {
    const int64_t column = tileIndex % grid.columns();
    const int64_t row = tileIndex / grid.columns();
    const Rect64 rect = grid.tileRect(tileIndex);
    if (contact.vertical) {
        return grid.tileIndex(contact.line == rect.x ? column - 1 : column + 1, row);
    }
    return grid.tileIndex(column, contact.line == rect.y ? row - 1 : row + 1);
}

std::vector<int64_t> SeamMerger::Impl::neighboursAt(int64_t tileIndex, Point64 point) const {
    const int64_t column = tileIndex % grid.columns();
    const int64_t row = tileIndex / grid.columns();
    std::vector<int64_t> tiles;
    for (int64_t r = std::max<int64_t>(row - 1, 0); r <= std::min(row + 1, grid.rows() - 1); ++r) {
        for (int64_t c = std::max<int64_t>(column - 1, 0); c <= std::min(column + 1, grid.columns() - 1); ++c) {
            const int64_t other = grid.tileIndex(c, r);
            const Rect64 rect = grid.tileRect(other);
            if (other != tileIndex && point.x >= rect.x && point.x <= rect.right() && point.y >= rect.y &&
                point.y <= rect.bottom()) {
                tiles.push_back(other);
            }
        }
    }
    return tiles;
}

bool SeamMerger::Impl::isEightConnected(LayerId layer) const {
    std::lock_guard<std::mutex> lock(mutex);
    return eightConnected.count(layer) != 0;
}

double SeamMerger::Impl::integratedScale(LayerId layer) const {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = integratedScales.find(layer);
    return found == integratedScales.end() ? 0.0 : found->second;
}

int64_t SeamMerger::Impl::edgeKey(int64_t a, int64_t b) const {
    return std::min(a, b) * grid.tileCount() + std::max(a, b);
}

int64_t SeamMerger::Impl::find(int64_t fragment) {
    int64_t root = fragment;
    while (parent_[static_cast<size_t>(root)] != root) {
        root = parent_[static_cast<size_t>(root)];
    }
    while (parent_[static_cast<size_t>(fragment)] != root) {
        const int64_t next = parent_[static_cast<size_t>(fragment)];
        parent_[static_cast<size_t>(fragment)] = root;
        fragment = next;
    }
    return root;
}

void SeamMerger::Impl::unite(int64_t a, int64_t b) {
    int64_t rootA = find(a);
    int64_t rootB = find(b);
    if (rootA == rootB) {
        return;
    }
    detail::SeamComponent* big = &components_.at(rootA);
    detail::SeamComponent* small = &components_.at(rootB);
    if (big->members.size() < small->members.size()) {
        std::swap(big, small);
        std::swap(rootA, rootB);
    }
    big->members.insert(big->members.end(), small->members.begin(), small->members.end());
    big->openTiles.insert(small->openTiles.begin(), small->openTiles.end());
    big->hasPassFragment = big->hasPassFragment || small->hasPassFragment;
    if (big->residentCount > 0) {
        residentByOpening_.erase(big->first);
    }
    if (small->residentCount > 0) {
        residentByOpening_.erase(small->first);
    }
    big->first = std::min(big->first, small->first);
    big->residentCount += small->residentCount;
    if (big->residentCount > 0) {
        residentByOpening_.insert(big->first);
    }
    parent_[static_cast<size_t>(rootB)] = rootA;
    const int64_t size = static_cast<int64_t>(big->members.size());
    components_.erase(rootB);
    if (size > largestComponentFragmentCount.load()) {
        largestComponentFragmentCount.store(size);
    }
}

void SeamMerger::Impl::join(int64_t id, int64_t other, int64_t joinKey) {
    const detail::ProvenanceTags& ours = components_.at(find(id)).provenance;
    const detail::ProvenanceTags& theirs = components_.at(find(other)).provenance;
    if (ours != theirs) {
        // The operation tagged fragments of one object with different objects.
        throw InternalError(("SeamMerger::addFragment: fragments joining under join key " + std::to_string(joinKey) +
                             " carry different provenance (" + tagText(theirs) + " and " + tagText(ours) + ")")
                                .c_str());
    }
    unite(id, other);
}

void SeamMerger::Impl::add(std::unique_ptr<detail::SeamFragment> fragment, LayerId layer, int64_t joinKey,
                           const std::vector<detail::SeamContact>& contacts,
                           const std::vector<detail::SeamPointNeighbour>& points,
                           const std::vector<int64_t>& neighbours, int64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex);
    const int64_t id = static_cast<int64_t>(fragments_.size());
    const int64_t tile = fragment->tile;

    // A completed tile is re-examined no more, so only the tiles still to
    // complete hold the fragment open and list it. A deferred tile is among
    // them: it may yet be evaluated for the fragment.
    detail::SeamComponent component;
    component.layer = layer;
    component.joinKey = joinKey;
    component.provenance = fragment->provenance;
    component.admitAtTag = fragment->admitAtTag;
    component.members.push_back(id);
    component.first = id;
    component.residentCount = 1;
    // A fragment of a tile evaluated in the pass (still pending) is a pass fragment; one from a
    // demanded tile comes from its evaluation on demand.
    component.hasPassFragment = tiles_[static_cast<size_t>(tile)] == TileState::Pending;
    if (tiles_[static_cast<size_t>(tile)] != TileState::Completed) {
        component.openTiles.insert(tile);
        touching_[tile].push_back(id);
    }
    for (int64_t neighbour : neighbours) {
        if (tiles_[static_cast<size_t>(neighbour)] != TileState::Completed) {
            component.openTiles.insert(neighbour);
            touching_[neighbour].push_back(id);
        }
    }
    components_.emplace(id, std::move(component));
    residentByOpening_.insert(id);
    detail::FragmentSlot slot;
    slot.tile = tile;
    slot.resident = std::move(fragment);
    fragments_.push_back(std::move(slot));
    parent_.push_back(id);

    // Join with the fragments of the same key across each contact's seam, then
    // wait there for the ones still to come. The key waits with the contact, in
    // memory, so a fragment written to the scratch file keeps it. Only the
    // other tile's contacts that begin before this one ends and less than
    // their side's longest interval before it begins can overlap it.
    std::unordered_map<int64_t, int64_t> contactCounts; // Tile pair -> contacts added there.
    for (const detail::SeamContact& contact : contacts) {
        const int64_t across = neighbourAcross(tile, contact);
        const int64_t pair = edgeKey(tile, across);
        detail::SeamEdgesWaiting& waiting = edges_[pair];
        const int side = tile < across ? 0 : 1;
        const std::multimap<int64_t, detail::SeamEdgeContact>& others = waiting.bySide[1 - side];
        for (auto it = others.lower_bound(contact.begin - waiting.longest[1 - side] + 1);
             it != others.end() && it->first < contact.end; ++it) {
            const detail::SeamEdgeContact& other = it->second;
            if (other.joinKey == joinKey && !fragments_[static_cast<size_t>(other.fragment)].taken &&
                components_.at(find(other.fragment)).layer == layer && detail::contactsJoin(other.contact, contact)) {
                join(id, other.fragment, joinKey);
            }
        }
        waiting.bySide[side].emplace(contact.begin, detail::SeamEdgeContact{id, tile, joinKey, contact});
        waiting.longest[side] = std::max(waiting.longest[side], contact.end - contact.begin);
        ++contactCounts[pair];
    }
    // On an 8-connected layer, likewise at each point shared with another tile,
    // found through the tile pair's index of points.
    std::unordered_map<int64_t, int64_t> pointCounts; // Tile pair -> points added there.
    for (const detail::SeamPointNeighbour& point : points) {
        const int64_t pair = edgeKey(tile, point.tile);
        std::vector<detail::SeamPointContact>& waiting = points_[pair].byPoint[point.at];
        for (const detail::SeamPointContact& other : waiting) {
            if (other.tile != tile && other.joinKey == joinKey &&
                !fragments_[static_cast<size_t>(other.fragment)].taken &&
                components_.at(find(other.fragment)).layer == layer) {
                join(id, other.fragment, joinKey);
            }
        }
        waiting.push_back(detail::SeamPointContact{id, tile, joinKey, point.at});
        ++pointCounts[pair];
    }

    ++fragmentCount;
    ++residentFragmentCount;
    if (largestComponentFragmentCount.load() < 1) {
        largestComponentFragmentCount.store(1);
    }

    // The contacts and points wait in memory even once their fragments are
    // written out, so the budget holds their bytes with the tile pair.
    reserveFor(id, bytes);
    for (const auto& entry : contactCounts) {
        holdWaiting(edges_.at(entry.first).held, entry.second * detail::kSeamEdgeContactBytes);
    }
    for (const auto& entry : pointCounts) {
        holdWaiting(points_.at(entry.first).held, entry.second * detail::kSeamPointContactBytes);
    }
}

void SeamMerger::Impl::holdWaiting(detail::BudgetHold& held, int64_t bytes) {
    for (;;) {
        if (budget->tryReserve(bytes)) {
            held.add(budget, bytes);
            return;
        }
        if (residentByOpening_.empty()) {
            // Everything is written out and the memory still taken belongs to the
            // rest of the run: the contacts or points are kept, as joining needs
            // them.
            unreservedSeamBytes += bytes;
            return;
        }
        spillComponent(find(*residentByOpening_.begin()));
    }
}

void SeamMerger::Impl::reserveFor(int64_t id, int64_t bytes) {
    if (bytes > budget->ceilingBytes()) {
        // The budget can never hold it, so it goes straight to the scratch file.
        spillFragment(id);
        return;
    }
    for (;;) {
        if (!fragments_[static_cast<size_t>(id)].resident) {
            return; // Written out with its object: nothing to reserve.
        }
        if (budget->tryReserve(bytes)) {
            fragments_[static_cast<size_t>(id)].reservedBytes = bytes;
            return;
        }
        // The oldest-opened component with members in memory, other than a
        // component whose only resident member is this fragment, which holds no
        // bytes yet.
        const int64_t own = find(id);
        int64_t oldest = -1;
        for (int64_t first : residentByOpening_) {
            const int64_t root = find(first);
            if (root == own && components_.at(root).residentCount == 1) {
                continue;
            }
            oldest = root;
            break;
        }
        if (oldest < 0) {
            // Nothing else is left to write out, and the memory still taken
            // belongs to the rest of the run, perhaps to this caller's own tile:
            // the fragment is written out itself rather than wait for it.
            spillFragment(id);
            return;
        }
        spillComponent(oldest);
    }
}

void SeamMerger::Impl::spillFragment(int64_t fragment) {
    detail::FragmentSlot& slot = fragments_[static_cast<size_t>(fragment)];
    if (!slot.resident) {
        return;
    }
    if (!spill_) {
        spill_ = std::make_unique<detail::FragmentSpill>(scratchDirectory);
    }
    int64_t written = 0;
    slot.spillOffset = spill_->write(slot.resident->polygon, slot.resident->partials, written);
    slot.resident.reset();
    const int64_t held = slot.reservedBytes;
    slot.reservedBytes = 0;
    --residentFragmentCount;
    ++spilledFragmentCount;
    spilledBytes += written;
    detail::SeamComponent& component = components_.at(find(fragment));
    if (--component.residentCount == 0) {
        residentByOpening_.erase(component.first);
    }
    if (held > 0) {
        budget->release(held);
    }
}

void SeamMerger::Impl::spillComponent(int64_t root) {
    const std::vector<int64_t> members = components_.at(root).members;
    for (int64_t member : members) {
        spillFragment(member);
    }
}

detail::ClosedComponent SeamMerger::Impl::takeComponent(int64_t root) {
    auto it = components_.find(root);
    detail::ClosedComponent closed;
    closed.layer = it->second.layer;
    closed.joinKey = it->second.joinKey;
    closed.provenance = it->second.provenance;
    closed.admitAtTag = it->second.admitAtTag;
    int64_t resident = 0;
    for (int64_t member : it->second.members) {
        detail::FragmentSlot& slot = fragments_[static_cast<size_t>(member)];
        slot.taken = true;
        if (slot.resident) {
            closed.fragments.push_back(std::move(slot.resident));
            closed.reserved.add(budget, slot.reservedBytes);
            slot.reservedBytes = 0;
            ++resident;
        } else {
            closed.spilled.push_back(detail::SpilledFragment{slot.tile, slot.spillOffset});
        }
    }
    residentFragmentCount -= resident;
    if (it->second.residentCount > 0) {
        residentByOpening_.erase(it->second.first);
    }
    components_.erase(it);
    return closed;
}

std::vector<detail::ClosedComponent> SeamMerger::Impl::complete(int64_t tileIndex) {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<detail::ClosedComponent> closed;
    completeLocked(tileIndex, closed);
    return closed;
}

void SeamMerger::Impl::defer(int64_t tileIndex) {
    std::lock_guard<std::mutex> lock(mutex);
    if (tiles_[static_cast<size_t>(tileIndex)] == TileState::Pending) {
        tiles_[static_cast<size_t>(tileIndex)] = TileState::Deferred;
        deferred_.insert(tileIndex);
    }
}

std::vector<int64_t> SeamMerger::Impl::takeAwaitedDeferred() {
    std::lock_guard<std::mutex> lock(mutex);
    // A fragment listed with a tile that has not completed belongs to a
    // component still open on that tile, unless its object closed already.
    // Only a component holding a fragment of a tile the pass evaluated demands
    // the tile: one made of on-demand fragments alone lies wholly in skipped
    // tiles, and the restriction drops it (SeamMergerAccess::takeAwaitedDeferred).
    std::vector<int64_t> awaited;
    for (int64_t tile : deferred_) {
        const auto touching = touching_.find(tile);
        if (touching == touching_.end()) {
            continue;
        }
        const bool expected = std::any_of(touching->second.begin(), touching->second.end(), [this](int64_t fragment) {
            return !fragments_[static_cast<size_t>(fragment)].taken && components_.at(find(fragment)).hasPassFragment;
        });
        if (expected) {
            awaited.push_back(tile);
        }
    }
    for (int64_t tile : awaited) {
        tiles_[static_cast<size_t>(tile)] = TileState::Demanded;
        deferred_.erase(tile);
    }
    return awaited;
}

std::vector<detail::ClosedComponent> SeamMerger::Impl::completeDeferred() {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<detail::ClosedComponent> closed;
    // Each completion takes its tile out of deferred_, in ascending order.
    while (!deferred_.empty()) {
        completeLocked(*deferred_.begin(), closed);
    }
    return closed;
}

void SeamMerger::Impl::completeLocked(int64_t tileIndex, std::vector<detail::ClosedComponent>& closed) {
    if (tiles_[static_cast<size_t>(tileIndex)] == TileState::Completed) {
        return;
    }
    if (tiles_[static_cast<size_t>(tileIndex)] == TileState::Deferred) {
        // Completed without being demanded, by notifyTileComplete or
        // completeDeferred.
        deferred_.erase(tileIndex);
    }
    tiles_[static_cast<size_t>(tileIndex)] = TileState::Completed;

    // No fragment arrives any more on an edge or at a corner whose tiles have
    // both completed.
    const int64_t column = tileIndex % grid.columns();
    const int64_t row = tileIndex / grid.columns();
    for (int64_t r = std::max<int64_t>(row - 1, 0); r <= std::min(row + 1, grid.rows() - 1); ++r) {
        for (int64_t c = std::max<int64_t>(column - 1, 0); c <= std::min(column + 1, grid.columns() - 1); ++c) {
            const int64_t neighbour = grid.tileIndex(c, r);
            if (neighbour != tileIndex && tiles_[static_cast<size_t>(neighbour)] == TileState::Completed) {
                edges_.erase(edgeKey(tileIndex, neighbour));
                points_.erase(edgeKey(tileIndex, neighbour));
            }
        }
    }

    const auto touching = touching_.find(tileIndex);
    if (touching == touching_.end()) {
        return;
    }
    const std::vector<int64_t> fragments = std::move(touching->second);
    touching_.erase(touching);
    std::vector<int64_t> roots;
    for (int64_t fragment : fragments) {
        if (!fragments_[static_cast<size_t>(fragment)].taken) {
            roots.push_back(find(fragment));
        }
    }
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    for (int64_t root : roots) {
        detail::SeamComponent& component = components_.at(root);
        component.openTiles.erase(tileIndex);
        if (component.openTiles.empty()) {
            closed.push_back(takeComponent(root));
        }
    }
}

std::vector<detail::ClosedComponent> SeamMerger::Impl::takeRemaining() {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& entry : components_) {
        if (!entry.second.openTiles.empty()) {
            throw InternalError(("SeamMerger::resolve: an object in " + layerText(entry.second.layer) +
                                 " is still open: " + std::to_string(entry.second.openTiles.size()) +
                                 " of its tiles never completed (" + std::to_string(entry.second.members.size()) +
                                 " fragments)")
                                    .c_str());
        }
    }
    std::vector<int64_t> roots;
    for (const auto& entry : components_) {
        roots.push_back(entry.first);
    }
    std::vector<detail::ClosedComponent> closed;
    for (int64_t root : roots) {
        closed.push_back(takeComponent(root));
    }
    touching_.clear();
    edges_.clear();
    points_.clear();
    return closed;
}

std::function<bool(Point64)> SeamMerger::Impl::currentFilter() const {
    std::lock_guard<std::mutex> lock(mutex);
    return filter;
}

void SeamMerger::Impl::emit(detail::ClosedComponent& component, ObjectSink& sink) {
    // Fragments written out come back from the scratch file here, outside the
    // merger's lock; the file has its own. The file exists: the component was
    // taken under the lock after the write that created it.
    for (const detail::SpilledFragment& spilled : component.spilled) {
        auto fragment = std::make_unique<detail::SeamFragment>();
        fragment->tile = spilled.tile;
        fragment->provenance = component.provenance;
        fragment->admitAtTag = component.admitAtTag;
        spill_->read(spilled.offset, fragment->polygon, fragment->partials);
        fragment->anchor = fragment->polygon.anchor();
        component.fragments.push_back(std::move(fragment));
    }
    component.spilled.clear();

    // Canonical fragment order: ascending anchor (y, then x), ties by tile. The
    // float sums below are combined in this order, never in arrival order.
    std::vector<const detail::SeamFragment*> ordered;
    for (const auto& fragment : component.fragments) {
        ordered.push_back(fragment.get());
    }
    std::sort(ordered.begin(), ordered.end(), [](const detail::SeamFragment* a, const detail::SeamFragment* b) {
        return std::make_tuple(a->anchor.y, a->anchor.x, a->tile) < std::make_tuple(b->anchor.y, b->anchor.x, b->tile);
    });

    std::vector<const Polygon*> polygons;
    for (const detail::SeamFragment* fragment : ordered) {
        polygons.push_back(&fragment->polygon);
    }
    Polygon merged;
    try {
        merged = detail::mergeFragments(polygons, isEightConnected(component.layer));
    } catch (const InternalError& e) {
        throw InternalError((layerText(component.layer) + ": " + e.what()).c_str());
    }

    std::map<int32_t, IntensityPartial> combined;
    for (const detail::SeamFragment* fragment : ordered) {
        for (const IntensityPartial& partial : fragment->partials) {
            const auto found = combined.find(partial.channel);
            if (found == combined.end()) {
                combined.emplace(partial.channel, partial);
            } else {
                found->second = detail::combinePartials(found->second, partial);
            }
        }
    }
    std::vector<IntensityPartial> partials;
    for (const auto& entry : combined) {
        partials.push_back(entry.second);
    }

    ObjectRecord record;
    record.setGeometry(merged);
    record.setLayer(component.layer);
    applyStandardMeasurements(merged, partials.data(), static_cast<int32_t>(partials.size()),
                              record.measurements(), integratedScale(component.layer));
    component.fragments.clear();
    component.reserved.reset();
    ++mergedObjectCount;

    // Tested at the tag's anchor for a producer admitting at the tag, else at the object's own.
    const std::function<bool(Point64)> admits = currentFilter();
    // addFragment() refuses several tags on a fragment admitted at its tag.
    const Point64 judged = component.admitAtTag && !component.provenance.empty()
                               ? detail::unpackAnchor(component.provenance.first())
                               : merged.anchor();
    if (admits && !admits(judged)) {
        return;
    }
    // Handed over uncopied either way: the finishing step finishes it in place.
    if (component.provenance.empty() && component.joinKey == 0) {
        sink.emitOwned(std::move(record));
        return;
    }
    sink.emitTaggedOwned(std::move(record), component.provenance.data(), component.provenance.count(),
                         component.joinKey);
}

SeamMerger::SeamMerger(const TileGrid& grid, MemoryBudgetPtr budget, const char* scratchDirectory) {
    if (!budget) {
        throw InvalidArgumentError("SeamMerger: the memory budget must not be null");
    }
    if (scratchDirectory == nullptr) {
        throw InvalidArgumentError("SeamMerger: the scratch directory must not be null");
    }
    // A path that cannot be formed (not UTF-8, say) is no directory either.
    bool isDirectory = false;
    std::string cause;
    try {
        std::error_code error;
        isDirectory = std::filesystem::is_directory(std::filesystem::u8path(scratchDirectory), error);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        cause = detail::diagnosticText(e);
    }
    if (!isDirectory) {
        ErrorContext context;
        context.cause = cause.c_str();
        const std::string message =
            detail::withPath("SeamMerger: the scratch directory is not a directory", scratchDirectory);
        throw InvalidArgumentError(message.c_str(), context);
    }
    impl_ = std::make_unique<Impl>(grid, std::move(budget), std::string(scratchDirectory));
}

SeamMerger::~SeamMerger() = default;

void SeamMerger::addFragment(int64_t tileIndex, const Polygon& fragment, LayerId layer,
                             const IntensityPartial* partials, int32_t partialCount, int64_t joinKey,
                             int64_t provenance, bool admitAtTag) {
    addFragment(tileIndex, fragment, layer, partials, partialCount, joinKey, &provenance, provenance == -1 ? 0 : 1,
                admitAtTag);
}

void SeamMerger::addFragment(int64_t tileIndex, const Polygon& fragment, LayerId layer,
                             const IntensityPartial* partials, int32_t partialCount, int64_t joinKey,
                             const int64_t* tags, int32_t tagCount, bool admitAtTag) {
    checkTile(impl_->grid, tileIndex, "addFragment");
    if (fragment.isEmpty()) {
        throw InvalidArgumentError("SeamMerger::addFragment: the fragment is empty");
    }
    if (!layer.isValid()) {
        throw InvalidArgumentError("SeamMerger::addFragment: the layer is invalid");
    }
    if (partialCount < 0) {
        throw InvalidArgumentError("SeamMerger::addFragment: the partial count is negative");
    }
    if (partials == nullptr && partialCount > 0) {
        throw InvalidArgumentError("SeamMerger::addFragment: partials are null but the partial count is positive");
    }
    if (tagCount < 0) {
        throw InvalidArgumentError("SeamMerger::addFragment: the tag count is negative");
    }
    if (tags == nullptr && tagCount > 0) {
        throw InvalidArgumentError("SeamMerger::addFragment: tags are null but the tag count is positive");
    }
    detail::ProvenanceTags provenance(tags, tagCount);
    // Fragments bypass the tile filter, so its one-tag rule is applied here.
    if (admitAtTag && provenance.count() > 1) {
        throw InternalError(("SeamMerger::addFragment: a fragment admitted at its tag carries " +
                             std::to_string(provenance.count()) + " tags")
                                .c_str());
    }
    auto held = std::make_unique<detail::SeamFragment>();
    held->tile = tileIndex;
    held->polygon = fragment;
    held->anchor = fragment.anchor();
    held->provenance = std::move(provenance);
    held->admitAtTag = admitAtTag;
    held->partials.assign(partials, partials + partialCount);
    for (size_t i = 0; i < held->partials.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (held->partials[i].channel == held->partials[j].channel) {
                throw InvalidArgumentError(
                    ("SeamMerger::addFragment: two partials name channel " + std::to_string(held->partials[i].channel))
                        .c_str());
            }
        }
    }

    const std::vector<detail::SeamContact> contacts = detail::seamContacts(fragment, impl_->grid, tileIndex);
    std::vector<int64_t> neighbours;
    for (const detail::SeamContact& contact : contacts) {
        neighbours.push_back(impl_->neighbourAcross(tileIndex, contact));
    }
    // On an 8-connected layer the fragment also waits at each of its seam
    // points for every other tile touching the point: across a corner, that is
    // the diagonal tile.
    std::vector<detail::SeamPointNeighbour> pointNeighbours;
    if (impl_->isEightConnected(layer)) {
        for (const Point64& point : detail::seamPoints(fragment, impl_->grid, tileIndex)) {
            for (int64_t tile : impl_->neighboursAt(tileIndex, point)) {
                pointNeighbours.push_back(detail::SeamPointNeighbour{point, tile});
                neighbours.push_back(tile);
            }
        }
    }
    std::sort(neighbours.begin(), neighbours.end());
    neighbours.erase(std::unique(neighbours.begin(), neighbours.end()), neighbours.end());

    // What the fragment costs in memory while it is held: its points, its
    // partials and a fixed allowance for the rest.
    int64_t points = 0;
    for (int32_t ring = 0; ring < fragment.ringCount(); ++ring) {
        points += fragment.ringPointCount(ring);
    }
    const int64_t bytes =
        points * 16 + static_cast<int64_t>(partialCount) * static_cast<int64_t>(sizeof(IntensityPartial)) + 64;

    impl_->add(std::move(held), layer, joinKey, contacts, pointNeighbours, neighbours, bytes);
}

void SeamMerger::notifyTileComplete(int64_t tileIndex, ObjectSink& sink) {
    checkTile(impl_->grid, tileIndex, "notifyTileComplete");
    std::vector<detail::ClosedComponent> closed = impl_->complete(tileIndex);
    for (detail::ClosedComponent& component : closed) {
        impl_->emit(component, sink);
    }
}

void detail::SeamMergerAccess::notifyTileSkipped(SeamMerger& merger, int64_t tileIndex) {
    checkTile(merger.impl_->grid, tileIndex, "notifyTileSkipped");
    merger.impl_->defer(tileIndex);
}

std::vector<int64_t> detail::SeamMergerAccess::takeAwaitedDeferred(SeamMerger& merger) {
    return merger.impl_->takeAwaitedDeferred();
}

void detail::SeamMergerAccess::completeDeferred(SeamMerger& merger, ObjectSink& sink) {
    std::vector<detail::ClosedComponent> closed = merger.impl_->completeDeferred();
    for (detail::ClosedComponent& component : closed) {
        merger.impl_->emit(component, sink);
    }
}

void SeamMerger::resolve(ObjectSink& sink, ProgressObserver* progress, const CancellationToken& token) {
    token.throwIfCancelled();
    std::vector<detail::ClosedComponent> closed = impl_->takeRemaining();
    const int64_t total = static_cast<int64_t>(closed.size());
    for (int64_t done = 0; done < total; ++done) {
        token.throwIfCancelled();
        impl_->emit(closed[static_cast<size_t>(done)], sink);
        if (progress != nullptr) {
            progress->onProgress("seam merge", static_cast<double>(done + 1) / static_cast<double>(total), done + 1,
                                 total);
        }
    }
}

int64_t SeamMerger::fragmentCount() const noexcept { return impl_->fragmentCount.load(); }

int64_t SeamMerger::mergedObjectCount() const noexcept { return impl_->mergedObjectCount.load(); }

int64_t SeamMerger::residentFragmentCount() const noexcept { return impl_->residentFragmentCount.load(); }

int64_t SeamMerger::spilledFragmentCount() const noexcept { return impl_->spilledFragmentCount.load(); }

int64_t SeamMerger::spilledBytes() const noexcept { return impl_->spilledBytes.load(); }

int64_t SeamMerger::largestComponentFragmentCount() const noexcept {
    return impl_->largestComponentFragmentCount.load();
}

} // namespace slideio::processor
