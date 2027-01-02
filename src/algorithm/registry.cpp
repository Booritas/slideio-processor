// Requirements: UR-EXT-5, UR-IMG-12, UR-SEG-11, UR-SEG-14, UR-PIX-10, UR-PIX-11, UR-PIX-12
#include <slideio/processor/algorithm/registry.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>

#include "detail/builtin_operations.hpp"

#include <mutex>

namespace slideio::processor {

namespace {

std::mutex& registryMutex() {
    static std::mutex mutex;
    return mutex;
}

// Registers one built-in unless the catalog already holds its name, whoever
// registered it. The mutex serialises this module's registrations; a name
// registered by another caller in between makes registerFactory throw, which is
// swallowed once the name is known to be registered.
void registerOne(const char* name, OperationFactoryPtr (*makeFactory)()) {
    std::lock_guard<std::mutex> lock(registryMutex());
    OperationCatalog& catalog = OperationCatalog::instance();
    if (catalog.isRegistered(name)) {
        return;
    }
    try {
        catalog.registerFactory(makeFactory());
    } catch (const InvalidArgumentError&) {
        if (!catalog.isRegistered(name)) {
            throw;
        }
    }
}

// Registers the built-ins when the engine library is loaded. An exception
// escaping a static initialiser would terminate the process, so it is dropped;
// registerBuiltinOperations() can be called again to see it.
struct LoadTimeRegistration {
    LoadTimeRegistration() noexcept {
        try {
            registerBuiltinOperations();
        } catch (...) {
        }
    }
};

const LoadTimeRegistration loadTimeRegistration;

} // namespace

void registerBuiltinOperations() {
    registerPixelOperations();
    registerSegmentationOperations();
    registerMeasurementOperations();
}

void registerPixelOperations() {
    registerOne("pixel.threshold_fixed", &detail::makeFixedThresholdFactory);
    registerOne("pixel.threshold_otsu", &detail::makeOtsuThresholdFactory);
    registerOne("pixel.threshold_percentile", &detail::makePercentileThresholdFactory);
    registerOne("pixel.threshold_multi_otsu", &detail::makeMultiOtsuThresholdFactory);
    registerOne("pixel.threshold_adaptive", &detail::makeAdaptiveThresholdFactory);
    registerOne("pixel.convert_type", &detail::makeTypeConvertFactory);
    registerOne("pixel.from_auxiliary", &detail::makeFromAuxiliaryFactory);
    registerOne("pixel.math", &detail::makeMathFactory);
    registerOne("pixel.rescale", &detail::makeRescaleFactory);
    registerOne("pixel.colour_convert", &detail::makeColourConvertFactory);
    registerOne("pixel.stain_deconvolution", &detail::makeStainDeconvolutionFactory);
    registerOne("pixel.gaussian_blur", &detail::makeGaussianBlurFactory);
    registerOne("pixel.median_blur", &detail::makeMedianBlurFactory);
    registerOne("pixel.sobel", &detail::makeSobelFactory);
    registerOne("pixel.scharr", &detail::makeScharrFactory);
    registerOne("pixel.laplacian", &detail::makeLaplacianFactory);
    registerOne("pixel.blob_response", &detail::makeBlobResponseFactory);
    registerOne("pixel.morph_erode", &detail::makeErodeFactory);
    registerOne("pixel.morph_dilate", &detail::makeDilateFactory);
    registerOne("pixel.morph_open", &detail::makeOpenFactory);
    registerOne("pixel.morph_close", &detail::makeCloseFactory);
    registerOne("pixel.distance_transform", &detail::makeDistanceTransformFactory);
    registerOne("pixel.distance_weight", &detail::makeDistanceWeightFactory);
    registerOne("pixel.fill_holes", &detail::makeFillHolesFactory);
    registerOne("pixel.remove_large_objects", &detail::makeRemoveLargeObjectsFactory);
    registerOne("pixel.bilateral_filter", &detail::makeBilateralFilterFactory);
    registerOne("pixel.canny", &detail::makeCannyFactory);
    registerOne("pixel.texture", &detail::makePixelTextureFactory);
}

void registerSegmentationOperations() {
    registerOne("segment.connected_components", &detail::makeConnectedComponentsFactory);
    registerOne("segment.contours", &detail::makeContoursFactory);
    registerOne("segment.local_maxima", &detail::makeLocalMaximaFactory);
    registerOne("segment.watershed", &detail::makeWatershedFactory);
    registerOne("segment.multiresolution", &detail::makeMultiresolutionFactory);
    registerOne("segment.tissue_detect", &detail::makeTissueDetectFactory);
    registerOne("segment.refine_objects", &detail::makeRefineObjectsFactory);
    registerOne("segment.expand_cells", &detail::makeExpandCellsFactory);
}

void registerMeasurementOperations() {
    registerOne("measure.intensity", &detail::makeMeasureIntensityFactory);
    registerOne("measure.texture", &detail::makeMeasureTextureFactory);
    registerOne("measure.spots", &detail::makeMeasureSpotsFactory);
}

} // namespace slideio::processor
