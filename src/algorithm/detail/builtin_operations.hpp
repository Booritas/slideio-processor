// Requirements: UR-EXT-5, UR-ALG-4, UR-SEG-11, UR-SEG-14, UR-SEG-15, UR-PIX-10, UR-PIX-11, UR-PIX-12
#pragma once

#include <slideio/processor/pipeline/operation_catalog.hpp>

namespace slideio::processor::detail {

// The factories of the built-in operations, one per operation, each defined in
// its operation's source file and registered by name in registry.cpp.

/// pixel.threshold_fixed
OperationFactoryPtr makeFixedThresholdFactory();

/// pixel.threshold_otsu
OperationFactoryPtr makeOtsuThresholdFactory();

/// pixel.threshold_percentile
OperationFactoryPtr makePercentileThresholdFactory();

/// pixel.threshold_multi_otsu
OperationFactoryPtr makeMultiOtsuThresholdFactory();

/// pixel.threshold_adaptive
OperationFactoryPtr makeAdaptiveThresholdFactory();

/// pixel.colour_convert
OperationFactoryPtr makeColourConvertFactory();

/// pixel.convert_type
OperationFactoryPtr makeTypeConvertFactory();

/// pixel.from_auxiliary
OperationFactoryPtr makeFromAuxiliaryFactory();

/// pixel.math
OperationFactoryPtr makeMathFactory();

/// pixel.rescale
OperationFactoryPtr makeRescaleFactory();

/// pixel.stain_deconvolution
OperationFactoryPtr makeStainDeconvolutionFactory();

/// pixel.gaussian_blur
OperationFactoryPtr makeGaussianBlurFactory();

/// pixel.median_blur
OperationFactoryPtr makeMedianBlurFactory();

/// pixel.distance_transform
OperationFactoryPtr makeDistanceTransformFactory();

/// pixel.distance_weight
OperationFactoryPtr makeDistanceWeightFactory();

/// pixel.fill_holes
OperationFactoryPtr makeFillHolesFactory();

/// pixel.remove_large_objects
OperationFactoryPtr makeRemoveLargeObjectsFactory();

/// pixel.sobel
OperationFactoryPtr makeSobelFactory();

/// pixel.scharr
OperationFactoryPtr makeScharrFactory();

/// pixel.laplacian
OperationFactoryPtr makeLaplacianFactory();

/// pixel.blob_response
OperationFactoryPtr makeBlobResponseFactory();

/// pixel.morph_erode
OperationFactoryPtr makeErodeFactory();

/// pixel.morph_dilate
OperationFactoryPtr makeDilateFactory();

/// pixel.morph_open
OperationFactoryPtr makeOpenFactory();

/// pixel.morph_close
OperationFactoryPtr makeCloseFactory();

/// pixel.bilateral_filter
OperationFactoryPtr makeBilateralFilterFactory();

/// pixel.canny
OperationFactoryPtr makeCannyFactory();

/// pixel.texture
OperationFactoryPtr makePixelTextureFactory();

/// segment.connected_components
OperationFactoryPtr makeConnectedComponentsFactory();

/// segment.contours
OperationFactoryPtr makeContoursFactory();

/// segment.local_maxima
OperationFactoryPtr makeLocalMaximaFactory();

/// segment.watershed
OperationFactoryPtr makeWatershedFactory();

/// segment.multiresolution
OperationFactoryPtr makeMultiresolutionFactory();

/// segment.refine_objects
OperationFactoryPtr makeRefineObjectsFactory();

/// segment.expand_cells
OperationFactoryPtr makeExpandCellsFactory();

/// segment.tissue_detect
OperationFactoryPtr makeTissueDetectFactory();

/// measure.intensity
OperationFactoryPtr makeMeasureIntensityFactory();

/// measure.texture
OperationFactoryPtr makeMeasureTextureFactory();

/// measure.spots
OperationFactoryPtr makeMeasureSpotsFactory();

} // namespace slideio::processor::detail
