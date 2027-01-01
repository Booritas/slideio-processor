// Requirements: UR-STG-14, UR-ALG-9
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/stage_state_writer.hpp>

#include <pipeline/test_support/test_rules.hpp>
#include <storage/store_fixture.hpp>

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <utility>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

ObjectRecord cellOf(LayerId layer) {
    const Point64 points[] = {{0, 0}, {4, 0}, {4, 4}, {0, 4}};
    Polygon polygon;
    polygon.addRing(points, 4, false);
    ObjectRecord record;
    record.setLayer(layer);
    record.setGeometry(polygon);
    record.measurements().set("area", 16.0, MeasurementUnit::SquarePixels);
    return record;
}

class MapLabels : public LabelResolver {
public:
    LabelId find(const char* name) const override {
        const auto it = ids_.find(name);
        return it != ids_.end() ? it->second : LabelId();
    }
    LabelId add(const char* name) override {
        return ids_.emplace(name, LabelId(static_cast<int32_t>(ids_.size()) + 1)).first->second;
    }
    const char* nameOf(LabelId label) const override {
        for (const auto& entry : ids_) {
            if (entry.second == label) {
                return entry.first.c_str();
            }
        }
        return "";
    }

private:
    std::map<std::string, LabelId> ids_;
};

// A context over a real store, as a runner gives one to the rule of `stage`.
class StoreContext : public RuleContext {
public:
    StoreContext(Store& store, StageId stage) : store_(store), edges_(store.edges().writerForStage(stage)) {}
    ObjectSource& objects() const override { return store_.objects(); }
    ObjectView view(const ObjectRecord& record) const override { return ObjectView(record, store_.annotations()); }
    LabelResolver& labels() override { return labels_; }
    StageId stageNamed(const char*) const override { return StageId(); }
    LayerId layerNamed(const char*) const override { return LayerId(); }
    bool stageRule(StageId, const char*&, OperationParameters&) const override { return false; }
    bool pixelSizeMicrometres(double&) const override { return false; }
    const CancellationToken& cancellation() const override { return cancellation_; }
    EdgeSink& edges() override { return *edges_; }
    LayerId parentLayer(LayerId layer) const override {
        try {
            return store_.layers().parent(layer);  // invalid for the pixel layer
        } catch (const InvalidArgumentError&) {  // unknown or primitive
            return LayerId();
        }
    }
    bool parentOf(ObjectId child, ObjectId& out) const override { return store_.edges().parentOf(child, out); }
    RasterSink* raster() override { return nullptr; }
    Rect64 sceneRect() const override { return {0, 0, 0, 0}; }
    int64_t memoryCeilingBytes() const override { return int64_t(2) << 30; }

private:
    Store& store_;
    EdgeWriterPtr edges_;
    MapLabels labels_;
    CancellationToken cancellation_;
};

class PlainDeclaration : public StageDeclarationView {
public:
    const char* stageName() const override { return "classify"; }
    bool readsLayerNamed(const char*) const override { return false; }
    bool dependsOnStage(const char*) const override { return false; }
    LayerId selectionLayer() const override { return LayerId(); }
    bool writesAnyRaster() const override { return false; }
};

class ObjectRuleTest : public StoreFixture {
protected:
    void SetUp() override {
        StoreFixture::SetUp();
        cells = store().layers().declareSemantic("cells", store().layers().pixelLayer());
        segment = declareStage("segment");
        score = declareStage("score");
        other = declareStage("other");
        record = cellOf(cells);
        ObjectWriterPtr writer = store().objects().writerForStage(segment);
        writer->emit(record);
        writer->flush();
        complete(segment);
    }
    StageId declareStage(const char* name) { return store().stageStateWriter().declare(name, ""); }
    void complete(StageId stage) { store().stageStateWriter().setStatus(stage, StageStatus::Complete); }

    LayerId cells;
    StageId segment, score, other;
    ObjectRecord record;
};

} // namespace

TEST_F(ObjectRuleTest, ViewReadsTheProducersMeasurementOnly) {
    AnnotationWriterPtr writer = store().annotations().writerForStage(score);
    writer->assertMeasurement(record.id(), "area", 99.0, MeasurementUnit::Dimensionless);
    writer->assertMeasurement(record.id(), "score", 0.5, MeasurementUnit::Dimensionless);
    writer->flush();
    complete(score);

    const ObjectView view(record, store().annotations());
    EXPECT_EQ(&view.record(), &record);
    EXPECT_EQ(view.id(), record.id());

    double value = -1.0;
    ASSERT_TRUE(view.measurement("area", value));
    EXPECT_EQ(value, 16.0);
    // An asserted value never stands in for a missing producer's value.
    value = -1.0;
    EXPECT_FALSE(view.measurement("score", value));
    EXPECT_FALSE(view.measurement(nullptr, value));
    EXPECT_EQ(value, -1.0);
}

TEST_F(ObjectRuleTest, ViewReadsTheMeasurementOneStageAsserted) {
    for (const auto& [stage, value] : {std::pair{score, 0.5}, std::pair{other, 0.75}}) {
        AnnotationWriterPtr writer = store().annotations().writerForStage(stage);
        writer->assertMeasurement(record.id(), "score", value, MeasurementUnit::Dimensionless);
        writer->flush();
        complete(stage);
    }

    const ObjectView view(record, store().annotations());
    double value = -1.0;
    ASSERT_TRUE(view.assertedMeasurement("score", score, value));
    EXPECT_EQ(value, 0.5);
    ASSERT_TRUE(view.assertedMeasurement("score", other, value));
    EXPECT_EQ(value, 0.75);
    value = -1.0;
    EXPECT_FALSE(view.assertedMeasurement("score", segment, value));
    EXPECT_FALSE(view.assertedMeasurement("area", score, value));
    EXPECT_FALSE(view.assertedMeasurement(nullptr, score, value));
    EXPECT_EQ(value, -1.0);
}

TEST_F(ObjectRuleTest, ACreatedRuleRunsAgainstAContext) {
    const char* name = ts::registerTestRule();
    const ObjectRulePtr rule =
        OperationCatalog::instance().createRule(name, OperationParameters().setString("label", "flagged"));
    ASSERT_NE(rule, nullptr);
    StoreContext context(store(), score);
    rule->validate(context, PlainDeclaration());
    EXPECT_FALSE(context.labels().find("flagged").isValid());
    rule->prepare(context, ObjectQuery());
    const LabelId flagged = context.labels().find("flagged");
    ASSERT_TRUE(flagged.isValid());
    EXPECT_STREQ(context.labels().nameOf(flagged), "flagged");

    AnnotationWriterPtr writer = store().annotations().writerForStage(score);
    EXPECT_TRUE(rule->apply(context.view(record), *writer));
    writer->flush();
    complete(score);
    ASSERT_EQ(store().annotations().labelCount(record.id()), 1);
    EXPECT_EQ(store().annotations().labelAt(record.id(), 0), flagged);
}

TEST_F(ObjectRuleTest, FinishAndWrittenRasterFormatDefaultToNothing) {
    ts::FlagRule rule("object.test.flag", "flagged");
    StoreContext context(store(), score);
    rule.finish(context);
    EXPECT_FALSE(context.labels().find("flagged").isValid());

    const ts::FlagRuleFactory factory("x");
    DataType type = DataType::Unknown;
    int32_t planes = 0;
    EXPECT_FALSE(factory.writtenRasterFormat(type, planes));
    EXPECT_EQ(type, DataType::Unknown);
    EXPECT_EQ(planes, 0);
}
