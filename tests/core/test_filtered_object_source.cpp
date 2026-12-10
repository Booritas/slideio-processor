// Requirements: UR-SEG-11, UR-RES-2
#include "fake_object_source.hpp"

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>

#include <gtest/gtest.h>

#include <string>

using namespace slideio::processor;

TEST(FilteredObjectSource, CopiesEveryFilterAndIntersectsTheRectangle) {
    FakeObjectSource inner({rec(3, 0, 0, 4), rec(3, 100, 100, 4)});
    ObjectQuery filter;
    filter.layer(LayerId(3)).measurementAtLeast("area", 10.0)
        .measurementAtMost("compactness", 0.7).labelFilter(LabelFilter::LabelledOnly)
        .attachment(AttachmentFilter::UnattachedOnly).intersecting(Rect64{0, 0, 50, 50});
    auto source = makeFilteredObjectSource(inner, filter);
    ObjectQuery tile;
    tile.layer(LayerId(9)).intersecting(Rect64{40, 40, 100, 100}).visibility(StageVisibility::IncludeInFlight);
    source->query(tile);
    const ObjectQuery& seen = inner.lastQuery();
    EXPECT_EQ(seen.layerValue(), LayerId(3));
    EXPECT_EQ(seen.intersectingValue(), (Rect64{40, 40, 10, 10}));
    EXPECT_EQ(seen.measurementBoundCount(), 2);
    EXPECT_EQ(seen.labelFilterValue(), LabelFilter::LabelledOnly);
    EXPECT_EQ(seen.attachmentValue(), AttachmentFilter::UnattachedOnly);
    EXPECT_EQ(seen.visibilityValue(), StageVisibility::CompletedOnly);
}

TEST(FilteredObjectSource, DisjointRectanglesYieldNothing) {
    FakeObjectSource inner({rec(3, 0, 0, 4), rec(3, 100, 100, 4)});
    ObjectQuery filter;
    filter.layer(LayerId(3)).intersecting(Rect64{0, 0, 10, 10});
    auto source = makeFilteredObjectSource(inner, filter);
    ObjectQuery tile;
    tile.intersecting(Rect64{100, 100, 10, 10});
    EXPECT_EQ(source->count(tile), 0);
    CursorPtr cursor = source->query(tile);
    EXPECT_FALSE(cursor->next());
    EXPECT_FALSE(inner.lastQuery().hasLayer()); // inner was never queried
}

TEST(FilteredObjectSource, TileWithoutRectangleKeepsTheFilterRectangle) {
    FakeObjectSource inner({rec(3, 0, 0, 4), rec(3, 100, 100, 4)});
    ObjectQuery filter;
    filter.layer(LayerId(3)).intersecting(Rect64{0, 0, 50, 50});
    auto source = makeFilteredObjectSource(inner, filter);
    ObjectQuery tile;
    EXPECT_EQ(source->count(tile), 1);
    CursorPtr cursor = source->query(tile);
    EXPECT_TRUE(cursor->next());
    EXPECT_FALSE(cursor->next());
    EXPECT_EQ(inner.lastQuery().intersectingValue(), (Rect64{0, 0, 50, 50}));
}

TEST(FilteredObjectSource, RefusesLimitAndMissingLayer) {
    FakeObjectSource inner({});
    ObjectQuery limited;
    limited.layer(LayerId(3)).limit(5);
    try {
        makeFilteredObjectSource(inner, limited);
        FAIL() << "expected InvalidArgumentError";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("limit"), std::string::npos);
    }
    ObjectQuery layerless;
    try {
        makeFilteredObjectSource(inner, layerless);
        FAIL() << "expected InvalidArgumentError";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find("layer"), std::string::npos);
    }
}

TEST(FilteredObjectSource, GetForwardsToInner) {
    ObjectRecord r = rec(3, 5, 6, 4);
    FakeObjectSource inner({r});
    ObjectQuery filter;
    filter.layer(LayerId(3));
    auto source = makeFilteredObjectSource(inner, filter);
    ObjectRecord out;
    EXPECT_TRUE(source->get(r.id(), out));
    EXPECT_EQ(out.id(), r.id());
    EXPECT_FALSE(source->get(rec(3, 50, 60, 4).id(), out));
}
