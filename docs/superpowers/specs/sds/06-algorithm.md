# SDS 06 — `algorithm`

**Module:** `algorithm` · **Library:** `slideio-processor-engine` · **Depends on:** `core`, `config`, `pipeline`

The catalog. A leaf module — nothing depends on its operations, and only the
parameter reader and a centroid helper are used from outside, by `workspace`'s object
rules (6.11) — compiled against public headers only, so UR-EXT-2 holds for every entry
rather than for one demonstration filter.

Conventions in [00-conventions.md](00-conventions.md).

---

## 6.1 Registration — `algorithm/registry.hpp`

```cpp
/// Registers every built-in operation with pipeline::OperationCatalog.
/// Idempotent. Called automatically at library load; exposed so a static
/// build can force it.
void registerBuiltinOperations();

/// Registers one category only, for a build that ships a subset.
void registerPixelOperations();
void registerSegmentationOperations();
void registerMeasurementOperations();
```

**Thread-safety:** ThreadSafe. **Requirements:** UR-EXT-5, UR-IMG-12.

This is the coupling of the module's operations to the rest of the library.
`workspace` also reads the parameters of its built-in object rules through the
module's internal `detail::BagReader`, and `object.neighbours` and `object.relate` compute
centroids with its internal `detail::centroidOf` (6.11). Operations
self-register by name; `workspace` resolves stages against the catalog and
never links this module. That is what makes the catalog a leaf, and what let
its contents be settled last (6.10) without touching anything above it.

**Registration is per name and never replaces.** Each built-in is registered
under one module-wide mutex, and a name that `OperationCatalog::isRegistered`
already holds is left as it is, whoever registered it: a caller who registered
its own factory under a built-in's name first keeps it, and calling any of the
four functions again registers nothing new. The mutex serialises this module's
registrations only, so another caller may register the same name between the
check and the registration; `registerFactory` then throws
`InvalidArgumentError`, which is swallowed when the name is now registered and
rethrown otherwise. The functions throw only for a factory the catalog refuses
for another reason, and `std::bad_alloc`.

**Automatic at load.** A file-scope static object calls
`registerBuiltinOperations()` when the engine library is loaded, inside a
`try` that discards any exception, because an exception escaping a static
initialiser terminates the process; calling `registerBuiltinOperations()`
again surfaces the error. It is not guarded by a once-flag, because a callable
that throws can leave `std::call_once` hung on some standard libraries, and
idempotence per name makes a flag unnecessary.

`registerSegmentationOperations()` and `registerMeasurementOperations()` exist
so a build can ship a subset. The first registers the eight `segment.*`
operations of 6.7. The second registers `measure.intensity`, `measure.texture`
and `measure.spots` (6.8), the three operations that measure objects they did not
produce.

**Build.** The module is the OBJECT library `slideio-processor-algorithm`,
linked into `slideio-processor-engine` (`05-pipeline.md` 5.11). Its include
path is `include/`, SlideIO's headers and `src/algorithm/` as the root of its
own `detail/` headers, and deliberately not `src/`, so it cannot reach
`pipeline`'s private headers and is compiled against the public API only, as
a third-party operation would be (UR-EXT-2). It links `opencv_core` and
`opencv_imgproc` privately: OpenCV is confined to the engine library, not to
`pipeline`, because the catalog's median, morphology and Canny and its
derivative coefficients (6.4) need it. The segmentation operations of 6.7 do
not: their labelling, tracing, flooding and closing are the module's own,
because each must give one answer however the level is tiled. No
OpenCV type, header or macro appears in an `algorithm/` header, which the
build's OpenCV-free header check compiles as it does `pipeline/`'s. Using OpenCV does not mean trusting it: each operation keeps
its own correctness test (6.9).

## 6.2 Naming and parameter conventions

Every operation is named `category.operation` and constructed either by name
through the catalog or by a typed factory function here. Both paths produce the
same `OperationPtr`; the typed factories exist so C++ callers get compile-time
parameter checking, while the name path is what a stage configuration records
and replays (UR-STG-4).

```cpp
// Equivalent:
auto op1 = makeGaussianBlur(2.0, 0);
OperationParameters p; p.setDouble("sigma", 2.0).setInt("kernelSize", 0);
auto op2 = OperationCatalog::instance().create("pixel.gaussian_blur", p);
```

"Equivalent" is load-bearing rather than approximate: every factory here fills
the same parameter bag the catalog would receive and exposes it through
`Operation::parameters()` (5.1), so `PipelineSpec::then(op1)` and
`PipelineSpec::operation("pixel.gaussian_blur", p)` append an identical entry
and record identically (5.4). A factory that computed a value it did not put in
the bag would break that, and the round-trip conformance test of 5.1 is what
catches it.

**Parameter bags.** An operation's `parameters()` is always its **complete**
bag: every key of the table below is present, with the default filled in for any
key the caller omitted, so a typed factory and `OperationCatalog::create` with a
partial bag give bags that compare equal. An **unknown key, or a value of the
wrong type, throws `InvalidArgumentError`** naming the operation and the key,
never the value, so a misspelt recorded configuration fails rather than
replaying as defaults. An enumeration is stored as its enumerator spelling
(`"Above"`, `"Gaussian"`, `"TowardZero"`), and a `DataType` as
`dataTypeName()` (`"Float32"`); an unknown spelling is a value out of range and
throws the same way. A `double` key also accepts an integer whose magnitude is
at most 2⁵³, so exactly representable as a double: a configuration written by
hand with `"value": 128` reads back from JSON as an integer and still creates
the operation. The operation stores the value as a `double`, so its bag equals
the one created with `128.0` and round-trips unchanged; a larger integer is a
value of the wrong type. A typed factory refuses an argument out of range, or an
enumeration value that is not an enumerator, with `InvalidArgumentError` naming
the operation and the parameter.

| Operation | Key | Type | Default by name | Range |
|---|---|---|---|---|
| `pixel.colour_convert` | `from` | string | `"Rgb"` | a `ColourSpace` spelling, differing from `to` |
| | `to` | string | `"Grey"` | a `ColourSpace` spelling |
| `pixel.stain_deconvolution` | `vectors` | double array | hematoxylin and eosin | 6 or 9 components, stain by stain, as given; each vector valid as `StainVectors::setVector` requires |
| | `stainName0` … `stainName<count - 1>` | string | `"Hematoxylin"`, `"Eosin"` when `vectors` is absent too, else `""` | any |
| `pixel.threshold_fixed` | `value` | double | 128.0 | finite |
| | `direction` | string | `"Above"` | `"Above"`, `"Below"` |
| `pixel.threshold_otsu` | `direction` | string | `"Above"` | `"Above"`, `"Below"` |
| | `histogramMinimum`, `histogramMaximum` | double | absent | finite, minimum less than maximum, given together |
| | `binCount` | int | 256 when a range is given | 2 to 1048576; only with a range |
| `pixel.threshold_multi_otsu` | `classes` | int | 3 | 2 to 5 |
| | `cut` | int | `classes` − 1, the top boundary | 1 to `classes` − 1 |
| | `direction` | string | `"Above"` | `"Above"`, `"Below"` |
| | `histogramMinimum`, `histogramMaximum`, `binCount` | | | as for `pixel.threshold_otsu` |
| `pixel.threshold_percentile` | `percentile` | double | 50.0 | finite, 0 to 100 |
| | `direction` | string | `"Above"` | `"Above"`, `"Below"` |
| | `histogramMinimum`, `histogramMaximum`, `binCount` | | | as for `pixel.threshold_otsu` |
| `pixel.threshold_adaptive` | `method` | string | `"Mean"` | `"Mean"`, `"Gaussian"` |
| | `blockSize` | int | 11 | odd, 3 to 1025 |
| | `offset` | double | 2.0 | finite |
| | `direction` | string | `"Above"` | `"Above"`, `"Below"` |
| `pixel.convert_type` | `target` | string | `"Float32"` | a `dataTypeName()` spelling other than `Unknown` |
| | `rounding` | string | `"Nearest"` | a `RoundingMode` spelling |
| | `overflow` | string | `"Saturate"` | `"Saturate"`, `"Error"` |
| `pixel.gaussian_blur` | `sigma` | double | 1.0 | finite, at least 10⁻⁶; with `kernelSize` 0, small enough that the derived size 2·⌈3·`sigma`⌉ + 1 is at most 1025 |
| | `kernelSize` | int | 0 | odd, 1 to 1025, or 0 to derive it from `sigma` |
| `pixel.median_blur` | `kernelSize` | int | 3 | odd, 3 to 255 |
| `pixel.distance_transform` | `maximumDistancePx` | int | 32 | 1 to 4096 |
| `pixel.distance_weight` | `maximumDistancePx` | int | 64 | 1 to 4096 |
| `pixel.math` | `operation` | string | required | `"Add"`, `"Subtract"`, `"Multiply"`, `"Divide"`, `"Minimum"`, `"Maximum"`, `"Invert"`, `"Log"`, `"Exp"`, `"Abs"`, `"Clip"`, `"Scale"` |
| | `operand` | string | `"Constant"` | `"Constant"`, `"Plane"`, `"Auxiliary"`: the second operand of the first six operations; the others ignore it |
| | `constant` | double | 0.0 | the constant operand; for `"Clip"` the lower bound, for `"Scale"` the multiplier |
| | `constant2` | double | 0.0 | for `"Clip"` the upper bound, not below `constant`; for `"Scale"` the offset |
| | `plane` | int | 0 | at least 0: the input plane that is the operand with `"Plane"` |
| | `auxiliaryName` | string | `""` | the binding of the raster that is the operand; not empty with `"Auxiliary"` and a two-operand operation |
| | `auxiliaryPlane` | int | 0 | at least 0: the plane of that raster |
| | `outputType` | string | `"Same"` | `"Same"`, `"Float32"`, `"Float64"` |
| `pixel.rescale` | `mode` | string | `"MinMax"` | `"MinMax"`, `"Percentile"`, `"Fixed"` |
| | `lowPercentile`, `highPercentile` | double | 1.0, 99.0 | 0 to 100, the low one less than the high one |
| | `inputLow`, `inputHigh` | double | absent | finite, `inputLow` not above `inputHigh`; both required with `"Fixed"` |
| | `outputLow`, `outputHigh` | double | 0.0, 1.0 | finite; `outputHigh` below `outputLow` inverts the plane |
| | `outputType` | string | `"Float32"` | `"Same"`, `"Float32"`, `"Float64"` |
| | `clip` | bool | true | false lets the map continue beyond the output range |
| | `histogramMinimum`, `histogramMaximum`, `binCount` | | | as for `pixel.threshold_otsu`; needed with `"Percentile"` for every type but `Byte`, `Int8`, `UInt16` and `Int16` |
| `pixel.from_auxiliary` | `auxiliaryName` | string | required | not empty: the name of a bound raster |
| | `outputType` | string | required | a `dataTypeName()` spelling: the raster's own type; nothing is converted |
| | `plane` | int | −1: every plane | −1 or more |
| | `planeCount` | int | 1 | 1 to 4096: the number of planes copied; 1 when `plane` is 0 or more |
| `pixel.fill_holes` | `maximumHoleSizePx` | int | 32 | 1 to 4096 |
| | `maximumHoleAreaPx` | int | absent (no area limit) | at least 1 when given |
| `pixel.remove_large_objects` | `maximumObjectSizePx` | int | 32 | 1 to 4096 |
| `pixel.sobel` | `dx` | int | 1 | 0, 1 or 2; `dx` + `dy` at least 1 |
| | `dy` | int | 0 | 0, 1 or 2 |
| | `kernelSize` | int | 3 | 1, 3, 5 or 7 |
| `pixel.scharr` | `dx`, `dy` | int | 1, 0 | (1, 0) or (0, 1) |
| `pixel.laplacian` | `kernelSize` | int | 1 | 1, 3, 5 or 7 |
| `pixel.blob_response` | `sigmaMinPx` | double | 2.0 | finite, at least 0.5; with `scales` 1 the only scale |
| | `sigmaMaxPx` | double | 2.0 | finite, at least `sigmaMinPx`, equal to it when `scales` is 1; small enough that the derived size 2·⌈3·`sigmaMaxPx`⌉ + 1 is at most 1025 |
| | `scales` | int | 1 | 1 to 16: the scales, spaced geometrically from `sigmaMinPx` to `sigmaMaxPx` inclusive |
| | `polarity` | string | `"Bright"` | `"Bright"`, `"Dark"`: the blobs that respond positively |
| `pixel.canny` | `lowThreshold` | double | 50.0 | finite, at least 0, at most `highThreshold` |
| | `highThreshold` | double | 150.0 | finite, at least 0 |
| | `apertureSize` | int | 3 | 3, 5 or 7 |
| `pixel.bilateral_filter` | `diameter` | int | 5 | odd, 3 to 255 |
| | `sigmaColour` | double | 25.0 | finite, at least 10⁻⁶ |
| | `sigmaSpace` | double | 5.0 | finite, at least 10⁻⁶ |
| `pixel.morph_erode`, `pixel.morph_dilate`, `pixel.morph_open`, `pixel.morph_close` | `shape` | string | `"Rectangle"` | a `StructuringShape` spelling, or `"Custom"` for an element built by `StructuringElement::custom` |
| | `elementWidth`, `elementHeight` | int | 3, 3 | odd, 1 to 255 |
| | `elementMask` | double array | absent | present exactly when `shape` is `"Custom"`: `elementWidth` · `elementHeight` values, row by row from the top, each 0 or 1, at least one 1 |
| | `iterations` | int | 1 | 1 to 64 |
| `segment.connected_components` | `connectivity` | string | `"EightConnected"` | a `Connectivity` spelling |
| | `minimumAreaPx` | int | 0 | at least 0; square level-0 pixels |
| | `maximumAreaPx` | int | 0 (unbounded) | at least 0; when not 0, at least `minimumAreaPx` |
| | `extractHoles` | bool | true | |
| | `measurements` | string | the standard selection: every kind but `PlaneMean` and `IntensityIntegrated` | `MeasurementKind` spellings separated by commas, without spaces (`"Area,Perimeter"`); empty selects none |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `segment.local_maxima` | `minimumDistancePx` | int | 5 | 1 to 4096; analysis-level pixels, Chebyshev |
| | `minimumValue` | double | 0.0 | finite; a maximum must be above it |
| | `measurements` | string | the geometric selection: `"Area,Perimeter,Centroid,BoundingBox,Shape"` | as `segment.connected_components` |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `segment.contours` | `includeHoles` | bool | true | |
| | `valueMode` | string | absent: `"Distinct"` | a `ValueMode` spelling; recorded only when `"Foreground"`, so a bag recorded before the key existed keeps its meaning |
| | `valueMeasurement` | string | absent: no such measurement | a measurement name other than `area`, `area.um2`, `perimeter` and `perimeter.um`; used only with `"Distinct"` |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `segment.watershed` | `markers` | string | `"LocalMaxima"` | a `WatershedMarkers` spelling |
| | `auxiliaryName` | string | `""` | with `"AuxiliaryRaster"`, not empty: the name of a bound raster |
| | `minimumMarkerDistancePx` | int | 5 | 1 to `maximumMarkerSpacingPx` |
| | `maximumMarkerSpacingPx` | int | 32 | 1 to 1073741823, so the halo 2 · spacing + 1 fits an `int32_t`; with `unreachedForeground` `"Drop"`, 1 to 536870911, so the halo 4 · spacing + 1 does |
| | `minimumAreaPx` | int | 0 | at least 0; square level-0 pixels |
| | `measurements` | string | the standard selection: every kind but `PlaneMean` and `IntensityIntegrated` | as `segment.connected_components` |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| | `minimumMarkerValue` | double | absent: every local maximum is a marker | finite; only with `"LocalMaxima"`; absent rather than a default so that existing recorded configurations are unchanged |
| | `unreachedForeground` | string | absent: `"Fail"` | a `WatershedUnreached` spelling, `"Fail"` or `"Drop"`; recorded only when `"Drop"`, so a Fail operation's bag is what it was before the parameter existed |
| `segment.tissue_detect` | `mode` | string | `"Brightfield"` | `"Brightfield"` or `"Fluorescence"`; recorded only in fluorescence mode, so a brightfield operation's bag is what it was before the mode existed |
| | `saturationThreshold` | double | 0.07 | 0 to 1; brightfield only, refused in fluorescence mode |
| | `thresholdMethod` | string | `"Triangle"` in fluorescence mode | `"Triangle"` or `"Fixed"`; fluorescence only, refused in brightfield mode |
| | `intensityThreshold` | double | absent | finite; required with `"Fixed"`, refused with `"Triangle"` and in brightfield mode |
| | `ignoreZeros` | bool | true with `"Triangle"` | recorded with fluorescence and `"Triangle"` only, always, so a Triangle bag is complete; refused with `"Fixed"` and in brightfield mode |
| | `minimumRegionAreaPx` | int | 0 | at least 0; square level-0 pixels |
| | `closingRadiusPx` | int | 2 | 0 to 127; 0 for no closing |
| | `simplifyTolerancePx` | double | 0 (off) | finite, 0 to 64; analysis-level pixels, the unit of `closingRadiusPx`; recorded only when above 0, so a bag without it is what it was before the parameter existed |
| | `minimumHoleAreaPx` | int | 0 (keep every hole) | 0 to 2^53; square level-0 pixels, the unit of `minimumRegionAreaPx`; recorded only when above 0; also the minimum region area (an object below it is discarded, standalone ones included) |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `segment.multiresolution` | `scale` | double | 50 | finite, above 0 |
| | `colourWeight` | double | 0.9 | 0 to 1 |
| | `compactnessWeight` | double | 0.5 | 0 to 1 |
| | `bandWeights` | double array | absent: every band weighs the same | each finite and at least 0, the sum finite and above 0; one per input plane, checked when the run is validated; an empty array is the same as absent |
| | `partitionSource` | string | `"InternalWatershed"` | a `PartitionSource` spelling |
| | `auxiliaryName` | string | `""` | with `"AuxiliaryRaster"`, not empty: the name of a bound raster |
| | `seedScalePx` | int | 0: derived when the run is validated | 0 (`"InternalWatershed"` only) or 1 to `maximumMarkerSpacingPx` |
| | `maximumMarkerSpacingPx` | int | 64 | 1 to 536870911, the bound `segment.watershed` sets with `"Drop"` |
| | `minimumRegionSizePx` | int | 0: no check | at least 0; when above 0, at least the resolved `seedScalePx` |
| | `measurements` | string | the standard selection: every kind but `PlaneMean` and `IntensityIntegrated` | as `segment.connected_components` |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `segment.refine_objects` | `auxiliaryName` | string | `""` | not empty: the binding of the raw layer's unfiltered `ObjectAnchor` raster |
| | `maximumObjectSizePx` | int | 64 | 1 to 4096: the declared size; an object whose bounding box is wider or higher is oversize; the halo is this plus the largest action chain's |
| | `oversizeObjects` | string | `"Keep"` | an `OversizeObjects` spelling, `"Keep"`, `"Drop"` or `"Fail"`: pass an oversize object through unchanged, leave it out, or fail the run naming the operation, the anchor and the size |
| | `actions` | string | `"[]"` | a JSON array of actions, applied in order, the first whose selection names an object being the one applied; empty passes every object through; spelt below |
| | `derivedFromEdges` | bool | true | tag emitted objects with their raw object's anchor, so the run asserts a derived-from edge for each; false emits untagged objects, for a raw layer that is semantic |
| | `measurements` | string | the standard selection: every kind but `PlaneMean` and `IntensityIntegrated` | as `segment.connected_components`; the pieces are measured by this operation, never by a chain's segmenter |
| | `minimumAreaPx` | int | 0 | at least 0; square level-0 pixels, applied by the finisher to every emitted object |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `segment.expand_cells` | `nuclei` | string | required | not empty: the binding of the nucleus layer's `ObjectAnchor` raster, one `Int64` plane |
| | `radiusPx` | int | required | 1 to 4096: the farthest a cell reaches from its nucleus, in analysis-level pixels |
| | `maximumNucleusSizePx` | int | required | 1 to 4096: the declared size, analysis-level pixels; a nucleus whose bounding box is wider or higher is oversize and grows no cell; the halo is 2 times this plus 2 times `radiusPx` |
| | `limit` | string | `""`: none | not `nuclei`: the binding of a raster growth may not enter, a pixel whose first plane is 0 or NaN being claimed by no cell but its own nucleus's |
| | `growth` | string | `"Distance"` | `"Distance"`: a pixel goes to the nearest nucleus; or `"Propagation"`: to the nucleus with the cheapest path over plane 0 (6.7); recorded only as `"Propagation"` |
| | `intensityWeight` | double | absent: 0 with `"Propagation"` | finite, at least 0: what an intensity change costs a path against distance, in pixels per unit of plane 0; recorded only when set; refused with `"Distance"` |
| | `intensityCeiling` | double | absent: no ceiling | finite, in the units of plane 0: a sample above it counts as the ceiling in a path's cost, and only there (6.7); recorded only when set; refused with `"Distance"` |
| | `membraneWidthPx` | int | absent: no membrane compartment | 1 to 32, analysis-level pixels: the width of the membrane, a band of the cell's pixels inside its boundary (6.7); recorded only when set |
| | `membranePlane` | int | absent: 0 | 0 to 2: the input plane `membrane.completeness` reads; recorded only when set; refused without `membraneWidthPx`, 0 included, so the descriptor declares no default; refused by `Pipeline::validate()` when the input has no such plane |
| | `membraneThreshold` | double | absent: no completeness | finite, in the units of that plane: a sector of the membrane whose mean is at or above it is stained (6.7); recorded only when set; refused without `membraneWidthPx` |
| | `containsEdges` | bool | true | the run asserts a parent edge from each nucleus to its cell; false emits the cells with no edge, for a cell layer that is not a proper ancestor of the nucleus layer |
| | `measurements` | string | the standard selection: every kind but `PlaneMean` and `IntensityIntegrated` | as `segment.connected_components`; the compartment areas, fraction, means and completeness of 6.7 are set whatever it says, and `nucleus.`, `cytoplasm.`, `membrane.` and `cell.plane.<i>.integrated` only with `IntensityIntegrated` |
| | `targetLayer` | string | absent: valid only when exactly one layer is bound | the name of a bound layer |
| `measure.intensity` | `objects` | string | required | not empty: the binding of the measured layer's `ObjectAnchor` raster, one `Int64` plane |
| | `measurements` | string | `"IntensityMean,IntensityStdDev,IntensityMin,IntensityMax"` | those four spellings, `"PlaneMean"` and `"IntensityIntegrated"` (`intensity.<p>.integrated`, and `plane.<p>.integrated` with `PlaneMean`), as `segment.connected_components` spells a selection; a geometric kind is refused |
| | `maximumObjectSizePx` | int | 256 | 1 to 4096: the declared size, analysis-level pixels; the halo is this plus 1 |
| | `prefix` | string | `""`: none | put before every name, with a dot between unless it ends in one |
| `measure.texture` | `objects` | string | required | as `measure.intensity` |
| | `features` | string | `"Haralick,LocalBinaryPatterns,Entropy,LocalStdDev"` | one or more of those four spellings, separated by commas, without spaces or repeats |
| | `levels` | int | 8 | 2 to 64: the grey levels `Haralick` and `Entropy` quantise to |
| | `rangeMin` | double | absent: each object's own smallest finite sample | finite; refused without `rangeMax` |
| | `rangeMax` | double | absent: each object's own largest finite sample | finite, above `rangeMin`; refused without `rangeMin` |
| | `distancesPx` | string | `"1"` | one to eight increasing integers from 1 to 64, separated by commas, without spaces: the offset distances of `Haralick`, analysis-level pixels |
| | `windowPx` | int | 5 | odd, 3 to 31: the side of the window of `LocalStdDev`, analysis-level pixels |
| | `maximumObjectSizePx` | int | 256 | as `measure.intensity` |
| | `prefix` | string | `""`: none | as `measure.intensity` |
| `measure.spots` | `objects` | string | required | as `measure.intensity` |
| | `sigmaMinPx` | double | 2.0 | as `pixel.blob_response` |
| | `sigmaMaxPx` | double | 2.0 | as `pixel.blob_response` |
| | `scales` | int | 1 | as `pixel.blob_response` |
| | `polarity` | string | `"Bright"` | as `pixel.blob_response` |
| | `minimumDistancePx` | int | 5 | as `segment.local_maxima` |
| | `minimumValue` | double | 0.0 | finite: the response a spot must be above, as `segment.local_maxima` |
| | `ratios` | string | `""`: none | pairs `p/q` of plane indices from 0, separated by commas, without spaces: *p* not *q*, no pair twice, leading zeros accepted and indices compared by value; an index at or beyond the input's plane count is refused at the first tile |
| | `maximumObjectSizePx` | int | 256 | as `measure.intensity`; the halo is this plus 1, plus `minimumDistancePx`, plus ⌈3 · `sigmaMaxPx`⌉ |
| | `prefix` | string | `""`: none | as `measure.intensity` |
| `pixel.texture` | `features` | string | `"haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,localStdDev"` | not empty: words separated by commas, spaces around a word ignored: `haralick.<statistic>` or `haralick` for all thirteen, `lbp.<bin>` with a bin from 0 to 9 or `lbp` for all ten, `entropy`, `localStdDev`; no plane selected twice; the order of the planes does not follow the list (6.8) |
| | `levels` | int | 8 | 2 to 64: the grey levels of `haralick` and `entropy` |
| | `rangeMin` | double | absent: the smallest value of the input type | finite; refused without `rangeMax`; required for a float input, checked at the first tile |
| | `rangeMax` | double | absent: the largest value of the input type | finite, above `rangeMin`; refused without `rangeMin`; required for a float input, checked at the first tile |
| | `distancesPx` | string | `"1"` | one to eight increasing integers from 1 to 64, each below `windowPx`, separated by commas, without spaces: the offset distances of `haralick`, analysis-level pixels |
| | `windowPx` | int | 15 | odd, 3 to 63: the side of the window, analysis-level pixels; the halo is half of it, rounded down |

An action of `segment.refine_objects` is one element of the `actions` array:

| Action key | Type | Default | Range and meaning |
|---|---|---|---|
| `select` | string | required | not empty: a selection binding, an `ObjectAnchor` raster of the raw layer bound through a query (`04-workspace.md` 4.2) |
| `operations` | array | `[]` | a `BlockChain` (`05-pipeline.md` 5.12) in the pipeline spec's spelling; empty removes the object, or in a merging action emits the group whole |
| `minimumPieceAreaPx` | int | 0 | at least 0, level pixels: a smaller piece is absorbed into the neighbour it shares the longest 4-boundary with |
| `maximumNeckRatio` | double | 1 | 0 to 1: with two or more pieces, the object is kept whole unless every cut passes the neck test (6.7); 1 switches the test off |
| `mergeDistancePx` | int | absent | absent (or -1, which spells it): no merging; 0 to `maximumObjectSizePx`: the action merges the objects its selection names that touch (0) or have a gap of at most this many level pixels (6.7) |
| `minimumBridgeIntensityFraction` | double | 0 | 0 to 1, above 0 only with `mergeDistancePx` 1 or more: the continuity criterion of 6.7; 0 switches it off |

The range of the histogram thresholds (`pixel.threshold_otsu` and the two like it) is the one exception to completeness: the three
range keys are present only when the operation was created with a range, since
"no range" has no value to fill in (6.5). Their bags still round-trip, which is
what the conformance test checks. An object producer's `targetLayer` is the
other: the typed setter given `""`, the default, leaves the key out of the bag,
and an absent key means the run's only bound layer (6.7, `05-pipeline.md` 5.5),
so a one-layer stage records no layer name at all. A `measurements` text naming
an unknown kind is a value out of range and is refused naming the key; the bag
records the selected kinds in enumerator order, so a selection round-trips
whatever order it was given in. A morphology operation's `elementMask` is the
same kind of key: a drawn shape is fully described by its name and size, so the
mask is recorded only for `"Custom"`, and a bag that gives it with another
shape, or omits it with `"Custom"`, is refused naming `elementMask`.

A range that couples two keys is reported against the key the caller set.
`pixel.gaussian_blur` with `kernelSize` 0 and a `sigma` whose derived size
would exceed 1025 is refused naming `sigma`, not `kernelSize`: the limit
belongs to the derived size, and `sigma` is what produced it. A Canny
`lowThreshold` above `highThreshold` is refused naming `lowThreshold`, and a
Sobel or Scharr pair of orders that selects no derivative names `dx`.
`StructuringElement`'s constructor and `custom` refuse a bad shape, size or
mask with `InvalidArgumentError` naming the parameter (`shape`, `width`,
`height`, `mask`) and
`StructuringElement`, since no operation exists yet; a morphology factory
given a moved-from element refuses it naming the parameter `element`, rather
than reading an element that holds nothing.

Every factory's operation declares its channel arity, supported types, halo,
correctness reference and complexity note (UR-ALG-3, UR-ALG-4, UR-ALG-6,
UR-ALG-8). Algorithms of the same kind take comparable parameters in a
comparable order, and report errors, progress and cancellation through the same
mechanisms (UR-ALG-7) — which is an API review against a documented convention
applied to the whole catalog, not per algorithm.

**Working sets.** Every built-in also declares its working set (5.1): the
memory one `apply()` or `accumulate()` call allocates beyond the input and
output blocks the framework supplies, as bytes per pixel of the rect the call
is given (`workingSetBytesPerLevelPixel()`) and bytes per call
(`workingSetBytesPerTile()`). The pipeline reserves the larger of its
operations' working sets with each tile (5.5), so these figures are what keep
a run inside its memory ceiling. Both are computed from the instance's
parameters, so the factory's figures are those of the default parameters and
the instance is authoritative; the parameter tables above need no change. The
declarations are upper bounds derived from the code, each with a comment
beside it saying which buffers it counts:

| Operations | Per pixel | Per call |
|---|---|---|
| `pixel.colour_convert`, `pixel.stain_deconvolution`, `pixel.convert_type`, `pixel.threshold_fixed` | 0: they write straight into the output | 0: row pointers, tables and bounds live on the stack |
| `pixel.threshold_adaptive` | the window sums and the separable box filter's row and ring of row sums | the allocator's overhead on those buffers |
| `pixel.threshold_otsu` | `accumulate()` packs the tile's admitted samples into one row, at most 8 bytes per pixel; `apply()` allocates nothing | one channel's histogram and its local copy (16 bytes per bin; without a range, the largest per-value histogram of 65,536 bins) and its bookkeeping, whatever the number of channels |
| `pixel.threshold_multi_otsu`, `pixel.threshold_percentile` | as `pixel.threshold_otsu` | as `pixel.threshold_otsu`; in the instance's state, the search's working arrays for multi-class Otsu (two rows of 1,024 doubles, up to five rows of 1,024 `int32` choices, two prefix-sum arrays of 1,025 eight-byte entries) |
| `pixel.gaussian_blur`, `pixel.sobel`, `pixel.scharr`, `pixel.laplacian` | the tile's values as doubles (and one more pass's for a derivative that sums two) and the separable filter's row of samples and ring of row sums, one pass at a time | the allocator's overhead on those buffers |
| `pixel.blob_response` | the running maximum and the two passes' values as doubles (24), the index of the winning scale (1), and the separable filter's row and ring for the largest kernel, ⌈8 · (*b* + 1) / *b*⌉ for its side *b*, one pass at a time | the allocator's overhead on those six buffers |
| `pixel.median_blur` | one sort key per pixel on the module's own path; the backend's destination and bordered copy on the `Byte` path | the larger of the window's copy (grows with the kernel's area) and the backend's per-column histograms on the `Byte` path |
| `pixel.distance_transform` | the module's own two passes, all metered: the column distances of the tile's rows as `uint16`, at most 2 bytes per pixel of the halo'd rect, and two rows of the rect's width (the running column distances, `uint16`, and the envelope's columns, `int64`), at most 10 / (2 · `maximumDistancePx` + 1) bytes per pixel; no backend buffer | the three vectors' allocator blocks |
| `pixel.distance_weight` | the distance transform's figure (the row above) plus one `float` per pixel (4) as headroom, the distance being written into the output plane and weighed in place; so 2 + ⌈10 / (2 · `maximumDistancePx` + 1)⌉ + 4 | the three vectors' allocator blocks |
| `pixel.math`, `pixel.from_auxiliary` | nothing: every sample is computed or copied into the output plane | nothing |
| `pixel.rescale` | with a pass, `accumulate()` packs the tile's admitted samples into one row, at most 8 bytes per pixel; nothing with `"Fixed"` | with a pass, one channel's histogram and its local copy (16 bytes per bin; without a range 65,536 bins; no bins with `"MinMax"`) and bookkeeping; nothing with `"Fixed"` |
| `pixel.fill_holes` | the module's own labelling, all metered: per pixel of the halo'd rect the `Byte` state mask (1) and the queue of one component's pixel indices as `int32` (4), 5 bytes; no backend buffer | the two vectors' allocator blocks |
| `pixel.remove_large_objects` | the module's own labelling, all metered: per pixel of the halo'd rect the `Byte` state mask (1) and the queue of one component's pixel indices as `int32` (4), 5 bytes; no backend buffer | the two vectors' allocator blocks |
| `pixel.bilateral_filter` | the plane as doubles and the tile's values | the allocator's overhead on those buffers |
| `pixel.canny` | the edge and suppression maps, the derivatives of every row, the one stack of edge pixels and the backend's magnitude and Sobel rows, all from the backend's single stripe of rows | the kernel-sized parts of the magnitude rows and of Sobel's filter, the kernels and bookkeeping, whatever the tile |
| `pixel.morph_erode`, `pixel.morph_dilate`, `pixel.morph_open`, `pixel.morph_close` | the larger of the float path's two copies of the plane and the integer path's ring buffer, rows and the backend's destination | the larger of the float path's element offsets and the integer path's filter engine (grows with the element's size) |
| `segment.connected_components` | 192: the union-find parents, the traced rings, the region table and the objects emitted inside the call (the tile filter's and the finisher's copies included), one intensity partial per object and measured plane for at most three measured planes; with `PlaneMean` selected, 96 more, one more partial (48) per object and input plane, up to four, at most N / 2 objects | 16384: one object's record and its finished copy with every measurement, and the small arrays of a tile with few objects |
| `segment.local_maxima` | 14 per pixel of the halo'd tile (`minimumDistancePx` on every side): plane 0 as doubles (8), the first pixel of each row window (4) and one sliding window as long as the longer side (at most 4 / 3), all freed before emission; the maxima are marked in the output plane, so their number and `PlaneMean` add nothing. The meter measures at most 12.5 per halo'd pixel (MSVC) | 16384: one object's record and its finished copy; the meter measures at most 4.3 KiB |
| `segment.contours` | 264: as connected components, without partials, but regions of different values touch side by side, so the traced arrays and a join key per region can reach one per pixel | 4096, and 4 bytes per character of `valueMeasurement` |
| `measure.intensity` | 152 per pixel of the halo'd tile (`maximumObjectSizePx` + 1 on every side): the map of the owned objects' statistics and bounding boxes, in the worst case of one object per pixel, a node of 104 and 48 for the buckets while they are rehashed; the planes are measured one after the other in the same map, so their number does not count | 1792 for the empty map and the seven measurement names (512, and ten strings of 128), and 20 per byte of the prefix |
| `measure.texture` | 114 per pixel of the halo'd tile (`maximumObjectSizePx` + 1 on every side): the map of the owned objects with their bounding boxes, in the worst case of one object per pixel, a node of 64 and 48 for the buckets while they are rehashed, and the grey level of each pixel of the measured object's box, 2 with the vector's growth; the column sums of `LocalStdDev` fit in what the map frees after its last rehash. The planes are measured one after the other in the same map and buffers, so their number does not count. The meter measures at most 108 per halo'd pixel (MSVC) | 512 + (13*D* + 16) · (216 + 2*P*) + 40*L* + 32*L*², for *D* distances, a prefix of *P* bytes with its dot and *L* levels: the empty map, the measurement names of a plane and the list of figures, the marginal, sum and difference vectors and the histogram, and the four co-occurrence matrices; 9144 with the default parameters |
| `measure.spots` | 141 per pixel of the halo'd tile (`maximumObjectSizePx` + 1 + `minimumDistancePx` + ⌈3 · `sigmaMaxPx`⌉ on every side): the response (8) and the two passes' values (16) as doubles, the first pixel of each row window (4) and the sliding window (1), and the map of the owned objects, in the worst case of one object per pixel, a node of 80 and 32 for the buckets; the 16 more the buckets take while they are rehashed are freed before any buffer is allocated. On top come the separable filter's row and ring for the largest kernel, ⌈8 · (*b* + 1) / *b*⌉ for its side *b*, and 8 for each plane `ratios` names, whose counts are kept to the last plane. The planes are measured one after the other in the same map and buffers, so their number does not count. The meter measures at most 153.1 per halo'd pixel of 175 declared (MSVC; 10,917,041 bytes), with the narrowest halo, a size and a distance of 1 and a sigma of 0.5, a 257-pixel tile, every pixel an object of its own and three planes in `ratios`; at a size of 256, a distance of 16 and sigmas 2 to 8 it measures 37.8 of 174 (27,346,088 bytes), as the tile owns less of the halo'd rect | 1792 for the empty map, the measurement names and the allocator's overhead on eight buffers, and 12 per byte of the prefix with its dot |
| `pixel.texture` | 8 per pixel of the halo'd tile (`windowPx` / 2 on every side): the grey level and the pattern bin of each pixel, a byte each, and the sums of the window's columns, 24 bytes for each of `windowPx` columns where the halo'd tile has at least `windowPx`² pixels; for a window of 3 over a tile of one pixel the columns take 18 bytes more than that, which the 1024 per tile cover | 32*D*·*L*² + 416*D* + 8 · (*L* + 10) + 1024, for *D* distances and *L* levels: the four co-occurrence matrices and the thirteen statistics in four directions of each distance, the histograms of the levels and of the pattern bins, the scratch of the statistics (about 32*L*, in the slack), and the allocator's overhead; 3632 with the default parameters. The meter measures at most 528,076 of 1,049,040 declared bytes in all, at 64 levels, a window of 63, seven distances and a tile of 64 (MSVC) |
| `segment.watershed` | 288 per pixel of the halo'd tile: plane 0 as doubles, each pixel's seed and the flood's queue, then the labelling, tracing and emission of contours with three measured planes. With `"Drop"` the halo is 4 · spacing + 1 rather than 2 · spacing + 1, so the declared working set per tile grows with that halo'd area, up to about four times at a large spacing; the per-pixel figure still holds, since only the flood scales with the halo'd area and a pixel is queued at most once at a time (measured peak 234.6 bytes per halo'd pixel in Drop, 248.6 in Fail). With `PlaneMean` selected, 192 more: one more partial (48) per basin and input plane, up to four, every tile pixel its own basin at worst | 16384 |
| `segment.tissue_detect` | 200 per pixel of the halo'd tile: the closing's two distance maps, then one label per tile pixel and the tracing and emission of the regions; fluorescence adds nothing, the mask being computed straight into the same buffer | 4096; with Triangle, 4096 + 2 · 65536 · 8 + 2 · 64 (the histogram's 65536 bins of 8 bytes and the allocator's overhead on them, counted twice: `accumulate()` keeps no local copy, so the second is a deliberate, conservative margin, which also covers `finalizeAccumulation()`'s reduced copy of a stepped `UInt16` histogram, at most 32768 bins). A Triangle instance's accumulated state, whatever the input type, is 65536 · 8 + 64 bytes of histogram, the instance, and 4096 + 128 · 4 + 64 bytes of bookkeeping; brightfield and Fixed instances declare 0 accumulated state and need no global context |
| `segment.multiresolution` | 352 per pixel of the halo'd tile, in two phases. Seeding, freed before labelling: with `"InternalWatershed"` the gradient, the bands' integer copies (freed once the gradient is taken), the lattice seeds and their keys, each pixel's seed and best path cost, and the ball's scratch block and heap; with `"AuxiliaryRaster"` each pixel's seed, the keys and the key index. Then, as for `segment.watershed`, the labelling, tracing and emission of the regions, with every band measured, up to four: 336 per tile pixel analytically. The meter measures at most 330 per halo'd pixel at four planes, on one-pixel cells. With `PlaneMean` selected, 192 more, as for `segment.watershed` | 16384: one object being emitted, its record and the finisher's copy, and the small arrays of a tile with few seeds; a whole call on a 6 × 6 tile with four planes measures at most 11983, the graph `accumulate()` builds included |
| `segment.refine_objects` | 328 per pixel of the halo'd tile (`maximumObjectSizePx` plus the largest action chain's halo on every side): the tracer, flood and emission as `segment.watershed` declares them (288), the emitted entries (32 with the vector's slack) and their provenance tags (8), the grouping of the raw objects' parts being freed before tracing. With `PlaneMean` selected, 192 more, as for `segment.watershed`. The meter measures at most 287 per halo'd pixel (302 per tile pixel, MSVC) on non-merging adversarial inputs at `maximumObjectSizePx` 3, every pixel its own object with three measured planes, at most 425 with `"Area,PlaneMean"` and 100 with every object removed. On merging inputs it measures at most 238 per halo'd pixel (every pixel an object, all in one group, `maximumObjectSizePx` 4, a 257-pixel tile), 1.4 times under the per-tile declaration | 16384, plus, when an action has a chain, one block at a time: (*S* + 2*h*)² pixels × 320 bytes (the input planes at the widest type, the chain's label plane and the pieces' labels, and the larger of the absorption's and the neck test's scratch), plus (*S* + 4*h*)² pixels × the chain's per-pixel figure, plus the chain's `workingSetBytesPerCall()` once, for *S* = `maximumObjectSizePx` and *h* the largest action chain's halo (below); plus, when the largest merge distance *D* is above 0, (*S* + 2*D* + 4)² × 49 for the one bridge being marked. Merge-and-split inputs measure 7 to 39 times under the declaration, the slack being the chain's block |
| `segment.expand_cells` | 509 per pixel of the halo'd tile (`2 · maximumNucleusSizePx + 2 · radiusPx` on every side), itemised in `kBytesPerPixel`: the nuclei's boxes in a hash map (96), the tracing and emission as `segment.watershed` declares them (288), per region its chosen flag, tag and cell index (13), and the two compartments' sums per cell, at most one per tile pixel (2 × 56). The growth's own arrays (27) are freed before tracing and so are not in the peak. Those of `"Propagation"` growth are 46: the copy of plane 0 (8), the heap's entries (16) and places (4), the settled flags (1), the seed copy (8), the blocked flags (1) and the labels (8); they are freed at the same point, but for the labels, and lie far below the 413 of tracing and emission, so the declaration is the same for both. `PlaneMean` adds nothing: the compartment means come from those sums. Nor does a membrane width, whose sums and sectors are kept for one cell at a time; the inputs with a membrane peak at 117. The meter measures at most 456.3 per halo'd pixel (MSVC) on adversarial inputs, every pixel a nucleus of its own with three measured planes in a 257-pixel tile; 361 with one plane, 231 on one-pixel nuclei on a checkerboard, and under 46 on long thin cells. The figure is declared per halo'd pixel and so bounds tile concurrency and the memory budget: at `radiusPx` 10 and `maximumNucleusSizePx` 120 with 256-pixel tiles the halo'd side is 776 pixels, about 306 MB declared per tile, dominated by numerous tiny cells | 16384, and with `membraneWidthPx` W 8 · (2W + 1)² more for the offsets of the band's disc (33800 at W = 32) |

The catalog's parameter-free figures for `segment.tissue_detect` (`accumulatedStateBytes`, `workingSetBytesPerTile`, the supported types and the plane count) describe the default, brightfield operation; a run uses the figures of its own instance. Those of `segment.multiresolution` describe the default bag, whose seed scale of 0 is not yet derived: the factory evaluates `accumulatedStateBytesOver()` at a seed scale of 1, the most seeds a level can hold.

**The backend's share is bounded from its source.** OpenCV allocates part of
its memory through its own allocator, which no test in this module can count.
An operation that calls OpenCV — the median's `Byte` path, Canny, the integer
morphology path — declares OpenCV's internal buffers analytically, from the
OpenCV 4.14 source, and cites the file and function beside the declaration.
OpenCV runs on the calling thread (6.4), so the figures are those of its
sequential paths: one stripe of rows in `cv::Canny`, and no per-thread tiles
in the filter engine behind Sobel and morphology. No figure depends on the
host's core count. The figures are read once, before a run.

**The module's own allocations are measured.** A separate test executable,
which compiles the pipeline and algorithm code in rather than linking the
engine library, replaces the global `operator new` and `operator delete` with a
counting pair that keeps per-thread live and peak bytes while a meter is
active, counting the meter's own thread only. For every built-in, at
representative and upper-limit parameters and on the types it supports, a test
applies one call under the meter and asserts that the measured peak is at most
the halo'd rect's area × the per-pixel figure + the per-call figure. For the
OpenCV paths the analytic OpenCV share is subtracted from the declaration
before the comparison, so the test proves the module's own memory, and the
OpenCV share stays documented rather than measured. OpenCV allocates on the
calling thread alone, so the meter sees everything it takes through
`operator new`. A further test bounds Canny's declaration from above as well:
at a 1024-pixel tile with the default parameters, on an input dense with
edges, it is at most three times the measured peak plus the OpenCV share.
A segmentation operation's objects are filtered, normalised and finished
inside its `apply()` call (`05-pipeline.md` 5.1, 5.5), so the copies the tile
filter and the finisher make count toward its figures, and the meter, which
for these operations also compiles in the core library, sees them. Its tests
apply each segmenter to adversarial inputs — checkerboards, a hole at every
other pixel, every pixel its own label or basin — as well as representative
ones. Further
tests refuse a run whose working set does not fit the ceiling (a bilateral
filter on a large tile, Otsu with a very large bin count) and bound Otsu over
many channels.

The working sets are per call. What a global-context operation's instance holds
between calls is its accumulated state, declared separately with
`accumulatedStateBytes(planeCount)` (5.1). Otsu's is, per plane, one histogram
of 8 bytes per bin (the largest per-value histogram of 65,536 bins when there is
no range), the allocator's overhead on its bin array and a fixed bookkeeping
share for the channel's map node, its `Histogram64` and that histogram's state;
plus the instance's own object, its parameter bag and its control block. A tile
of `planeCount` planes has at most that many channels, and combining adds a
channel only when it is new, so the figure bounds a per-tile instance after
`accumulate()` and the run's instance after `combine()` alike. The pipeline
reserves it for the run's instance and for the per-tile instances the fold may
hold, and refuses a run whose tile, states and one more instance do not fit the
ceiling (5.5, 5.8, 5.9). A test measures the instances' live bytes under the
meter against the declaration, for a `Byte`, a `UInt16` and a ranged `Float32`
input.

`segment.multiresolution`'s state is a region graph, one node per seed, and the
seeds grow with the level, so it declares that growth through
`accumulatedStateBytesOver(levelPixels, planeCount)` (5.1): `seedsIn(levelPixels)`
× 512 bytes, where `seedsIn(A)` is (⌈√A⌉ / `seedScalePx` + 2)², the division an
integer one and the + 2 covering partial cells on either side, whatever the
shape. With `"AuxiliaryRaster"` it declares twice per seed, since a supplied
partition is let through at up to twice the lattice's density (6.7).
`accumulatedStateBytes` is a fixed 4096: the instance, its bag and measurement
plan, and the graph's empty containers, which the meter measures at 2076 bytes
(MSVC). The 512 bytes per seed are its node (120 bytes; 180 when the node vector
has just grown by half under MSVC, 240 when it has doubled under libstdc++ and
libc++), its index entry (up to 64 with its share of the buckets) and its share
of the edges: the seeds' adjacency through shared pixel sides is planar, so at
most three edges per node of up to 64 bytes each. That is at most 436 bytes
under MSVC and 496 under doubling; the meter measures 347, 362 and 392 bytes per
seed at seed scales 2, 8 and 32, over the exact lattice of a 1028 × 1028 level
combined from 16 tiles of 257 pixels on texture. The margin also absorbs
`seedsIn()`'s blindness to shape, which counts fewer seeds over the sum of the
grid's adjacent halo'd tiles than their lattices hold. A supplied partition
whose keys appear in disconnected places need not be planar, up to two edges
per pixel, so `accumulate()` refuses a tile whose edges exceed three per
declared seed, the planar bound the 512 bytes assume.

## 6.3 Colour and stains — `algorithm/pixel/colour.hpp`

```cpp
enum class ColourSpace : int32_t { Rgb, Grey, Hsv, Lab };

/// pixel.colour_convert — Joint, requires uniform types, halo none.
OperationPtr makeColourConvert(ColourSpace from, ColourSpace to);

class StainVectors {
public:
    StainVectors();
    StainVectors(const StainVectors&);
    StainVectors(StainVectors&&) noexcept;
    StainVectors& operator=(const StainVectors&);
    StainVectors& operator=(StainVectors&&) noexcept;
    ~StainVectors();
    static StainVectors hematoxylinEosin() noexcept;
    static StainVectors hematoxylinDab() noexcept;

    int32_t count() const noexcept;
    void    setVector(int32_t index, double r, double g, double b);
    void    getVector(int32_t index, double& r, double& g, double& b) const;
    const char* stainName(int32_t index) const;
    void    setStainName(int32_t index, const char*);
};

/// pixel.stain_deconvolution — Joint, requires uniform types, halo none.
OperationPtr makeStainDeconvolution(const StainVectors&);
```

**Requirements:** UR-PIX-1, UR-PIX-2, UR-IMG-7, UR-ALG-3.

Both are `Joint` — they consume the selected channels together — and both
declare `requiresUniformTypes() == true`, so a selection mixing `Byte` and
`Float32` fails with an error naming the operation and both channels rather
than silently misinterpreting them (UR-ALG-3).

**RGB is inferred from the channels, and checked when the operation runs.**
Input that is to be read as RGB — `makeColourConvert` with `from == Rgb`, and
every `pixel.stain_deconvolution` — must be exactly three planes, each `Byte`,
whose `planeSourceChannel()` values are 0, 1 and 2 in that order. Fewer or more
planes throw `ChannelArityError`; another type or another channel order throws
`InvalidArgumentError`. The message names the operation, states the
requirement ("needs channels 0, 1, 2 as RGB, Byte") and lists the channels
found with their types, never a pixel value. Within a run the failure is
reported as every tile failure is: a `TileError` naming the operation, with the
message as its `cause()`.

An earlier draft had the factory throw when the scene's metadata did not state
that the selected channels were RGB. That cannot be built: an operation never
sees the scene — the factory has no scene, and `apply()` sees only planes — and
SlideIO's scene carries no "channels are RGB" flag to consult. Three `Byte`
channels in the order 0, 1, 2 is how SlideIO presents an RGB brightfield
scene, so the check is made on that shape, at the one point where the
planes and their source channels are known. A selection that reorders,
subsets or extends the channels is refused rather than interpreted, which is
what UR-IMG-7 asks of an operation that gives channels a meaning.

**A `UInt16` scene is refused before any tile runs.** `pixel.colour_convert`
declares `Byte` and `Float32` and `pixel.stain_deconvolution` declares `Byte`,
so the pipeline's validation rejects a `UInt16` selection with
`UnsupportedDataTypeError` naming the operation, which is earlier than the RGB
check and says the same thing (UR-IMG-11).

**Colour conversion.** Every pair converts through RGB, in double precision,
and writes `Float32`: one plane for `Grey`, else three. The units are fixed:

| Space | Planes | Units |
|---|---|---|
| `Rgb` | 3 | 0 to 255. As input: `Byte`, channels 0, 1, 2 as above |
| `Grey` | 1 | 0 to 255. From RGB, ITU-R BT.601 luma 0.299 R + 0.587 G + 0.114 B; to RGB, the value replicated. As input: `Byte` or `Float32` |
| `Hsv` | 3 | Hexcone model: H in degrees [0, 360), 0 when S is 0; S and V in [0, 1]. As input: `Float32` |
| `Lab` | 3 | CIE 1976 L\*a\*b\*, D65 white (0.95047, 1, 1.08883), L\* in [0, 100]. As input: `Float32` |

Lab goes through linear sRGB per IEC 61966-2-1, with its linearisation, and the
sRGB-to-XYZ matrix derived from that standard's primaries and the D65 white
point to seven digits (0.4124564, 0.3575761, 0.1804375, …), whose rows sum to the
white point. The four-digit matrix often quoted misses the published Lab
values by about 8 × 10⁻³, which the seven-digit form does not. An input of the
wrong plane count or type for its source space throws `ChannelArityError` or
`UnsupportedDataTypeError` naming the operation. The output is never clamped:
an out-of-gamut Lab or HSV input gives RGB outside 0 to 255. A pixel with a NaN
in any input component is NaN in every output component, whatever the pair.

Because RGB output is `Float32` and RGB input must be `Byte`, an `X → Rgb`
conversion cannot feed an `Rgb → Y` conversion; a chain wanting `X → Y` uses
that pair directly, which converts through RGB internally and loses nothing.
Writing RGB back as `Byte` would round and clamp, which UR-IMG-11 forbids an
operation to do silently; `pixel.convert_type` does it when asked.

**Stain vectors.** `StainVectors` is pimpl'd, with the full copy and move set
of C-2. It holds **at most three stains**. `setVector(index, …)` takes an index
from 0 to `count()`, where `count()` appends a stain; any other index, a fourth
stain, a negative, NaN or infinite component, or three zero components throws
`InvalidArgumentError` and leaves the object unchanged. Vectors are stored as
given, so `getVector` returns what `setVector` received, and are normalised to
unit length where they are used. `getVector`, `stainName` and `setStainName`
with an index out of range throw `InvalidArgumentError`, as does `setStainName`
with a null name. A stain's name is `""` until set, and the pointer `stainName`
returns is valid until the next non-const call. The built-in pairs are those of
Ruifrok and Johnston (2001): hematoxylin (0.650, 0.704, 0.286) with eosin
(0.072, 0.990, 0.105), and hematoxylin with DAB (0.268, 0.570, 0.776), named
`"Hematoxylin"`, `"Eosin"` and `"DAB"`.

**Stain deconvolution** is colour deconvolution after Ruifrok and Johnston.
Per pixel, each channel's optical density is OD = −log₁₀(max(I, 1) / 255), so a
sample of 0 reads as 1 and white is no stain. The unit stain vectors are the
rows of a 3 × 3 matrix M; with two stains the third row is the unit cross
product of the first two, whose amount is computed but not written. The stain
amounts are OD · M⁻¹ in double precision, written as one `Float32` plane per
stain in stain order. The factory throws `InvalidArgumentError` for fewer than
two stains, or when M's determinant is below 10⁻⁶ in magnitude, that is when
the vectors are linearly dependent.

Deconvolution output is `Float32` per stain, and it reaches a consumer
losslessly. Open question 3 asked whether that fits SlideIO's `Scene`
channel-type model and is now closed: the model always carried floats, but was
unreachable from outside the tree, so SlideIO gains a public extension seam —
`ISceneSource`, `SceneMetadata`, `makeScene` — which `slideio-processor`
implements. `SceneMetadata` carries a `DataType` per channel, so a scene mixing
`Byte` input with `Float32` stain planes declares the mix truthfully.

What a caller must expect is one read per type group rather than one read for
all channels: `cv::Mat` holds a single depth for every channel it carries, so
no block can span `Byte` and `Float32`. That is a property of every SlideIO
scene rather than of a computed one, nothing is lost by it, and `BlockView` is
planar with a `DataType` per plane for exactly this reason (`01-core.md` 1.8).

## 6.4 Filters and morphology — `algorithm/pixel/filter.hpp`

```cpp
enum class BorderMode : int32_t { Reflect, Replicate, Constant };

/// All PerChannel but makeBlobResponse, which is Joint. Halo derives from kernel size.
OperationPtr makeGaussianBlur(double sigma, int32_t kernelSize);
OperationPtr makeMedianBlur(int32_t kernelSize);
OperationPtr makeDistanceTransform(int32_t maximumDistancePx);
OperationPtr makeFillHoles(int32_t maximumHoleSizePx,
                           int64_t maximumHoleAreaPx = 0); // 0: no area limit
OperationPtr makeRemoveLargeObjects(int32_t maximumObjectSizePx);
OperationPtr makeSobel(int32_t dx, int32_t dy, int32_t kernelSize);
OperationPtr makeScharr(int32_t dx, int32_t dy);
OperationPtr makeLaplacian(int32_t kernelSize);
enum class BlobPolarity : int32_t { Bright, Dark };
OperationPtr makeBlobResponse(double sigmaMinPx, double sigmaMaxPx,
                              int32_t scales, BlobPolarity polarity);
OperationPtr makeCanny(double lowThreshold, double highThreshold,
                       int32_t apertureSize);
OperationPtr makeBilateralFilter(int32_t diameter,
                                 double sigmaColour, double sigmaSpace);

enum class StructuringShape : int32_t { Rectangle, Ellipse, Cross };

class StructuringElement {
public:
    StructuringElement(StructuringShape, int32_t width, int32_t height);
    StructuringElement(const StructuringElement&);
    StructuringElement(StructuringElement&&) noexcept;
    StructuringElement& operator=(const StructuringElement&);
    StructuringElement& operator=(StructuringElement&&) noexcept;
    ~StructuringElement();
    static StructuringElement custom(const uint8_t* mask,
                                     int32_t width, int32_t height);
    int32_t width() const noexcept;
    int32_t height() const noexcept;
};

/// All PerChannel. Halo derives from the structuring element.
OperationPtr makeErode(const StructuringElement&, int32_t iterations);
OperationPtr makeDilate(const StructuringElement&, int32_t iterations);
OperationPtr makeOpen(const StructuringElement&, int32_t iterations);
OperationPtr makeClose(const StructuringElement&, int32_t iterations);
```

**Requirements:** UR-PIX-3, UR-PIX-4, UR-EXT-3, UR-QA-2, UR-IMG-11, UR-ALG-6,
UR-ALG-8, UR-SEG-11.

Every one of these is a neighbourhood operation whose halo derives from its
parameters, and the framework supplies exactly the declared border context so
results are correct at tile seams; pixels beyond the level read as zero. Each
must produce whole-slide output matching a single-tile reference computation
on an image small enough to process in one tile (UR-QA-2) — the acceptance
criterion for both UR-PIX-3 and UR-PIX-4.

**Who computes what.** "Matching" is read as bitwise, and that decides where
OpenCV may be used. An operation that forms new values from sums — Gaussian,
Sobel, Scharr, Laplacian and bilateral — runs on the module's own kernels for
every type, because OpenCV's filters vectorise and may group a sum differently
depending on where a pixel falls in the buffer, so a pixel's value could depend
on its column within the tile. An operation that only selects an existing
value can use OpenCV wherever OpenCV's selection is exact: the median of `Byte`
(`cv::medianBlur`), erode, dilate, open and close of `Byte`, `UInt16` and
`Int16` (`cv::erode`, `cv::dilate`, `cv::morphologyEx`). Canny of `Byte` also
goes to OpenCV (`cv::Canny`): its gradients of `Byte` input are exact integers
and its output is a decision per pixel, so no sum is grouped differently from
one column to another. The median of every other type is the module's own exact order
statistic, so it agrees with OpenCV wherever both apply. OpenCV is called on a
`cv::Mat` header over the plane's own memory and row stride, made by the
private `detail::planeAsMat`, with no copy; it filters the whole halo'd plane,
and only the tile, whose windows lie wholly inside that plane, is copied out,
so OpenCV's own border rule never reaches an output pixel.

**OpenCV runs single-threaded.** The engine links its own OpenCV privately
and makes it sequential (`cv::setNumThreads(0)`, once per process, through the
private `detail::useSequentialOpenCv`) at the start of each `apply()` of an
operation that calls it: Canny, the four morphology operations and the median.
Never when an operation is built: the built-in factories build a default
operation while the library loads (6.1), when OpenCV's own statics may not
exist yet. The pipeline's tile
workers (5.5) are then the only parallelism: OpenCV's threads would
oversubscribe the cores those workers already occupy, make Canny's and
morphology's working sets depend on the host's core count, and allocate where
the memory accounting cannot see. A lazy read of a single tile is therefore not
parallelised inside OpenCV either. No result depends on the thread count: a
lazy read after an eager run on the same engine gives the same bits.

**Float morphology is the module's own.** Erode, dilate, open and close of
`Float32` and `Float64` do not go to OpenCV, although OpenCV accepts those
types: its vectorised minimum and maximum treat a NaN differently from its
scalar code for the last columns of a row, so the same window gave different
results in different columns, and the tiled output depended on where the
tiles fell. The module's own pass visits the element's set pixels in one fixed
order, row by row from the top and left to right; a NaN anywhere in the window
makes the result NaN, and between −0 and +0, which compare equal, the first met
is kept. On NaN-free input it equals OpenCV's result.

**Output types.** No operation here rounds or saturates silently (UR-IMG-11).
Gaussian, bilateral, Sobel, Scharr, Laplacian and `pixel.blob_response` compute
in `double` and write `Float32` for every input type except `Float64`, which
writes `Float64`; an integer image smoothed or differentiated has fractional and
negative values, and writing them back into the input type would lose them. A
`Float32` result is the double rounded to nearest. Median, erode, dilate, open and close write
the input type: they select existing samples and create no value. Canny writes
`Byte`, 255 on an edge and 0 elsewhere.

**Supported types.** The summing operations accept every type except `Int64`
and `UInt64`, whose samples do not all fit a `double` exactly. The median
accepts all eleven types; it compares integers exactly, puts NaN above every
number, and copies the selected sample's bytes, so a `Float16` or a NaN keeps
its bit pattern. Morphology accepts `Byte`, `UInt16`, `Int16`, `Float32` and
`Float64`, the types `cv::erode` and `cv::dilate` accept. Canny accepts `Byte`.
Another type is refused before any tile runs, with
`UnsupportedDataTypeError` naming the operation.

**Fixed-order evaluation.** The Gaussian, Sobel, Scharr, Laplacian and
`pixel.blob_response`, and `pixel.threshold_adaptive` (6.5), share one private
separable evaluator. For each output pixel it forms each window row's weighted sum left to right with
the horizontal kernel, then weights the column of those row sums top to bottom
with the vertical kernel, in `double`. Row sums may be shared between the
pixels of a tile, but each is a function of its own row's samples alone, so
every value is exactly what the per-pixel order gives and does not depend on
the tiling. The Laplacian is two such passes, d²/dx² and d²/dy², added per
pixel with the x term first. The evaluator's centre-subtracting mode, which the
blob response's second-derivative passes use, subtracts the centre sample inside
each weighted sum, in the same order. The bilateral filter sums over its disc in
its own fixed order, row by row and left to right. The algorithm library and its tests
are compiled with `-ffp-contract=off` on GCC and Clang, and MSVC's default
`/fp:precise` does not contract, so a multiply and an add are never fused into
one rounding in one place and kept apart in another.

**Non-finite samples in the sums.** In the Gaussian, Sobel, Scharr, Laplacian
and `pixel.blob_response` a NaN in a pixel's window makes it NaN; an infinity
makes it +∞ or −∞, or NaN where it meets a zero coefficient or an infinity of
the opposite sign, or, in the centre-subtracting mode, is itself the centre
sample. They are plain weighted sums, and nothing is skipped. The bilateral
filter, whose rule differs, is described below.

**Kernels, sizes and halos.** Every halo is the same on all four sides except
morphology's, which follows the element's two axes.

- **Gaussian.** Weights exp(−d²/2σ²) for d from −`kernelSize`/2 to
  `kernelSize`/2, normalised to sum 1, the same kernel along both axes.
  `kernelSize` 0 derives 2·⌈3·`sigma`⌉ + 1, at most 1025, and size 1 leaves
  every sample unchanged apart from the conversion to the output type. Halo
  `kernelSize`/2 of the size used. `sigma` is at least 10⁻⁶: below that
  2σ² can underflow to 0 and every weight become 0/0, while at it every
  off-centre weight is already 0, so nothing smaller is needed.
- **Sobel.** The separable, unnormalised coefficients OpenCV's `Sobel` uses,
  taken from `cv::getDerivKernels(dx, dy, kernelSize, false, CV_64F)` when the
  operation is built. Size 1 differentiates with a 3-tap kernel along the
  derivative's axis and does not smooth across it. Halo max(1, `kernelSize`/2).
- **Scharr.** The 3 × 3 coefficients [3 10 3] × [−1 0 1], from
  `cv::getDerivKernels` with `FILTER_SCHARR`. Halo 1.
- **Laplacian.** Size 1 is the 3 × 3 kernel [[0, 1, 0], [1, −4, 1], [0, 1, 0]],
  the sum of the second differences [1, −2, 1] in x and in y; a larger size is
  d²/dx² + d²/dy² from the Sobel second-derivative coefficients of that size.
  Halo max(1, `kernelSize`/2).
- **Median.** The middle value of the sorted `kernelSize` × `kernelSize`
  window. The window is gathered in the same row-major order for every pixel,
  so the choice among equal keys (signed zeros, NaNs) does not depend on the
  tiling. Halo `kernelSize`/2.
- **Bilateral.** The weighted mean over the disc of radius `diameter`/2, a
  sample at distance d with value v weighing
  exp(−d²/2σs²)·exp(−(v − c)²/2σc²), c the centre sample, on the sample values
  as read. A centre that is not finite (NaN, +∞ or −∞) is written unchanged,
  and a neighbour that is not finite is skipped, contributing to neither sum:
  otherwise one NaN or infinity would turn every finite pixel within the
  radius into NaN, which no caller asking for edge-preserving smoothing wants.
  `sigmaColour` and `sigmaSpace` are at least 10⁻⁶, for the Gaussian's
  reason. Halo `diameter`/2.
- **Morphology.** r = `elementWidth`/2 horizontally and `elementHeight`/2
  vertically. Erode and dilate take the minimum or maximum over the element's
  set pixels `iterations` times, halo `iterations`·r per axis. Open erodes
  `iterations` times then dilates `iterations` times, and close does the
  reverse, as OpenCV's `morphologyEx` does, halo 2·`iterations`·r per axis.
  Because pixels beyond the level read as zero, an erosion reaching the
  level's edge pulls it to zero.
- **Canny.** Sobel gradients of aperture `apertureSize`, the L1 magnitude
  (`L2gradient = false`), non-maximum suppression and hysteresis, as
  `cv::Canny` computes them. Halo `apertureSize`/2 + 1 + 32 (34, 35 or 36): the
  gradient and the suppression need `apertureSize`/2 + 1, and the 32 is the
  reach declared for hysteresis, below. OpenCV converts each threshold to
  `int`, which is undefined beyond `int`'s range, so a threshold above 10⁷ is
  passed to it as 10⁷: that, and 10⁷/16 at aperture 7, already exceeds every
  L1 magnitude of two 16-bit gradients, so the result is unchanged. The
  parameters keep the value given.

**The structuring element.** `StructuringElement` is pimpl'd with the full copy
and move set of C-2. Width and height are odd, from 1 to 255, and the anchor is
the centre: the set pixel in column i and row j covers the sample at offset
(i − width/2, j − height/2). The three shapes are drawn as
`cv::getStructuringElement` draws `MORPH_RECT`, `MORPH_ELLIPSE` and
`MORPH_CROSS`. `custom(mask, width, height)` copies width · height bytes, row by
row from the top, a non-zero byte being a set pixel; the mask must be non-null
and have at least one set pixel. A moved-from element's `width()` and
`height()` return 0, and a factory refuses it (6.2). The operation copies the
element, and its bag records it as `shape`, `elementWidth`, `elementHeight`
and, for a custom element only, `elementMask`, so the name path rebuilds the
same element. `iterations` runs from 1 to 64.

**`BorderMode` is declared and not yet taken.** No factory in this version
takes a `BorderMode`: the framework supplies each operation's border context,
and pixels beyond the level read as zero, as with `Constant` and a value of 0.
The enumeration is declared as above so a later version can expose the choice
without changing the header's other declarations, and its documentation says
so.

**`makeCanny` is the exception to exactness, and it is declared rather than
discovered.** Canny's final stage is edge tracking by hysteresis: a weak edge
is kept when it is connected, along a chain of any length, to a strong one.
Connectivity of unbounded reach is not a neighbourhood property, so no fixed
halo makes it exact — a weak chain whose strong seed lies further away than
the halo is dropped where single-tile processing would have kept it.

The halo is therefore a **stated bound on the approximation**, not a guarantee
of equality. The gradient and suppression of every tile pixel lie wholly
inside the halo'd plane; the further 32 pixels are the reach hysteresis is
allowed. The operation reports that bound through its complexity note
(UR-ALG-8), which reads exactly: *"O(n) in the number of pixels; equals
single-tile Canny wherever every weak edge chain reaches a strong edge within
32 pixels, and may drop or keep weak edges beyond that reach"*. Tiling can
change a weak chain beyond that reach either way. A tile may lack the chain's
strong seed and drop it. And OpenCV computes its Sobel gradients with
`BORDER_REPLICATE` inside the halo'd plane, so in the outer
`apertureSize`/2 + 1 rows and columns of the halo a pixel can get a gradient
the whole level would not give it, become a strong seed the level does not
have, and keep a weak chain one tile covering the level drops. The tile
pixels themselves, whose gradients lie wholly inside the plane, are never
seeds of that kind. UR-PIX-3's acceptance criterion — "whole-slide output
matches a single-tile reference" — is stated without tolerance and cannot be
met unconditionally by this one operation; that conflict stays recorded as
open question 15 in `requirements.md` and needs a requirements amendment
rather than a silent reinterpretation here.

Everything else in 6.4 and 6.5 is genuinely local. Gaussian, median, Sobel,
Scharr, Laplacian, the blob response, bilateral, the distance transform, hole filling, removal of large objects and all four morphology operations depend on a
bounded neighbourhood, so the declared halo makes them exact, and Otsu is
global by construction rather than by accident (6.5).


### Distance transform

`pixel.distance_transform` is the input `segment.watershed` needs (6.7): a
`Float32` surface that peaks at the centre of each object. A pixel is foreground
when its sample is neither 0 nor NaN, the rule the watershed uses; the output is
0 on background and, on foreground, the Euclidean distance to the centre of the
nearest background pixel, clamped at `maximumDistancePx`. Pixels beyond the level
are zero (05 §5.5) and so are background, in a tiled run and a whole-level run
alike.

**Why it is exact at any tile size.** The halo is the clamp, *H* =
`maximumDistancePx`. A tile pixel whose true distance *d* is at most *H* has its
nearest background pixel within Chebyshev distance *H*, so inside the halo'd
context, and the context gives *d*. If *d* > *H*, every background pixel in the
context is further than *H* and the output is *H*; a context with no background
at all gives *H* as well. So the output is min(*d*, *H*) at every tile size.

**How it is computed.** The module's own two-pass squared distance transform of
Felzenszwalb and Huttenlocher, in integers throughout. Pass 1 gives, per column
of the halo'd context and for each of the tile's rows, the distance to the
nearest background pixel of that column, capped at *H* + 1 (a column whose
background is further than *H* cannot give a distance of at most *H*, so the cap
changes no output). Pass 2 takes, per tile row, the lower envelope of the
parabolas (*x* − *p*)² + *g*(*p*)² over the columns with *g*(*p*) ≤ *H*; it compares
the parabolas' breakpoints by cross-multiplication in `int64`, with no division
and no floating point. Columns more than 2 *H* + 1 apart share no pixel within
*H*, so each run of columns without such a gap is an envelope of its own; that
bounds the gap between two members of an envelope by 4 *H* + 1 and keeps every
product below about 3 · 10¹², far inside `int64`. The output is the square root,
in double, of the least integer squared distance, rounded to float, or *H* when
that squared distance is at least *H*², compared as integers. Nothing depends on a
pixel's position in its context, so tiled output is bitwise equal.
OpenCV's `distanceTransform` (`DIST_MASK_PRECISE`) was the first
implementation; the final review of the branch found that OpenCV 4.14.0 computes
the breakpoints in `float`, which picks the wrong parabola for long distances in
contexts thousands of pixels wide (an error of one to three in the squared
distance, depending on the context column, so on the tiling, from a maximum of
about 1024 up), and the module took the computation over.

### Distance weight

`pixel.distance_weight` multiplies a plane by how deep inside its own
foreground each pixel lies: `out = in · min(edt(foreground(in)), maximum)`,
where `edt` is the exact Euclidean distance transform of `pixel.distance_transform`
(a pixel is foreground when its sample is neither 0 nor NaN, the distance is to
the centre of the nearest background pixel, and everything beyond the level is
background) and `maximum` is `maximumDistancePx`, 1 to 4096, default 64. A
background pixel gives 0, and so does a NaN sample, since NaN times a background
pixel's 0 would not be 0; a negative sample keeps its sign. It is PerChannel,
accepts every input type and writes `Float32`. It is the surface the spike
behind `segment.refine_objects` flooded, a density combined with depth, and
it serves a watershed in an action's chain on any plane; outside an action it is
an ordinary chain operation (6.7).

**Why it is exact at any tile size.** As for the distance transform: the halo
is the clamp, `Halo::uniform(maximumDistancePx)`, so every tile sees the same
`min(d, maximum)`, and the product is taken per pixel from the same sample.
Tiled output is bitwise equal to one tile. The working set is the distance
transform's plus one `float` per pixel (6.2).

Verified by `tests/algorithm/test_distance_weight.cpp`
(`DistanceWeight.EqualsPlaneTimesBruteForceDistance`,
`DistanceWeight.NaNGivesZeroAndNegativeKeepsItsSign`,
`DistanceWeight.TiledEqualsSingleTile`, `DistanceWeight.ParametersAndRefusals`) and,
for the declared working set, `WorkingSetFilter.DistanceWeightDeclarationBoundsTheMeasuredPeak`.

### Blob response

`pixel.blob_response` says how strongly each pixel looks like the centre of a
blob, and of what size. It is Joint: it reads plane 0, ignores the others and
writes two planes. For a scale σ the response is the scale-normalised Laplacian
of Gaussian, σ² · (g″σ(x) gσ(y) + gσ(x) g″σ(y)) applied to the plane, negated for
`polarity` `"Bright"`, so a blob of the chosen polarity has a positive maximum at
its centre. Output plane 0 is the largest response over the `scales` scales,
σₖ = `sigmaMinPx` · (`sigmaMaxPx` / `sigmaMinPx`)^(k / (`scales` − 1)); with one
scale, σ₀ = `sigmaMinPx`. Plane 1 is the σ that gave it, the smallest on a tie.
The factor σ² makes the scales comparable: a disc of radius *R* responds most at
σ = *R* / √2, and a Gaussian blob at its own standard deviation. It accepts every type but the 64-bit
integers and writes `Float32`, or `Float64` for `Float64`.

**The kernels.** Both have 2·⌈3σ⌉ + 1 samples. gσ is the Gaussian of
`pixel.gaussian_blur`, normalised to sum 1. g″σ is the sampled analytic second
derivative, (d² − σ²) / σ⁴ times the same weight, with its sum taken from the
centre weight, so it sums to zero on paper. The sum is not zero in floating
point, so the derivative pass computes Σ kᵢ (Iᵢ − I_centre): every term is 0 over
equal samples, and a constant plane gives exactly 0. Ending the kernel at 3σ and
moving its residue to the centre lowers the response a little: a Gaussian blob
of amplitude 100 and width 3 px gives 47.8 at σ = 3, where the continuous figure
is 50.

**What is not finite.** A NaN in the window of any scale makes the response NaN,
plane 1 then holding the smallest scale that saw it; an infinity can make it
infinite or NaN. Pixels beyond the level read as zero, so the level's edge
responds as it does for every filter.

**Source channels.** The framework gives output plane *j* of a Joint operation
the source channel of input plane *j*, or of the last input plane when there are
fewer. Both planes carry the channel of plane 0 when the input has one plane;
with more, plane 1 carries that of input plane 1.

**Why it is exact at any tile size.** The halo is ⌈3 · `sigmaMaxPx`⌉, the reach
of the largest kernel. Every value is computed in double from the pixel's own
window in one fixed order, and the maximum is taken per pixel over the scales in
the same order, so tiled output is bitwise equal to one tile.

Verified by `tests/algorithm/test_blob_response.cpp`
(`BlobResponse.ConstantPlaneIsExactlyZero`,
`BlobResponse.GaussianBlobPeaksAtItsOwnScale`,
`BlobResponse.DiscPeaksNearRadiusOverRootTwo`,
`BlobResponse.MatchesTheDirectTwoDimensionalSum`,
`BlobResponse.ReadsPlaneZeroAlone`, `BlobResponse.NaNGivesNaNWhereverAScaleSeesIt`,
`BlobResponse.TiledEqualsSingleTile`, `BlobResponse.FactoryEqualsNamePath`,
`BlobResponse.Refusals`) and, for the declared working set,
`WorkingSetFilter.BlobResponseDeclarationBoundsTheMeasuredPeak`.

### Hole filling

`pixel.fill_holes` closes the holes of a binary mask, the usual cleaning step
before the distance transform and the watershed. A pixel is foreground when its
sample is neither 0 nor NaN; the output is `Byte`, 255 for foreground and for
filled holes and 0 elsewhere, the convention of the thresholds. A **hole** is a
4-connected component of background (the complement of an 8-connected
foreground, the usual pair) that does not reach the level edge, whose bounding
box is at most `maximumHoleSizePx` on each side, and whose area is at most
`maximumHoleAreaPx` when that is given. A diagonal gap in a ring therefore does
not let the inside out.

**Why it is exact at any tile size.** The halo is the size bound, *S* =
`maximumHoleSizePx`. In the halo'd context, a background component that does not
touch the context's border is a whole component of the level, because it cannot
connect beyond the context without crossing that border. A component that does
touch the border is either larger than the bound or not decided here. For a tile
pixel in a hole of bounding box at most *S*, every pixel of the hole lies within
Chebyshev distance *S* - 1, so the hole lies inside the context clear of its
border and is found whole. A tile pixel in a larger background component sees it
touching the border or with a bounding box above *S*, and is not filled in
either case. Background beyond the level is zero (05 §5.5), so a region open to
the level edge joins the strip outside the level and touches the context's
border, which matches the whole-level pass. The rule is therefore exact.

**Implementation.** The module's own labelling, not OpenCV's: a breadth-first
search of each 4-connected background component of the halo'd context, over a
`Byte` state mask with one queue of `int32` indices for the component in hand,
recording its bounding box and area. A component that is enclosed and within the
bounds is marked as a hole, and the tile's rect is written from the mask. Every
buffer comes from `operator new`, so the working-set check measures all of it
(the table of 6.2): 5 bytes per pixel of the halo'd rect. The result is a set of
whole components and does not depend on the order of the search.

### Removal of large objects

`pixel.remove_large_objects` removes from a binary mask the objects wider or
higher than a declared bound, the cleaning step for a stained area too large to
be a nucleus before the distance transform and the watershed. A pixel is
foreground when its sample is neither 0 nor NaN; the output is `Byte`, 255 for a
foreground pixel whose object fits and 0 elsewhere. An **object** is an
8-connected component of foreground, the pair of `pixel.fill_holes`' 4-connected
background; it is removed when its bounding box is wider than
`maximumObjectSizePx` or higher than it. Pixels beyond the level are zero (05
§5.5), so an object cut by the level edge is measured by its pixels inside the
level. Removal takes the whole object, so a nucleus touching a large stained
area, even diagonally, is removed with it; a cut-off that merges nuclei into
large regions loses them silently, so check the threshold (for example compare
object counts with and without the step).

**Why it is exact at any tile size.** The halo is the size bound, *S* =
`maximumObjectSizePx`, as for hole filling. In the halo'd context, an object
that does not touch the context's border is a whole object of the level. One
that does touch it reaches at least the halo from a tile pixel, so its bounding
box spans more than *S* in a direction and the whole-level pass removes it too.
For a tile pixel in an object of bounding box at most *S*, every pixel of the
object lies within Chebyshev distance *S* - 1, so the object lies inside the
context clear of its border and is measured whole. The rule is therefore exact.

**Implementation.** The labelling of the hole filler with the roles swapped: a
breadth-first search of each 8-connected foreground component of the halo'd
context, over a `Byte` state mask with one queue of `int32` indices, recording
the bounding box and whether the component touches the border. Components that
touch the border or exceed the bound are cleared, and the tile's rect is written
from the mask. All of it comes from `operator new`, so the working-set check
measures it (the table of 6.2): 5 bytes per pixel of the halo'd rect. A context
of more than 2147483647 pixels cannot be labelled and fails the tile with
`InvalidArgumentError`, giving the count and asking for a smaller tile size,
as hole filling does. The halo is the size bound, so choose a tile several times
the bound: at *S* = 4096 a 512 tile's context is about 8700 pixels a side, as
for hole filling.

## 6.5 Thresholding — `algorithm/pixel/threshold.hpp`

```cpp
enum class ThresholdDirection : int32_t { Above, Below };
enum class AdaptiveMethod     : int32_t { Mean, Gaussian };

/// pixel.threshold_fixed — PerChannel, halo none.
OperationPtr makeFixedThreshold(double value, ThresholdDirection);

/// pixel.threshold_otsu — PerChannel, halo none, global context.
/// Accumulates a 64-bit histogram over the whole slide or ROI, then applies.
OperationPtr makeOtsuThreshold(ThresholdDirection);

/// pixel.threshold_multi_otsu — PerChannel, halo none, global context.
/// Otsu with `classes` (2 to 5) classes; the threshold is the last bin before
/// boundary `cut` (1 to classes - 1). Shares Otsu's two passes.
OperationPtr makeMultiOtsuThreshold(int32_t classes, int32_t cut, ThresholdDirection);

/// pixel.threshold_percentile — PerChannel, halo none, global context.
/// The smallest bin whose cumulative count reaches `percentile` percent of
/// the counted samples.
OperationPtr makePercentileThreshold(double percentile, ThresholdDirection);

/// pixel.threshold_adaptive — PerChannel, halo = blockSize/2.
OperationPtr makeAdaptiveThreshold(AdaptiveMethod, int32_t blockSize,
                                   double offset, ThresholdDirection);
```

**Requirements:** UR-PIX-5, UR-EXE-1, UR-QA-2, UR-QA-3, UR-IMG-11.

`makeOtsuThreshold` is a global-context operation, the first and the
reason `pipeline::Reduction` exists; the other is `segment.tissue_detect` in
fluorescence mode with the Triangle method (6.7), which takes the same route.
It returns `needsGlobalContext() == true`,
accumulates a `Histogram64` per tile, combines order-independently because the
bins are integers, and computes the threshold once before the apply pass.

Its acceptance criterion is that the streamed whole-slide value equals the
value computed from a full in-memory histogram of the same slide — which also
makes it the natural regression test for UR-QA-3's worker-count invariance,
since a float accumulator here would break it non-deterministically.

**Every threshold writes `Byte`: 255 for foreground, 0 for background.**
`Above` makes a sample foreground when it is **strictly greater** than the
threshold, `Below` when it is **strictly less**; a sample equal to the
threshold is background either way. A NaN sample is always background.

**Integer samples are compared exactly.** No integer sample is converted to
`double` for the comparison, so an `Int64` sample of 2⁵³ + 1 is above a
threshold of 2⁵³, although both are the same `double`. A fractional threshold
on an integer type falls between two integers (100 is below 100.5, 101 above
it). A threshold outside the type's range is not clamped into it — clamping
would make `0 > −5` false for `Byte` — but puts every sample on one side: for
`Byte`, `Above` −5 makes every sample foreground and `Below` −5 every sample
background, and 300 the reverse.

**Fixed.** `pixel.threshold_fixed` accepts every type and compares each sample
with `value`.

**Otsu, its bins.** Without a histogram range, `Byte`, `Int8`, `UInt16` and
`Int16` get one bin per value of the type, and `binCount` must not be given.
Any other type needs `histogramMinimum` and `histogramMaximum` (with `binCount`,
256 by default); without them the run fails, reported as a `TileError` whose
cause is an `InvalidArgumentError` naming the operation, the type and the two
missing keys. With a range the bins divide [minimum, maximum] evenly, as
`Histogram64` does, a sample equal to the maximum falling in the last bin; a
sample below the range counts as bin −1 and one above it as bin `binCount`.
**A ranged Otsu is reachable only by name** — `OperationCatalog::create` or
`PipelineSpec::operation` with the range keys — because the typed factory
takes only a direction, as above, and its bag then holds `direction` alone.

**Otsu, the two passes.** The first pass accumulates one 64-bit histogram per
source channel from the samples of each tile rect that the run's restriction
admits (`05-pipeline.md` 5.4, 5.5), and tiles combine by adding their
integer bins, so the result depends on neither worker count nor tile order.
Each channel's threshold bin k\* is then the smallest k in [0, binCount − 2]
maximising
w₀ · w₁ · (m₀ − m₁)² over splits whose two classes are both non-empty, the class
means taken over bin indices; when no split has two non-empty classes, k\* is
the highest non-empty bin. The second pass makes a bin above k\* foreground for
`Above`, and a bin at or below it foreground for `Below`. A channel that counted
nothing — every sample NaN or outside the restriction — is all background.

**Otsu, distinct channels.** Each source channel has one histogram, so the
planes of a tile must come from distinct source channels. A `Joint` operation
that writes several planes from one source channel gives them all that channel
— `pixel.colour_convert` from `Grey` to `Hsv` does — and Otsu after it
would otherwise pool H, S and V into one histogram. The first pass refuses
such a tile with `InvalidArgumentError` naming the operation and stating that
the source channels must be distinct, and so does the second when one call
holds such planes; a run reports it as a `TileError` naming the operation,
with that message as its `cause()`.

**Histogram thresholds, one base.** `pixel.threshold_otsu`,
`pixel.threshold_multi_otsu` and `pixel.threshold_percentile` share one internal
base class, `detail::HistogramThresholdOperation` (`src/algorithm/detail/histogram_threshold.hpp`),
which holds everything in the two passes above: the per-channel 64-bit
histograms, the masked accumulation, `combine`, the bin shape (per value or a
given range), the distinct-channel check, the working-set declarations and the
second pass. A subclass supplies only the rule that picks a channel's threshold
bin k\* from its finished histogram, whose total count is above 0, and the
parameters it adds. Everything said about Otsu's bins, passes, distinct channels
and range keys holds for the other two, with the same errors; `Above` makes a
bin above k\* foreground and `Below` a bin at or below it; a NaN sample is
background; a channel that counted nothing is all background. The bin shape is
Otsu's, so a type without per-value bins needs `histogramMinimum` and
`histogramMaximum`, and a range is reachable only by name; the typed factories
create the operation without one.

**Multi-class Otsu.** `pixel.threshold_multi_otsu` takes `classes` (2 to 5;
default 3), `cut` (1 to `classes` − 1; default `classes` − 1, the top boundary,
and when created by name without `cut` it follows `classes`) and `direction`.
It splits the bins into `classes` contiguous, non-empty classes, numbered from
one, by boundaries `b_1 < … < b_{classes−1}`, where `b_j` is the first bin of
class j + 1. The boundaries maximise Σ (Σ i · count_i)² / Σ count_i over the
classes, i the bin index: the between-class variance up to a constant. The
threshold bin is k\* = `b_cut` − 1, the last bin before boundary `cut`, that is
the last bin of class `cut`; classes 1 to `cut` are the `Below` side. A `cut`
outside 1 to `classes` − 1 is refused with `InvalidArgumentError` naming `cut`.
`classes` 2 is Otsu's own rule, the same function `pixel.threshold_otsu` calls,
so with `cut` 1 its k\* equals Otsu's bit for bit on every histogram.

For 3 to 5 classes the search is a dynamic programme over prefix sums of the
counts (exact 64-bit integers) and of the index-weighted counts, O(`classes` ·
G²) for G search groups. One function scores a class from its two prefix
differences, and both the search and the tests' brute force call it, so every
sum is formed in the same order and the result is reproducible across
platforms: the classes' scores are added right-nested, score(class 1) +
(score(class 2) + (…)). A tie means exactly equal doubles, with no tolerance,
and is broken per suffix: at each step the search keeps the smallest boundary
among those whose score of the remaining classes is exactly the largest. The
search runs over the occupied bins, from the first non-empty to the last. When
more than 1,024 bins are occupied, as on a 16-bit per-value shape whose content
spans more than that, or a large `binCount`, it runs on groups of
⌈occupied / 1024⌉ consecutive bins counted from the first non-empty bin, and a
boundary can fall only at the end of a group and maps back to that group's last
bin; the class counts and means stay over the original bin indices. The
histogram itself keeps full resolution, and with 1,024 occupied bins or fewer
nothing is grouped, so a 16-bit slide holding 8- or 12-bit content, or any
narrow content, is searched bin by bin whatever its histogram's size. When
there are fewer non-empty groups than `classes`, the search uses as many
classes as there are non-empty groups: two are Otsu's rule over the bins, and
if `cut` then exceeds the boundaries it has, k\* is the highest non-empty bin,
so `Above` makes everything background, as Otsu's single-bin rule does. The
operation's finishing step copies one channel's counts at a time and allocates
the search's working arrays, and the instance-state declaration counts both.

**Percentile.** `pixel.threshold_percentile` takes `percentile` (a finite double
from 0 to 100; default 50) and `direction`. With n samples counted in a channel,
the target count is t = min(n, max(1, ⌈percentile · n / 100⌉)) and k\* is the
smallest bin whose cumulative count is at least t. The target is computed once,
from integer counts, as ⌈percentile · n / 100⌉ with the percentile taken to one
millionth of a percent: m = round(percentile · 10^6) and t = ⌈m · n / 10^8⌉ in
int64 arithmetic, exact at every n (a finer percentile is rounded to that
resolution). Percentile 7 of 100 counts has the target 7 and percentile 32.2 of
500 counts the target 161, though in doubles 0.07 · 100 and 32.2 · 500 / 100
round past them. Percentile 0 puts k\* at the first non-empty bin and 100
at the last, so at 100 `Above` makes only samples above the histogram's range
foreground. The cut falls on a bin boundary, so every sample of bin k\* is on the
`Below` side whatever its value: with one bin per value the result is the exact
empirical quantile, and with a range it is resolved to the bin width, the
foreground share differing from 100 − `percentile` by at most the count of one
bin.

**Adaptive.** `pixel.threshold_adaptive` compares each sample with
T = W − `offset`, W the average of the `blockSize` × `blockSize` window centred
on it: for `Mean` the window sum over `blockSize`²; for `Gaussian` the
separable weights exp(−d² / 2σ²), d from −`blockSize`/2 to `blockSize`/2,
σ = 0.3 · ((`blockSize` − 1)/2 − 1) + 0.8, normalised to sum 1. Its halo is
`blockSize`/2 on every side, and window pixels beyond the level read as zero.
A NaN anywhere in the window makes the pixel background, since the window
average is then NaN. **Each pixel is computed from its own window alone**, in
double, in one fixed order — each window row's weighted sum left to right, then
the row sums top to bottom — with no running sum carried from a neighbour, so
the result is bitwise independent of the tiling (UR-QA-2). It accepts every
type except `Int64` and `UInt64`, whose window sums are not exact in double;
every other type's samples are exact in double, so its integer comparisons stay exact.

## 6.6 Type conversion, arithmetic and bound rasters

### Type conversion — `algorithm/pixel/convert.hpp`

```cpp
enum class RoundingMode   : int32_t { Nearest, TowardZero, Floor, Ceil };
enum class OverflowMode   : int32_t { Saturate, Error };

/// pixel.convert_type — PerChannel, halo none.
OperationPtr makeTypeConvert(DataType target, RoundingMode, OverflowMode);
```

**Requirements:** UR-IMG-13, UR-IMG-10, UR-IMG-11.

Conversion behaviour is explicit and documented rather than implicit, and
`OverflowMode::Error` raises rather than saturating. No operation in the catalog
silently narrows, saturates or loses precision — UR-IMG-11 forbids it, and this
is the one place a caller opts into it deliberately.

Tested at type boundaries — minimum, maximum, overflow — against the documented
behaviour (UR-IMG-13).

`pixel.convert_type` accepts every type and writes `target`. Each sample is
converted by exactly one rule, and integer samples never pass through `double`:

| Source → target | Rule |
|---|---|
| the same type | copied bit for bit |
| integer → integer | exact when in range; out of range, it overflows |
| integer → float | the nearest representable value, ties to even, rounded in integer arithmetic, so `Int64` 2⁵³ + 1 gives 2⁵³ and a `UInt64` with its top bit set rounds correctly to `Float32` and `Float64` on every compiler. A `Float16` result of magnitude 65520 or more, which would round to infinity, overflows; 65519 gives 65504 |
| float → integer | rounded by the `RoundingMode` (`Nearest` is ties to even), then out of range it overflows; NaN and ±infinity overflow |
| float → wider or equal float | exact |
| float → narrower float | the nearest representable value, ties to even; a finite value whose rounded result would be infinite overflows; NaN and ±infinity are kept |

**Overflow.** Under `OverflowMode::Saturate` an overflowing sample becomes the
target's minimum or maximum — for a float target, the largest finite value with
the sample's sign — and NaN converted to an integer type becomes 0. Under
`OverflowMode::Error` the tile fails with `InvalidArgumentError`
`"pixel.convert_type: <n> samples of <source type> do not fit <target type>"`,
counting every overflowing sample of the tile and naming no value. When planes
of several types overflow, the source types are listed in plane order, each
once (`"… 4 samples of Int16, Int32 do not fit Int8"`). The
`RoundingMode` affects only conversions to an integer type.

`Float16` is decoded exactly by the module's own binary16 routine and encoded
with rounding to nearest, ties to even, so the eleven types convert among
themselves without passing through a lossy intermediate (UR-IMG-10).

### Arithmetic on planes: `pixel.math`

Created by name only; it has no typed factory. **Requirements:** UR-PIX-10.

`pixel.math` applies one operation to every pixel of every input plane and writes
one output plane per input plane. It is Joint with no halo and accepts every
sample type, but the planes of one call must share a type; mixed planes are
refused. Planes of different types are brought together with `pixel.convert_type`
first.

| `operation` | Result for a sample x and an operand y |
|---|---|
| `Add`, `Subtract`, `Multiply` | x + y, x − y, x · y |
| `Divide` | x / y; 0 where y is 0 |
| `Minimum`, `Maximum` | the smaller, the larger of x and y |
| `Invert` | the type's largest value − x for an integer type, 1 − x for a floating one |
| `Log` | the natural logarithm of the larger of x and the smallest positive normal `double` |
| `Exp`, `Abs` | eˣ, the absolute value of x |
| `Clip` | x limited to `constant` … `constant2` |
| `Scale` | x · `constant` + `constant2` |

The operand of the first six is `constant`, the input plane `plane`, or the plane
`auxiliaryPlane` of the bound raster `auxiliaryName` (`05-pipeline.md` 5.5), which
is how a plane is combined with one an earlier stage stored. The operand raster
may have any type. A raster that is not bound, or a plane beyond the input's or
the raster's, fails the run on its first tile with `InvalidArgumentError` naming
the parameter.

**One rule for every number.** Each sample is read as a `double`, the operation is
computed in `double`, and the result is written by the output type's rule:

- An integral output is rounded half away from zero and saturated. NaN becomes 0.
- A floating output takes the nearest representable value. A finite result beyond
  the type's range becomes its largest finite value with the result's sign, and
  NaN stays NaN.

A 64-bit integer beyond 2⁵³ therefore passes through its nearest `double`.
`outputType` `"Same"` keeps the input's type. `Log` and `Exp` with an integral
output are refused, because the rounded result would mean nothing; the refusal
comes with the first tile, where the input's type is known. This is the
deliberate saturation UR-IMG-11 allows, stated here and in the operation's
parameter descriptions.

### Rescaling: `pixel.rescale`

Created by name only. **Requirements:** UR-PIX-11.

`pixel.rescale` maps each plane from an input range [a, b] to
[`outputLow`, `outputHigh`]:

```
y = outputLow + (x − a) · (outputHigh − outputLow) / (b − a)
```

It is PerChannel with no halo and accepts every type. `mode` says where the range
comes from:

- **`"MinMax"`** — the smallest and largest finite sample of the plane over the
  whole slide, collected with the `MinMax` reduction (`05-pipeline.md` 5.8).
- **`"Percentile"`** — `lowPercentile` and `highPercentile` of the plane's
  whole-slide histogram. The bins and the target count are those of
  `pixel.threshold_percentile` (6.5), and the value is the lower edge of the bin.
  A type without one bin per value needs `histogramMinimum` and
  `histogramMaximum`, and is refused on the first tile of the pass without them.
- **`"Fixed"`** — `inputLow` and `inputHigh`. No pass runs, so
  `needsGlobalContext()` is false.

The first two accumulate per source channel, over the samples the restriction
admits. They refuse planes that share a source channel, as the histogram
thresholds do and for the same reason (6.5).

A plane whose range is empty, or a single value, has no slope: every one of its
samples becomes `outputLow`. With `clip` a result is limited to the output range;
without it the map continues beyond. The result is written by the rule of
`pixel.math` above.

### A bound raster as the planes: `pixel.from_auxiliary` — `algorithm/pixel/from_auxiliary.hpp`

```cpp
/// pixel.from_auxiliary — Joint, halo none, every type, reads no scene input.
OperationPtr makeFromAuxiliary(const char* auxiliaryName, DataType outputType,
                               int32_t plane = -1, int32_t planeCount = 1);
```

**Requirements:** UR-PIX-12.

`pixel.from_auxiliary` discards its input and writes the planes of the bound
raster `auxiliaryName`: all of them, `planeCount` in number, or the single plane
`plane`. The raster may be a stored raster, a rasterised layer or an image file
(`makeSceneRasterSource`, `08-class-diagrams.md` D.8.1). The samples are copied
bit for bit. `outputType` and `planeCount` must state the raster's own type and
plane count, because a chain's types and arity are checked before any raster is
read; a difference fails the first tile with `InvalidArgumentError` naming the
binding.

Its `readsSceneInput()` is false (`05-pipeline.md` 5.1). As the first operation of
a chain it makes the run decode no pixel of the slide, and the run refuses a later
segmenter that selects an intensity kind (`05-pipeline.md` 5.5). Later in a chain
it only replaces the planes.

## 6.7 Segmentation — `algorithm/segment/segment.hpp`

```cpp
enum class Connectivity : int32_t { FourConnected, EightConnected };

/// segment.connected_components — Joint, halo none, every type, one Int32 plane,
/// writes objects. Plane 0 is segmented; planes 1 to 3 are measured.
class ConnectedComponentsParameters {
public:
    ConnectedComponentsParameters();
    ConnectedComponentsParameters& connectivity(Connectivity);       // EightConnected
    ConnectedComponentsParameters& minimumAreaPx(int64_t);           // 0
    ConnectedComponentsParameters& maximumAreaPx(int64_t);           // 0 = unbounded
    ConnectedComponentsParameters& extractHoles(bool);               // true
    ConnectedComponentsParameters& measurements(const MeasurementSelection&); // standard()
    ConnectedComponentsParameters& targetLayer(const char*);         // "" = the only bound layer
};
OperationPtr makeConnectedComponents(const ConnectedComponentsParameters&);

/// segment.local_maxima — Joint, halo minimumDistancePx, every type, one Int32
/// plane, writes objects. Plane 0 is searched; planes 1 to 3 are measured.
class LocalMaximaParameters {
public:
    LocalMaximaParameters();
    LocalMaximaParameters& minimumDistancePx(int32_t);               // 5, 1 to 4096
    LocalMaximaParameters& minimumValue(double);                     // 0
    LocalMaximaParameters& measurements(const MeasurementSelection&); // geometryOnly()
    LocalMaximaParameters& targetLayer(const char*);
};
OperationPtr makeLocalMaxima(const LocalMaximaParameters&);

/// What a region of a label raster is.
enum class ValueMode : int32_t {
    Distinct,     // each connected set of one equal value
    Foreground    // each connected set of pixels neither 0 nor NaN
};

/// segment.contours — PerChannel, halo none, integers up to 32 bits and Float32,
/// one Int32 plane per input plane, writes objects. Traces a label raster.
class ContourParameters {
public:
    ContourParameters();
    ContourParameters& includeHoles(bool);                           // true
    ContourParameters& valueMode(ValueMode);                         // Distinct
    ContourParameters& valueMeasurement(const char* name);           // "" = none
    ContourParameters& targetLayer(const char*);
};
OperationPtr makeContourExtraction(const ContourParameters&);

enum class WatershedMarkers : int32_t {
    LocalMaxima,       // detected in plane 0
    AuxiliaryRaster    // one basin per distinct value other than -1 of a bound
                       // Int64 raster (5.1), normally LayerRasterContent::ObjectAnchor
};

enum class WatershedUnreached : int32_t {
    Fail,              // a foreground pixel no marker reaches fails the run
    Drop               // it is left out of every object and counted
};

/// segment.watershed — Joint, halo 2 * maximumMarkerSpacingPx + 1 (with Drop,
/// 4 * maximumMarkerSpacingPx + 1), every type, one Int32 plane, writes
/// objects. Plane 0 is flooded; planes 1 to 3 are measured.
class WatershedParameters {
public:
    WatershedParameters();
    WatershedParameters& markers(WatershedMarkers);                  // LocalMaxima
    WatershedParameters& auxiliaryName(const char*);                 // for AuxiliaryRaster
    WatershedParameters& minimumMarkerDistancePx(int32_t);           // 5
    WatershedParameters& minimumMarkerValue(double);                 // absent

    /// The bound that makes this operation tileable, and a hard one: every
    /// foreground pixel must lie within this distance of the marker pixel its
    /// basin reached it from. Derives the halo. Exceeding it is an error,
    /// never a silent approximation, unless unreachedForeground is Drop,
    /// which leaves it out and counts it.
    WatershedParameters& maximumMarkerSpacingPx(int32_t);            // 32
    WatershedParameters& unreachedForeground(WatershedUnreached);    // Fail

    WatershedParameters& minimumAreaPx(int64_t);                     // 0
    WatershedParameters& measurements(const MeasurementSelection&);  // standard()
    WatershedParameters& targetLayer(const char*);
};
OperationPtr makeWatershed(const WatershedParameters&);

enum class TissueMode : int32_t { Brightfield, Fluorescence };
enum class TissueThresholdMethod : int32_t { Triangle, Fixed };

/// segment.tissue_detect — Joint over planes of one type, Byte, UInt16 or
/// Float32; brightfield: exactly three (RGB); fluorescence: one or more.
/// Halo 2 * closingRadiusPx + 1, one Byte plane, writes objects.
class TissueDetectParameters {
public:
    TissueDetectParameters();
    TissueDetectParameters& mode(TissueMode);                        // Brightfield
    TissueDetectParameters& thresholdMethod(TissueThresholdMethod);  // Triangle, fluorescence only
    TissueDetectParameters& intensityThreshold(double);              // required with Fixed
    TissueDetectParameters& saturationThreshold(double);             // 0.07, brightfield only
    TissueDetectParameters& minimumRegionAreaPx(int64_t);            // 0
    TissueDetectParameters& closingRadiusPx(int32_t);                // 2, 0 = none
    TissueDetectParameters& targetLayer(const char*);
};
OperationPtr makeTissueDetect(const TissueDetectParameters&);

enum class PartitionSource : int32_t {
    InternalWatershed,  // the lattice flood over the bands' gradient (below)
    AuxiliaryRaster     // one seed per distinct value other than -1 of a bound
                        // Int64 raster, normally LayerRasterContent::ObjectAnchor
};

/// segment.multiresolution — Joint over one to four bands of one type, Byte,
/// Int8, UInt16 or Int16; halo 2 * maximumMarkerSpacingPx + 2 (1 with
/// AuxiliaryRaster); global context; one Int32 plane; writes objects.
class MultiresolutionParameters {
public:
    MultiresolutionParameters();
    MultiresolutionParameters& scale(double);                        // 50
    MultiresolutionParameters& colourWeight(double);                 // 0.9
    MultiresolutionParameters& compactnessWeight(double);            // 0.5
    MultiresolutionParameters& bandWeights(const double*, int32_t);  // absent: equal
    MultiresolutionParameters& partitionSource(PartitionSource);     // InternalWatershed
    MultiresolutionParameters& auxiliaryName(const char*);           // for AuxiliaryRaster
    MultiresolutionParameters& seedScalePx(int32_t);                 // 0 = derived
    MultiresolutionParameters& maximumMarkerSpacingPx(int32_t);      // 64
    MultiresolutionParameters& minimumRegionSizePx(int64_t);         // 0 = no check
    MultiresolutionParameters& measurements(const MeasurementSelection&); // standard()
    MultiresolutionParameters& targetLayer(const char*);
};
OperationPtr makeMultiresolutionSegmentation(const MultiresolutionParameters&);

enum class OversizeObjects : int32_t {
    Keep,   // an object wider or higher than maximumObjectSizePx is emitted unchanged
    Drop,   // it is left out
    Fail    // it fails the run, naming the operation, the anchor and the size
};

/// One action of segment.refine_objects: a selection and what to do with an
/// object it selects. Spelt in the operation's `actions` JSON (6.2).
class RefineAction {
public:
    RefineAction();
    RefineAction& select(const char* binding);                        // required
    RefineAction& addOperation(const char* name, const OperationParameters&);
    RefineAction& minimumPieceAreaPx(int64_t);                        // 0
    RefineAction& maximumNeckRatio(double);                           // 1
};

/// segment.refine_objects — Joint over one to three planes of one type, every
/// input type, halo maximumObjectSizePx plus the largest action chain's halo,
/// one Int32 plane, writes objects tagged with the raw object each derives from.
class RefineObjectsParameters {
public:
    RefineObjectsParameters();
    RefineObjectsParameters& auxiliaryName(const char*);              // required
    RefineObjectsParameters& maximumObjectSizePx(int32_t);            // 64
    RefineObjectsParameters& oversizeObjects(OversizeObjects);        // Keep
    RefineObjectsParameters& addAction(const RefineAction&);          // none
    RefineObjectsParameters& derivedFromEdges(bool);                  // true
    RefineObjectsParameters& minimumAreaPx(int64_t);                  // 0
    RefineObjectsParameters& measurements(const MeasurementSelection&); // standard()
    RefineObjectsParameters& targetLayer(const char*);
};
OperationPtr makeRefineObjects(const RefineObjectsParameters&);

/// Which nucleus a pixel goes to: the nearest, or the one with the cheapest path
/// over plane 0. Spelled by name in the parameter bag.
enum class CellGrowth : int32_t { Distance, Propagation };

/// segment.expand_cells — Joint over one to three planes of one type, every
/// input type, halo 2 * maximumNucleusSizePx + 2 * radiusPx, one Int32 plane,
/// writes one cell per nucleus, tagged with the nucleus's anchor
/// (EmitEdge::Contains, or NoEdge without containsEdges).
class ExpandCellsParameters {
public:
    ExpandCellsParameters();
    ExpandCellsParameters& nuclei(const char* bindingName);           // required
    ExpandCellsParameters& radiusPx(int32_t);                         // required, 1 to 4096
    ExpandCellsParameters& maximumNucleusSizePx(int32_t);             // required, 1 to 4096
    ExpandCellsParameters& limit(const char* bindingName);            // "" = none
    ExpandCellsParameters& growth(CellGrowth);                        // Distance; or Propagation
    ExpandCellsParameters& intensityWeight(double);                   // unset; Propagation only
    ExpandCellsParameters& intensityCeiling(double);                  // unset; Propagation only
    ExpandCellsParameters& membraneWidthPx(int32_t);                  // unset; 1 to 32
    ExpandCellsParameters& membranePlane(int32_t);                    // unset, read as 0; with a width only
    ExpandCellsParameters& membraneThreshold(double);                 // unset; with a width only
    ExpandCellsParameters& containsEdges(bool);                       // true
    ExpandCellsParameters& measurements(const MeasurementSelection&); // standard()
    ExpandCellsParameters& targetLayer(const char*);
};
OperationPtr makeExpandCells(const ExpandCellsParameters&);
```

Each parameters class is pimpl'd with the full copy and move set; a
moved-from object may only be assigned to or destroyed, and a setter or
factory given one throws `InvalidArgumentError`.

**Requirements:** UR-SEG-1, UR-SEG-2, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-6,
UR-SEG-7, UR-SEG-8, UR-SEG-9, UR-SEG-11, UR-SEG-12, UR-SEG-15, UR-SEG-16,
UR-SEG-17, UR-STG-4, UR-STG-10.

**The target layer is named, never passed as a `LayerId`.** An earlier draft
took `LayerId target` as a constructor argument on each of these factories,
which broke the name path: a stage constructs its operations through
`OperationCatalog::create(name, OperationParameters)` (5.3), the bag holds only
int, double, bool, string and double-array, and there is nowhere for a
`LayerId` to go. Every object-producing operation in the catalog was therefore
unconstructible by the only route a stage uses.

Naming the layer instead fixes that and buys two further things. A `LayerId` is
an opaque handle valid in one store, so a recorded configuration containing one
could not be replayed against a different workspace — a layer *name* round-trips
through `configurationJson` and stays meaningful (UR-STG-4, UR-RES-11). And the
typed factories here and the name path now produce byte-identical parameter
bags, because `targetLayer(const char*)` is simply `setString("targetLayer", …)`;
the equivalence claimed in 6.2 holds for object-producing operations too, which
it previously did not.

Resolution and validation belong to the framework, not to the operation. The
framework resolves the name against the layer registry before the run starts and
exposes the result as `OperationContext::targetLayer()` (5.1), so an operation
author writes `ctx.targetLayer()` and never touches a registry. An empty name
means *the single layer the stage declared* — the common case, and the reason a
one-layer stage need not repeat itself. The typed setter given `""` leaves the
key out of the bag rather than storing an empty string, so the empty name and
the absent key are one case (6.2). A stage declaring several layers must
name one per object-producing operation; omitting it there is an error, not a
guess (4.4). Two operations of one run may not target the same layer
(`05-pipeline.md` 5.5).

### One tracer, one finisher

The segmentation operations share their structure, and so the guarantees
below hold for all of them alike. `segment.local_maxima` is the exception in
its first three parts: its objects are single pixels, so it has no foreground
test, labels and traces nothing and emits no fragment (**Local maxima,
exactly**, below); it finishes, measures and writes its raster as the others do.

**Foreground.** A pixel of plane 0 is foreground when its sample is neither 0
nor NaN; -0 is background, as 0 is, and an infinite sample is foreground. For
`segment.contours` a region is a maximal 4-connected set of pixels of one
**equal** foreground value, compared exactly (a `Float32` label and the next
`Float32` are two labels); for the others, a maximal connected set of
foreground pixels. `segment.multiresolution` has no foreground test: every pixel
inside the level, and admitted by the run's restriction, belongs to a region,
and a region is a maximal 4-connected set of pixels whose seeds grew into one
merged region (**`segment.multiresolution`**, below).

**Labelling and tracing.** Each operation labels the regions of its tile rect
at level coordinates — a two-pass union–find, regions numbered 1 to K in the
order their first pixel is met row by row — and one shared tracer follows each
region's boundary along pixel edges into rings: the outer ring positive
(clockwise on screen, y down), holes negative. Where a region's outline meets
itself diagonally at a point, the tracer takes the sharpest left turn for an
8-connected region, so that one outer ring passes twice through the point,
and the sharpest right turn otherwise — the rule the seam merger applies to
merged objects (`05-pipeline.md` 5.7), so an object found in one tile and the
same object merged agree point for point. The framework normalises the rings
of every emitted object (`05-pipeline.md` 5.5), so an operation need not; the
shared tracer already emits the normal form, which the framework recognises
and passes on without copying the polygon, a saving the working sets of 6.2
count on.

**Emission.** A region touching the tile rect's edge is emitted with
`emitSeamFragment` (`05-pipeline.md` 5.1) together with its intensity partials
and its join key; the rest are emitted as finished objects with
`applyStandardMeasurements` applied. Rings are mapped to level-0 coordinates
through `toLevel0` (UR-SEG-4). An operation author never writes merging logic:
`SeamMerger` joins the fragments into single objects with geometry and
measurements computed as if the slide had been processed as one image
(UR-SEG-3). The join keys, which agree across tiles, keep apart regions that
touch: `segment.connected_components` and `segment.tissue_detect` use 0,
since their regions are separated by background (or, for 8-connected
components, joined anyway); `segment.contours` uses the region's sample value,
its bit pattern as an `int64_t` for `Float32`, the bit pattern of the value as a
`double` when `valueMeasurement` is set, and one key for every region under
`ValueMode::Foreground`; `segment.watershed` uses its
basin's identity (below); `segment.multiresolution` its merged region's key.

**Finishing.** Every object, whole or merged, passes through its operation's
`finishObject` (`05-pipeline.md` 5.1), which applies one
`detail::MeasurementPlan`: without holes kept it removes the hole rings and
recomputes `area` and `perimeter` from the outer ring, intensity statistics
staying over the object's own pixels; it discards an object whose final `area`
lies outside the area bounds; it adds the centroid and bounding box when
selected and the calibrated units when the pixel size is known (6.8); and it
removes every measurement of a kind not selected. An operation that measures
nothing beyond the geometry (`segment.contours`, `segment.tissue_detect`) keeps
`area` and `perimeter` and their calibrated forms. A segmenter therefore
always finishes, and keeps the default `finishesObjects()` of true
(`05-pipeline.md` 5.1): whatever its parameters, its measurement plan writes or
strips the standard measurements — `area` is set when selected and removed
when not, so even an empty selection with no area bounds and holes kept
changes the record.

**Channels and measured intensity.** `segment.connected_components` and
`segment.watershed` are **Joint** with no uniform-type requirement: plane 0 is
segmented, and planes 1 onward are measured, each partial's channel being that
plane's source channel. They measure **at most three planes** besides plane 0,
because their working set is declared for three (6.2); validating a run that
gives them more fails with `InvalidArgumentError` "measures at most three
channels besides the one it segments", from `outputPlaneCount`
(`05-pipeline.md` 5.5). A NaN intensity sample is skipped, not counted; an
infinite one is counted. The measured samples are the **scene's**, as read,
not the segmenter's input planes: for each input plane from 1 on, the
segmenter measures the plane of `OperationContext::sourceInput()`
(`05-pipeline.md` 5.1) with the same source channel. A PerChannel pixel
operation ahead of it transforms planes 1 onward as well as plane 0, so in
blur → threshold →
`segment.connected_components` plane 0 is the thresholded mask while the
measured samples are the unblurred channels; `intensity.<c>.*` therefore
always describes channel c as it is in the scene, and a channel carried by
several input planes (after a Joint operation that writes more planes than it
reads, such as grey to RGB) is measured once. Keeping the samples as read
for the whole chain costs no reservation: the tile already reserves every
step's buffers at once (`05-pipeline.md` 5.5).
Derived planes, such as stain densities or HSV, are therefore never measured
in the chain that derives them: to measure them, derive them in an inner
pipeline and run the segmenter over its `Pipeline::asScene()` (`05-pipeline.md` 5.5), whose
samples they then are.
`segment.contours` is **PerChannel** and measures no intensity; it runs on exactly
one channel, the label raster: per channel over several, every region would
be stored once per channel under one id, so validation refuses a run giving
it more than one plane (`05-pipeline.md` 5.5).
`segment.multiresolution` is **Joint** over one to four bands of one integer
type and segments them all together, so it measures every band, up to four:
the scene's samples, as for the others.
`segment.tissue_detect` is **Joint** over planes of one type, `Byte`, `UInt16`
or `Float32`. In brightfield mode it takes exactly three planes; in
fluorescence mode one or more. Another count throws `ChannelArityError`, the
error of the catalog's other RGB operations; the brightfield message points to
fluorescence mode.

**The raster output.** Every operation must write a raster, and for the
segmenters it is a view for inspection: one `Int32` plane holding each region
pixel's 1-based index among the regions of its tile, and 0 elsewhere — local
to the tile, not an object's identity. `segment.tissue_detect` writes one
`Byte` plane, 255 on closed tissue and 0 elsewhere.

**Nothing may grow the tile after them.** Each operation finds its seams on
its own tile rect, so a run in which an operation with a halo follows one of
these is refused (`05-pipeline.md` 5.5).

### The eight operations

**`segment.connected_components`** labels the foreground of plane 0 under
`connectivity`, `EightConnected` by default because nuclei touch at corners
(UR-SEG-8); `objectsAreEightConnected()` follows it, so the merger joins
diagonal contacts across seams too. No halo. Holes are kept by default
(`extractHoles`).

**`segment.local_maxima`** makes a one-pixel object of each local maximum of
plane 0 above `minimumValue`, the highest pixel within `minimumDistancePx`
(UR-SEG-15): seeds for a watershed when plane 0 is a blob response
(`pixel.blob_response`, 6.4), bound to it as the `ObjectAnchor` raster of their
layer. The halo is `minimumDistancePx`. Its `measurements` default to the
geometric kinds, because an intensity statistic over one pixel is one sample;
`PlaneMean`, opt-in, records the value of every input plane at the maximum, over
a blob response the response and the scale that gave it. **Local maxima,
exactly**, below, states the rule.

**`segment.contours`** turns a label raster into objects: every region of one
value becomes an object with its rings, and regions of different values may
touch, sharing the edges between them. Its regions are 4-connected
(`objectsAreEightConnected()` is false): two regions of one value touching
only at a corner are two objects. No halo. It accepts every integer type up to
32 bits and `Float32`, whose values it compares exactly. Holes are kept by
default (`includeHoles`).

That is `ValueMode::Distinct`, the default. Under `ValueMode::Foreground` every
pixel that is neither 0 nor NaN belongs to one foreground, so regions of different
values that share an edge are one object, inside a tile and across seams
(UR-SEG-13). `valueMeasurement` names a measurement that carries the region's
value, exactly and as `Dimensionless`; the merged object of a seam carries it
too, since its fragments share the value. A `Foreground` object may hold several
values and gets none. Neither key is recorded at its default, so a stage recorded
before they existed replays unchanged.

**`segment.watershed`** separates touching objects (UR-SEG-8); the next
subsection describes it.

**`segment.multiresolution`** partitions tissue into homogeneous regions at a
chosen scale (UR-SEG-9); its own subsection, after the watershed's, describes
it.

**`segment.refine_objects`** replaces objects an earlier stage stored, selected
by what is known about them, by what a chain of operations segments inside each
(UR-SEG-11); its own subsection, after the multiresolution's, describes it.

**`segment.expand_cells`** grows each nucleus an earlier stage stored into a
cell by a radius (UR-SEG-12), by distance or by the cheapest path over an
intensity plane (UR-SEG-16), and measures its compartments, a membrane band among
them when a width is given (UR-SEG-17); its own subsection, after the refinement's,
describes it.

**`segment.tissue_detect`** marks a pixel as tissue when its HSV saturation,
(max − min) / max over its three samples in any order, exceeds
`saturationThreshold`; a pixel whose samples are all 0, as pixels beyond the
level are, is background. The mask is then closed — dilated, then eroded —
with a Euclidean disc of radius `closingRadiusPx` in pixels of the analysis
level (the pixels within that distance of its centre; 0 for no closing). The
closing is the module's own and exact under tiling: the halo,
2 · `closingRadiusPx` + 1, holds every pixel a tile pixel's closed value
depends on. Each maximal 4-connected set of closed tissue pixels is an object,
traced as above; `minimumRegionAreaPx` filters in the finisher on level-0
area. One tissue region may span the level, and the merger holds its
fragments until it is complete (`05-pipeline.md` 5.7), so tissue detection
should run at a coarse `analysisLevel`; its documentation says so.

**Fluorescence mode.** The brightfield rule above is the default and is
unchanged; in brightfield mode a `Float32` pixel follows the same saturation
rule, and one whose maximum is not above 0, or is NaN, is background. With
`mode` set to `"Fluorescence"` the operation takes one or more planes of one
type (the pipeline's channel selection chooses them, for example DAPI alone),
and tissue shows as brightness, not colour:

- **The rule.** A pixel's signal is the maximum over its planes, NaN samples
  ignored; the pixel is tissue when the signal is strictly above the cut-off.
  Pixels beyond the level are background whatever the cut-off, so a negative
  cut-off cannot turn them into tissue, and a pixel whose samples are all NaN
  is background. The closing, the labelling, the area filter, the measurements
  and the output plane are those of brightfield mode, by the same code.
- **The cut-off.** With `thresholdMethod` `"Fixed"` it is
  `intensityThreshold`, in the input's units; `Byte`, `UInt16` and `Float32`
  are accepted. With `"Triangle"`, the default, it comes from the whole slide,
  by the route `pixel.threshold_otsu` takes: `needsGlobalContext()` is true
  only in this case, `accumulate()` counts the signal of the tile rect (not
  the halo) at the pixels the run's mask admits into 256 bins (`Byte`) or
  65536 (`UInt16`) of exact 64-bit counts, leaving out a signal of exactly 0
  when `ignoreZeros` is true (the default), `combine()` adds the bins and
  `finalizeAccumulation()` takes the cut-off from the sum. The cut-off does
  not depend on the tile size, the worker count or the tile order.
  `Float32` with `"Triangle"` throws `UnsupportedDataTypeError` naming
  `"Fixed"` as the way out, from `outputType()` when validation plans the run,
  before any tile is read (`supportedTypes()` does not depend on the mode, so
  it cannot refuse it; `accumulate()` refuses it again): a triangle on
  `Float32` would need a histogram range, and no slide needs it.
- **The triangle** is that of Zack, Rogers and Latt (*J Histochem Cytochem*
  25:741–753, 1977), as OpenCV 4.14's `getThreshVal_Triangle_8u` implements
  it, generalised to 256 or 65536 bins of 64-bit counts and matched step for
  step: the bounds widened by one bin, the histogram flipped when the peak lies
  nearer the left bound, the bin farthest from the line joining the bound to
  the peak (the first maximum kept, not the lowest bin among ties), OpenCV's
  final decrement, and the flip undone. On `Byte` it equals `cv::threshold`
  with `THRESH_TRIANGLE` on the same pixels, which the test takes as its
  oracle.
- **UInt16 in steps.** `UInt16` data is often a narrower range scaled up,
  every value a multiple of a step g (257 for 8-bit data stretched to 16
  bits); the empty bins between the populated ones would put the cut-off right
  next to the glass's peak. So for `UInt16` the bins are first reduced by g,
  the greatest common divisor of the populated values (0 fits every step):
  value v is counted as v / g over 65535 / g + 1 bins, the triangle gives t on
  them, and the cut-off is t · g. For a multiple of g, v > t · g exactly when
  v / g > t, so 8-bit data scaled by 257 gives the cut-off of the 8-bit data
  times 257 and the same objects. When t is at or above the largest reduced
  value, every counted value would be at or below t · g: two values, 0 and
  1000, reduce to bins 0 and 1, whose triangle gives 2, and 2000 would leave
  the signal out. Then the reduction is dropped and the triangle is taken on
  the unreduced 65536 bins, which gives a cut-off between the two values.
  Dense data (g = 1) is unchanged, and `Byte` is never reduced, so it still
  equals OpenCV.
- **The empty histogram.** Only a histogram with nothing counted, the mask
  admitting no pixel or, with `ignoreZeros`, no pixel above 0, has no cut-off,
  and then nothing is tissue.
- **The cut-off's floor.** The cut-off never falls below the smallest counted
  value minus 1. The triangle can fall below it: OpenCV gives -1 for a
  histogram that rises straight to its peak from bin 0 and for a uniform 1,
  and a single `UInt16` value v reduces to 1, whose -1 scales back to −v. A
  cut-off that low would make the pixels nothing counted tissue, such as the
  zeros outside a polygon or mask restriction; raised to the floor, every
  counted pixel keeps its side of the cut-off (still OpenCV's answer on the
  counted pixels) and only uncounted values below the smallest counted one
  change. So a single counted value v > 0 gives the cut-off v − 1 (all counted
  pixels are tissue), and a single bin at 0 finds nothing.
- **Exact zeros: `ignoreZeros`.** Pixels outside the scanned area are exactly
  0. Counted, they can be the histogram's peak even as a fifth of the slide
  (the example slide at level 2, below): the line from the peak at 0 then
  makes the sparsest low glass bin the farthest, the cut-off falls into the
  glass, and glass is found as tissue. So with `ignoreZeros` true, the
  default, a pixel whose signal is exactly 0 is not counted. It stays
  background: the cut-off is never below the smallest counted value minus 1,
  which is at least 0. A histogram of nothing but zeros is then empty and
  finds nothing, as before. The `UInt16` step reduction and the floor apply to
  whatever was counted, unchanged. `ignoreZeros` false counts the zeros like
  any value; it is for a slide whose glass is genuinely 0, where the zeros are
  the background the cut-off must lie above.
- **The bag.** The operation records `mode`, `thresholdMethod` and
  `intensityThreshold` only in fluorescence mode, and `ignoreZeros` only with
  fluorescence and `"Triangle"`, always with its value, so a Triangle bag is
  complete. A brightfield operation records exactly the keys it recorded
  before the mode existed, so existing pipeline files and workspaces compare
  equal and do not turn stale. `saturationThreshold` is refused in
  fluorescence mode, the fluorescence keys in brightfield mode, and
  `ignoreZeros` with `"Fixed"`, whether given typed or by name.

**Evidence from the example slide.** The design rests on measurements of one
5-channel, 8-bit PerkinElmer scan (DAPI, FITC, CY3, Texas Red, CY5) at its
three coarsest levels, 780, 1560 and 3120 pixels wide:

- Outside the scanned area the pixels are 0. Glass inside it is 1 to 4 in the
  per-pixel channel maximum. Tissue starts at about 5.
- The triangle cut-off on the histogram of the channel maximum is 6, 7 and 7;
  on DAPI alone it is the same. A cut-off of about 5 to 7, followed by a
  closing of radius 2, gives a clean tissue outline with the alveolar spaces
  left open.
- Otsu on the same histogram picks 22, which cuts holes through the tissue, so
  the automatic cut-off is the triangle, not Otsu.
- The unscanned area, exactly 0, is about 21% of the pixels and the
  histogram's peak. Counted, it breaks the triangle at level 2 (6240 pixels
  wide): the cut-off collapses to 2 and the glass becomes tissue. Left out
  (`ignoreZeros`), the cut-off is 7 or 8 at every level. Measured with OpenCV's
  triangle on the per-pixel channel maximum of the whole level; tissue is the
  share of the level's pixels above the cut-off, before the closing:

| Level | Width | Cut-off, zeros counted | Cut-off, zeros left out |
|---|---|---|---|
| 1 | 12480 | not measured | 8 (40.1% tissue) |
| 2 | 6240 | 2 (glass found as tissue: 68.3%) | 7 (40.9%) |
| 3 | 3120 | 7 (41.3%) | 7 (41.3%) |
| 4 | 1560 | 7 (42.2%) | 7 (42.2%) |
| 5 | 780 | 6 (44.2%) | 7 (43.7%) |

The slide is not in the repository, so its check (about 40–44% tissue at levels
1 to 5 with zeros left out, the cut-off 7 or 8) is outside the test suite, as
the labelled corpus of 6.9 is. `TriangleZeroBandWithBroadGlass` reproduces the
level-2 failure on a synthetic slide: a fifth exact zeros, glass broad over 1
to 4 but sparse at 1.

**The analysis level is set on the run, not here.** Tissue detection does not
need full resolution, and UR-IMG-4 requires reading from the coarsest adequate
level — but that is `PipelineSpec::analysisLevel` (5.4), defaulting to -1 for
automatic selection. An earlier draft put `analysisLevel` on
`TissueDetectParameters`, which gave the decision two owners: the tile grid is
laid out at one level for the whole run (5.6), so an operation asking for a
different one had nowhere to be honoured. A chain that needs two levels is two
stages.

**Outline simplification (UR-SEG-10).** With `simplifyTolerancePx` or
`minimumHoleAreaPx` above 0, `segment.tissue_detect` reshapes each object in
its `finishObject`, so a region found whole in one tile and the same region
merged from seam fragments are reshaped by the same code from the same input,
and the result is the same at every tile size (UR-SEG-3). With both at 0 no
step runs and the bag and the objects are those of every earlier version. The
steps, for an object whose rings are normalised (5.5) and whose `area` and
`perimeter` are applied:

1. every hole ring whose own area (shoelace, level-0) is below
   `minimumHoleAreaPx` is removed; a hole of exactly the bound is kept, as
   `minimumRegionAreaPx`'s bound is inclusive;
2. every remaining ring is simplified with the tolerance
   `simplifyTolerancePx` × `ObjectFinishContext::levelScale`, in level-0
   pixels (5.1); a non-finite or non-positive `levelScale` with a tolerance
   set throws `InternalError` rather than skipping the step;
3. `area` and `perimeter`, with `area.um2` and `perimeter.um`, are measured
   again from the stored geometry whenever step 1 or 2 changed it, so the
   measurements describe the stored shape, not the traced one;
4. an object whose final area is below `minimumRegionAreaPx`, or whose area
   before simplification (step 2's input: its traced area less the holes step 1
   removed) is below `minimumHoleAreaPx`, is discarded, counted in
   `droppedByFilter`. With a tolerance of 0 this is the larger of the two bounds
   applied to the final area.

A tissue region inside a hole is an object of its own and smaller than the
hole, so when the hole is removed step 4 discards the island with it, with no
search across objects. The hole bound is applied to the area before
simplification, so simplifying the island's outline cannot lift it past the
bound and let it survive beside the hole's parent (counted twice). An island in
a kept hole survives only if its own area is at least `minimumRegionAreaPx` and
its area before simplification at least `minimumHoleAreaPx`; a standalone region
below `minimumHoleAreaPx`, in no hole, is discarded as well.

Working memory is per object, not per pixel, so it sits outside `MemoryBudget`
(`workingSetBytesPerLevelPixel` does not change). The simplifier holds, per
input vertex, the ring copy (16 bytes), the contact and kept flags, the grid
cells listing segments and vertices (about 60 bytes with their vector headers),
the segment table and its in/out indexes, and the output ring: on the order of
150 bytes per input vertex, an estimate from the data structures in
`ring_simplify.cpp`, not a measurement. A region of 500,000 vertices needs about
75 MB while it is simplified, per object finishing at that moment.

The simplifier (`detail::simplifyPolygon`, `ring_simplify.hpp`) is
Douglas-Peucker per ring, made topology-preserving, and guarantees:

- **Subset.** Every output vertex is an input vertex of the same ring, in the
  same cyclic order, so vertices stay on the integer lattice.
- **Error bound.** Every dropped vertex lies within the tolerance (Euclidean,
  level-0 pixels) of the output segment that replaced it.
- **Fixed vertices.** Each ring's topmost-then-leftmost vertex is kept, so
  `Polygon::anchor()` and with it the object's identity are unchanged. So is
  every contact point: a vertex whose coordinate occurs more than once in the
  polygon, within a ring or across rings, and a vertex lying inside an edge of
  the polygon other than its own two (a point where a ring touches itself or
  another ring). The input edge holding such a vertex is kept too, so the
  contact stays. Each ring also keeps one vertex that is not a contact point,
  when it has one, so that its position against the other rings pins its
  containment.
- **Validity.** No ring crosses itself or another and no two share a segment;
  rings meet only at the input's contact points (vertex to vertex, or, after the
  normalising pass, a vertex on an edge); each hole stays inside the region it
  was inside. A shortcut that would break this is split at its farthest vertex
  and both halves are simplified again, until every shortcut is safe: at worst
  the ring is kept as traced.
- **No collapse.** A ring that cannot keep a triangle of positive area with the
  input ring's orientation is kept as traced.
- **Normalised form.** The output passes `ringsAreNormalised`: a turn at every
  vertex, each ring starting at its topmost-then-leftmost vertex, outer rings
  first, then the holes ordered by first vertex (y, then x). The pass that
  removes kept vertices without a turn can remove a contact vertex from one
  passage; it stays a vertex of the other.
- **Determinism.** The result depends on the polygon and the tolerance only;
  ties between equally distant vertices go to the earlier one in ring order
  from the fixed starting vertex.

The work is iterative, with explicit stacks and queues, because rings reach
hundreds of thousands of vertices and polygons thousands of holes. **Working
memory** is proportional to the object's vertex count (the input copy, the kept
flags and the grid index the crossing checks use). It is per object, not per
pixel, so `workingSetBytesPerLevelPixel` is the figure in the table of 6.2,
unchanged.

What the documentation of `makeTissueDetect()` states as consequences:

- **Restriction.** A later stage restricted to the layer sees the simplified
  outline. The restriction is widened by half an analysis-level pixel, so at a
  tolerance up to 0.5 nothing traced is lost; above it, tissue in a band at most
  `simplifyTolerancePx` − 0.5 analysis-level pixels wide along the traced edge
  may fall outside it.
- **Raster and objects** disagree by up to the tolerance: the output plane is
  the traced mask and keeps the holes the objects lost.
- **Overlap.** Each object is simplified on its own, so regions that touch or
  lie within the tolerance of one another may overlap or cross by up to the
  tolerance, and summed areas may count the overlap twice.

`minimumAreaPx`, `maximumAreaPx` and `minimumRegionAreaPx` filter **during
extraction**, in the finisher, so discarded objects are never written to the
store. UR-SEG-7's acceptance criterion is that a filtered run on a slide with
many small artefacts yields a materially smaller store, and that the filtered
objects appear in no query. Because the finisher sees the final object, a
bound applies identically however the object was assembled — whole in one
tile or merged from fragments, each of which may be below the bound on its
own. The bounds compare `area` in square **level-0** pixels, after any holes
were removed, so a bound means the same at every analysis level.

Contours are polygon rings in level-0 slide coordinates, with holes as separate
rings (UR-SEG-4).

### Model label images — `algorithm/segment/label_image.hpp`

```cpp
/// Abstract; no catalog name of its own. A subclass (a segmentation model,
/// in C++ or, later, Python) declares name(), halo() and parameters() and:
class LabelImageOperation : public Operation {
public:
    /// One Int32 plane over the halo rect, zero-filled, owned by the base;
    /// 0 is background, other values need be distinct only within the call.
    virtual void predictLabels(const OperationContext& context, BlockView& labels) = 0;
    // Defaults: Joint, every type, not uniform, one Int32 output plane,
    // producesObjects() true, area and perimeter (calibrated forms too).
    void apply(OperationContext& context) final;
};
```

A network such as Cellpose or StarDist predicts, per tile, a label image whose
values mean something only inside that tile. `segment.contours` cannot take it:
it joins seam fragments by value, and here one nucleus has value 7 on one side of
a seam and 12 on the other, while 7 names another nucleus elsewhere in the same
tile. `LabelImageOperation` delivers each object whole from the one tile that
owns its anchor, over a halo the subclass declares at least as large as its
largest object (`05-pipeline.md`, "Anchor ownership instead of seam joining").
Its `apply()`:

1. calls `predictLabels()` over the halo rect, then clears the labels beyond the
   analysis level (`OperationContext::levelRectAtLevel()`);
2. labels each maximal 4-connected set of one non-zero value as one region
   (`detail::labelRegions`), so two disjoint regions of one value are two
   objects and touching regions of different values share an edge;
3. traces the regions, holes included (`detail::traceRegions`), from the halo
   rect's origin;
4. takes each region's anchor, the first vertex of its first outer ring;
5. keeps the region only when the anchor lies in the half-open tile rect;
6. drops a kept region that touches a side of the halo rect lying strictly
   inside the level, counting it with `countTruncatedObjects()`; a side on the
   level's edge does not count. The count is per region dropped in this tile's
   view: another tile may see a part of the same object whose own anchor it
   owns and drop and count that too, so a truncated object counts at least
   once and the total depends on the tile size (SDS 05, 5.5);
7. emits every other kept region whole through the object sink
   (`detail::emitWholeRegions`, which shares `emitRegions`' body), never as a
   seam fragment, with `area` and `perimeter` and, on a calibrated scene,
   `area.um2` and `perimeter.um`;
8. writes the labels over the tile rect into its output plane.

Its working set is 272 bytes per pixel of the halo rect: the predicted and
region label planes, the union-find parents, and the tracing and emission
figures `segment.contours` declares; plus 4096 bytes and the allocator's
overhead on 16 buffers per call. A halo too large for the memory ceiling is
refused by validation before any tile runs. With a halo covering its objects,
its objects are the same for every tile size and worker count (UR-QA-3);
`test.disks`, the test subclass, checks that at tile sizes 512 and 1024 with 1
and 4 workers.

### Local maxima, exactly

**The rule.** A pixel of plane 0 is a maximum when its value is above
`minimumValue` and it comes before every other pixel within `minimumDistancePx`
(Chebyshev): greater, or equal and above it, or equal on the same row and to its
left. A plateau thus gives its topmost, then leftmost, pixel. A pixel that is not
a maximum still suppresses the lower pixels around it, so of three peaks each
within reach of the next, falling in height, only the first is one. The rule is
that of the watershed's `LocalMaxima` markers (below) with two differences. Zero
is an ordinary value here, not background, so a maximum of 0 counts when
`minimumValue` is negative. And the floor is strict, where `minimumMarkerValue`
admits a value equal to it.

**What takes no part.** A NaN is never a maximum and suppresses nothing. Nor does
anything beyond the level: the halo reads as zero there, and with a negative
`minimumValue` those zeros would otherwise suppress a maximum at the slide's
edge. No restriction mask is read: an excluded pixel suppresses like any other,
and the framework's anchor filter drops the maxima outside the restriction, so a
restricted run's maxima are exactly the unrestricted run's that lie inside it.
Values are compared as doubles, exactly for every type but 64-bit integers beyond
2⁵³ in magnitude.

**The search.** Value, then row, then column is a total order on the pixels that
are not NaN, so the first pixel of a square window is the first among the first
pixels of its rows. One sliding window along the rows and one along the columns
find it, in time that does not depend on the distance, and a pixel is a maximum
when it is the first of its own window. The watershed's detector slides the same
window (`detail::slidingFirst`).

**What it emits.** Each maximum is the one-pixel square of its level pixel,
mapped to level 0 as every outline is, so its anchor is that pixel's. Read back
as an `ObjectAnchor` raster at the same level, at an integer level scale the
raster marks exactly that pixel; at any other it can also mark adjacent pixels,
all with the seed's value, and which ones can depend on the tile size
(`01-core.md`, "The view overload works on a rounded grid"). `PlaneMean` gives
`plane.<i>.mean`, the value of input plane *i* there. The output plane holds a
label at each maximum, 1 upwards row by row, and 0 elsewhere.

**Why it is exact at any tile size.** The halo is `minimumDistancePx`, so every
tile pixel is decided from its whole window, and by level coordinates where
values tie. A one-pixel object is complete in the tile that holds its pixel, on
the tile's edge too, so it is emitted as a finished object, never through
`detail::emitRegions`, which hands every region on the edge to the seam merger.

Verified by `tests/algorithm/test_local_maxima.cpp`
(`LocalMaxima.PlateauGivesTopmostThenLeftmost`, `LocalMaxima.FloorAndSuppression`,
`LocalMaxima.NaNNeverWinsOrSuppresses`, `LocalMaxima.ZeroIsAnOrdinaryValue`,
`LocalMaxima.OnePixelObjectsWithPlaneMeans`,
`LocalMaxima.RestrictedRunEmitsTheInsideSeeds`,
`LocalMaxima.TilingInvariantAtThreeSizes`, which also compares with the rule
evaluated per pixel over the whole level) and, for the declared working set,
`WorkingSetSegment.LocalMaximaDeclarationBoundsTheMeasuredPeak`.

### Watershed, and why it is tileable after all

`segment.watershed` is **marker-controlled**, and that is the whole of the
reason it can live in a tiled catalog. Unseeded watershed — flooding from every
local minimum — assigns a basin by competition that can propagate the length of
a connected component, so segmenting a confluent sheet would need the whole
sheet, which no tile has and `SeamMerger` cannot supply because it runs
downstream of the operation that emits. That variant is not in v1 and is not
merely deferred; it does not fit this execution model.

Marker-controlled flooding is different in the way that matters. A basin grows
until it meets a neighbouring basin, so the line between two markers is decided
by the pixels between them. **The reach is bounded by marker spacing, not by
component size.** Nuclei in H&E sit roughly 28 px apart at 0.25 µm/px, so a
clump of them is segmented inside an ordinary halo however large the sheet they
belong to — the component may span fifty tiles and every boundary within it is
still a local decision.

`maximumMarkerSpacingPx` turns that from an observation into a contract, and
it is UR-SEG-8's declared reach. It derives the halo, and the operation
**throws** when a pixel of a segmented region lies further than that from the
marker its basin reached it from, or is reached by none, because such a
pixel's basin could be decided by
evidence the tile cannot see — which is the rejection UR-SEG-8 requires rather
than permits. Failing is what keeps UR-QA-2 within reach: for every input
that runs, each pixel's seed lies within the supplied context, so that much of
the result is bounded by construction rather than by hoping clumps stay small.
Where values tie at the meeting of basins, which basin wins can depend on how
the flood reached the tie, and that case is tested, not proven (below).
Degrading quietly instead — segmenting what fits, passing through what does not
— would make the output depend on tile position, which 5.6 identifies as the
worst failure available because the count comes out nearly right.

**Drop, the declared alternative.** With `unreachedForeground` `"Drop"`,
foreground that no marker can claim within the spacing is left out of every
object instead of failing the run: it takes no basin, is written as 0 to the
output plane, contributes to no measurement, and is counted. UR-SEG-8 allows
this as the caller's declared choice, and it does not reopen the hazard above.
It is opt-in, never a fallback: `"Fail"` stays the default and is unchanged.
What it leaves out is the same at every tile size (**Watershed, exactly**,
below). And it is counted once per level pixel, so the count does not depend on
tile size either, and a non-zero count tells the caller to look. It exists
because one object nobody expected otherwise costs a whole run: a fluorescence
nucleus chain failed one slide on a single dim strand of 6 × 43 px against a
spacing of 31. It is not the cleanup tool. A marker inside a large area still
floods the part within reach, and that part is emitted as an object, so
`pixel.remove_large_objects` (6.4) remains the way to keep such areas out.

Drop changes the flood itself, because clearing the out-of-reach pixels after
an ordinary flood is not tile-invariant. A large blob whose peak lies outside a
tile's context can touch a nucleus whose marker lies within reach of a pixel P
near the blob's edge. A context without the peak lets the nucleus flood P
within reach, and P is kept; a context with the peak lets the blob's front
reach P first, from beyond reach, and P is dropped. The harness of
**Watershed, exactly** found that on 5,496 of 30,000 random inputs and on all
48 blob-touching-a-nucleus shapes. Drop therefore **bounds claims**: a flooded
neighbour may claim a pixel only if its seed lies within the spacing of that
pixel. At the Fail halo, bounded claims still left 167 of 30,000 inputs
tile-dependent, because that halo does not show every front that can reach a
tile pixel; with a halo of 4 · `maximumMarkerSpacingPx` + 1 none were.

### Watershed, exactly

**Flooding.** Plane 0 is flooded, foreground only, **from the markers
downhill**, as a frontier flood rather than a global sort: the frontier holds
the unflooded foreground pixels beside a flooded one, the frontier pixel of
highest value is flooded next, ties broken by level coordinates (row, then
column), and it joins the basin of the flooded side neighbour that comes
first at the time it is flooded — highest value, ties again by level
coordinates. A pixel enters the frontier only when
a neighbour has been flooded, so a lower pixel next to a basin may be flooded
before a higher one no basin has reached yet. Within a halo'd context the
order is that of level coordinates, so it never depends on where the tile
lies.

**With `"Drop"`, claims are bounded.** A flooded side neighbour is a candidate
to claim a pixel only if its seed lies within `maximumMarkerSpacingPx`
(Chebyshev) of the pixel, and the pixel joins the candidate that comes first. A
frontier pixel with no candidate stays unflooded and propagates nothing, but it
is taken again when another neighbour floods, and is claimed then if that
neighbour's seed is near enough. Foreground never claimed is left out (**The
reach check**, below). `"Fail"` floods exactly as it did before Drop existed.

That the result is then the same at every tile size is what the tests
assert, exactly (6.9), not a theorem: the reach check bounds each pixel's
distance to its seed, but not the length of the flood paths that decide ties
between basins, and there is no general proof that a halo of
2 · `maximumMarkerSpacingPx` + 1, or 4 · `maximumMarkerSpacingPx` + 1 with
`"Drop"`, makes every input tile-invariant. As evidence, not proof,
`tests/algorithm/test_watershed_model.cpp` runs the operation through the tiled
framework in both modes and compares Drop with a whole-image reference model of
the flood, with no tiles and no halo (`tests/algorithm/support/flood_model.cpp`).
It covers 30,000 tie-heavy random inputs of 16 to 80 pixels a side, at spacings
1 to 8 and 31, with both marker sources, with and without `minimumMarkerValue`,
at six tile sizes from 1 pixel to twice the halo and with 1 and 4 workers; 81
generated shapes (strands longer than the spacing, unmarked blobs, blobs
touching a nucleus); and 15 named regressions. In Fail mode, 3,807 of the random
inputs run at every tile size, 26,193 are refused at every tile size, and none
runs at some sizes and is refused at others. In Drop mode, no input gave
objects, a dropped set or a dropped count that differed between tile sizes or
from the model, and Drop equals Fail on every input Fail runs at every tile
size. The evidence is strongest at spacings 1 to 4, where most tiled runs had a
context smaller than the image, and thins towards spacing 8; at spacing 31
every tile of those images sees the whole image, so it adds nothing.
`WatershedModel.RealSlideDrop`, run when `SLIDEIO_WATERSHED_REAL_SLIDE` names a
slide, adds a real H&E slide: three regions of 2048 × 2048 pixels at spacings 12
and 30, 48 tiled runs, no mismatch. Samples
are compared as doubles, exactly for every type but 64-bit integers beyond 2⁵³
in magnitude.

**Markers.** With `LocalMaxima`, a marker is a foreground pixel that comes
before every other foreground pixel within `minimumMarkerDistancePx`
(Chebyshev) — greater, or equal and above it, or to its left on the same row
— so a plateau gives its topmost, then leftmost, pixel. A pixel whose window
reaches beyond the halo'd context is not decided there, which the halo makes
irrelevant to the tile's own pixels. With `AuxiliaryRaster`, every foreground
pixel whose value in the bound `Int64` raster is not -1 is a marker, and one
basin is one value. A tile whose run binds no raster under `auxiliaryName`, or
one that is not a single `Int64` plane, throws `InvalidArgumentError` naming
the parameter `auxiliaryName`, never the binding's name, since messages carry
no parameter values. `minimumMarkerDistancePx` must not exceed
`maximumMarkerSpacingPx`.

With `minimumMarkerValue` set, a `LocalMaxima` candidate below it is simply
not a marker; it still floods and counts as foreground. The halo and the
working set are unchanged. A region it leaves with no marker within the
spacing fails the reach check. The floor is refused with `AuxiliaryRaster` by an
`InvalidArgumentError` naming `minimumMarkerValue`; a non-finite value is
refused by the typed setter, and `OperationParameters` cannot hold one.

**Settings that keep the reach on a distance transform.** One object with no
marker fails the whole run, so a debris speck below the floor would stop a
slide. Flooding `pixel.distance_transform` of a mask, three settings rule every
such failure out, and the operation's documentation states them:

- *Open the mask first* with `pixel.morph_open` and an `Ellipse` element of
  side 2k + 1, k ≥ `minimumMarkerValue` and k ≥ `minimumMarkerDistancePx` + 1.
  Every object the opening keeps contains a whole element, and every pixel
  outside OpenCV's drawn ellipse of radius k lies further than k from its
  centre, so the object's peak exceeds k and the floor keeps it. A pixel p of
  one object and a pixel q of another, of values v and w, satisfy
  v + w ≤ |p − q| + 2, or a 4-connected path along the segment between them
  would join the objects. For q to outrank p, the first object's peak, it
  needs w ≥ v > k within Chebyshev d = `minimumMarkerDistancePx`, so at most
  √2·d away, which needs 2k < √2·d + 2: false for k ≥ d + 1. Specks, lines and spurs narrower than
  the element are removed. `NucleiChain.OpeningClearsDebrisBelowTheMarkerFloor`
  runs the chain over debris with and without the opening.
- *Set the spacing to the largest object*: at least the largest width or height
  of an object. An elongated object of even width has a flat ridge, which
  gives one marker, and that marker has to reach the whole object.
- *Or remove the large objects* with `pixel.remove_large_objects` after the
  opening, with `maximumObjectSizePx` at most `maximumMarkerSpacingPx`: only
  objects within the spacing are left, so the reach holds even when the
  cut-off lets large stained areas through. Those areas are removed, not
  segmented. `NucleiChain.LargeStainedAreaRemovedBeforeWatershed` runs the
  chain over a band of 144 by 18 pixels at spacing 36, which fails the reach
  without the step, and finds the 12 nuclei the band-free scene gives.

Dropping an object with no marker *after* an ordinary flood was considered
and not taken: a tile cannot tell an object with no marker from one whose marker
lies beyond its halo, so the result would depend on the tiling. `"Drop"`
answers that with bounded claims and a wider halo (**Halo**, below), with
which the harness above found no tile-dependent result. It leaves out pixels,
not whole objects: an object can span many tiles, and a tile that does not see
the unreached part has already emitted its own.

**Halo, 2 · `maximumMarkerSpacingPx` + 1.** A tile pixel's basin depends on the
markers within the spacing, and their detection on pixels a further
`minimumMarkerDistancePx` away, at most the spacing; the one more keeps the
pixels just beyond in view. The working set is declared per pixel of that
halo'd tile, which is large beside the tile when the spacing is: a spacing of
32 grows a 256-pixel tile to 386 pixels a side.

With `"Drop"` the halo is **4 · `maximumMarkerSpacingPx` + 1**: a bounded front
that can reach a tile pixel travels within twice the spacing of it, its seed
lies within the spacing of that path, and the seed's detection looks a further
`minimumMarkerDistancePx`, at most the spacing. That is an estimate the harness
confirmed, not a proof. A spacing of 32 then grows a 256-pixel tile to 514
pixels a side, and Drop refuses a spacing above 536870911, where the halo would
overflow an `int32_t`; Fail keeps its limit of 1073741823. On a 2048 × 2048
field of discs at a spacing of 91 with 512-pixel tiles and 4 workers, Drop took
0.718 s, against 0.397 s for the same rule at the Fail halo — 1.81 times, the
halo'd tile being 2.0 times the area — and 0.383 s for Fail; bounded claims
alone cost about 4%. Fail's halo and flood are unchanged.

**The reach check.** After flooding the halo'd context, and before anything
is emitted, every foreground pixel of the tile rect must have been flooded
from a marker pixel within `maximumMarkerSpacingPx` (Chebyshev). The distance
is measured to **the seed pixel its flood path started from** — each flooded
pixel carries its seed's position — not to its basin's marker region as a
whole: an auxiliary marker region may be large, and a distance to its corner
would refuse inputs that flood correctly. A pixel no marker reached, or
reached from a seed further away, fails the tile with `InvalidArgumentError`,
and the run with it; nothing is ever segmented partially in its place. The
message names the first such pixel of the tile, in row order, in level
coordinates, and what to change. A pixel reached from too far gives
"segment.watershed: the foreground at level pixel (x, y) lies further than
maximumMarkerSpacingPx from its marker; set maximumMarkerSpacingPx to at least
the largest width or height of an object". A pixel no marker reached gives
"segment.watershed: no marker within maximumMarkerSpacingPx reaches the
foreground at level pixel (x, y): its object has no marker, because its peak is
below minimumMarkerValue or a higher object lies within
minimumMarkerDistancePx, or it is wider or higher than maximumMarkerSpacingPx;
on a distance transform, open the mask first with an Ellipse element of radius
at least minimumMarkerValue and minimumMarkerDistancePx + 1, and set
maximumMarkerSpacingPx to at least the largest width or height of an object",
with the floor's clauses only when it is set. The tile cannot tell those causes
apart: its object's marker may lie beyond the halo. UR-SEG-8 asks the
diagnostic to name the operation and the distance: it names the distance by
its parameter, not its value, because no message carries a parameter value; a
pixel position is not a parameter. The executor wraps the failure of a tile as
it wraps any `apply()` failure (5.9); the inner message is the one above.

With `"Drop"` nothing fails the reach. Every pixel the bounded flood claimed
lies within the spacing of its seed by construction, and a foreground pixel of
the tile rect it never claimed is left out of every object: no basin, 0 in the
output plane, no part of any measurement. The operation counts those pixels with
`OperationContext::countDroppedPixels()`, once per tile pixel and only where
the run's restriction (`mask()`) admits the pixel, so the count is the dropped
level pixels at the analysis level inside the restriction and does not depend
on tile size: a restricted run's final pass applies over whole tiles, and which
tiles it evaluates depends on the tile size. It has
the pass semantics of `countTruncatedObjects()` (SDS 05, 5.5) and reaches the
caller as `Pipeline::droppedPixelCount()`, `StageRunner::droppedPixels()` and
`SlideRunResult::stageDroppedPixels()`. Leaving pixels out can cut a basin's
part within the tile into several 4-connected pieces; each is an object, as for
any basin split within a tile (**Objects**, below).

**Objects.** Within the tile rect, a basin's pixels are labelled into
4-connected parts — a basin restricted to the tile may split — and each part
is an object, traced as 6.7 describes; basins touching each other share the
edges between them. `objectsAreEightConnected()` is false. A basin's join key
is its identity, the same in every tile: the marker's pixel packed from level
coordinates as `(y << 31) | x`, or with `AuxiliaryRaster` the raster's value.
Holes are kept; `minimumAreaPx` filters in the finisher.

**Flood a surface that peaks inside each object.** On a plateau the markers
are only the topmost-leftmost pixels within each window, and the flood
reaches the rest of a flat region from them, so a flat or binary input — a
thresholded mask flooded as it is — gives few markers far apart and usually
fails the reach check rather than separating anything. The input to flood is a
distance transform of the mask, whose maxima sit at the objects' centres (the
test of 6.9 floods exactly that), or a smoothed intensity. The distance
transform is `pixel.distance_transform` (6.4), which clamps at its parameter
`maximumDistancePx`, so that should be at least the objects' radius for a peak to survive.

### `segment.multiresolution`

Partition-seeded region merging after Baatz and Schäpe (2000), as the design
specifies it
([2026-10-12](../2026-10-12-multiresolution-segmentation-design.md), with its
amendments of 2026-12-06): the analysis level is cut into **seeds**, each
seed's exact aggregates and the boundaries seeds share are accumulated over
the whole slide, and the seeds then grow into regions by local mutual best
fitting without touching a pixel. It is a global-context operation (5.1 of
`05-pipeline.md`), so a run makes two passes over the tiles: `accumulate()`
seeds each tile and adds it to a graph, and `apply()` seeds each tile again,
maps each seed to its region and emits the regions. The name is the
literature's; it does not mean pyramid levels. The operation runs at one
analysis level like every other, and coarse-to-fine (below) stays a separate
mechanism.

**Seeds from a lattice, `"InternalWatershed"`.** The gradient of a halo'd
context is g = Σ over the bands of |v(x+1) − v(x−1)| + |v(y+1) − v(y−1)|,
computed in `int32`; it is −1, background that no seed enters, on the context's
outer ring, where a neighbour is missing, and beyond the level. Every level
pixel whose x and y are multiples of `seedScalePx` (s) and that lies inside the
context and the level is a lattice point, and each is one seed, keyed
`(y << 32) | x` from its level coordinates, so the key is the same in every
tile. When s ≥ 3 the seed's marker moves to the pixel of least gradient in the
point's 3 × 3 neighbourhood inside the level (the point itself on a tie, then
the first in row order), as SLIC moves its seeds: a marker left on the corner
of an edge would have edge pixels on every side and reach nothing cheaply. The
seed keeps its lattice point's key. Below 3 the neighbourhoods would overlap,
and the markers stay.

Each seed then computes, on its own, a **bounded minimax field** over its
ball: the pixels within R = min(`maximumMarkerSpacingPx`, 2s), Chebyshev, of
its lattice point, clipped to the context. A pixel's cost is the cost of a
4-connected path inside the ball from the marker, whose cost is (0, 0); the
cost of a path is the largest gradient it enters, then the sum of the
gradients it enters, compared in that order. The largest is the watershed's
minimax, so a seed reaches a pixel cheaply only if no edge lies between. The
sum breaks its ties: a pixel on an edge, or where four blocks meet, that both
sides reach over the same largest gradient joins the side that reaches it
through flat pixels, not along the edge. Extending a path does not preserve
this order in every case, so the search is label-correcting: it re-expands a
pixel whose cost falls after it was expanded, and settles each pixel at a fixed
point of the (largest gradient, gradient sum) order. That is deterministic and
independent of the context, and need not be the minimum over all paths. Every
pixel goes to the seed
of least (cost, Chebyshev distance to the seed's lattice point, squared
Euclidean distance to it, key). Distances are to the lattice point, not the
marker, so the cells of a flat area are the lattice's own squares.

- **Locality.** No seed blocks another: each field depends only on its own
  ball's gradient, computed the same way in every context. A pixel's seed
  therefore depends only on the seeds within R of it and on samples within
  2R + 1 of it, inside the halo of 2 · `maximumMarkerSpacingPx` + 2 by
  construction. A lattice point within 1 of the context's outer ring, whose
  3 × 3 neighbourhood is cut short, lies at least 2 · spacing + 1 from the
  tile, so its ball holds no tile pixel nor a tile pixel's neighbour.
- **Totality.** Every pixel's nearest lattice point lies within s / 2 of it,
  or within s − 1 beside the level's right or bottom edge, where the lattice
  stops short; R is at least s, so that seed's ball holds the pixel, and the
  ball meets the level in a rectangle, which is connected, so every level pixel
  away from the context's edge is reached. There is no reach error and no
  fallback.
- **Work.** Each pixel lies in at most (2R / s + 1)² ≤ 25 balls. Within a ball
  the search is Dijkstra's when no pixel is re-expanded, O(m log m) for a ball
  of m pixels; with re-expansion under the (largest, sum) order no such bound
  is established, and the catalog's complexity note, "O(n log n) per halo'd
  tile for the flood when no pixel is re-expanded", says so.

Two seeders were built and rejected on the way. A static surface ordered by
distance to the *nearest* lattice point, flooded once, fails along a straight
edge: the strip of flat pixels whose nearest lattice point lies across the
edge outranks the middle of the cell, and the first front to touch the strip
floods it along the edge's whole length. One shared flood fails either way: a
front left unbounded runs along the low-gradient channels of a texture far
from its seed, and a bounded front that stops still blocks another's path, so
a pixel's seed depends on a chain of blockers that no finite halo closes.
Markers at local maxima, as `segment.watershed` uses, were never adopted: a
flat area has no local maximum inside a tile.

**Seeds from a raster, `"AuxiliaryRaster"`.** A pixel's seed is its value in
the `Int64` raster bound under `auxiliaryName`, normally the
`LayerRasterContent::ObjectAnchor` of an earlier stage's objects; −1 and every
pixel outside the level are no seed. Nothing is flooded: the partition is taken
as it is, so the output **is** the published algorithm on that partition,
which is what makes the operation testable (6.9). A run that binds no raster
under that name, or one that is not a single `Int64` plane, fails its first
tile with `InvalidArgumentError` naming `auxiliaryName`. `seedScalePx` must
then be given, since nothing derives it before a pixel is read, and it is a
declaration the operation checks: a halo'd context of w × h pixels may hold at
most 2 · (⌈w / s⌉ + 1) · (⌈h / s⌉ + 1) seeds, twice the lattice cells the rect
crosses, judged by its shape so that a thin tile at the level's edge is judged
by the cells it crosses, not by its area. More fails the tile with "the
partition is finer than seedScalePx declares: N seeds where at most M were
declared in one tile". The bound never exceeds what the largest tile's square
rect holds, which the doubled state declaration (6.2) covers. Each key should
label one connected region: keys that recur in scattered places make a graph
that is not planar, so after the tile's pixels are counted, more edges added by
the tile than three per declared seed fail it with "the partition is denser
than seedScalePx declares: E edges where at most B were declared in one tile".

**Accumulation, and who counts what.** Both passes seed a context the same
way, so they see the same partition. In `accumulate()`, each pixel of the tile
rect, never of its halo, that lies inside the level and is admitted by the
run's restriction (`mask()`) adds itself to its seed's node: its pixel count n,
for each band c the sum Σ_c and the sum of squares Σ²_c, and the bounding box,
all `int64_t`. Its perimeter counts each of its four sides that faces a pixel
of another seed, of no seed, outside the level or outside the restriction. A
pair of side neighbours of different seeds adds one pixel edge to the two
seeds' shared boundary, counted for the tile pixel's right and lower neighbour
only, so every edge is counted by exactly one tile. A seed seen only in the
halo enters the graph empty, as an edge's end. Every aggregate is an integer,
so `combine()` (`detail::RegionGraph::combine`: nodes of one key add field by
field and their boxes unite, edges add) is exactly associative and
commutative, and neither the worker count nor the tile size can change a merge
decision (UR-QA-3, the rule of `05-pipeline.md` 5.1). This is why the
supported types are `Byte`, `Int8`, `UInt16` and `Int16`: their sums of
squares stay exact in `int64_t` up to a stated size. The sums saturate, so a
`UInt16` region above about 2.1 × 10⁹ pixels (65535² × n beyond `int64_t`), or
an `Int16` one above about 8.6 × 10⁹, no longer has an exact colour term;
`Byte` and `Int8` reach that only beyond 1.4 × 10¹⁴ pixels. A float input is
refused by validation with the error UR-IMG-11 prescribes; the caller converts
it with `pixel.convert_type`, which owns the quantisation and records it.

**Growth.** `finalizeAccumulation()` drops the seeds that own no admitted
pixel, with their edges, then grows. The fusion factor of merging neighbours 1
and 2 into 3, sharing `shared` pixel edges, is the published one:
h_colour = Σ_c w_c (n₃σ₃c − n₁σ₁c − n₂σ₂c), with σ = √max(0, Σ²/n − (Σ/n)²);
h_cmpct = n₃l₃/√n₃ − n₁l₁/√n₁ − n₂l₂/√n₂; h_smooth = n₃l₃/b₃ − n₁l₁/b₁ −
n₂l₂/b₂, with l₃ = l₁ + l₂ − 2 · shared and b the inclusive bounding box's
perimeter 2(w + h); and f = w_colour h_colour + (1 − w_colour)(w_cmpct h_cmpct +
(1 − w_cmpct) h_smooth), with w_colour = `colourWeight` and w_cmpct =
`compactnessWeight`. The two shape terms are what the `Shape` kind records on the
finished objects, and for this operation, which keeps holes and does not
simplify, the recorded values equal the merge's own to floating-point rounding at an integral level scale, and match it to the rounding of `OperationContext::toLevel0()` otherwise. The band weights `bandWeights` are normalised to sum 1 over
the bands present, and default to equal; a zero weight ignores its band in the
colour term. The factor is symmetric bit for bit. Each iteration computes every
region's best partner, its neighbour of least factor, ties to the smaller key;
the pairs that are each other's best and whose factor is below `scale`² merge,
the merged region keeping the smaller key and the perimeter l₁ + l₂ − 2 ·
shared; the edges are rebuilt on the regions, parallel edges summed. The loop
ends after the first iteration that merges nothing. Mutual best fitting makes
an iteration's merges independent of the visiting order by construction, and
the nodes are ordered by key first, so nothing depends on the order of
insertion. Only the mapping from each seed key to its region's key is kept;
the graph is freed.

**Emission.** `apply()` seeds the tile again and labels each pixel of the tile
rect, inside the level and admitted by the restriction, with its seed's region
key; a seed absent from the mapping, which owned no admitted pixel, is
background. The labelled regions are cut into 4-connected parts within the
tile, traced, and emitted with the region's key as the join key, so the parts
tiles emit of one region join across seams (`objectsAreEightConnected()` is
false). Nearly every region of a level-0 run touches a seam and goes through
the merger (`05-pipeline.md` 5.7). Both passes honour the restriction, so a
restricted run segments the restriction alone: a seed with no admitted pixel
joins no region. A region the restriction cuts into disconnected parts, which a
non-convex restriction can do, is emitted as two objects with the same join
key, as other segmenters' objects are clipped by the mask. The lattice flood can
do the same without a restriction: a seed may win a pixel whose path runs
through another seed's pixel, so its territory need not be connected, and the
definition of a region as a maximal 4-connected set, with the merger joining
parts by seam contact, keeps the output the same at every tiling. The measurements are
those of `segment.connected_components` over the regions' own pixels and every
band, holes kept and no area filter (`minimumRegionSizePx` is not one). The
output plane holds each region pixel's 1-based index among the regions of its
tile, and 0 elsewhere.

**The seed scale, declared or derived.** `seedScalePx` is the lattice's
spacing with `"InternalWatershed"`, so it sets the seeds' size, and the figure
the state grows with: the graph holds one node per seed, `seedsIn(A)` =
(⌈√A⌉ / s + 2)² seeds over A pixels (6.2). At a fixed seed scale the graph grows
with the slide, which UR-EXE-2 forbids, so 0, the default, lets validating the
run derive the scale through `resolveForRun()` (`05-pipeline.md` 5.1, 5.5). The
operation bisects s over 1 to `maximumMarkerSpacingPx` for the finest scale at
which 2 · 4096 + `accumulatedStateBytesOver(haloedPixels)` +
`accumulatedStateBytesOver(largestHaloedTileArea)` fits `stateBudgetBytes`,
which is `validate()`'s own check, the figure falling as s grows; it writes the
scale into its own bag, which `Pipeline::resolvedParameters` exposes and from
which the run's instances are created. The spec's bag keeps 0. The same slide
at another ceiling can therefore give another partition, and the derived value
is what the caller reads to know which; recording it on the stage record is a
follow-up ([analysis resolution](../2026-10-13-analysis-resolution.md) §5). An
explicit scale is checked against the same inequality and never changed. The
halo does not depend on the scale, so the grid laid out before the resolution
stays valid. With `"AuxiliaryRaster"` the scale is a declaration and must be
given.

**`maximumMarkerSpacingPx`** bounds the balls (R ≤ the spacing) and so derives
the halo, 2 · spacing + 2: a tile pixel's seed depends on markers within the
spacing, whose fields read the gradient one pixel further, and the one more
keeps the pixels just beyond in view. With `"AuxiliaryRaster"` the halo is 1,
since a seed's perimeter and shared boundaries need the side neighbours only.
Its upper bound, 536870911, is the one `segment.watershed` sets with `"Drop"`;
the halo it gives fits an `int32_t`.

**Rejections.** Messages name the operation and the parameter, never its
value, except where stated.

- *Before the run, by the factory:* `scale` not finite or not above 0; a weight
  out of its range; band weights not finite, negative, or not summing above 0;
  `partitionSource` not an enumerator; an empty `auxiliaryName` with
  `"AuxiliaryRaster"`; `seedScalePx` negative, 0 with `"AuxiliaryRaster"`, or
  above `maximumMarkerSpacingPx`; `maximumMarkerSpacingPx` outside 1 to
  536870911; `minimumRegionSizePx` negative, or above 0 and below an explicit
  `seedScalePx`: "minimumRegionSizePx N is below seedScalePx M: the seed scale
  bounds the finest region", naming both values. `minimumRegionSizePx` is a
  linear figure in level pixels, compared with the seed scale, not an area.
- *At validation:* fewer than one or more than four planes, or a plane count
  other than the band weights given (`outputPlaneCount`); a type outside the
  four (UR-IMG-11's `UnsupportedDataTypeError`); planes of mixed types
  (`ChannelArityError`); from `resolveForRun()`, no scale up to the spacing that
  fits ("no seedScalePx up to maximumMarkerSpacingPx fits the
  accumulated-state budget of B bytes; raise the memory ceiling or
  maximumMarkerSpacingPx"), an explicit scale that does not ("seedScalePx S
  needs N bytes of accumulated state, above the budget of B bytes left by the
  memory ceiling"), and `minimumRegionSizePx` below a derived scale.
- *In a tile:* a missing or mistyped raster, and a supplied partition finer
  than declared, both above. The run fails with `TileError`, the operation's
  `InvalidArgumentError` as its cause.
- *After growth:* with `"InternalWatershed"`, a graph that has an edge and
  merged nothing fails the run with "segment.multiresolution: no seeds merged at scale <scale> with seedScalePx <s>: scale is finer than seedScalePx can express; raise scale or lower seedScalePx", naming both values as
  UR-SEG-9 requires: <scale> is `scale` with up to 15 significant digits in the
  classic locale (1e-06, 50) and <s> the resolved seed scale. The test is
  exact, zero merges rather than a fraction, and it is UR-SEG-9's second half,
  catching a `scale` the seed scale cannot express. It is a heuristic all the
  same: h_colour is never negative, but h_cmpct and h_smooth can be, so a pair
  whose merge makes the shape more regular can merge at any scale and the test
  then passes. With `"AuxiliaryRaster"` no merge is legal, since the caller's
  partition may already be the answer.

**What it is not.** Boundaries fall only on seed edges, so it is not the
published algorithm run on pixels; with `"InternalWatershed"` the seeds' edges
follow the gradient at the analysis level, a constrained choice among real
boundaries, and the seed scale is the declared bound on the precision the
output can reach. It adds no multi-pass stage: the iteration lives inside
`finalizeAccumulation()`.

### `segment.refine_objects`

The operation behind UR-SEG-11. An earlier stage stored a layer of **raw**
objects, say the basins of a watershed, with measurements. Some of them are
wrong in a way those measurements show: pale blobs that are not nuclei, clumps
that are two nuclei. A refinement stage revisits the selected ones with the
pixels under them and replaces each by what a caller-declared chain segments
inside it: nothing, one object or several. It is Joint over one to three input
planes of one type, accepts every type, writes one `Int32` plane (each tile
pixel's 1-based index among the tile's emitted objects, 0 elsewhere, as the
other segmenters write it) and produces objects. Its input planes are what the
stage's chain prepared (for H&E, blurred hematoxylin and eosin density from
`pixel.stain_deconvolution` and `pixel.gaussian_blur`; for fluorescence, a
blurred nuclear channel), and an action's chain receives all of them. An action may
also **merge** the objects it selects into groups and work on a group as it does on one
object (UR-SEG-18; design `superpowers/specs/2026-12-31-object-merging-design.md`).
The scene
channels behind input planes 0 to 2 are measured for the intensity kinds, at
most three, as `segment.connected_components` measures its planes 1 to 3, except that
here plane 0 is an ordinary input: the plane-cap refusal ("takes one to three
planes ... the input has N") is `Pipeline::validate()`'s and names the actual
count. Nothing with a halo may follow it in the chain, the rule
`Pipeline::validate()` already applies to every producer.

**Raw objects and selections.** The raw objects come from the raster bound under
`auxiliaryName`, which must be `LayerRasterContent::ObjectAnchor` of the raw
layer (`Int64`, -1 where no object covers) read through the unfiltered binding.
A raw object in a tile's context is the set of context pixels inside the level
that hold one anchor value, whatever `mask()` says of them: as for every
operation a restriction never alters pixels, only emission (`05-pipeline.md`
5.5), so an object straddling an ROI edge is refined on its whole pixel set and
its pieces are then kept or dropped by their anchors, which is also what the
whole-image reference of the tests computes. Its pixels are 4-connected by
construction except where the rasterisation at a coarse level separates them
(below). A **selection** is another `ObjectAnchor` raster of the same layer,
bound through a query (`04-workspace.md` 4.2), so that which objects it holds
is the store's answer; a raw object is in a selection when the selection raster
holds its anchor at any of the object's pixels. Not only at the pixel its
anchor maps to: when the raw layer was segmented at a finer level than the
run's, that pixel can be another object's. The operation itself knows nothing
of measurements or layers.

**Groups and bridges.** All geometry is on the run's level, in level pixels, inside
one tile's halo'd context.

- *Gap.* The gap between two raw objects X and Y is the fewest background pixels a
  4-connected path from a pixel of X to one of Y crosses: for the pixel pair at the
  smallest Manhattan distance, |Δx| + |Δy| − 1. Objects sharing a pixel side have gap
  0 (**touching**), two meeting at a corner gap 1, one straight background pixel
  between them gap 1, one diagonal background pixel gap 3.
- *Path.* The nearest pair is the pixel pair (x in X, y in Y) at that distance, X the
  member with the smaller anchor, ties to the row-major first x, then y. The path is
  Bresenham's segment from x to y, each diagonal step split into a horizontal step
  and then a vertical one, without its two ends. The shoulders are the pixels of X,
  and likewise of Y, within Chebyshev distance 2 of a path pixel.
- *Relation.* X and Y are related under an action with merge distance *d* when all
  hold: both are named by its selection and owned by it; gap ≤ *d*; every path pixel
  is background whose nearest raw object (Euclidean between pixel centres, ties to
  the smaller anchor) is X or Y; and, when `minimumBridgeIntensityFraction` *f* is
  above 0 and the path is not empty, the minimum of input plane 0 over the path is at
  least *f* times the smaller of the two shoulder means. A group is a connected
  component of the relation. A pair whose path fails is unrelated even if another
  background route exists, so every tile decides alike.
- *Bridge.* For every related pair with a gap: the path, and the **lens**, the
  background pixels whose nearest raw object is X or Y and whose distances to X and
  to Y sum to at most *g* + 1, *g* being the Euclidean distance of the nearest pair,
  restricted to the lens pixels 4-connected to the path or to a member through lens
  or path pixels. The lens is exact for merge distances up to 2046; above that its
  rim may differ by a pixel, identically at every tiling. A corner contact fills
  both corner pixels. A touching pair has no bridge. Since a background pixel has one
  nearest object, bridges of different groups are disjoint.
- *Mask and owner.* A group's mask is its members' pixels and its bridges, and
  everything the refinement does to "the object" is done to the mask. It is one
  4-connected region unless a member has several 4-connected parts at the run's level
  (**Join keys and provenance** below): such a member keeps them, so its group can
  leave as several objects with the same tag list. The first
  action whose selection names an object owns it, and groups form only among the
  objects an action owns, so a later merging action cannot take an earlier one's
  object and an unselected neighbour never joins.

**What one tile does.** For each raw object with a pixel in the context:

1. *Select and own.* The first action, in order, whose selection raster holds the
   object's anchor at any of the object's pixels owns it. With none, no action does.
   This is done for every object of the context, not only those in the tile rect,
   because a group may reach objects whose pixels are outside the tile.
2. *Group.* Each action with a `mergeDistancePx` of 0 or more merges the objects it
   owns, by union-find over the relation above. Every other object is a group of one,
   its mask its own pixels. A group goes on in every tile holding a pixel of its
   mask.
3. *Extent.* A group is **oversize** when any pixel of its mask lies on a side of the
   context that is inside the level, its mask's bounding box exceeds
   `maximumObjectSizePx` in width or height, or a relation test or the bridge's
   nearest-object test would have read a pixel of the level beyond the context. By
   `oversizeObjects`: `"Keep"` emits each member unchanged as an object of its own,
   `"Drop"` emits nothing, `"Fail"` throws `InvalidArgumentError` naming the
   operation, the anchor of the object or of the group's first member and the size.
   An object touching the level's edge is bounded by the level, as its rasterisation
   is, so every tile agrees. An object in no selection is emitted unchanged unless it
   is oversize.
4. *Block.* The mask's bounding box grown by the action chain's halo. The
   block's planes are the input planes under the mask's pixels and the
   type's zero (background) everywhere else, so a neighbour never influences an
   outcome. The chain is evaluated on the block, as its own level, by
   `BlockChain` (`05-pipeline.md` 5.12).
5. *Pieces.* An empty chain removes the object, except in a merging action, where it
   emits the group whole, a group of one included. Otherwise the pieces are the
   4-connected parts of (the chain's label plane ∩ the mask's pixels): each
   part is a piece of its own, even where the segmenter gave two parts one
   label, and two labels meeting are two pieces; pixels the segmenter left at 0
   belong to no piece. A piece below `minimumPieceAreaPx` is absorbed into the
   neighbouring piece sharing the longest 4-boundary with it (the smallest
   piece first, ties to the piece whose first pixel is earlier in row-major
   order, and to the neighbour whose first pixel is earlier), until none
   remains; a piece with no neighbour is kept. When two or more pieces were
   found and absorption leaves one, the object is kept whole, emitted
   unchanged. With two or more pieces left and `maximumNeckRatio` below 1 the
   neck test (below) runs, and failing it keeps the object whole.
6. *Outcome.* No pieces from a chain: the object, or the whole group, is removed and
   nothing is emitted. One or more: each piece is emitted in step 7. A chain that
   labels only part of the object leaves the rest unassigned; the pieces are what it
   labelled, which is the replace case.
7. *Emit.* Each piece, or the whole object, is traced by the shared tracer into
   rings, mapped to level 0, measured and emitted: whole when it does not touch
   the tile rect's edge, otherwise as seam fragments. Only pixels of the tile
   rect are traced; the context beyond it serves the decision alone. The
   pieces are measured by this operation over their own pixels, never by a
   chain's segmenter, whose `measurements` is ignored (one measurement plan per
   stored layer). Holes are the rasterisation's: the pieces keep them and the
   finisher's plan removes hole rings unless `Holes` is selected, as for every
   segmenter.

**Join keys and provenance.** The join key of a **piece**, and of an object
or a mask emitted **whole** that is not oversize (no action, a merged object, a split
that failed the neck test or was absorbed into one piece), is the packed level-0
corner of the mask's first pixel in row-major order of the run's level, bridge pixels
included, `(y << 31) | x`. Every tile computes it alike, the mask being whole in the
context, and it differs between all of them, since the pixel sets of different raw
objects are disjoint in the anchor raster and a bridge pixel belongs to one group. The raw anchor will not do: when the raw layer
was segmented at a finer level than the run's, a raw anchor can be the corner
of a pixel the raster gives to a neighbour, whose piece would then share the
key and join it across a seam at some tile sizes and not others. An
**oversize** object kept reaches beyond the context, so no tile can compute a
first pixel for it; its join key is its raw anchor with bit 62 set, which every
tile reads from the raster alike and which no pixel corner reaches (a packed
level-0 point stays below bit 62). With `derivedFromEdges` (the
default) every emitted object is tagged with the list of the raw anchors it derives
from, ascending and without duplicates (`OperationContext::emitObject`, the tagged
forms of `emitSeamFragment`, `05-pipeline.md` 5.1): an object's own anchor; for a
merged object, or a group kept whole, every member's; for a piece of a group, those
of the members it shares a pixel with, or every member's when it lies in a bridge
alone, so that no emitted object is untagged while its group is not.
`provenanceBinding()` names `auxiliaryName`, so the run asserts one derived-from edge
per stored object and source (`05-pipeline.md` 5.5). A raw object rasterised at a
coarse level into several 4-connected parts is emitted part by part, each traced
on its own: under the object's first-pixel key when unchanged (the parts share
it; they never touch, and the merger joins only fragments with overlapping
contact on a seam line, so they stay separate objects with one provenance in
the tiled run and in the whole-image reference alike) and under the piece rule
when refined (the block holds every part and the chain labels them as it labels
anything else).

**Counts.** The operation counts the selected objects it removed (an empty
chain, or a chain labelling none of the object's pixels) with
`OperationContext::countRemovedObjects()`, those it left whole (pieces absorbed
into one, or the neck test failing) with `countKeptWholeObjects()`, and the raw
objects it found oversize, kept or left out, with `countOversizeObjects()`
(`05-pipeline.md` 5.5). The raw objects that disappeared into merged ones are
counted with `countMergedObjects()`: members less one for each group of two or more
that is not oversize, also when a chain then removes the group. Removed and
kept-whole count one per group, at the mask's first pixel; oversize counts one per
member, at its raw anchor, since no tile need hold an oversize group whole. Every
tile whose context reaches a group decides it alike, so each is counted once, by the
tile whose rect holds its first pixel in row-major order at the run's level, an
oversize member by the tile whose rect holds the level pixel of its raw anchor, and
only where the run would keep an object anchored there
(`OperationContext::admitsAnchor()`: the ROI exactly, then `mask()`): the counts do
not depend on the tile size. One known limit: when the raw layer was segmented at a
finer level than the run's, a raw object's anchor pixel need not be one of its
run-level pixels, and the oversize count of such a member can then be missed at a
tile size whose seam separates the anchor pixel from the object. The limit predates
merging, and the other three counts sit at a pixel of the mask and are unaffected.
A policy that fails the run counts nothing. They reach the caller as
`Pipeline::removedObjectCount()`, `keptWholeObjectCount()`, `oversizeObjectCount()`
and `mergedObjectCount()`, `StageRunner::removedObjects()`, `keptWholeObjects()`,
`oversizeObjects()` and `mergedObjects()` (stage-state key `"mergedObjects"`, after
`"oversizeObjects"`), and `SlideRunResult::stageRemovedObjects()`,
`stageKeptWholeObjects()`, `stageOversizeObjects()` and `stageMergedObjects()`.

**The neck test.** Let *d* be the exact Euclidean distance transform of the
object's own mask, or the group's (every pixel outside it background), after small
pieces are absorbed. A piece's **width** *W* is 2 × the maximum of *d* within the
piece. For two 4-adjacent pieces *i* and *j* the **cut length** *L* is the smaller
of two counts: the pixels of *i* 4-adjacent to a pixel of *j*, and the pixels of
*j* 4-adjacent to a pixel of *i*. The split is accepted when, for every pair of
adjacent pieces, *L* ≤ `maximumNeckRatio` × min(*W*<sub>i</sub>, *W*<sub>j</sub>), the narrower
of the two widths. One piece, or pieces of which no two touch, pass; a ratio of 1
switches the test off and accepts every split. For example, a disc of radius 9
cut through its centre has a cut of 17 against a narrower half about 16 wide
and is kept whole at 0.85, while two such discs joined by a neck 2 pixels high
pass at ratios down to about 0.1. The test is per pair, not over the whole cut
set at once. A first draft took 2 × the median of *d* over the cut pixels as the
neck width; along a cut the median of the object's distance transform measures
about half the cut's length, so overlapping discs could never fail at the
default 0.85 and the intent, an object narrower at the cut than its narrowest
piece, was lost. The distance is computed over the block with a background pixel
around it, clamped at `maximumObjectSizePx`.

**Why it is exact at any tile size.** Without merging the halo is *S* + *h*, with
*S* = `maximumObjectSizePx` and *h* the largest action chain's halo; when an action
merges it is *S* + 2*D* + 4 + *h*, *D* the largest merge distance. For a tile pixel
in a raw object of bounding box at most *S*, every pixel of the object lies
within Chebyshev distance *S* − 1 of it and the object's block within *S* + *h* − 1,
so the block lies inside the context clear of its border: every tile holding any
of the object's pixels sees the same pixel set, the same selection rasters
under it and the same plane values (the chain ahead has its own halo), and
steps 1 and 4 to 6 are functions of those alone, with every tie broken by level
coordinates and the block chain deterministic by the catalog's contract
(`BlockChain` refuses a nondeterministic operation). An object of larger extent
either shows its full bounding box, exceeding *S*, or touches the context's
border; either way every tile calls it oversize.

Merging adds one step: every tile must compute the same groups. Let a group's mask be
at most *S* and hold a pixel of the tile rect, so that every member pixel is within
*S* − 1 of that pixel. A path pixel lies within the bounding box of its pair; the
obstruction test reads at most *D* + 1 around it and the shoulders 2. A lens pixel
has distances to X and Y summing to at most *g* + 1 ≤ *D* + 3, so it lies within
*D* + 2 of a member, and the nearest-object test around it reads another *D* + 2.
Every pixel any test reads is therefore within *S* − 1 + 2*D* + 4 of the tile pixel,
clear of the context's border. Every raw object within *D* of a member has a pixel in
the context, so no member and no obstructing object is missed, and the relation, the
groups, the bridges, the mask and the block are functions of the same pixels in every
such tile. Let instead the true mask exceed *S* or reach the border of some context:
a tile that holds it sees its box exceed *S*, and one that does not holds a member cut
by the border or a test that reads beyond it. Either way every tile calls the group
oversize, and under `"Keep"` the members leave under their raw-anchor keys, which the
merger assembles as any oversize object. A merged mask is 4-connected, each related
pair's path being in the bridge and every other bridge pixel 4-connected to the path
or a member, so the tracer emits it as one region; the exception is a member rasterised
into several 4-connected parts, which it emits part by part under the mask's one
first-pixel key, as it does such an object unmerged.

The pieces are then regions with
tile-independent join keys, and the seam merger assembles them as it assembles
watershed basins. The remaining hazard is the one UR-SEG-8 records for the
watershed, ties at the meeting of basins, which the flood's fixed order settles;
the tiling-invariance test is the evidence: a 700 × 700 layer of clumps, singles,
pale blobs and one oversize bar, with two selections and two actions, refined
at tile sizes 64, 100 and 257, yields objects, measurements, join results and
derived-from edges identical to a whole-image reference computed by the same
rules in one block. For merging, a second 700 × 700 scene with groups and bridges
lying over column and row seams, refined merge-only and merge-then-split with
*S* = 48 and *D* = 4, gives the same objects, tags, counts and join results at those
tile sizes.

**Memory.** Per pixel of the halo'd context the operation declares 328 bytes
(`workingSetBytesPerLevelPixel()`): the 288 of the tracer, the flood and the
emission as `segment.watershed` declares them, the emitted entries (32) and the
provenance tags (8); with `PlaneMean` selected 192 more. Per tile it declares
16384, plus, when an action has a chain, one block at a time: the block is
(*S* + 2*h*)² pixels at 320 bytes (the input planes at the widest type, 3 × 8,
the chain's label plane and the pieces' labels, 4 + 4, and 288 for the larger of
the absorption's and the neck test's scratch, each freed before the other
runs), and the chain evaluated on it holds (*S* + 4*h*)² pixels at the largest
`BlockChain::workingSetBytesPerPixel()` over the types and plane counts the chain
accepts, plus `BlockChain::workingSetBytesPerCall()` once. The auxiliary rasters'
buffers are the framework's. When the largest merge distance *D* is above 0 the
per-tile figure adds (*S* + 2*D* + 4)² × 49 bytes for the one bridge being marked
(1 for the open-pixel flags and 48 for the flood stack while its vector grows); the
object tables of grouping stay in the per-pixel figure. No bridge is marked when the
two objects' boxes together exceed *S* or a member is on the context's border, the
group being oversize anyway, which is what keeps that bound. The factory computes
these from the parameters, so the instance is authoritative. The meter measures at
most 287 bytes per halo'd pixel on the non-merging adversarial inputs and, on
two-disc clumps split by a distance-transform watershed chain at the default size of
64, a whole `apply()` at most 8.6 MB against a declared 65.8 MB per tile. On merging
inputs the declaration is as little as 1.4 times the measured peak, when every pixel
is an object of one group, and 7 to 39 times on merge-and-split inputs, whose slack is the chain's
block, there unchanged by merging.

**Validation, and when it happens.** Construction refuses, naming the operation
and for an action its index: an `auxiliaryName` or a `select` that is empty, a
`maximumObjectSizePx` outside 1 to 4096, an `oversizeObjects` that is not an
enumerator, a negative `minimumAreaPx` or `minimumPieceAreaPx`, a neck ratio
outside 0 to 1, a merge distance below -1 or above `maximumObjectSizePx`, a bridge
intensity fraction outside 0 to 1 or above 0 without a merge distance of 1 or more
(the last three checked in the factory's action check), an action chain that names an unknown operation, whose halo is
not the same on every side, or that `BlockChain::validate` refuses for every
input type and one to three planes, and a halo that does not fit `int32`.
`Pipeline::validate()` refuses, with `derivedFromEdges` and an edge sink bound,
an `auxiliaryName` that is not bound with a layer (the provenance binding,
`05-pipeline.md` 5.5), and an input of more than three planes. The checks that need the run's bindings
and input, which an operation sees only in `apply()`, run on **a run's first
tile, before anything is emitted**, and fail the run there with
`InvalidArgumentError` naming the operation, the action's index and the binding,
not at `Pipeline::validate()`: that `auxiliaryName` and every action's selection
are bound to one `Int64` plane, that a selection's layer is `auxiliaryName`'s when
both were bound with a layer, and that each action's chain accepts the
operation's input type and plane count. The layer kinds of the derived-from
edges are `StageRunner`'s gate (`04-workspace.md` 4.4).

**What an action's chain cannot hold.** The chain is a `BlockChain`, so it
cannot contain `segment.multiresolution` (it needs global context), nor any
operation that is not deterministic, nor an object-producing operation that is
not last or does not write the region label plane, so its segmenter is
`segment.connected_components` or `segment.watershed`. A watershed whose markers
come from an auxiliary raster cannot be used either: no raster is bound inside
a chain, so it fails when first evaluated.

Verified by `tests/algorithm/test_refine_objects.cpp`: by-name and typed creation
(`RefineObjects.ParametersRoundTripByNameAndTyped`), the validation refusals
(`RefineObjects.ValidationRefusals`), the actions (`RefineObjects.ObjectInNoSelectionPassesThroughUnchanged`,
`RefineObjects.EmptyChainRemovesSelectedObject`, `RefineObjects.ChainSplitsATwoDiscClump`,
`RefineObjects.ChainLabellingNothingRemoves`, `RefineObjects.ChainLabellingPartReplaces`,
`RefineObjects.FirstMatchingActionWins`, `RefineObjects.OversizePolicies`,
`RefineObjects.ProvenanceTagIsTheRawAnchor`), the pieces (`RefinePieces.SmallPieceJoinsTheLongestBoundaryNeighbour`,
`RefinePieces.IsolatedSmallPieceStays`, `RefinePieces.NeckTestAcceptsThinNeckRejectsWideCut`,
`RefineObjects.NeckTestKeepsASingleDiscWhole`, `RefineObjects.MinimumPieceAreaAbsorbsSlivers`),
and the tiling (`RefineObjects.TilingInvariantAtThreeSizes`, `RefineObjects.OversizeKeptLeavesAsOneObject`,
`RefineObjects.TilingInvariantWhenRawLayerIsFiner`, `RefineObjects.RestrictionKeepsPiecesAnchoredInsideTheRoi`); by
`tests/workspace/test_refine_stage.cpp` through a workspace
(`WorkspaceRefine.TwoStageLayoutRefinesAndLinks`,
`WorkspaceRefine.DroppingTheRawLayerKeepsRefinedObjectsAndEdges`,
`WorkspaceRefine.RerunningTheRawStageMarksRefinedStale`,
`WorkspaceRefine.UnknownMeasurementSelectsNothing`,
`WorkspaceRefine.RecordRoundTripsTheRefinedStage`); and for the declared working
set by `WorkingSetSegment.RefineObjectsBoundedOnClumps`,
`WorkingSetSegment.RefineObjectsBoundedOnAdversarialInputs`,
`WorkingSetSegment.RefineObjectsPlaneMeanBoundedOnAdversarialInputs` and
`WorkingSetSegment.CatalogMirrorsRefineObjects`.

Merging is verified by `tests/algorithm/test_refine_merge.cpp` (the kernel:
`RefineMerge.GapCountsFourConnectedBackground`, `PathIsBresenhamHorizontalFirst`,
`PathVerdicts`, `ContinuityUsesTheShoulders`, `BridgeIsPathPlusRestrictedLens`,
`GroupsAreTransitiveOverCandidates`) and `tests/algorithm/test_refine_objects.cpp`:
the keys (`RefineObjects.MergeKeysRoundTripByNameAndTyped`, `MergeKeyRefusals`), the
outcomes (`MergeTouchingEmitsOneObjectWithEveryEdge`,
`UnifyWithinDistanceBridgesTheGap`, `CornerContactIsGapOne`,
`GroupOfOneInAMergingActionPassesThrough`, `MergeThenSplitRedrawsTheClump`,
`PieceInABridgeTakesTheWholeGroup`, `FirstOwningActionWins`,
`UnselectedNeighbourNeverJoins`, `ContinuityKeepsADarkGapApart`,
`GroupOversizePolicies`, `MergedCountIsMembersMinusGroups`) and the tiling
(`MergeTilingInvariantAtThreeSizes`, `MergeAndSplitTilingInvariantAtThreeSizes`,
`MergeWithContinuityTilingInvariantAtThreeSizes`,
`RestrictionAdmitsAGroupWhereItsFirstPixelIs`, `MergeTilingInvariantWhenRawLayerIsFiner`);
for the declared working set by `WorkingSetSegment.RefineObjectsMergeBoundedOnPairs`,
`RefineObjectsMergeBoundedOnAdversarialInputs`, `RefineObjectsMergeSplitBoundedOnPairs`,
`RefineObjectsMergeSplitBoundedOnTouchingBlocks` and
`RefineObjectsMergeSplitBoundedOnSpacedBlocks`; and for the merged count and the
edges of a stored run by `WorkspaceRefine.MergingStageLinksEveryMemberAndStoresTheCount`
and `SlideRun.ReportsMergedObjectsPerStage`.

**The stage, as a caller declares it.** Two layers and two stages: a primitive
layer `nuclei_raw`, written by a stage whose `segment.watershed` selects
`PlaneMean` in its `measurements` so that `plane.0.mean`, the blurred hematoxylin
density, is recorded; and a semantic layer `nuclei`, written by a refinement
stage that reads `nuclei_raw` through three bindings (`"all"`, unfiltered;
`"junk"`, `measurementAtMost("plane.0.mean", 0.40)`; `"clumps"`, bounds on measurements such as
`compactness` and `area`), restricts to `nuclei_raw`, and runs
`pixel.stain_deconvolution`, `pixel.gaussian_blur` and `segment.refine_objects`
with the actions `[{select: "junk"}, {select: "clumps", operations:
[pixel.distance_weight, segment.watershed], minimumPieceAreaPx, maximumNeckRatio:
0.85}]`. Re-running the raw stage marks the refined stage stale through the
layer-read path (`04-workspace.md` 4.5); dropping `nuclei_raw` afterwards leaves
`nuclei` and its derived-from edges intact (UR-STG-12). Changing the two queries
and the chain refines another layer with the same operation. An action that sets
`mergeDistancePx` joins the selected objects first, so that `clumps` with
`mergeDistancePx: 0` and the same chain re-splits a clump from its whole mask.

### `segment.expand_cells`

The operation behind UR-SEG-12, UR-SEG-16 and UR-SEG-17. An earlier stage stored a
layer of **nuclei**. A cell stage grows each into a **cell**: the pixels within a radius of the
nucleus that no other nucleus is nearer to, stopped by an optional limit raster
and by nuclei too large to be nuclei. With `growth` `"Propagation"` the nearest
nucleus is the one with the cheapest path over plane 0 instead. It is Joint over
one to three input planes of one type, accepts every type, writes one `Int32` plane (each tile
pixel's 1-based index among the cells its tile emits, in the order their first
pixel in the halo rect is met row by row, 0 elsewhere) and produces objects.
The nuclei are read as an `Int64` `ObjectAnchor` raster of their layer bound
under `nuclei` (`04-workspace.md` 4.2): each pixel holds the packed level-0
anchor of the nucleus covering it, or -1. The optional `limit` is any bound
raster. The input planes are what the stage's chain prepared. The scene channels
behind planes 0 to 2 are measured for the intensity kinds through
`OperationContext::sourceInput()`, as `segment.refine_objects` measures them,
and the planes themselves give the compartment means below. Nothing with a halo
may follow it in the chain, the rule `Pipeline::validate()` applies to every
producer.

**What one tile does**, over its halo rect:

1. **Seeds.** Each nucleus's bounding box within the halo rect is taken from
   the raster. A nucleus whose box is at most `maximumNucleusSizePx` wide and
   high is a seed. A wider or higher one is **oversize**: it grows no cell, and
   its pixels are blocked, so no neighbour's cell grows into it. Nuclei are
   assumed connected, as this library's segmenters emit them: pieces sharing one
   anchor are judged on one box across them all, which can differ by tile when a
   piece leaves the halo. A nucleus whose anchor pixel the growth gave to
   another nucleus or to none is skipped silently; with anchors stored as this
   library's segmenters store them that happens only to a raster whose anchors
   are not its objects' first-pixel corners. Pixels beyond the level are
   blocked.
2. **Growth.** `detail::labelledDistance`
   (`algorithm/detail/labelled_distance.hpp`) is the exact distance transform of
   6.4 carrying the label of the nearest seed pixel: the two-pass
   lower-envelope algorithm, exact in squared integer distance, giving each
   pixel the label of its nearest seed pixel when that is at most `radiusPx`
   away, and none otherwise. A pixel the limit raster holds at 0 or NaN in its
   first plane is blocked, and so is every pixel of an oversize nucleus; no
   blocked pixel is ever claimed. A nucleus's own pixels are its cell's whatever
   the limit says, so a nucleus outside the limit keeps its own pixels as its
   cell (cytoplasm area 0, fraction 1) and no cell is empty.

   **With `growth` `"Propagation"`** `detail::propagateLabels`
   (`algorithm/detail/propagate_labels.hpp`) takes the place of the transform,
   over the same seeds and blocked pixels. Plane 0 is the cytoplasm image *I*.
   Steps join 8-neighbours, and a step from *p* to *q* of length Δd, 1 or √2,
   costs √(Δd² + (w · (I(q) − I(p)))²), with w the `intensityWeight`. Every pixel
   of a seed nucleus is a source at cost 0, a path costs the sum of its steps, and
   a pixel belongs to the nucleus with the least cost when that cost is at most
   `radiusPx`. A step whose origin *p* is a nucleus pixel costs Δd: the nucleus is
   a source, and its stain within the outline is not part of the landscape a path
   is judged on.
   With `intensityCeiling` *c* set, min(I, c) stands for *I* in the cost, so a
   change between two samples at or above the ceiling costs nothing.
   Where either sample is not finite the step costs Δd. A pixel
   outside every nucleus whose own sample is not finite is blocked as well,
   whatever the ceiling.
   Blocked pixels are not stepped through, so a cell reaches behind a wall in the
   limit only around it; `"Distance"` measures straight across. A path can pass
   between blocked pixels that touch only at a corner, so a limit should be at
   least 4-connected where it must hold. The flood is
   Dijkstra's algorithm from every source at once, over an indexed binary heap
   holding one entry per pixel.
3. **Ties.** With `"Propagation"` equal costs go to the nucleus with the smaller
   packed level-0 anchor, the raster's value, a global order that no tile
   changes. With `"Distance"` a pixel equidistant from two seed pixels goes to
   the seed pixel with the smaller column, then the smaller row. That is what the envelope
   walk gives, and it depends on nothing but the seeds' positions, so it is as
   tile-independent as an anchor rule would be.
4. **One piece per cell.** The cell is the 4-connected set of its nucleus's
   pixels that holds the nucleus's anchor pixel; pieces the limit or a
   neighbour cut off are dropped. `detail::anchorLevelPixel`
   (`algorithm/detail/anchor_pixel.hpp`, shared with `segment.refine_objects`'
   oversize count) maps the level-0 anchor by the exact inverse of the
   level-to-level-0 mapping: per coordinate the largest level ordinate whose
   `llround(v · scale)` is at or below the anchor's, decided through
   `OperationContext::toLevel0()`. It is the pixel the run's tile filter and
   `RasterMask::testLevel0()` judge the anchor by and, for an anchor stored as
   the segmenters store it, the nucleus's first pixel at any scale of at least
   1. Dividing and rounding down would land one pixel before the nucleus where
   `llround` rounds down, losing the cell at a seam or beside a touching
   neighbour.
5. **Emit.** Each cell is traced and mapped to level 0 as every region is
   (6.7, *One tracer, one finisher*), measured, and emitted whole, never as a
   seam fragment, by the tile whose rect holds its nucleus's anchor pixel.

**Why it is exact at any tile size.** A pixel of a cell the tile owns lies within
`maximumNucleusSizePx - 1 + radiusPx` of the tile's rect, since the anchor
pixel is in the rect and the nucleus is at most that size, and every nucleus
competing for it has a pixel within `radiusPx` more. A competitor that leaves
the halo therefore shows a side of at least `maximumNucleusSizePx + 1` inside
it, so every tile judges it oversize alike, and one that does not leave it is
judged on its whole box. That is why the halo is
`2 · maximumNucleusSizePx + 2 · radiusPx` on every side, twice the size and
not once: with only `maximumNucleusSizePx + 2 · radiusPx`, an oversize
competitor cut by the halo's edge could look eligible in one tiling and oversize
in another. With twice the size in the halo, any nucleus that can influence a
tile's pixels is seen whole in that tile's halo, so it is judged the same at
every tile size; `ExpandCells.OversizeCompetitorCutByTheHaloIsJudgedTheSame`
pins this. The limit raster is read over the same rect. A cell is at most
`maximumNucleusSizePx + 2 · radiusPx` across.

**Tile invariance in Propagation.** The halo and the argument are the same,
because a step never costs less than its length. A path of cost at most
`radiusPx` therefore has at most that length, and every pixel on it lies within
`radiusPx` of both its ends. So any nucleus that can claim a pixel has a pixel
within `radiusPx` of it, and everything that decides the pixel lies within
`maximumNucleusSizePx - 1 + 2 · radiusPx` of the tile's rect, inside the halo.
Two paths of mathematically equal cost may compare either way in floating point,
but every tile whose halo holds them computes the same sums, so it compares them
alike. That the halo suffices is tested, not proven, as for the watershed
(`ExpandCells.PropagationTilingInvariantAtThreeSizes`).

CellProfiler's propagation weighs the spatial distance against the intensity
difference with a regularisation factor λ (0: intensity only; large: distance only).
At small λ a step can cost less than its length, so the straight-line reach is not
bounded by the cap, which is why this library's cost keeps the step length as a floor.

**What the weight decides.** The weight settles the competition between
neighbouring nuclei, not where a cell ends. Crossing an edge once adds only about
w · contrast to a path, and the rest of the radius is still available beyond it,
so stopping at the cytoplasm's edge is the job of `limit`. A dim line between two
cells costs about 2 · w · contrast to cross and climb out of, and the distance
advantage it has to outweigh is at most about `radiusPx`. The rule is
**w ≈ `radiusPx` / (2 · contrast)**, with contrast the difference between the
cytoplasm and the dim gap in plane 0's units. Where a nucleus touches the gap, the
step into it costs only its length and crossing costs only about w · contrast, so up
to twice the weight, `radiusPx` / contrast, is needed there. A very large weight makes any
intensity change cost more than the radius, so where the plane varies a cell
barely leaves its nucleus. A ceiling at the cytoplasm's typical value keeps stain
denser than the cytoplasm, such as the soft edge of a nucleus outside its detected
outline, from being charged, and leaves a paler gap its whole contrast; below the
cytoplasm it takes contrast from the gaps too. Weight 0 is the eight-neighbour path
distance, an octagonal approximation of the Euclidean one that goes around a limit; it does not
reproduce `"Distance"` pixel for pixel. `docs/algorithms/cell-propagation.md`
says when to use which.

**Ownership and the tag.** Each cell is tagged with its nucleus's anchor
(`OperationContext::emitObject`) and `provenanceBinding()` always names
`nuclei`. `provenanceEdge()` is `EmitEdge::Contains` with `containsEdges` (the
default) and `EmitEdge::NoEdge` without, so the run either asserts the nucleus a
child of its cell, `assertParent(nucleus, cell)`, or asserts nothing
(`05-pipeline.md` 5.5, *Parent edges and admission at the tag*). In both cases the
run admits the cell by its tag (`RunPlan::admitAtTag`, this operation's own
entry, which leaves other producers of the run judged by their own anchors):
the tile owning a cell is the one whose rect holds its nucleus's anchor, and a
restriction admits a cell exactly when it admits its nucleus. The stage runner's gate
(`04-workspace.md` 4.4) refuses `Contains` unless the cell layer is a proper
ancestor of the nucleus layer, so a caller declares the cell layer above the
nucleus layer.

**Measurements.** Each cell carries the measurements of its selection, as
`segment.connected_components` defines them, and its compartments' areas, fraction
and means, whatever the selection says (`PlaneMean` has no effect on cells); only
the integrated intensities depend on it. The nucleus is the cell's
pixels that the raster gives its nucleus's anchor. The cytoplasm is the rest without
`membraneWidthPx`; with it the rest is the membrane, defined below, and the
cytoplasm, the cell's pixels in neither of the other two:

| Name | Unit | Meaning |
|---|---|---|
| `nucleus.area`, `cytoplasm.area` | `SquarePixels` | the compartment's pixel count times the level scale squared (level-0 pixels); `area` stays the cell's |
| `membrane.area` | `SquarePixels` | with `membraneWidthPx` only: the same for the membrane |
| `nucleus.fraction` | `Dimensionless` | nucleus over the cell's pixels, a ratio of pixel counts |
| `nucleus.plane.<i>.mean`, `cytoplasm.plane.<i>.mean`, `cell.plane.<i>.mean` | `Intensity` | the mean of input plane *i* of the chain (not the scene channel) over the compartment |
| `nucleus.plane.<i>.integrated`, `cytoplasm.plane.<i>.integrated`, `cell.plane.<i>.integrated` | `Intensity` | with `IntensityIntegrated` selected: the sum of the same samples times the level scale squared; absent, as the mean is, without a sample |
| `membrane.plane.<i>.mean`, `membrane.plane.<i>.integrated` | `Intensity` | with `membraneWidthPx` only: the same two over the membrane, the second with `IntensityIntegrated` |
| `membrane.completeness` | `Dimensionless` | with `membraneThreshold` only: the stained sectors of the membrane over those that hold a sample, 0 to 1 |

`nucleus.fraction` is not `nucleus.area / area`: at a non-integer level scale
the polygon's level-0 vertices are rounded, its `area` drifts from the
compartments' pixel sum by O(perimeter), and the ratio could exceed 1. A plane
mean is summed in double in row-major order over the halo rect, NaN samples
skipped and infinite ones counted; the cell's sum is its nucleus's plus that of
its other pixels. A mean is **absent, not zero,** when its compartment has no sample
that is not NaN: with `cytoplasm.area` 0 no `cytoplasm.*` mean is set, and a
plane that is NaN on every nucleus pixel sets no `nucleus.plane.<i>.mean`.

**Membrane.** With `membraneWidthPx` W a pixel of the cell outside its nucleus is
membrane when some pixel that is not the cell's lies within
dx² + dy² ≤ (W + ½)² of it. At W = 1 that is the cell's outline, the pixels with an
outside pixel among their 8 neighbours. Every outside pixel counts: a neighbouring
cell's, one beyond the radius, one the limit blocks, one beyond the level, one of a
hole inside the cell, and one of a piece the one-piece rule dropped. A cell cut by the
limit therefore has membrane along the cut and is judged there. The nucleus is never
membrane, also where it reaches the boundary. The band lies inside the boundary growth
produced; the operation does not search for a stain ridge. `nucleus.*`, `cell.*` and
`nucleus.fraction` are the same to the bit with and without a width; only
`cytoplasm.*` changes.

With `membraneThreshold` T, `membrane.completeness` says how much of the ring is
stained. The band's pixels fall into 36 sectors of 10° around the centroid of the
nucleus's pixels. A sector holds when input plane `membranePlane` has a sample there
that is not NaN, and is stained when the mean of those samples is at or above T; the
completeness is the stained sectors over the holding ones. Sectors with no sample drop
out: those where the nucleus reaches the boundary, and in a small cell those no band
pixel falls into. The measurement is absent when no sector holds, and when the cell
has no pixel of its nucleus and so no centroid, which takes a raster whose anchors are
not its objects' first pixels.

W is chosen at the membrane's thickness, because a wider band dilutes the sector
means. T is chosen between the `membrane.plane.<i>.mean` of negative and of positive
cells, read from a run without a threshold: a ring whose sector means sit at T scores
about one half.

The halo is the same with and without a width. The band asks only whether a pixel is
the cell's, and a pixel can be the cell's only within `radiusPx` of the cell's own
nucleus, where the halo already decides every label. A pixel beyond the halo is never
the cell's, and the band test reads it as outside. The centroid and the
sectors are computed from offsets to the nucleus's anchor pixel, so the arithmetic is
the same in every tile. The band test costs O(W²) per cell pixel.
`docs/algorithms/cell-expansion.md` §7.1 describes the band in full.

**Counts.** The operation counts the oversize nuclei with
`OperationContext::countOversizeObjects()`, each by the tile whose rect holds
its anchor and only where the run would keep an object anchored there
(`OperationContext::admitsAnchor()`: the ROI exactly, then `mask()`), so the
count does not depend on the tile size and agrees with what the run keeps. It reaches the caller as
`Pipeline::oversizeObjectCount()`, `StageRunner::oversizeObjects()` and
`SlideRunResult::stageOversizeObjects()`. It uses no other counter.

**Validation.** `makeExpandCells()` refuses an empty `nuclei`, a `radiusPx` or
`maximumNucleusSizePx` outside 1 to 4096, a `limit` equal to `nuclei`, a `growth`
that is neither mode, an `intensityWeight` or `intensityCeiling` set with
`"Distance"`, and a `membranePlane` or `membraneThreshold` set without
`membraneWidthPx` ("parameter 'membranePlane' applies only with membraneWidthPx"),
each as `InvalidArgumentError` naming the key. A `membraneWidthPx` outside 1 to 32 and
a `membranePlane` outside 0 to 2 are refused by their setters, and by name at
creation. A negative `intensityWeight` is refused by its setter, and by name at
creation. A non-finite `intensityWeight`, `intensityCeiling` or `membraneThreshold`
is refused by its setter, and by name already by
`OperationParameters::setDouble()`. By name, an absent `radiusPx`
or `maximumNucleusSizePx` is refused as required ("parameter 'radiusPx' is
required"), not as out of range. The refusals that need the run's bindings
are made on the first tile of a run, before anything is emitted: that `nuclei` is
bound to one `Int64` plane and, when set, that a raster is bound under `limit`.
The plane-count refusals ("takes one to three planes ... the input has N", and
"membranePlane 2 but the input has 1 planes") are `Pipeline::validate()`'s.

**Memory.** The declared working set is 509 bytes per pixel of the halo'd
tile, itemised beside `kBytesPerPixel` and in the table of 6.2, in both growth
modes. It is dominated
by numerous tiny cells, measured at up to 456.3 bytes per pixel when every pixel
is a nucleus of its own, and under 46 on long thin cells. It is a declaration,
so it bounds how many tiles run at once and what the memory budget admits, and
the halo'd tile is large because the halo is: at `radiusPx` 10 and
`maximumNucleusSizePx` 120 with 256-pixel tiles the halo'd side is 776 pixels,
about 306 MB declared per tile. A membrane width W adds nothing per pixel and leaves
the halo as it is; it adds 8 · (2W + 1)² bytes per tile for the offsets of the band's
disc.

Verified by `tests/algorithm/test_expand_cells.cpp`: by-name and typed creation
(`ExpandCells.ParametersRoundTripByNameAndTyped`), the refusals
(`ExpandCells.ValidationRefusals`), the growth
(`ExpandCells.TwoDistantDiscsGrowByTheRadius`, `ExpandCells.BisectorBetweenTwoDiscs`,
`ExpandCells.RadiusOneGrowsOnePixelRing`), the limit and oversize rules
(`ExpandCells.LimitRasterStopsGrowthAndKeepsTheNucleusPiece`,
`ExpandCells.NaNInTheLimitBlocksLikeZero`,
`ExpandCells.NucleusOutsideTheLimitKeepsItsPixels`,
`ExpandCells.OversizeNucleusGetsNoCellAndBlocksNeighbours`,
`ExpandCells.OversizeCompetitorCutByTheHaloIsJudgedTheSame`), the measurements
(`ExpandCells.CompartmentMeasurementsMatchHandSums`,
`ExpandCells.MeasurementsAreInLevel0Units`,
`ExpandCells.NaNSamplesAreSkippedPerCompartment`) and the tiling
(`ExpandCells.TilingInvariantAtThreeSizes`,
`ExpandCells.NonIntegerLevelScaleKeepsEveryCellAtEveryTileSize`,
`ExpandCells.RestrictionAdmitsACellWhereItsNucleusIs`); `"Propagation"` by the
same file: its parameters (`ExpandCells.GrowthRoundTripsByNameAndTyped`,
`ExpandCells.IntensityWeightRefusedWithDistance`,
`ExpandCells.IntensityWeightRejected`,
`ExpandCells.IntensityCeilingRecordedOnlyWhenSet`,
`ExpandCells.IntensityCeilingRefusedWithDistance`,
`ExpandCells.IntensityCeilingRejected`, `ExpandCells.GrowthSpellingRefused`), the
rule (`ExpandCells.PropagationStopsAtADimGap`,
`ExpandCells.PropagationWeightZeroGrowsAnOctagon`,
`ExpandCells.PropagationDarkNucleusGrowsLikeAPaleOne`,
`ExpandCells.PropagationCeilingGrowsASoftDarkNucleusLikeAPaleOne`,
`ExpandCells.PropagationCeilingAtTheGapMovesTheBorderToTheMidline`,
`ExpandCells.PropagationCeilingWithInfiniteSampleBlocks`,
`ExpandCells.PropagationGoesAroundTheLimit`,
`ExpandCells.PropagationNonFinitePlaneBlocks`,
`ExpandCells.PropagationCompartmentsMatchHandSums`) and the tiling
(`ExpandCells.PropagationTilingInvariantAtThreeSizes`,
`ExpandCells.PropagationNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize`,
`ExpandCells.PropagationRestrictionAdmitsACellWhereItsNucleusIs`); the membrane by
the same file: its parameters (`ExpandCells.MembraneParametersRecordedOnlyWhenSet`,
`ExpandCells.MembraneParametersRejected`,
`ExpandCells.MembranePlaneBeyondTheInputIsRefused`), the band
(`ExpandCells.MembraneWidthOneIsTheOutline`,
`ExpandCells.MembraneWidthThreeMatchesTheBruteForceBand`,
`ExpandCells.TwoTouchingCellsHaveMembraneAlongTheirBorder`,
`ExpandCells.MembraneRunsAlongALimitCutAndTheLevelEdge`,
`ExpandCells.MembraneWiderThanTheCellLeavesNoCytoplasm`,
`ExpandCells.MembraneIntegratedIsOptIn`,
`ExpandCells.AnInfiniteMembraneSampleLeavesTheCytoplasmFinite`,
`ExpandCells.NoWidthLeavesEveryNumberAsBefore`), the completeness
(`ExpandCells.CompletenessOfAHalfStainedRing`,
`ExpandCells.CompletenessIsAroundTheNucleusCentroid`,
`ExpandCells.CompletenessIsOneAndZeroAtTheExtremes`,
`ExpandCells.CompletenessReadsTheChosenPlane`,
`ExpandCells.SectorsTheNucleusFillsDropOut`, `ExpandCells.ACutByTheLimitIsJudged`,
`ExpandCells.CompletenessIsAbsentWithoutASampleOrAThreshold`,
`ExpandCells.CompletenessIsAbsentWithoutANucleusPixel`) and the tiling
(`ExpandCells.MembraneTilingInvariantAtThreeSizes`,
`ExpandCells.PropagationMembraneTilingInvariantAtThreeSizes`,
`ExpandCells.MembraneNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize`); the flood by
`tests/algorithm/test_propagate_labels.cpp`
(`PropagateLabels.MatchesTheBruteForceReference`,
`PropagateLabels.WeightZeroIsTheOctagonalDistance`,
`PropagateLabels.TiesGoToTheSmallerAnchor`, `PropagateLabels.CapIsOnPathCost`,
`PropagateLabels.NonFinitePlaneBlocksNonSeeds`,
`PropagateLabels.NaNOnASeedCostsTheStep`,
`PropagateLabels.SeedStepCostsItsLength`,
`PropagateLabels.CeilingMatchesTheBruteForceReference`,
`PropagateLabels.CeilingClampsDenseStain`,
`PropagateLabels.CeilingLeavesPalenessCharged`,
`PropagateLabels.CeilingBelowEverySampleIsWeightZero`,
`PropagateLabels.CeilingRefusesNaNAndMinusInfinity`); the labelled distance by
`tests/algorithm/test_labelled_distance.cpp`
(`LabelledDistance.MatchesBruteForceOnRandomSeeds`,
`LabelledDistance.BeyondMaximumIsUnlabelled`,
`LabelledDistance.TiesGoToTheSmallerColumnThenRow`,
`LabelledDistance.SeedsKeepTheirOwnLabel`, `LabelledDistance.UniqueLabelsMatchBruteForce`,
`LabelledDistance.ThreeTiedColumnsGoToTheSmallest`,
`LabelledDistance.PaddedStrideMatchesDense`); through a workspace by
`tests/workspace/test_expand_cells_stage.cpp`
(`ExpandCellsStage.CellsCarryParentEdgesFromTheirNuclei`,
`ExpandCellsStage.ContainsEdgesOffGrowsCellsWithoutEdges`,
`ExpandCellsStage.LimitFromATissueLayer`,
`ExpandCellsStage.StageIsExactAcrossConfigurations`,
`ExpandCellsStage.PropagationWithALimitFromATissueLayer`,
`ExpandCellsStage.MembraneThroughAWorkspace`); and for the declared
working set by `WorkingSetSegment.ExpandCellsBoundedOnAdversarialInputs`,
`WorkingSetSegment.ExpandCellsPlaneMeanBoundedOnAdversarialInputs`,
`WorkingSetSegment.ExpandCellsDeclaresTheDiscOffsets` and
`WorkingSetSegment.CatalogMirrorsExpandCells`.

**The stages, as a caller declares them.** The layers are declared pixel, then
`tissue`, then `cells` beneath it, then `nuclei` beneath `cells`: the parent edge
needs the cell layer above the nucleus layer. One stage detects the tissue, one
writes the nuclei, and the cell stage reads `nuclei` through an anchor binding
(and `tissue`, the limit, through another), runs the chain that prepares the
planes to be measured and `segment.expand_cells` with a radius and a size in
analysis-level pixels (a caller converts from micrometres with the scene's pixel
size and the level scale), and writes `cells`. Re-running the nuclei stage marks
the cell stage stale through the layer-read path (`04-workspace.md` 4.5).

### Coarse-to-fine, as a supported pattern

`WatershedMarkers::AuxiliaryRaster` is the fine half of a two-stage
multi-resolution pass, and it is why `TileRasterSource` exists (`01-core.md`
1.9). A coarse stage runs at `analysisLevel` 3 or 4, where the whole slide is
10⁸ pixels or fewer and a whole-slide watershed is an ordinary in-memory
computation; it writes regions. A fine stage then runs at level 0 or 1 with
`readsLayerAsRaster` (`04-workspace.md` 4.2) binding those regions as pixels,
and segments detail the coarse level could not resolve — structure standing
above the coarse surface.

The two halves succeed for different reasons, which is worth keeping straight.
The coarse pass is correct because the whole slide fits; the fine pass is
correct because marker-controlled flooding is local. Neither inherits the
other's argument.

**What actually crosses between them is objects, and the representation goes
round a circle.** The coarse watershed floods pixels and produces a label
image; it traces basin contours to emit them as polygons, because UR-SEG-4
requires level-0 contours and `ObjectWriter` is the only way out of a stage;
the store holds polygons; and `makeLayerRasterSource` rasterises them back into
a plane at the fine level. Raster to polygon to raster, two conversions that
cancel.

That is the price of stages communicating only through a store that holds
objects and not pixels, and it is a price worth paying: the coarse result is
durable, so re-tuning the refinement re-runs only the fine stage; it is
queryable and exportable, so a basin can be inspected in QuPath; and the
rasterisation is per tile, so no whole-slide raster is ever built. A retained
in-memory buffer would have none of those properties, and persisting the label
image instead would need a raster layer in a store deliberately built around
objects.

**The conversion is lossy in one direction that a refinement must expect.** A
contour traced at level 4 has vertices on level-4 pixel corners, so mapped down
it lands on multiples of 16 and arrives at the fine stage as a **staircase with
16-pixel steps**. Which matters depends on the use:

- A refinement that **redraws** the boundary — flooding from its own markers,
  using the coarse basin only for membership and identity — is unaffected. The
  answer it needs is which basin a pixel belongs to, and that is right to
  within half a coarse pixel.
- A refinement that treats the coarse boundary as a **geometric reference**,
  constraining displacement to a band around it, reproduces the staircase
  faithfully. The band must exceed the step size, or the output carries the
  coarse grid as visible structure.

This is the argument for `ObjectAnchor` over any encoding of distance to the
coarse boundary: identity survives downsampling exactly, and geometry does
not.

What coarse-to-fine does **not** do is revise topology. A boundary the coarse
pass did not draw cannot be refined into existence, and two regions it merged
stay merged — the fine pass subdivides within coarse regions and moves their
edges, it does not re-partition them. An object whose separating feature is
gone at every level where the slide fits, and which is also larger than any
practical halo, is outside both arguments; a confluent sheet treated as one
region is the honest example, and it remains the one case needing a post-merge
pass the design does not have.

The pattern generalises past this operation. Any operation wanting coarse
context — background estimation for adaptive thresholding, tissue-aware
filtering, scale-space feature detection — reads it the same way, which is the
better reason to have built the binding than the one algorithm that prompted
it.

## 6.8 Measurements — `algorithm/measure/measure.hpp`

```cpp
enum class MeasurementKind : int32_t {
    Area, Perimeter, Centroid, BoundingBox,
    IntensityMean, IntensityStdDev, IntensityMin, IntensityMax,
    Shape,
    PlaneMean,      // opt-in: in no standard selection
    IntensityIntegrated  // opt-in likewise
};

class MeasurementSelection {                     // pimpl'd; empty until a kind is added
public:
    MeasurementSelection();                      // empty; does not allocate
    static MeasurementSelection standard();      // all of the above but the two opt-in kinds
    static MeasurementSelection geometryOnly();  // Area, Perimeter, Centroid, BoundingBox, Shape

    MeasurementSelection& add(MeasurementKind);
    MeasurementSelection& addAll();              // every kind, the opt-in ones included
    bool    contains(MeasurementKind) const noexcept;
    int32_t count() const noexcept;
};

/// Calibration is applied automatically from the scene's resolution metadata.
/// Reports whether it is available, by the rule of OperationContext::pixelSizeMicrons.
bool sceneIsCalibrated(std::shared_ptr<slideio::Scene>) noexcept;
double scenePixelSizeMicrons(std::shared_ptr<slideio::Scene>) noexcept;  // 0 if unavailable
```

**Requirements:** UR-SEG-5, UR-SEG-6, UR-IMG-2, UR-SEG-11.

Measurements live in `algorithm` rather than in their own module: they are
computed per object during extraction, share the catalog's declaration
machinery, and have no consumer that does not also use the catalog.

**The segmenters measure their own objects.** A selection is
a parameter of the operations that produce objects with intensity —
`segment.connected_components`, `segment.watershed`, `segment.multiresolution`,
`segment.refine_objects` and `segment.expand_cells`, bag key `measurements` (6.2), `standard()` by default, and
`segment.local_maxima` (`geometryOnly()` by default) — and their objects are measured
as they are finished (6.7). An earlier draft had a separate
`measure.object_measurements` operation over the run's intensity channels. It
could not have worked as a chain step: the objects it would measure are
emitted by an earlier operation and merged by the framework after that
operation's tiles close, so no later operation ever sees them, and a merged
object never passes through a later operation's `apply`. The intensity
channels are the run's own (`PipelineSpec::channels`), from plane 1 of the
segmenter's input onward, so the selection needs no `ChannelSelection` of its
own. They are measured on the scene's samples of those channels, as read,
whatever earlier steps of the chain did to the planes (6.7).

`standard()`, `geometryOnly()` and `addAll()` are not `noexcept`: the
selection is pimpl'd under C-2 and an empty one holds nothing, so filling one
allocates and may throw `std::bad_alloc`. `add` refuses a value that is not an
enumerator with `InvalidArgumentError`. A moved-from selection is empty.

`measure.intensity`, `measure.texture` and `measure.spots` (below) do not contradict this. They
measure the objects of a layer an earlier *stage* completed, which they read as a
raster, not objects their own chain produces.

**Names and units.** Every geometric measurement is in level-0 pixels,
whatever the analysis level:

| Kind | Names | Unit |
|---|---|---|
| `Area` | `area` | `SquarePixels` |
| `Perimeter` | `perimeter`, the length of every ring | `Pixels` |
| `Centroid` | `centroid.x`, `centroid.y` | `Pixels` |
| `BoundingBox` | `boundingBox.x`, `.y`, `.width`, `.height` | `Pixels` |
| `IntensityMean`, `IntensityStdDev`, `IntensityMin`, `IntensityMax` | `intensity.<c>.mean`, `.stddev` (population), `.min`, `.max`, for each measured channel c | `Intensity` |
| `Shape` | `compactness` (perimeter / √area), `smoothness` (perimeter / the box's perimeter) | `Dimensionless` |
| `PlaneMean` | `plane.<i>.mean`, for each input plane i of the segmenter | `Intensity` |
| `IntensityIntegrated` | `intensity.<c>.integrated` for each measured channel c, and `plane.<i>.integrated` when `PlaneMean` is selected too | `Intensity` |

`IntensityIntegrated` is the sum of the samples over the object's level-0 pixel
area: the sum at the analysis level times the level scale squared, NaN samples
skipped as the mean skips them. It crosses seams with the partials' sums, so it
does not depend on the tile size. Like `PlaneMean` it is opt-in: only `addAll()`
and an explicit `"IntensityIntegrated"` select it. It adds no partial, so no
segmenter declares a larger working set for it.

`PlaneMean` is the one kind that does not describe the scene. The intensity
kinds measure the scene's channels, as read, whatever earlier steps of the chain
did to the planes, so a condition such as "mean hematoxylin density under the
object", the plane `pixel.stain_deconvolution` and `pixel.gaussian_blur`
produced, could not be stored. `PlaneMean` records `plane.<i>.mean` for each of
the segmenter's input planes at the analysis level (NaN samples skipped,
accumulated in `double`), by every segmenter that takes a measurements
selection, through the shared finish step. A partial of it travels as an
`IntensityPartial` with the negative channel −(i + 1) (`05-pipeline.md` 5.1) and
crosses seams as the intensity means do (`05-pipeline.md` 5.7), so the value of an
object merged across a seam equals that of one finished inside a tile. It is not in
`standard()` or `geometryOnly()` and never in a default, so no existing output
changes; only `addAll()` and an explicit `"PlaneMean"` select it. It raises the
declared working set of `segment.connected_components` by 96 bytes per level
pixel and of `segment.watershed`, `segment.multiresolution` and
`segment.refine_objects` by 192 (6.2); `segment.local_maxima` and
`segment.expand_cells` declare nothing more for it, and `segment.expand_cells`
emits its compartment means under every selection (6.7).
`segment.refine_objects`' stage selects it
on the raw stage's watershed so that a junk selection can bound `plane.0.mean`
(6.7).

`Shape` has no `.um` variant: both figures are ratios of lengths. Neither is set
on an object whose area or bounding box is 0, and a stale value is removed: a
degenerate object has no shape, and a 0 would read as the most compact object
possible to a threshold.

`area` and `perimeter` come from `applyStandardMeasurements`, as do the
intensity statistics. The centroid is area-weighted, holes weighing
negatively, as `Polygon::centroid()` is, but **unrounded**: the finisher
computes it by the shoelace formula in `double`. When the run's pixel size s
is positive, each selected geometric measurement also gets a calibrated twin,
`<name>.um` in `Micrometres` (the pixel value × s) or `area.um2` in
`SquareMicrometres` (× s²). A kind not selected leaves no name behind, its
calibrated twin included.

Every accumulator is 64-bit. An intensity sum over a whole-slide tissue region
exceeds 2³¹ trivially, and UR-IMG-2's static check covers this path.

**Across a tile seam the operation emits partials, not measurements.** For a
region touching a boundary it calls `emitSeamFragment` with one
`IntensityPartial` per measured channel (`05-pipeline.md` 5.1, 5.7) instead of
finishing the measurement, because the rest of the object is in another tile.
`SeamMerger` merges the fragments into one polygon, combines the partials per
channel in canonical fragment order (ascending fragment anchor, ties by tile
index), and measures the result with `applyStandardMeasurements`
(`05-pipeline.md` 5.1). An object finished inside one tile is measured by the
same function, from its polygon and partials built the same way, and both then
pass through the operation's `finishObject`, so the two paths share one
formula rather than two that must agree. Area, perimeter, centroid, bounding
box and intensity statistics are then identical to single-tile processing —
bitwise for integer intensities whose sums stay below 2⁵³, to a relative
10⁻¹² for `Float32`, whose sums regroup with the tile size (`05-pipeline.md`
5.7) — which is what UR-SEG-3's acceptance criterion measures across three
tile sizes, and the reason the operation cannot simply average or sum what
each tile computed.

Measurements with a physical dimension are available in both pixels and
calibrated units. The pixel size comes from the scene through
`OperationContext::pixelSizeMicrons()` (`05-pipeline.md` 5.1): the mean of
SlideIO's x and y resolution when both are finite, positive and agree within
one part in a million. A scene lacking resolution metadata, or with anisotropic
pixels, yields pixel units only — no `.um` names, and no measurement with
`Measurement::isCalibrated()` true — and `sceneIsCalibrated()` returns false
for it: that is the documented indication UR-SEG-6 requires rather than a
silent fallback. `sceneIsCalibrated` and `scenePixelSizeMicrons` apply the same
rule as the run (`pixelSizeMicronsFromResolution`, `01-core.md` 1.5), so a
caller can tell before running what the objects will carry; a null scene, or
one whose resolution cannot be read, gives false and 0.

### `measure.intensity` — `algorithm/measure/measure_intensity.hpp`

```cpp
/// measure.intensity — Joint, uniform types, halo maximumObjectSizePx + 1.
/// Output: its input, unchanged. Writes no objects; asserts measurements.
class MeasureIntensityParameters {
public:
    MeasureIntensityParameters();
    MeasureIntensityParameters& objects(const char* auxiliaryName);          // required
    MeasureIntensityParameters& measurements(const MeasurementSelection&);   // the four intensity kinds
    MeasureIntensityParameters& maximumObjectSizePx(int32_t);                // 256
    MeasureIntensityParameters& prefix(const char*);                         // ""
};
OperationPtr makeMeasureIntensity(const MeasureIntensityParameters&);
```

**Requirements:** UR-SEG-14.

It measures the planes of its own chain under the objects of another layer, and
attaches the results to those objects. Two uses need it: a marker measured in a
stain plane under nuclei segmented from another channel, and imported objects,
which no segmenter of this library measured. The stage declares the layer twice:

```cpp
StageDefinition measure("marker");
measure.readsLayerAsRaster("objects", nuclei, LayerRasterContent::ObjectAnchor)
       .annotatesLayer(nuclei)
       .pipeline(PipelineSpec()
           .operation("pixel.stain_deconvolution", stains)
           .then(makeMeasureIntensity(
               MeasureIntensityParameters().objects("objects").prefix("dab"))));
```

**What it stores.** For each plane p of its input it sets
`intensity.<p>.mean`, `.stddev` (population), `.min` and `.max` as selected, and
`plane.<p>.mean` for `PlaneMean`, each after the prefix: `dab.intensity.0.mean`.
With `IntensityIntegrated` it also sets `intensity.<p>.integrated`, the sum of
the plane's samples times the level scale squared, and with `PlaneMean` as well
`plane.<p>.integrated`.
Here p is the index of the *chain's plane*, not of a scene channel as in the
segmenters' names above, and the prefix is what keeps the two apart. Without one,
a layer whose segmenter already stored `intensity.0.mean` would hold two
measurements of one name, one produced and one asserted. The unit is `Intensity`.
NaN samples are skipped, an object without a sample gets nothing for that plane,
and a figure that is not finite is left out. The geometric kinds are refused when
the operation is created, because the pixels a tile sees do not carry the object's
exact geometry.

The measurements are assertions of the stage (`03-storage.md` 3.7). The layer's
objects, and the stage that produced them, are unchanged, and re-running the
measuring stage replaces its own figures only.

**Which tile measures an object.** The raster gives every pixel the anchor of the
object covering it, and of overlapping objects the one with the smallest id. The
tile whose core holds the anchor, and only that one, measures the object, over
every pixel of its halo'd rectangle that carries the anchor. An anchor on or
beyond the level's right or bottom edge is judged at the last column or row. Under
a restriction the object is measured where the restriction admits its anchor
(`05-pipeline.md` 5.5). The halo is `maximumObjectSizePx` + 1 on every side, the
extra pixel because an anchor may lie one pixel beyond the object's own pixels. So
an object no larger than the declared size is measured whole, once, and equally at
every tile size.

**An object larger than the declared size.** When the pixels of an owned object
reach a side of the halo'd rectangle that lies inside the level, the object may
continue beyond it. It is not measured, and it is counted through
`countTruncatedObjects()`, so the stage's `truncatedObjects` shows it.

> **Limit.** The operation sees the raster, not the geometry, so it cannot
> recognise every oversize object. An object with parts farther apart than the
> declared size, or whose pixels at the halo's side lie under an object with a
> smaller id, is measured over the pixels that are visible and is **not** counted
> truncated. Its figures describe a part of the object. When a later operation of
> the chain has a halo, the tiles overlap and can find different figures for such
> an object; the annotation writer refuses the second, and the stage fails.
> `maximumObjectSizePx` must cover the largest object of the layer. The
> foundations design (§6.6) asked for every oversize object to be skipped, which
> needs the object's bounding box in the operation.

It measures the planes at the analysis level of the run. A chain that starts with
`pixel.from_auxiliary` is accepted: the operation measures the chain's planes,
never `sourceInput()` (`05-pipeline.md` 5.5).

### `measure.texture` — `algorithm/measure/measure_texture.hpp`

```cpp
/// measure.texture — Joint, uniform types, halo maximumObjectSizePx + 1.
/// Output: its input, unchanged. Writes no objects; asserts measurements.
class MeasureTextureParameters {
public:
    MeasureTextureParameters();
    MeasureTextureParameters& objects(const char* bindingName);     // required
    MeasureTextureParameters& features(const char* list);           // all four
    MeasureTextureParameters& levels(int32_t);                      // 8
    MeasureTextureParameters& range(double minimum, double maximum);// each object's own
    MeasureTextureParameters& distancesPx(const char* list);        // "1"
    MeasureTextureParameters& windowPx(int32_t);                    // 5
    MeasureTextureParameters& maximumObjectSizePx(int32_t);         // 256
    MeasureTextureParameters& prefix(const char*);                  // ""
};
OperationPtr makeMeasureTexture(const MeasureTextureParameters&);
```

**Requirements:** UR-SEG-19, UR-SEG-14.

It measures the texture of the planes of its own chain under the objects of
another layer, and attaches the results to those objects. The stage declares the
layer twice, with `readsLayerAsRaster` and `annotatesLayer`, as for
`measure.intensity`. The formulas and worked values are in
`docs/algorithms/texture.md`.

**What it stores.** For each plane p of its input, each name after the prefix:

| Feature | Names | Unit |
|---|---|---|
| `Haralick` | `texture.<p>.haralick.<d>.<statistic>` for each distance d and the thirteen statistics `angularSecondMoment`, `contrast`, `correlation`, `variance`, `inverseDifferenceMoment`, `sumAverage`, `sumVariance`, `sumEntropy`, `entropy`, `differenceVariance`, `differenceEntropy`, `informationMeasure1`, `informationMeasure2` | `Dimensionless` |
| `LocalBinaryPatterns` | `texture.<p>.lbp.<bin>`, bin 0 to 9, each the share of the counted pixels | `Dimensionless` |
| `Entropy` | `texture.<p>.entropy`, in bits | `Dimensionless` |
| `LocalStdDev` | `texture.<p>.localStdDev` | `Intensity` |

Here p is the index of the chain's plane, as for `measure.intensity`, and d the
distance as a number, so `"01"` is named `1`. The measurements are assertions of
the stage, and re-running it replaces its own figures only.

**Only the object's own pixels count.** A pixel pair, an eight-pixel
neighbourhood or a window counts only when it lies wholly in the object. So the
halo does not grow with the distances or the window, and no neighbouring object
enters a figure. A NaN sample counts as outside the object. An object without a
finite sample in a plane gets nothing for that plane. A family with no pair,
neighbourhood or window to count records nothing, and a figure that is not finite
is left out.

**Quantisation.** `Haralick` and `Entropy` work on `levels` grey levels. A sample
v is in level ⌊(v − lo) / (hi − lo) · `levels`⌋, at most `levels` − 1. Without a
range, lo and hi are the object's own smallest and largest finite samples in the
plane, so the figures do not change with the object's brightness or contrast. With
`rangeMin` and `rangeMax` they are those, the same for every object, and a sample
outside is clipped to the nearer end. When lo equals hi, every sample is in level
0. `LocalBinaryPatterns` and `LocalStdDev` use the samples as they are.

**The four directions are averaged per statistic.** At each distance d the
symmetric co-occurrence matrix is counted over the offsets (d, 0), (d, d), (0, d)
and (−d, d). Each statistic is the mean over the directions that have a pair and
where it is defined: `correlation` is undefined where the marginal variance is 0,
and `informationMeasure1` where the marginal entropy is 0. The other statistics
keep their own directions. So a thin or uniform object keeps the figures it has.

**The walk is that of `measure.intensity`.** The two operations and `measure.spots` use
`src/algorithm/measure/detail/owned_objects.hpp`: the binding check, which tile
measures an object, the treatment of the level's edge and of a restriction, and
the object that reaches a side of the walked rectangle, which is skipped and
counted through `countTruncatedObjects()`. The walked rectangle is the tile grown by
`maximumObjectSizePx` + 1 on every side. For `measure.intensity` and `measure.texture` it is
the halo'd rectangle; for `measure.spots` it is the inner one, and the halo is wider (below).

> **Limit.** That of `measure.intensity`: an object with parts farther apart than
> the declared size, or whose pixels at the halo's side lie under an object with a
> smaller id, is measured over the pixels that are visible and is **not** counted
> truncated. `maximumObjectSizePx` must cover the largest object of the layer.

It measures the planes at the analysis level of the run, and the distances and the
window are in pixels of that level. Figures of two levels are not comparable.

### `pixel.texture` — `algorithm/pixel/texture.hpp`

```cpp
/// pixel.texture — Joint over exactly one plane, halo windowPx / 2.
/// Output: one plane per selected figure. Writes no objects, asserts nothing.
class PixelTextureParameters {
public:
    PixelTextureParameters();
    PixelTextureParameters& features(const char* list);             // the six default planes
    PixelTextureParameters& levels(int32_t);                        // 8
    PixelTextureParameters& range(double minimum, double maximum);  // the input type's
    PixelTextureParameters& distancesPx(const char* list);          // "1"
    PixelTextureParameters& windowPx(int32_t);                      // 15
};
OperationPtr makePixelTexture(const PixelTextureParameters&);
```

**Requirements:** UR-SEG-20.

It writes the figures of `measure.texture` at every pixel of the level, over the square
window centred on it. It is a pixel operation and measures no object; it stands here beside
the operation whose kernels it shares (`src/algorithm/detail/texture_kernels.hpp`). The
planes are an ordinary raster, which a stage stores with `writesRaster`. The formulas and
examples are in `docs/algorithms/texture-planes.md`.

**The order of the planes is fixed**, whatever the order of `features`: for each distance
ascending, the selected `haralick` statistics in the order of the table of
`measure.texture`; the selected `lbp` bins ascending; `entropy`; `localStdDev`. The default
is six planes: `haralick.angularSecondMoment`, `haralick.contrast`,
`haralick.inverseDifferenceMoment`, `haralick.entropy`, `entropy` and `localStdDev`. All
figures at *D* distances are 13*D* + 12 planes. A raster stores no plane names, so the order
is part of the contract.

**The window is clipped to the level**, so every pixel has a value. A NaN sample is left out
of every window, and an infinite one is a sample of the end level. A pixel pair counts with
both ends in the window, and a local binary pattern with its centre and all eight neighbours
in it. A figure that is not defined is NaN: `correlation` and `informationMeasure1` in a flat
window, every `haralick` plane without a pair, every `lbp` plane without a centre,
`localStdDev` with an infinite sample, and every plane without a sample.

**The grey levels span one range for every window**: `rangeMin` to `rangeMax`, or the range
of an integer input type. A float input needs the two parameters. Its absence is found **at
the first tile, not at validation**: the catalog holds every instance of an operation to one
`supportedTypes()`, and neither that nor `outputType()` may depend on both the parameters and
the input type. `apply()` throws `UnsupportedDataTypeError` naming the type and both keys.

**Why it is tile-invariant.** The halo is half the window, so a tile sees every window of its
pixels whole. The matrices and histograms are counts, which slide without rounding.
`localStdDev` keeps for each column of the window the count, the mean and the sum of squared
deviations of that column's samples alone (Welford), and merges the columns from left to
right afresh at every pixel. Nothing in it comes from the rest of the tile, so an extreme
sample outside the window does not change it, and a flat window gives exactly 0 for every
input type. Every plane is therefore the same bit for bit at every tile size.

> **Difference.** `localStdDev` is here the deviation of the window's samples that are not
> NaN. `measure.texture` records the mean over the whole windows inside the object, and
> nothing when none fits.

### `measure.spots` — `algorithm/measure/measure_spots.hpp`

```cpp
/// measure.spots — Joint, uniform types, every type but Int64 and UInt64, halo
/// maximumObjectSizePx + 1 + minimumDistancePx + ceil(3 * sigmaMaxPx).
/// Output: its input, unchanged. Writes no objects; asserts measurements.
class MeasureSpotsParameters {
public:
    MeasureSpotsParameters();
    MeasureSpotsParameters& objects(const char* bindingName);       // required
    MeasureSpotsParameters& sigmaMinPx(double);                     // 2.0
    MeasureSpotsParameters& sigmaMaxPx(double);                     // 2.0
    MeasureSpotsParameters& scales(int32_t);                        // 1
    MeasureSpotsParameters& polarity(BlobPolarity);                 // Bright
    MeasureSpotsParameters& minimumDistancePx(int32_t);             // 5
    MeasureSpotsParameters& minimumValue(double);                   // 0.0
    MeasureSpotsParameters& ratios(const char* list);               // ""
    MeasureSpotsParameters& maximumObjectSizePx(int32_t);           // 256
    MeasureSpotsParameters& prefix(const char*);                    // ""
};
OperationPtr makeMeasureSpots(const MeasureSpotsParameters&);
```

**Requirements:** UR-SEG-21, UR-SEG-14.

It counts the small dots of each plane of its own chain under the objects of another
layer, and attaches the results to those objects: FISH signals or RNAscope transcripts per
nucleus. The stage declares the layer twice, with `readsLayerAsRaster` and
`annotatesLayer`, as for `measure.intensity`. The choice of parameters and the limits are
in `docs/algorithms/spots.md`.

**What it stores.** For each plane p of its input, and for each pair p/q of `ratios`, each
name after the prefix:

| Name | Value | Unit | Left out |
|---|---|---|---|
| `spots.<p>.count` | the number of spots | `Dimensionless` | never: 0 is asserted |
| `spots.<p>.peak.sum` | the sum of the plane's samples at the spots, 0 without one | `Intensity` | when not finite |
| `spots.<p>.peak.mean` | that sum over the count | `Intensity` | without a spot, or when not finite |
| `spots.ratio.<p>.<q>` | `spots.<p>.count` over `spots.<q>.count` | `Dimensionless` | when plane q has no spot |

Here p is the index of the chain's plane, as for `measure.intensity`. The peak figures read
the plane, not the response.

**The spots are those of the seeding chain.** They are the pixels of which
`segment.local_maxima` (6.7) makes objects on plane 0 of `pixel.blob_response` (6.4), run on
that plane with the same parameters. The code is shared, not copied: the scales and the
response are `src/algorithm/detail/blob_scales.hpp`, the detector
`src/algorithm/detail/strict_maxima.hpp`. The response is rounded to `Float32` unless the
plane is `Float64`, as the chain stores it, because two responses that differ in double can
tie once stored. Pixels beyond the level are NaN to the detector and never come first. What
is not finite follows the chain too: a NaN sample silences every pixel whose kernel reaches
it, and an infinite one hosts no spot while pixels near it may.

**Whose spot it is** the anchor raster decides at the spot's pixel. Where it holds −1, no
anchor, the spot is nobody's.

**Two rectangles.** The objects are walked, and truncation judged, over the inner rectangle,
the tile grown by `maximumObjectSizePx` + 1. Around it lies the window that decides a maximum
at its side, and around that the reach of the kernel; the three make the halo. An object with
a pixel on a side of the inner rectangle that lies inside the level is skipped and counted
through `countTruncatedObjects()`. Judged on the halo'd rectangle, an object could leave the
inner one unnoticed and lose the spots in between, a number that would depend on the tile.
The helper of `measure.intensity`, `src/algorithm/measure/detail/owned_objects.hpp`,
therefore takes the rectangle the anchors cover and the one that is walked separately. The
other two operations give the halo'd rectangle for both.

**Refusals at the first tile.** The plane count is unknown when the operation is created, so
a plane that `ratios` names and the input does not have is refused by the first tile, before
anything is asserted: `measure.spots: parameter 'ratios' names plane 3, but the input has 2
planes`. The detector indexes pixels with an `int32`, so a tile grown by the inner margin and
the distance to 2³¹ − 1 pixels or more is refused with `measure.spots: the tile has too many
pixels to search`, as by `segment.local_maxima`.

**Why it is tile-invariant.** Every response comes from the pixel's own window in one fixed
order, every maximum from its whole window, and the samples are summed in an order that
follows the level's coordinates. Every figure of an object within `maximumObjectSizePx` is
the same bit for bit at every tile size.

> **Limit.** That of `measure.intensity`, on the inner rectangle: of an object with parts
> farther apart than the declared size, a part beyond the inner rectangle is neither counted
> nor makes the object truncated, and so it is where the object's pixels at that side lie
> under an object with a smaller id. `maximumObjectSizePx` must cover the largest object of
> the layer.

## 6.9 Correctness references

UR-ALG-6 requires each algorithm to carry a documented correctness reference
and a test asserting agreement within a stated tolerance. This matters more
here than in most catalogs: the library takes no numerical compatibility with
OpenCV — own names, own parameters, own numerics — so nothing external supplies
that proof, and UR-QA-2 only shows that tiling does not change a result, not
that the result is right.

| Operation | Reference kind |
|---|---|
| Colour conversion | Analytic, round-trip within documented tolerance |
| Stain deconvolution | Synthetic image composed from known vectors; recovers component intensities |
| Gaussian, Sobel, Scharr, Laplacian | Analytic response to synthetic input |
| Blob response | Analytic response of a Gaussian blob and of a disc; the definition summed per pixel |
| Median, bilateral | Published definition, small-image reference |
| Canny | Published definition; OpenCV's `Canny` on one tile; tiling within the declared hysteresis reach |
| Morphology | Analytic on synthetic binary shapes |
| Otsu | Full in-memory histogram of the same slide |
| Connected components | Synthetic objects of known count and shape |
| Contours | Synthetic label rasters of known regions, touching and nested |
| Measurements | Analytic values for synthetic objects of known dimensions |
| Plane arithmetic, rescaling | Analytic: the same formula in double precision, sample by sample |
| Bound raster as planes | Identity with the bound raster |
| Intensity under another layer's objects | Analytic: per-object sums in double precision over the pixels the anchor raster assigns |
| Spots under another layer's objects | Analytic: dots of known position and height; the maxima of the blob response found by the seeding chain |
| Tissue detect | Labelled test corpus, area within documented tolerance; in v1 analytic on synthetic tissue and glass (below) |
| Local maxima | Published definition; the rule evaluated by brute force over every pixel's window |
| Watershed | Synthetic touching discs of known centres and radii; recovered count, area and centroid within tolerance |
| Multiresolution segmentation | Published fusion-factor definition applied to a supplied partition, on a synthetic mosaic of known regions; region count and per-region area exact |
| Distance weight | Published definition (exact Euclidean distance) times the sample; brute force over the background pixels |
| Refine objects | Synthetic raw objects of known pieces and selections; the rule applied in one block (whole-image reference); the neck test and absorption on hand-built piece grids |

The operations that exist state their reference through
`OperationCatalog::correctnessReference` and are tested to these tolerances:

| Operation | Reference | Tolerance the tests assert |
|---|---|---|
| `pixel.colour_convert` | Analytic: IEC 61966-2-1 sRGB, CIE 1976 L\*a\*b\* with D65 white, hexcone HSV, ITU-R BT.601 luma | Known values within 10⁻³ (pure red is L\*a\*b\* 53.2408, 80.0925, 67.2032; white is 100, 0, 0; HSV of pure red is 0, 1, 1) and BT.601 grey within 10⁻⁴; RGB → HSV → RGB and RGB → Lab → RGB round trips over a 512 × 512 grid of `Byte` colours within 10⁻³ on the 0 to 255 scale; tiled output bitwise equal to one tile |
| `pixel.stain_deconvolution` | Ruifrok and Johnston, *Anal Quant Cytol Histol* 23:291–299 (2001); synthetic images composed from known vectors | Amounts 0 to 1 recovered within 0.01 for H&E and H-DAB wherever every channel's intensity is at least 64 (darker pixels are limited by the input's 8-bit quantisation); white within 10⁻⁶ of zero; a three-stain pixel within 0.01 |
| `pixel.threshold_fixed` | Analytic: foreground exactly when strictly above (or below) the value; NaN background | Exact, on every type, including `Int64` around 2⁵³; tiled output bitwise equal to one tile |
| `pixel.threshold_otsu` | Otsu, *IEEE Trans SMC* 9:62–66 (1979); a full in-memory histogram of the same slide | Exact: the same threshold bin and output at 1, 4 and 8 workers and tile sizes 64, 100 and 257, and under a restriction the bins of only the admitted pixels |
| `pixel.threshold_multi_otsu` | Liao, Chen, Chung, *J Inf Sci Eng* 17:713–727 (2001); a brute force over every boundary set of a small histogram; the Otsu rule itself for two classes | Exact: with 2 classes the threshold bin equals `pixel.threshold_otsu`'s on random histograms, including above 1,024 bins; the brute force gives the same bin on random histograms of up to 64 bins and 2 to 5 classes, ties included; a trimodal image gives the boundaries between its modes; the streamed whole slide equals a full in-memory histogram, and tiled output equals one tile |
| `pixel.threshold_percentile` | The empirical quantile: the smallest bin whose cumulative count reaches ⌈percentile · count / 100⌉, by hand on small histograms | Exact: the bin at 0, 25, 50, 99.9 and 100 on small histograms, the target exact at every total to a resolution of 1e-6 percent, percentile 7 of 100 counts giving 7, 32.2 of 500 giving 161 and 99.999 of 17,179,899,999 giving 17,179,728,201; the streamed whole slide equals a full in-memory histogram, and tiled output equals one tile |
| `pixel.threshold_adaptive` | Analytic: window mean (or Gaussian-weighted mean) minus the offset, against a direct per-pixel computation | Exact: a `Mean` step edge analytically, `Gaussian` on random `Float32` against the direct computation; tiled output bitwise equal to one tile for both methods on `Float32` and `UInt16` |
| `pixel.math` | Analytic: the documented formula per pixel in `double` | Equal to the reference for every operation, every sample type and each kind of operand; division by zero 0; `Invert` per type family; the logarithm of 0 and an overflowing exponential saturated; tiled output equal to one tile |
| `pixel.rescale` | Analytic: the affine map in `double`; the range by a scan of the whole image | Equal to the reference on every type, integral output included, at tile sizes 64 and 37; non-finite samples not widening the range; the range under a restriction that of the admitted pixels; a percentile the lower edge of its bin; a constant plane at `outputLow` |
| `pixel.from_auxiliary` | Identity: output equals the bound raster | Exact, for all planes of a stored raster, for one plane, and for a rasterised layer |
| `pixel.convert_type` | Analytic: the documented rounding and overflow rules at each type's minimum, maximum and overflow | Exact bit patterns, including ties to even and the `Float16` limit |
| `pixel.gaussian_blur` | Analytic: a normalised Gaussian kernel's response to constant, linear and impulse images | A constant image unchanged exactly and a linear ramp reproduced within 10⁻⁹, away from the level's edge; an impulse gives the outer product of the 1-D kernel within 10⁻¹⁵; random `Float64` equal bit for bit to a direct per-pixel computation in the stated order; size 1 the identity; tiled output bitwise equal to one tile on `Float32` and `UInt16` |
| `pixel.sobel`, `pixel.scharr`, `pixel.laplacian` | Analytic: responses to polynomial images; the coefficients of OpenCV's `getDerivKernels` (Scharr [3 10 3] × [−1 0 1]) | Exact: Sobel 8 on x, y and x², Sobel of size 1 2 on x, Scharr 32 on x, Laplacian of size 1 4 on x² + y² and of size 3 8 on x²; the impulse response equals the coefficients' outer product, which equals OpenCV's `Sobel`, `Scharr` and `Laplacian` exactly, for every order and size; tiled output bitwise equal to one tile |
| `pixel.blob_response` | Analytic: the scale-normalised Laplacian of Gaussian of a Gaussian blob and of a disc (Lindeberg, *Int J Comput Vis* 30:79–116 (1998)); the definition summed directly over each pixel's window | A Gaussian blob of amplitude A and width s answers A/2 at scale s in the continuum: with A = 100 and s = 3 the response is within 5% of 50 (the discrete kernel, ending at 3σ, gives 47.85), the scale reported is exactly s, and the sign follows the polarity; a disc of radius 8 peaks at its centre at the scale nearest R/√2; a patterned plane equal to the direct sum within 10⁻⁹, the winning scale exactly; a constant plane exactly 0 away from the level's edge; a NaN where any scale's window holds one; tiled output bitwise equal to one tile at tile sizes 64, 100 and 257, both planes |
| `pixel.median_blur` | Published definition: the middle value of the sorted window, against a direct sort | Exact: equal to the direct sort on random `Byte`, `UInt16`, `Float32` and full-range `Int64`; `Byte` through OpenCV equal to `UInt16` through the module's own selection; a constant sample kept bit for bit in all eleven types; NaN above every number; tiled output bitwise equal to one tile on `Byte` and `Float32` |
| `pixel.distance_transform` | Published definition: exact Euclidean distance (Felzenszwalb and Huttenlocher, *Theory of Computing* 8:415–428 (2012)); brute force over all background pixels | Exact: equal to the brute-force distance, clamped at the maximum, on random 0/1 `Byte` masks at maximums 3, 8 and 32, the level's edge counting as background; the centre of a disc equal to the brute force; a NaN sample background and a negative one foreground; output `Float32` for every input type; at maximums 300 and 1000 on sparse masks; over the 4096-pixel row of a context 8192 pixels wide, at maximum 2048 the final review's case (background 545 and 568 rows away at columns 4481 and 6081, where a `float` breakpoint gives √949889 for √949888) and sparse background at maximums 2048 and 4096; tiled output bitwise equal to one tile on `Byte` and `Float32`, at maximum 600 on a sparse mask, and at maximum 1100 on a sparse 3000 by 2600 level whose distances run to the maximum, at tiles 1000 and 1536, the single tile equal to the brute force on a lattice |
| `pixel.fill_holes` | Published definition: background components enclosed within the declared size; a brute-force flood fill | Exact: equal to the flood fill, over the whole image, on random masks (60 by 50, 55% foreground) at sizes 2, 4 and 8 with the area absent and 6; a hole of 5 by 5 filled and one of 6 by 6 not at size 5; an area of 16 filled and of 15 not; a U open to the level edge unfilled; a ring closed only diagonally filled; nested rings; NaN background; output `Byte` 255 for `UInt16` and `Float32`; tiled output bitwise equal to one tile at tiles 64, 100 and 257 on `Byte` and `Float32`, with holes across the seams |
| `pixel.remove_large_objects` | Published definition: 8-connected foreground components within the declared size; a brute-force flood fill | Exact: equal to the flood fill, over the whole image, on random masks (60 by 50, 55% and 30% foreground) at sizes 2, 4 and 8; at size 5 a 5 by 5 square and 1 by 5 bars kept and objects of 6 by 5, 5 by 6 and 1 by 6 removed; six pixels on a diagonal one object removed and, with a gap, two kept; a 3 by 3 object in either corner of the level kept and a 10 by 3 one along its top edge removed; NaN background, splitting a 4 by 4 and a 3 by 4 block that would form an 8 by 4 object; output `Byte` 255 for `UInt16` and `Float32`; at size 32 on a 360 by 330 mask of rectangles of 20 to 39 pixels a side, specks, one blob of 120 by 90, and objects exactly at the bound (32 by 32 squares and 32 by 1 and 1 by 32 bars) across a seam of each tile size, kept, the single tile equal to the flood fill and tiled output bitwise equal to it at tiles 64, 100 and 257 on `Byte` and `Float32`; a context of 2³¹ pixels refused naming the count and a smaller tile size (release builds) |
| `pixel.bilateral_filter` | Tomasi and Manduchi, *ICCV* 1998; a direct per-pixel computation | Exact: `Float64` equal bit for bit to the direct computation and `Float32` to its rounding, also with NaN neighbours left out of both sums; an infinite centre kept and its finite neighbours exact; a 0/200 step edge kept within 10⁻⁶ and the neighbours of a NaN within 10⁻¹² of a constant; tiled output bitwise equal to one tile on `Byte` and on `Float32` with NaNs, and a column shift giving the same bits on `Float32` and `Float64` |
| `pixel.morph_erode`, `pixel.morph_dilate`, `pixel.morph_open`, `pixel.morph_close` | Analytic: erosion and dilation of synthetic binary shapes by known elements | Exact: squares eroded, dilated, opened and closed to their analytic shapes in all five types; on NaN-free input equal to OpenCV's `morphologyEx` on the zero-padded image in all five types; a NaN in the window gives NaN; the level's edge erodes inward; tiled output bitwise equal to one tile on `Float32` and `UInt16`, and on `Float32` with NaNs and signed zeros, and a column shift giving the same bits on `Float32` and `Float64` |
| `pixel.canny` | Canny, *IEEE TPAMI* 8:679–698 (1986); OpenCV's `Canny` on one tile | Exact on one tile against `cv::Canny` of the zero-padded level, at apertures 3, 5 and 7; tiled output equal to one tile where every edge is strong; on a weak chain longer than the reach, the pixels tiling changes there are dropped ones, each further than 32 pixels from every strong one; thresholds beyond every reachable magnitude, up to 10¹², give no edges; the complexity note states the bound verbatim |
| `segment.connected_components` | Analytic: known rectangles, rings with holes and diagonal chains | Exact counts, rings, areas, perimeters, centroids, bounding boxes, calibrated twins and intensity statistics; diagonal neighbours one object 8-connected and two 4-connected; NaN and 0 background in every type; NaN intensity samples skipped, the mean, minimum and maximum exact and the standard deviation within 10⁻⁹ relative of a direct computation; objects identical to one tile at tile sizes 64, 100 and 257, both connectivities — geometry and integer intensities exact, `Float32` intensities within 10⁻¹² relative; an object across four tiles with a hole cut by both seams, and an 8-connected chain across a tile corner, each one object equal to one tile; an area bound applied to merged objects; a filtered run storing fewer objects |
| `segment.contours` | Analytic: label rasters of touching regions, holes filled by other labels or by background, `Float32` labels one ulp apart | Exact counts, shared rings, areas and perimeters; `Float32` labels compared exactly, -0 and NaN background; fragments keyed by their value; objects identical to one tile at tile sizes 64, 100 and 257 with regions of different values touching across seams, and at 25, 50 and 64 on a checkerboard of two adjacent `Float32` labels |
| `segment.local_maxima` | Published definition: the rule of 6.7 evaluated by brute force over every pixel's whole window; known peaks and plateaus | Exact: the set of maxima equal to the brute force over a 300 × 260 level at distances 2, 5 and 40, floors of 0 and below; a plateau giving its topmost, then leftmost, pixel; a value at the floor no maximum, and one that is not a maximum still suppressing; NaN never a maximum and suppressing nothing; area, centroid, plane means and integrated intensities of a seed exact at level scales 1 and 2; a restricted run keeping exactly the maxima inside it; objects identical to one tile at tile sizes 64, 100 and 257, with maxima on the seams, and none handed to the seam merger |
| `segment.watershed` | Analytic: two touching discs of radius 10, centres 16 apart, whose distance transform is flooded | Two objects, each with an area within 5% of the disc less half the shared lens and a centroid within 1 pixel of the analytic one, their areas summing exactly to the union; plateau markers at their topmost-leftmost pixel; anchor-raster markers; objects identical to one tile, exactly, at tile sizes 64, 100 and 257 over thirty pairs of touching discs; a region beyond the spacing fails with the reach error at every tile size, never a partial segmentation. With `unreachedForeground` `"Drop"`: a strip longer than the spacing keeps the part within reach and drops the rest, an unmarked object is dropped whole, the dropped count equals the analytic one, Drop equals Fail on every input Fail runs at every tile size, and the random-input harness of 6.7 finds tiled Drop identical to single-tile Drop and to a whole-image model |
| `segment.tissue_detect` | Analytic: pink ellipses with one-pixel holes on grey-noise glass with dust | Detected area within 1% of the ellipses' analytic area at level 0, the holes closed; a 2-pixel gap bridged at radius 2 and left open at 0; at analysis level 2 areas in level-0 pixels (16 per level-2 pixel) within the staircase bound 16 · 4 · (a + b + 1) of the analytic area; calibrated area and perimeter exact; objects identical to one tile, exactly, at tile sizes 64, 100 and 257 and closing radii 0, 2 and 5, across bars and gaps on seams at every phase; `UInt16` samples (the `Byte` slide × 257) giving the same objects as `Byte`; fluorescence: two blobs bright in different channels over 0 to 4 glass noise and an exact-zero band give the blobs' area within 1% with a fixed and a triangle cut-off, the triangle equal to OpenCV's on `Byte` (random and shaped histograms), identical objects at tile sizes 64, 100 and 257 and 1 or 4 workers, only admitted pixels counted, the empty histogram finding nothing, `UInt16` with just two values (0 and 1000) found as `Byte` with 0 and 200 is and as `"Fixed"` at 500, a single counted value under a polygon restriction giving exactly the restricted rectangle in `Byte` and `UInt16`, `Float32` accepted with `"Fixed"` and refused with `"Triangle"` by validation, before any tile runs |
| `segment.multiresolution` | Baatz and Schäpe, *Angewandte Geographische Informationsverarbeitung XII*, 2000:12–23; the published fusion factor applied to a supplied partition (the 10-pixel lattice cells of a 120 × 80 four-block mosaic with an off-lattice 20 × 20 patch), against the test's own region growing, which rebuilds every region's aggregates from the image's pixels at every iteration | Exact: region count and the sorted per-region areas equal to the reference at scales 30 and 300, both merging and the larger more; the fusion factor by hand and a brute-force growth over random cells (`RegionGraph`); on a 240 × 200 four-block mosaic at seed scale 10, four objects of exactly 12000 pixels, each block's mean colour within 10⁻⁹, no background pixel; objects identical, exactly, at tile sizes 64, 100 and 257 on a mosaic whose blocks split off the tile grid, on a textured staircase (and at 1 worker) and with a supplied partition, and at 1, 4 and 8 workers; region count non-increasing over scales 2, 8, 30, 120 and 1000; each rejection with its own error; a one-pixel edge tile accepting a partition at the declared density; a derived seed scale validating when given explicitly and the next finer one refused |
| `pixel.distance_weight` | Published definition: the exact Euclidean distance (Felzenszwalb and Huttenlocher, as `pixel.distance_transform`) times the sample; brute force over all background pixels | Equal to the brute force, clamped at the maximum (8), within a relative 10⁻⁵ on random `Byte` and `Float32` planes with a block of foreground that reaches the clamp; a NaN sample gives 0 and a negative sample keeps its sign, the level's edge counting as background; tiled output bitwise equal to one tile at tile sizes 64, 100 and 257 on `Byte` and `Float32` with a solid block across the seams |
| `segment.refine_objects` | Synthetic raw objects of known pieces on a level of disjoint objects; the rule of 6.7 applied in one block (the whole-image reference); the absorption and the neck test on hand-built piece grids, the distance by brute force | Objects in no selection unchanged; an empty chain removes; a chain splitting a two-disc clump gives its two pieces; a chain labelling nothing removes and one labelling part replaces; the first matching action wins; each `oversizeObjects` policy; a sliver absorbed into the neighbour sharing the longest boundary and an isolated small piece kept; the neck test accepting two discs joined by a thin neck and refusing a wide cut, and keeping a single disc whole; objects, measurements, join results and derived-from edges identical to the whole-image reference at tile sizes 64, 100 and 257, also with the raw layer segmented at a finer level than the run's and a raw anchor on a neighbour's pixel corner, an oversize object kept leaving as one object at every size, and under a restriction the pieces kept being those anchored inside it; for merging, the gap, path, continuity and bridge cases computed by hand, each `oversizeObjects` policy on a group whose members fit, and merge-only and merge-then-split identical at three tile sizes with groups crossing seams |
| `segment.expand_cells` | Synthetic nuclei of known discs on a level; the rule of 6.7 applied in one block (the whole-image reference); the labelled distance by brute force over every seed pixel; the propagation by a brute-force relaxation of every pixel until nothing changes | Two distant discs growing a cell of exactly the radius and two close ones sharing the pixels between them along the bisector; the limit stopping growth, a NaN in it blocking like 0, and a nucleus outside it keeping its own pixels as its cell; an oversize nucleus growing no cell, counted once and never grown into, also when cut by the halo's edge; ties going to the smaller column, then row; compartment areas, fraction and plane means equal to hand sums, a plane mean absent where its compartment has no sample that is not NaN; objects, measurements and parent edges identical to the whole-image reference at tile sizes 64, 100 and 257, and a restriction admitting a cell exactly where it admits its nucleus. With `"Propagation"`: the border following a dim line off the bisector at w = R / (2 · contrast); an octagon at weight 0; a nucleus far above a flat plane growing the cell of one at the plane's value, at any weight, and one with a soft edge doing so under a ceiling at that value; a ceiling at the gap's value moving the border to the midline; a cell reaching behind a wall in the limit only around it; a sample that is not finite never claimed outside a nucleus; ties going to the smaller anchor; and objects and measurements identical to one tile at the same three tile sizes on a textured plane. With `membraneWidthPx`: the band equal to the cell's outline at W = 1 and to a brute-force band at W = 3, also along a shared border, a cut by the limit, the level's edge and a hole; the nucleus's and the cell's numbers unchanged to the bit; the completeness equal to a brute-force one, about one half on a half-stained ring, and absent without a threshold, a sample or a nucleus pixel; and all of it identical at the three tile sizes in both growth modes |
| `measure.intensity` | Analytic: per-object sums in `double` over the pixels the anchor raster assigns | Synthetic discs equal to the reference; the same at tile sizes 16, 37 and 256; an object beyond the declared size skipped and counted; one of exactly that size, and one anchored on the level's right edge, measured; overlaps going to the smaller id; imported mask objects measured in a deconvolved plane within 10⁻⁹ of sums over that plane |
| `measure.texture` | Haralick, Shanmugam and Dinstein, *IEEE Transactions on Systems, Man, and Cybernetics* SMC-3, 1973:610–621; Ojala, Pietikäinen and Mäenpää, *IEEE Transactions on Pattern Analysis and Machine Intelligence* 24, 2002:971–987; brute force per object in `double`: every pair, neighbourhood and window enumerated over the pixels the anchor raster assigns | Discs and a diagonal stripe in three planes, with NaN samples, equal to the reference within a relative 10⁻⁹ (10⁻¹² absolute near 0), `informationMeasure2` within 10⁻⁷ and the local standard deviation within 10⁻⁷ of the object's sample range; identical at tile sizes 16, 37 and 256; a checkerboard, a uniform object, a T-shaped object and a vertical edge by hand; each of the 256 patterns in its bin; a half-contrast copy scoring the same over its own range and differently over a fixed one; a pair, neighbourhood or window that leaves the object or holds a NaN not counted; an object beyond the declared size skipped and counted; imported mask objects measured in a deconvolved plane |
| `measure.spots` | Analytic: Gaussian dots of known position and height; `pixel.blob_response` followed by `segment.local_maxima`, their one-pixel objects grouped by the anchor at their pixel | Exact: the counts, sums, means and ratios of known dots; on a 300 × 220 scene of 300 random dots and noise under 40 overlapping discs, as `Float32`, `Float64` and `UInt8`, with one scale and with three, the count of every object equal to the chain's and the sum and mean within four units in the last place; the same for 165 dots centred between two pixels, whose responses tie once rounded to `Float32`; every figure identical bit for bit at tile sizes 32, 64 and 256, two planes and their ratios included; an object beyond the declared size, or crossing the inner rectangle's side but not the halo's, skipped and counted; a dot at the level's edge counted; a NaN sample hosting no spot, and an infinite one none itself; three dots drawn in each of two segmented nuclei of a slide, and none in the other seven, counted through a stage |
| `pixel.texture` | The papers of `measure.texture`; brute force per pixel in `double`: every window gathered afresh from the scene, every pair and neighbourhood in it enumerated; `measure.texture` itself on a square object of the window's side | Every plane at every pixel equal to the reference within a relative 10⁻⁹ (10⁻¹² absolute near 0), the local standard deviation within 10⁻⁷ of the sample range, and `Float32` planes within half a unit in the last place more, for `Float64` with NaN samples and `UInt8`, at two windows, two level counts and up to three distances; equal to `measure.texture` at the object's centre, NaN where it records nothing; at tile sizes 16, 37 and 256 identical bit for bit; the local standard deviation unchanged by an extreme sample elsewhere in the tile and exactly 0 in a flat window, for `UInt8` and `Float32`; a checkerboard, a ramp, a flat window, a bright pixel, NaN and infinite samples and a level smaller than the window by hand; the default planes stored by a stage and read back |
| Measurement finishing | Analytic: rectangles and rectangles with holes, finished directly | Exact: calibrated twins at 0.5 µm per pixel and none without a pixel size; centroid unrounded and holes weighing negatively; unselected names removed; area bounds inclusive and applied after holes are dropped; `sceneIsCalibrated` and `scenePixelSizeMicrons` following the run's rule, the mean of two agreeing resolutions within 10⁻¹² |

Exact agreement is asserted wherever the computation is defined in a fixed
order, and a tolerance only where the reference is a published constant, the
input is quantised, or the expected value is an analytic one computed by
another route.

**Open: the tissue corpus.** UR-SEG-1's acceptance asks for detected tissue
area within a documented tolerance of ground truth on a labelled test corpus,
and the reference table above names that corpus. No such corpus is in the
repository, so `segment.tissue_detect`'s test is analytic on synthetic
tissue and glass, which proves the operation computes what it is specified to
compute but not that a saturation threshold of 0.07 separates tissue from
glass on real slides. Its correctness reference says so. Agreeing on a corpus,
its location and the tolerance, and running the operation against it, is an
open item; until it is done UR-SEG-1 is covered only analytically.

## 6.10 Scope of v1 — the catalog, closed

**The v1 catalog is thirty-nine operations.** This resolves open question 7 in
`requirements.md`, which the requirements call the choice that decides the size
of v1 more than any other. It was closed at twenty-two; the twenty-second,
`measure.object_measurements`, left it when the segmentation operations took
over measuring (below), which made it twenty-one. Requirements 0.14 then added
`pixel.distance_transform` (UR-PIX-7), for the watershed's input, and
`pixel.fill_holes` (UR-PIX-8), for cleaning masks, which makes it twenty-three.
Requirements 0.16 added `pixel.remove_large_objects` (UR-PIX-9), for removing
stained areas too large to be nuclei, which makes it twenty-four. Requirements 0.19 amended UR-PIX-5 and added `pixel.threshold_multi_otsu` and `pixel.threshold_percentile`, which makes it twenty-six. Requirements 0.21 answered UR-SEG-9 with `segment.multiresolution`, which makes it twenty-seven. Requirements 0.23 added UR-SEG-11 and with it two operations, `pixel.distance_weight`, the surface a watershed inside an object floods, and `segment.refine_objects`, which makes it twenty-nine. Requirements 0.24 added UR-SEG-12 and with it `segment.expand_cells`, which grows each nucleus into a cell, which makes it thirty. Requirements 0.26 added UR-PIX-10, UR-PIX-11, UR-PIX-12 and UR-SEG-14 and with them `pixel.math`, `pixel.rescale`, `pixel.from_auxiliary` and `measure.intensity`, which makes it thirty-four. Requirements 0.31 added UR-PIX-13 and UR-SEG-15 and with them `pixel.blob_response` and `segment.local_maxima`, which makes it thirty-six. Requirements 0.36 added UR-SEG-18, answered by a setting of `segment.refine_objects`, so it stays thirty-six. Requirements 0.39 added UR-SEG-19 and with it `measure.texture`, which makes it thirty-seven. Requirements 0.40 added UR-SEG-20 and with it `pixel.texture`, which makes it thirty-eight. Requirements 0.41 added UR-SEG-21 and with it `measure.spots`, which makes it thirty-nine.

The object rules (6.11) are not among the thirty-nine operations: the catalog keeps
them apart, counts them with `ruleCount` and creates them with `createRule`.

| Name | Section | Arity | Halo |
|---|---|---|---|
| `pixel.colour_convert` | 6.3 | Joint, uniform types | none |
| `pixel.stain_deconvolution` | 6.3 | Joint, uniform types | none |
| `pixel.gaussian_blur` | 6.4 | PerChannel | `kernelSize`/2, of the derived size when 0 |
| `pixel.median_blur` | 6.4 | PerChannel | `kernelSize`/2 |
| `pixel.sobel` | 6.4 | PerChannel | max(1, `kernelSize`/2) |
| `pixel.scharr` | 6.4 | PerChannel | 1 |
| `pixel.laplacian` | 6.4 | PerChannel | max(1, `kernelSize`/2) |
| `pixel.blob_response` | 6.4 | Joint: reads plane 0, two planes out | ⌈3 · `sigmaMaxPx`⌉ |
| `pixel.canny` | 6.4 | PerChannel | `apertureSize`/2 + 1 + 32, **bounded approximation** |
| `pixel.bilateral_filter` | 6.4 | PerChannel | `diameter`/2 |
| `pixel.morph_erode` | 6.4 | PerChannel | `iterations`·(`elementWidth`/2) left and right, `iterations`·(`elementHeight`/2) top and bottom |
| `pixel.morph_dilate` | 6.4 | PerChannel | as `pixel.morph_erode` |
| `pixel.morph_open` | 6.4 | PerChannel | twice `pixel.morph_erode`'s |
| `pixel.morph_close` | 6.4 | PerChannel | twice `pixel.morph_erode`'s |
| `pixel.distance_transform` | 6.4 | PerChannel | `maximumDistancePx` |
| `pixel.distance_weight` | 6.4 | PerChannel | `maximumDistancePx` |
| `pixel.fill_holes` | 6.4 | PerChannel | `maximumHoleSizePx` |
| `pixel.remove_large_objects` | 6.4 | PerChannel | `maximumObjectSizePx` |
| `pixel.threshold_fixed` | 6.5 | PerChannel | none |
| `pixel.threshold_otsu` | 6.5 | PerChannel, global context | none |
| `pixel.threshold_multi_otsu` | 6.5 | PerChannel, global context | none |
| `pixel.threshold_percentile` | 6.5 | PerChannel, global context | none |
| `pixel.threshold_adaptive` | 6.5 | PerChannel | blockSize/2 |
| `pixel.convert_type` | 6.6 | PerChannel | none |
| `pixel.math` | 6.6 | Joint, uniform types | none |
| `pixel.rescale` | 6.6 | PerChannel, global context unless `"Fixed"` | none |
| `pixel.from_auxiliary` | 6.6 | Joint; reads no scene input; the planes are an auxiliary raster | none |
| `segment.tissue_detect` | 6.7 | Joint, planes of one type: three (RGB) in brightfield mode, one or more in fluorescence mode; global context with the triangle method | 2 · `closingRadiusPx` + 1 |
| `segment.connected_components` | 6.7 | Joint: plane 0 segmented, up to three planes measured | none |
| `segment.local_maxima` | 6.7 | Joint: plane 0 searched, up to three planes measured | `minimumDistancePx` |
| `segment.watershed` | 6.7 | Joint: plane 0 flooded, up to three planes measured | 2 · `maximumMarkerSpacingPx` + 1; 4 · `maximumMarkerSpacingPx` + 1 with `unreachedForeground` `"Drop"` |
| `segment.contours` | 6.7 | PerChannel | none |
| `segment.multiresolution` | 6.7 | Joint, uniform types, one to four planes, global context | 2 · `maximumMarkerSpacingPx` + 2; 1 with `AuxiliaryRaster` |
| `segment.refine_objects` | 6.7 | Joint, uniform types, one to three planes; the raw objects and each selection are auxiliary rasters | `maximumObjectSizePx` + the largest action chain's halo, and 2*D* + 4 more when an action merges |
| `segment.expand_cells` | 6.7 | Joint, uniform types, one to three planes; the nuclei and the optional limit are auxiliary rasters | 2 · `maximumNucleusSizePx` + 2 · `radiusPx`, in both growth modes |
| `measure.intensity` | 6.8 | Joint, uniform types; the objects are an auxiliary raster | `maximumObjectSizePx` + 1 |
| `measure.texture` | 6.8 | Joint, uniform types; the objects are an auxiliary raster | `maximumObjectSizePx` + 1 |
| `measure.spots` | 6.8 | Joint, uniform types; the objects are an auxiliary raster | `maximumObjectSizePx` + 1 + `minimumDistancePx` + ⌈3 · `sigmaMaxPx`⌉ |
| `pixel.texture` | 6.8 | Joint: exactly one plane in, one plane per selected figure out | `windowPx`/2 |

**`measure.object_measurements` left the catalog.** It was to measure, per
object as it was emitted, the objects an earlier operation produced. A chain
step cannot do that: steps pass rasters to each other, not objects, and an
object cut by seams is merged by the framework only after its producer's tiles
close, so no later operation ever sees it — and a measurement that only some
objects received would break UR-SEG-3. Measuring belongs where every object,
whole or merged, passes once: its producer's finishing step (`05-pipeline.md`
5.1). So the segmenters that see intensity, `segment.connected_components` and
`segment.watershed`, take a `MeasurementSelection` and measure their own
input planes besides the one they segment (6.7), and the requirement it answered now maps to them (6.8).
`measure.intensity`, `measure.texture` and `measure.spots` are not that operation come back. They
measure the objects of a completed layer, read as a raster and annotated through
the stage, so no object passes between steps of one chain.

Ten of those names are assigned here for the first time — the filter and
morphology entries of 6.4, which the earlier drafts gave typed factories but no
catalog name. The names are durable contract rather than documentation: a stage
records the name in `configurationJson` and replays it (UR-STG-4, 6.2), so
`pixel.morph_open` is what a recorded configuration will contain for the rest
of the major version. `morph_` prefixes all four morphology entries because
`pixel.open` and `pixel.close` read as file operations in a configuration file
and sort away from their siblings.

**The list is the requirements, exhausted — not a selection from them.** Every
Must and Should in `requirements.md` §7 and §8 maps to exactly one entry or to
a framework mechanism, and nothing here exists without such a mandate:

| Requirement | Satisfied by |
|---|---|
| UR-PIX-1 colour conversion (RGB, grey, HSV, Lab) | `pixel.colour_convert` |
| UR-PIX-2 stain deconvolution, H&E and H-DAB built in | `pixel.stain_deconvolution`, `StainVectors` |
| UR-PIX-3 Gaussian, median, Sobel, Scharr, Laplacian, Canny, bilateral | the seven filter entries |
| UR-PIX-4 erode, dilate, open, close, configurable element | the four `morph_` entries |
| UR-PIX-5 fixed, Otsu (2 to 5 classes), percentile, adaptive thresholding | the five `threshold_` entries |
| UR-PIX-6 composition | `pipeline`, not an operation |
| UR-PIX-7 distance transform for the watershed's input | `pixel.distance_transform` |
| UR-PIX-8 filling of holes in a binary mask | `pixel.fill_holes` |
| UR-PIX-9 removal of objects larger than a declared size from a binary mask | `pixel.remove_large_objects` |
| UR-PIX-10 per-pixel arithmetic on planes | `pixel.math` |
| UR-PIX-11 rescaling against a whole-slide range | `pixel.rescale`, with the `MinMax` reduction (`05-pipeline.md` 5.8) |
| UR-PIX-12 a bound raster as the planes of a chain | `pixel.from_auxiliary`; the run without decoding is a framework mechanism (`05-pipeline.md` 5.5) |
| UR-PIX-13 blob response over scales | `pixel.blob_response` |
| UR-IMG-13 explicit type conversion | `pixel.convert_type` |
| UR-SEG-1 tissue versus background | `segment.tissue_detect` |
| UR-SEG-2 connected components | `segment.connected_components` |
| UR-SEG-3 seam merging | `SeamMerger`, not an operation |
| UR-SEG-4 contours with holes | `segment.contours` |
| UR-SEG-5 per-object measurements | the `measurements` selection of `segment.connected_components`, `segment.watershed` and `segment.multiresolution`, finished per object (6.8) |
| UR-SEG-6 calibrated units | `sceneIsCalibrated`, `scenePixelSizeMicrons` |
| UR-SEG-7 filtering during extraction | `minimumAreaPx` / `maximumAreaPx` on 6.7 |
| UR-SEG-8 separation of touching objects | `segment.watershed` |
| UR-SEG-9 scale-controlled region segmentation | `segment.multiresolution` |
| UR-SEG-11 refinement of stored objects | `segment.refine_objects`, with `pixel.distance_weight` as the surface an action's watershed floods; the selection by query and the derived-from relation are framework mechanisms (`04-workspace.md` 4.2, `05-pipeline.md` 5.5) |
| UR-SEG-18 merging of stored objects | the `mergeDistancePx` setting of a `segment.refine_objects` action (6.7) |
| UR-SEG-12 growth of objects into cells | `segment.expand_cells`; the parent edge from a nucleus to its cell and the admission of a cell at its nucleus's anchor are framework mechanisms (`05-pipeline.md` 5.1, 5.5; `04-workspace.md` 4.4) |
| UR-SEG-13 contours of values or of a foreground | `valueMode` and `valueMeasurement` of `segment.contours` |
| UR-SEG-14 intensity under another layer's objects | `measure.intensity`; the raster of the layer and the annotation are framework mechanisms (`04-workspace.md` 4.2) |
| UR-SEG-15 local maxima as one-pixel objects | `segment.local_maxima` |
| UR-SEG-16 growth by propagation over an intensity plane | `growth`, `intensityWeight` and `intensityCeiling` of `segment.expand_cells` |
| UR-SEG-17 membrane compartment and completeness | `membraneWidthPx`, `membranePlane` and `membraneThreshold` of `segment.expand_cells` |
| UR-SEG-19 texture under another layer's objects | `measure.texture`, over the framework mechanisms of UR-SEG-14 |
| UR-SEG-20 texture planes over a window at every pixel | `pixel.texture`; the stored raster is a framework mechanism (`04-workspace.md` 4.2) |
| UR-SEG-21 spots under another layer's objects | `measure.spots`, over the framework mechanisms of UR-SEG-14 |

That the two columns exhausted each other was the actual answer to question 7.
The question asked what the catalog contains; the requirements had already
said, in fifteen Musts and Shoulds, and the interfaces of 6.3 to 6.8 had
already implemented every one.

**The last row holds again.** UR-SEG-9 was added to `requirements.md` in
version 0.11, after this section was written and after question 7 was closed,
and until 0.21 nothing answered it: the closure survived as a decision rather
than a derivation, and this section said so, with three ways out. The one
taken was to ship it. `segment.multiresolution` (6.7) is partition-seeded
Baatz & Schäpe region merging on the global-context contract, with no new
execution model: the fusion factor needs only additive per-seed aggregates,
so the growth touches no pixel, and the graph is declared through
`accumulatedStateBytesOver()` and its seed scale derived from the memory
ceiling when the caller gives none (`05-pipeline.md` 5.1, 5.5). The mapping is
a derivation again: every Must and Should here has an entry or a framework
mechanism.

**UR-SEG-11 maps the same way.** Refining objects an earlier stage stored
asks for three things, and each has one owner: choosing which objects, which is
a query on the store and so a stage declaration (`readsLayerAsRaster` with an
`ObjectQuery`, `04-workspace.md` 4.2); segmenting inside an object with a chain
the caller declared, which is `segment.refine_objects` evaluating a `BlockChain`
(`05-pipeline.md` 5.12), `pixel.distance_weight` being the one new pixel
operation the usual action needs; and linking each result to its source, which
is the derived-from relation the run asserts for tagged objects
(`05-pipeline.md` 5.5). The catalog grew by the two operations and no other.

**One of those fifteen exists because this table was built.** An earlier draft
of it had `segment.watershed` in the right-hand column with nothing on the
left: UR-SEG-2 requires connected-component labelling, which merges whatever
touches, and no requirement asked for the separation that makes a nuclear count
a count of nuclei. The operation was justified by the product hole and by
nothing in the requirements, which is the traceability gap the annotation store
had. It was closed by adding UR-SEG-8 (requirements 0.6) rather than by
accepting a hole in the mapping — and the gap was visible only because the
mapping was built in both directions.

### In v1: watershed, marker-controlled only

An earlier draft of this section excluded watershed, on the argument that
flooding a basin needs the whole connected component and a component spanning a
seam is not whole until `SeamMerger` has joined it. That argument is sound for
**unseeded** watershed and wrong for the **marker-controlled** variant, which is
the one worth shipping: basin reach is bounded by marker spacing rather than by
component size, so a clump of nuclei is segmented inside an ordinary halo no
matter how large the sheet containing it. 6.7 carries the full reasoning and
the `maximumMarkerSpacingPx` bound that makes it a contract rather than a hope.

Unseeded watershed remains out of v1, and not as a deferral — it does not fit
this execution model and would need a post-merge pass over written objects,
which is the multi-pass stage capability the design does not have
(`04-workspace.md` 4.2: a stage is one `PipelineSpec`).

What that leaves genuinely unsegmentable in v1 is narrow: a region whose
separating feature is gone at every level coarse enough for the slide to fit in
memory, *and* which exceeds any practical halo. A confluent sheet treated as a
single region is the honest example. It is rare enough to defer and specific
enough to document.

### Merging objects, since 0.36

An action of `segment.refine_objects` merges the objects its selection names, when it
sets `mergeDistancePx`: touching objects, or objects within a gap, are joined into a
group that is emitted whole or segmented again by the action's chain (6.7, UR-SEG-18).
Earlier versions of this section left merging out for want of a criterion and a join
key for the union; the relation and the mask's first pixel provide them.

Still left out: merging per parent region (a region is usually far wider than
`maximumObjectSizePx`, so the group would be oversize by construction), a second
selection whose objects are absorbed into a neighbour without propagating, merging
across layers or stages, operations that need global context inside an action's chain
(a per-object Otsu threshold, say, as an accumulation over the block, which
`BlockChain` refuses), and refining objects larger than `maximumObjectSizePx`, which
the exactness argument of 6.7 cannot cover.

### Not in v1: superpixels

Omitted, with a weaker argument and a cleaner conscience. Nothing in the
requirements mandates superpixel segmentation — no UR names it — so leaving it
out breaks no commitment. Primitive layers remain fully supported by the store
and the workspace (UR-STG-12, UR-RES-16); v1 simply ships no algorithm that
populates one, and an external tool importing primitives through GeoJSON
(`03-storage.md` 3.11) reaches them anyway.

Unlike watershed it has no architectural obstacle — superpixel seeding is grid
local and its boundaries are arbitrary by nature, so seam artefacts degrade
quality rather than correctness. It is out because nothing asked for it, which
is the right reason to leave something out of a first release.

### Built-in stain vectors: H&E and H-DAB only

UR-PIX-2 requires "at least H&E and H-DAB", and v1 ships exactly those two.
Each additional built-in vector is a set of published coefficients the library
would be asserting as correct, with a citation to maintain and a correctness
test to carry (UR-ALG-6), and `StainVectors::setVector` already covers every
other stain at no cost to the caller. The floor is the ceiling until someone
brings a specific stain and a reference for it.

### Why closing it now costs nothing later

The catalog is a leaf behind a registry (6.1): adding an entry in v1.1 changes
no other module and no stored artifact. What closing it buys is the thing a
catalog-shaped product most needs and most easily loses — a v1 whose contents
are a decision with reasons, rather than whatever the interfaces happened to
accumulate.

## 6.11 Object rules — `workspace/rules/`

An object rule computes over stored objects (`05-pipeline.md` 5.3a) and is run by an
object stage (`04-workspace.md` 4.4). The built-in rules belong to `workspace`,
because they work on objects and labels rather than pixels.
`registerBuiltinRules()` (`workspace/rules/builtin_rules.hpp`, internal) registers
them when the engine library is loaded, as 6.1 describes for the operations: per
name, never replacing one, and dropping an exception. The rules read their
parameters with `detail::BagReader`, so an unknown key, a missing required key and a
value of the wrong type are refused by `createRule`, and the oracle of the
declarations covers them (`tests/algorithm/test_declarations_oracle.cpp`, UR-ALG-9).
The reader is internal to `algorithm` (`src/algorithm/detail/bag.hpp`) and is
resolved in the engine library, which holds both modules. It stays there and not in
`pipeline/detail`, which the operations must not reach (6.1).

### `object.threshold_classes`

Bins a measurement by ascending cut-offs and asserts the bin's class.
**Requirements:** UR-CLS-1, UR-STG-14.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `measurement` | string | required | the measurement read from each object |
| `cutoffs` | array of double | required | the bin boundaries, strictly ascending, at least one |
| `classes` | array of string | required | the label of each bin, `cutoffs` + 1 names |
| `missing` | string | `"skip"` | what an object without the measurement gets: `"skip"` leaves it unannotated and counts it as skipped, the name of a class gives it that class |
| `source` | string | `""` | empty: the value the object's producer wrote; a stage name: the value that stage asserted |

**The bins.** With n cut-offs, bin 0 holds v < `cutoffs[0]`, bin k holds
`cutoffs[k-1] <= v < cutoffs[k]`, and bin n holds v >= `cutoffs[n-1]`: a value on a
cut-off is in the upper bin. One cut-off with two classes is a positive and negative
call; three with four are the 0 to 3+ grades.

**`source`.** The two values are never mixed. With `source` empty, a value another
stage asserted is not seen. With `source` set, an object that stage asserted nothing
about is missing the measurement even when its producer wrote one of the same name.
The stage must be named with `dependsOn`, so that every value the rule reads lies on
a staleness edge.

**Creating the rule** refuses, with an `InvalidArgumentError` naming the key: an empty
`measurement`; `cutoffs` that are empty, not finite or not strictly ascending; a
`classes` count other than one more than the cut-offs, an empty class name, a class
named `"skip"`, which `missing` could never choose, or a class named twice, ASCII case
ignored as the vocabulary ignores it; and a `missing` that is neither `"skip"` nor
exactly one of the classes. None of this needs a workspace, so `SlideRun` refuses such a
file before it creates anything (`09-run.md` 9.3). **`validate`** refuses a `source` that
the stage does not name with `dependsOn` or the workspace does not have. Neither
registers a label, so a refused run leaves the vocabulary as it was.
Two names the vocabulary resolves to one
label through an alias (`03-storage.md`) are not caught: both bins then assert that
label, and `class` still tells them apart.

**`prepare`** finds the label of each class and registers the ones the vocabulary
lacks as workspace-local labels, which the stage's `labelsRegistered` counts.

**`apply`** asserts the bin's label and the measurement `class`, the bin index,
`Dimensionless`. A NaN is in no bin and counts as missing. An object given the class
`missing` names is annotated like any other, and counts as annotated.

**Correctness reference:** analytic, the bin rule above.

### `object.score`

Scores each region of a layer from the classes a stage asserted on the cells it holds.
**Requirements:** UR-CLS-2, UR-STG-14.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `cells` | string | required | the layer of the cells |
| `classes` | string | required | the stage that asserted the cells' classes |
| `classMeasurement` | string | `"class"` | the asserted measurement that holds a cell's bin index |
| `bins` | integer | required | how many bins the classifier produces, 2 or 4 |
| `positiveFrom` | integer | `1` | the lowest bin that counts as positive, at least 1 and below `bins` |
| `prefix` | string | required | the start of the measurement names, `<prefix>.<figure>` |
| `minimumCells` | integer | `1` | a region with fewer classified cells gets the cell counts only |

**The cells of a region** are the objects of `cells` whose anchor the region's outline
holds (`SpatialPredicate::AnchorInside`), so a cell in a hole is not counted, and a cell
in a region nested in another is counted by both. Only cells and assertions of complete
stages are read (`StageVisibility::CompletedOnly`). The filters of the stage's selection
describe regions and do not carry over to the cells.

**The class of a cell** is the value of `classMeasurement` that the stage `classes`
asserted. A value v is in bin b when b <= v < b + 1. A cell without a value, or with one
below 0 or at or above `bins`, is unclassified: it is reported and not scored.

**Creating the rule** refuses, with an `InvalidArgumentError` naming the key: an empty
`cells`, `classes`, `classMeasurement` or `prefix`; a `prefix` that ends with a dot; a
`bins` other than 2 or 4; a `positiveFrom` outside [1, `bins`); and a `minimumCells` that
is negative or above 2147483647. **`validate`** refuses a `cells` that the stage does not
name with `readsLayer`, that the workspace does not have, or that is the layer the stage
selects; a `classes` that the stage does not name with `dependsOn` or the workspace does
not have; and, when the stage `classes` runs `object.threshold_classes`, a
`classMeasurement` other than `class`, the one measurement that rule asserts, and a `bins`
other than the number of its cut-offs plus one, with both numbers. Neither is checked for
a stage that runs another rule. A classifier that ran over a different layer than `cells`
is not refused: it leaves every cell unclassified, and the stage completes with zero
`cells` on every region, which the counts reveal. The two declarations put the cell layer
and the classifier on staleness edges, so the scores go stale with either.

**`prepare`** resolves the layer and the stage, and registers no label.

**`apply`** checks the cancellation token, counts the region's cells per bin, checking the
token again every 4096 cells, and has
`ScoreSummary::fromCounts` (`07-reporting.md` 7.7a) compute the figures, as
`scoreSummary` does for any selection of cells. It asserts on the region, all
`Dimensionless`:

| Measurement | Asserted |
|---|---|
| `<prefix>.cells` | always; the classified cells |
| `<prefix>.unclassified` | always |
| `<prefix>.positive` | with at least `minimumCells` classified cells |
| `<prefix>.positivity` | as `positive`, when there is a classified cell |
| `<prefix>.h_score` | as `positivity`, with four bins |
| `<prefix>.allred` | as `positivity`, with four bins |

A region with fewer than `minimumCells` classified cells counts as skipped, any other as
annotated.

**Correctness reference:** Allred, Harvey, Berardo and Clark 1998 for the Allred score and
McCarty et al. 1985 for the H-score; the intensity score from binned cells is this
library's definition (`docs/algorithms/scoring.md`).

### `object.neighbours`

Counts the objects within a radius of each object, edge to edge, and measures the
distance to the nearest.
**Requirements:** UR-SPA-1, UR-STG-14.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `radiusPx` | double | required | the neighbourhood radius in level-0 pixels, finite and above 0 |
| `layer` | string | `""` | the pool's layer; empty means the layer the stage selects |
| `label` | string | `""` | when set, only pool objects that `labelledBy` put in this class count |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class; set exactly when `label` is |
| `classMeasurement` | string | `"class"` | the measurement `labelledBy` asserted with the bin index |
| `prefix` | string | `"neighbours"` | the start of the measurement names, `<prefix>.<figure>` |

**The distance** between two objects is `edgeDistance`
(`workspace/rules/detail/polygon_distance.hpp`, internal): 0 when a vertex of one
polygon lies inside or on the other, or two edges cross, else the smallest distance
between an edge of one and an edge of the other. Every ring counts, holes included.
The point-in-polygon test is made on the lattice vertex itself, the boundary counted
as inside; `Polygon::contains` tests the pixel centre and is not used. An empty
polygon is infinitely far.

**The pool** is the objects of `layer`, or of the layer the stage selects, of
complete stages (`StageVisibility::CompletedOnly`). No other filter of the stage's
selection applies to it. With `label`, the label query only narrows the candidates: a
candidate counts when the value of `classMeasurement` that the stage `labelledBy`
asserted on it lies in the bin of `label`, so the same label from another stage does
not count.

**Creating the rule** refuses, with an `InvalidArgumentError` naming the key: a
missing `radiusPx`, or one that is not finite or not above 0; `label` without
`labelledBy` and `labelledBy` without `label`; an empty `classMeasurement`; an empty
`prefix`; and a `prefix` that ends with a dot. **`validate`** refuses a `layer` that
the workspace does not have or the stage does not name with `readsLayer`; a
`labelledBy` that the workspace does not have, that the stage does not name with
`dependsOn` or that does not run `object.threshold_classes`; a `classMeasurement`
other than `class` when `label` is set, the one measurement that rule asserts; and a
`label` that is not one of the classifier's `classes`, compared exactly, with the
classes it has.

**`prepare`** resolves the pool's layer and the pixel size and, with `label`, the
classifier, the bin of the class and its label. It registers no label. A label the
vocabulary does not hold leaves the pool empty. The classifier must have classified the
objects of the pool layer. A classifier of another layer gives count 0 on every object,
without an error.

**`apply`** checks the cancellation token. An object with an empty geometry is
skipped. Otherwise:

1. Unless the pool is empty, query the objects of the pool layer whose box intersects
   the object's box grown by `floor(radiusPx) + 1`, with the label filter when `label`
   is set. The query may leave out a box that only touches the rectangle, so a growth
   of exactly the radius would lose a neighbour at a whole radius. The growth is
   capped so that it fits 64 bits.
2. For each candidate, checking the token: drop the object itself; drop an empty
   geometry and a box farther than `radiusPx`; with `label`, drop a candidate the
   classifier did not put in the bin; then compute the edge distance and drop it above
   `radiusPx`.
3. Count the rest, count those at distance 0 as touching, and keep the nearest, a tie
   going to the smaller `ObjectId`.

It asserts on the object:

| Measurement | Unit | Asserted |
|---|---|---|
| `<prefix>.count` | `Dimensionless` | always |
| `<prefix>.touching` | `Dimensionless` | always |
| `<prefix>.distance` | `Pixels` | with a count above 0 |
| `<prefix>.centroidDistance` | `Pixels` | with a count above 0 |
| `<prefix>.distance.um` | `Micrometres` | as `distance`, when the pixel size is known |
| `<prefix>.centroidDistance.um` | `Micrometres` | as `centroidDistance`, when the pixel size is known |

`centroidDistance` is between the object's and the nearest neighbour's area-weighted,
unrounded centroids (`algorithm/detail/polygon_centroid.hpp`, the arithmetic of the
measured `centroid.x` and `centroid.y`). Each `.um` twin is the pixel value times the
pixel size.

**Verified by** (`tests/workspace/test_object_neighbours.cpp`,
`tests/workspace/test_polygon_distance.cpp`):
`ObjectNeighbours.CountsAndDistancesByHand`,
`ObjectNeighbours.TouchingAlongAnEdgeIsCountedAtDistanceZero`,
`ObjectNeighbours.BoxWithinRadiusButOutlineBeyondIsNotCounted`,
`ObjectNeighbours.MicrometreTwinsWhenThePixelSizeIsKnown`,
`ObjectNeighbours.AnotherLayerAsThePool`,
`ObjectNeighbours.OnlyTheNamedClassCounts`,
`ObjectNeighbours.TheSameLabelFromAnotherStageDoesNotCount`,
`ObjectNeighbours.ClassifierRefusals`,
`ObjectNeighbours.StaleWithTheClassifier`,
`ObjectNeighbours.AgreesWithAllPairs`,
`ObjectNeighbours.IdenticalAtTwoTileSizes`,
`PolygonDistance.InsideAHoleMeasuresToTheHole` and
`PolygonDistance.SpikeThroughASideIsZero`, among others.

**Correctness reference:** analytic, the smallest distance between two outlines, 0
when they touch or overlap (`docs/algorithms/neighbours.md`).

### `object.relate`

Relates each object to the regions of another layer: attaches it to the region that
holds it and measures its signed distance to a region boundary.
**Requirements:** UR-SPA-2, UR-RES-5, UR-STG-14.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `regions` | string | required | the layer whose objects are the regions |
| `label` | string | `""` | when set, only regions of this class count; alone it is the regions' own label |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class; needs `label` |
| `classMeasurement` | string | `"class"` | the measurement `labelledBy` asserted with the bin index |
| `prefix` | string | `"region"` | the start of the measurement names, `<prefix>.<figure>` |
| `assignParent` | bool | `true` | give an object without a parent the region that holds it |
| `maximumDistancePx` | double | absent | when set, finite and above 0: no distance is recorded beyond it |

**Containment.** A region holds an object when `Polygon::contains` accepts the object's
`anchor()`, the test of the restriction and of `AggregateQuery::groupByRegionsOf`. Of several holders, the one
with the smallest `ObjectId` is taken. The regions are the objects of complete stages
(`StageVisibility::CompletedOnly`), and no filter of the stage's selection applies to them.
With `label` alone a region counts when its record's `label()` is that label; with
`labelledBy`, when the value of `classMeasurement` that the stage asserted on it lies in
the bin of `label`. The filter applies to containment and to distance alike.

**The distance** is between the object's outline and the region's rings, holes included,
with no containment test: 0 when they touch or cross. `detail::RegionIndex`
(`workspace/rules/detail/region_index.hpp`, internal) holds the segments of one region
under a uniform grid of square cells. The cell side is the region's mean segment length,
rounded up, at least 1, doubled until the grid has no more cells than the region has
segments, or than 4. The rule keeps the indices of the 8 regions asked for last. An object
with very many vertices whose box spans most of a region's outline approaches the all-pairs
cost.

**Creating the rule** refuses, with an `InvalidArgumentError` naming the key: a missing or
empty `regions`; `labelledBy` without `label`; a `classMeasurement` other than `class` with
`labelledBy`; an empty `prefix` or one that ends with a dot; and a `maximumDistancePx`
that is not finite or not above 0. **`validate`** refuses a `regions` layer that the
workspace does not have, that is the selection's layer or that the stage does not name
with `readsLayer`; a `labelledBy` that the workspace does not have, that the stage does not
name with `dependsOn` or that does not run `object.threshold_classes`; a `label` that is
not one of that classifier's `classes`; and, with `assignParent`, a `regions` layer that is
not a proper ancestor of the selection's layer. That last message names the regions' layer
by name and the selection's layer by id, since `RuleContext` has no call from an id to a
name. A `label` without `labelledBy` that no region has, or that the vocabulary does not
hold, is not refused.

**`prepare`** resolves the regions' layer, the pixel size, the label and the classifier's
bin. It registers no label. One pass over the regions finds whether any counts and the
union of their boxes. With `assignParent`, and a region that counts, it compares the number
of attached objects of the selection's layer under `CompletedOnly` and under
`IncludeInFlight`; a difference says that edges exist which `parentOf` does not see.

**`apply`** checks the cancellation token. An object with an empty geometry is skipped.
Otherwise:

1. Unless no region counts, query the regions that intersect the anchor pixel and take the
   holder.
2. With a holder and `assignParent`, assert the parent edge unless the object has a parent:
   one `parentOf` reads, or, when `prepare` found a difference, one that an `AttachedOnly`,
   `IncludeInFlight` query of the object's box returns. The first parent wins. The rule
   looks first because a second edge of a child fails the commit and drops the writer's
   whole batch. An edge another stage commits between `prepare` and the flush still fails
   the run.
3. With a holder, measure to its boundary. Otherwise search: query the regions whose boxes
   meet the object's box grown by 1, 2, 4 and so on until one counts, then once more grown
   by `ceil(d) + 1` for the smallest distance `d` found, unless the last growth was that
   large. A tie goes to the smaller `ObjectId`. When the grown box covers the union of the
   regions' boxes, one query of all regions ends the search. With `maximumDistancePx` the
   search ends after the first growth beyond it; without, a growth of 65536 is followed by
   a query of all regions.

It asserts on the object:

| Measurement | Unit | Asserted |
|---|---|---|
| `<prefix>.inside` | `Dimensionless` | always |
| `<prefix>.distance` | `Pixels` | with a region whose outline distance is at most `maximumDistancePx` |
| `<prefix>.centroidDistance` | `Pixels` | as `distance` |
| `<prefix>.distance.um` | `Micrometres` | as `distance`, when the pixel size is known |
| `<prefix>.centroidDistance.um` | `Micrometres` | as `centroidDistance`, when the pixel size is known |

Both distances are positive for an object a region holds and negative otherwise; 0 has no
sign. `centroidDistance` is from the object's area-weighted, unrounded centroid to the
rings of the same region. The outline's distance decides the cap for both.

A re-run discards the stage's edges and annotations. The stage reads the regions' layer,
so it goes stale with the regions' producer (`04-workspace.md` 4.5).

**Verified by** (`tests/workspace/test_object_relate.cpp`,
`tests/workspace/test_region_index.cpp`):
`ObjectRelate.CountsAndDistancesByHand`,
`ObjectRelate.TheCapDropsFarDistancesOnBothSides`,
`ObjectRelate.OfTwoRegionsEquallyNearTheSmallerIdMeasures`,
`ObjectRelate.AnEarlierParentSurvives`,
`ObjectRelate.AnEdgeOfAnUnfinishedStageStaysAndCostsNoOtherEdge`,
`ObjectRelate.TheRegionsOwnLabelAndAnAssertedOneAreToldApart`,
`ObjectRelate.Refusals`,
`ObjectRelate.ClassifierRefusals`,
`ObjectRelate.StaleWithTheRegionsProducerAndRerunReplacesTheEdges`,
`ObjectRelate.AgreesWithBruteForce`,
`ObjectRelate.IdenticalAtTwoTileSizes` and
`RegionIndex.AgreesWithBruteForceOnRandomPolygons`, among others.

**Correctness reference:** analytic, the smallest distance between an outline and a
region's rings, positive inside and negative outside (`docs/algorithms/relate.md`).

### `object.density`

Bins the selected objects into a grid of square cells and writes one figure per cell as a
raster.
**Requirements:** UR-SPA-3, UR-STG-14, UR-ALG-9.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `cellSizeUm` | double | 0 | the side of a cell in micrometres, above 0, or 0 when not given; needs the pixel size |
| `cellSizePx` | int | 0 | the side of a cell in level-0 pixels, at least 1, or 0 when not given |
| `statistic` | enum `Count`, `Density`, `Sum`, `Mean` | `Count` | what a cell holds |
| `measurement` | string | `""` | the measurement `Sum` and `Mean` take |
| `assertedBy` | string | `""` | the stage whose assertion of `measurement` is read; empty for the producer's value |

Exactly one of `cellSizeUm` and `cellSizePx` is given, that is, not 0. The rule writes one raster,
`Float64` with one plane, which the stage declares with `writesRaster`
(`04-workspace.md` 4.4).

**Creating the rule** refuses, with an `InvalidArgumentError` that reads
`object.density: parameter '<key>' <problem>`:

| Key | Problem |
|---|---|
| `cellSizePx` | `and cellSizeUm are both given; give one` |
| `cellSizeUm` | `must be finite and above 0` |
| `cellSizePx` | `must be at least 1` |
| `measurement` | `has no use with statistic <statistic>`, for `Count` and `Density` |
| `assertedBy` | `has no use with statistic <statistic>`, for `Count` and `Density` |
| `assertedBy` | `needs the measurement it asserted, in measurement` |
| `measurement` | `is needed by statistic <statistic>`, for `Sum` and `Mean` |

**`validate`** refuses, in the same form:

| Key | Problem |
|---|---|
| `cellSizePx` | `or cellSizeUm is needed` |
| `cellSizeUm` | `needs the workspace's pixel size` |
| `statistic` | `Density needs the workspace's pixel size` |
| `assertedBy` | `names stage "<stage>", which the workspace does not have` |
| `assertedBy` | `names stage "<stage>", which the stage does not declare with dependsOn` |
| `cellSizeUm` or `cellSizePx` | `<value> gives a grid of <columns> x <rows> cells, <bytes> bytes, above the memory ceiling of <ceiling> bytes` |

**The grid.** The cell side in level-0 pixels is `c = cellSizePx`, or
`max(1, llround(cellSizeUm / pixelSize))`. With the scene rectangle of width `W` and
height `H` and origin (0, 0), cell `(i, j)` covers the pixels `[i c, (i + 1) c) ×
[j c, (j + 1) c)`, and the grid has `ceil(W / c)` columns and `ceil(H / c)` rows. The last
column and row may reach past the scene. An object belongs to the cell that holds its
anchor pixel (`ObjectId::anchorPoint()`). An object whose anchor lies outside the scene is
skipped.

**The statistics.**

| `statistic` | A cell holds | A cell with nothing to take |
|---|---|---|
| `Count` | the number of objects | 0 |
| `Density` | that number divided by `(c · pixelSize / 1000)²`, per mm² | 0 |
| `Sum` | the sum of the measurement over the objects that have it | 0 |
| `Mean` | that sum divided by the number of objects that have it | NaN |

`Density` divides by the area of a whole cell, also in a last column or row that reaches
past the scene. Under `Sum` and `Mean` an object without the measurement is skipped.
`measurement` is read as `ObjectView::measurement`, or with `assertedBy` as
`ObjectView::assertedMeasurement` of that stage. Every object that is binned counts as
annotated, in `objectsAnnotated`, although the rule asserts nothing on it. Sums are added
in the order of the store's cursor, by layer and anchor, so a run repeats exactly.

**Memory.** The rule holds 8 bytes per cell for `Count` and `Density`, and 16 for `Sum`
and `Mean`. `validate` refuses a grid above `RuleContext::memoryCeilingBytes()`. The bound
covers these accumulators; no state grows with the number of objects.

**The raster.** `finish` writes the grid in tiles of at most 1024 × 1024 cells, each a
`BlockView` of level 0 whose `slideRect` is the tile's cells in level-0 pixels. One raster
pixel is one cell, and the stored scale is `c`. The cancellation token is checked for
every object and for every tile.

**Overviews.** The raster's pyramid takes the mean of the samples of each 2 × 2 block that
are not NaN (`03-storage.md`, S43), so a sparse `Mean` map keeps its values in the
overviews. An overview sample of a `Count`, `Density` or `Sum` grid is therefore a
per-cell average, not a total. An overview sample of a `Mean` grid is the unweighted mean
of the cell means that are not NaN, not the mean over the objects.

**Verified by** (`tests/workspace/test_object_density.cpp`,
`tests/workspace/test_object_stage.cpp`):
`ObjectDensity.CountsByHand`,
`ObjectDensity.AnAnchorAtACellsFirstAndLastPixelIsInThatCell`,
`ObjectDensity.DensityPerSquareMillimetre`,
`ObjectDensity.SumAndMeanOfAProducerMeasurement`,
`ObjectDensity.AnAssertedMeasurementThroughAssertedBy`,
`ObjectDensity.EveryParameterRefusal`,
`ObjectDensity.AGridAboveTheMemoryCeilingIsRefused`,
`ObjectDensity.TilesOfACoarseGridStartAtTheirCellOrigin`,
`ObjectDensity.ALaterStageReadsTheGridBack` and
`ObjectStage.AFailureInFinishLeavesNoRaster`, among others.

**Correctness reference:** analytic, hand-laid objects on a grid
(`docs/algorithms/density.md`).

### `object.overlap`

Compares each object with the objects of another layer: how many overlap it, the
intersection over union (IoU) with the best match, and how much of it they cover.
**Requirements:** UR-SPA-4, UR-RES-5, UR-STG-14.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `layer` | string | required | the layer whose objects the selected ones are compared with |
| `label` | string | `""` | when set, only objects of this class count; alone it is the objects' own label |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class; needs `label` |
| `classMeasurement` | string | `"class"` | the measurement `labelledBy` asserted with the bin index |
| `prefix` | string | `"overlap"` | the start of the measurement names, `<prefix>.<figure>` |
| `minimumIoU` | double | 0 | the IoU below which the best match does not count, 0 to 1 |
| `assignParent` | bool | `false` | give an object without a parent its best match |

**The pixels** of an object are the level-0 pixels whose centre `Polygon::contains` accepts.
`detail::membershipRuns` (`workspace/rules/detail/pixel_runs.hpp`, internal) finds them with
a scanline, as sorted, disjoint runs per row. The intersection and both areas are counts of
these pixels, so the three ratios, `iou`, `fraction` and `covered`, lie in [0, 1] and an
object that holds a pixel has IoU 1 with a copy of itself. `Polygon::area()` and the
conservative coverage kernel of `core` differ from the count on diagonal edges and are not
used.

**The candidates** are the objects of `layer` of complete stages
(`StageVisibility::CompletedOnly`), and no filter of the stage's selection applies to them.
The class filter and the parent edge are those of `object.relate`: both rules use
`detail::ClassFilter` and `detail::ParentEdges` (`workspace/rules/detail/other_layer.hpp`,
internal).

**Creating the rule** refuses, with an `InvalidArgumentError` that reads
`object.overlap: parameter '<key>' <problem>`:

| Key | Problem |
|---|---|
| `layer` | `is required` |
| `layer` | `must not be empty` |
| `labelledBy` | `needs the class of the layer's objects, in label` |
| `classMeasurement` | `must be "class" with labelledBy` |
| `prefix` | `must not be empty` |
| `prefix` | `must not end with a dot` |
| `minimumIoU` | `must be between 0 and 1` |

**`validate`** refuses, in the same form:

| Key | Problem |
|---|---|
| `layer` | `names layer "<layer>", which the workspace does not have` |
| `layer` | `is the selection's own layer` |
| `layer` | `names layer "<layer>", which the stage does not declare with readsLayer` |
| `labelledBy` | `names stage "<stage>", which the workspace does not have` |
| `labelledBy` | `names stage "<stage>", which the stage does not declare with dependsOn` |
| `labelledBy` | `names stage "<stage>", which does not run object.threshold_classes` |
| `label` | `is "<label>" but stage "<stage>" has the classes <classes>` |
| `layer` | with `assignParent`: `names layer "<layer>", which is no ancestor of the layer the stage selects (id <id>), so its objects cannot be parents; set assignParent to false for the figures alone` |

A `label` without `labelledBy` that no object has, or that the vocabulary does not hold, is not refused.

**`prepare`** resolves the layer, the label and the classifier's bin. It registers no label.
With `assignParent` it looks for edges that `parentOf` does not see, as `object.relate` does.

**`apply`** checks the cancellation token. An object with an empty geometry is skipped.
Otherwise:

1. Find the object's pixels over its box. With none, all figures are 0.
2. Query the candidates whose boxes meet the object's box. For each, checking the token,
   count the pixels in both. Ignore a candidate that shares none.
3. Keep the candidate with the largest `I / (area(A) + area(B) − I)`, a tie going to the
   smaller `ObjectId`, and add the common pixels to a union.
4. With `assignParent` and a best match of at least `minimumIoU`, assert the parent edge
   unless the object has a parent, as `object.relate` does.

It asserts on the object, always all four and all `Dimensionless`:

| Measurement | Value |
|---|---|
| `<prefix>.count` | the number of candidates that share a pixel with the object |
| `<prefix>.iou` | the IoU with the best match; 0 without one or below `minimumIoU` |
| `<prefix>.fraction` | the common pixels with the best match over the object's; 0 as `iou` |
| `<prefix>.covered` | the pixels of the union over the object's |

**Memory.** `detail::PixelsCache` (`workspace/rules/detail/pixels_cache.hpp`, internal) keeps
the runs of the candidates asked for last, within a budget of 2²¹ rows and runs together and
without a limit on their number. A candidate above the whole budget is not kept, so it is
scanned again for every object that meets it.

A re-run discards the stage's edges and annotations. The stage reads `layer`, so it goes stale
with that layer's producer (`04-workspace.md` 4.5).

**Verified by** (`tests/workspace/test_object_overlap.cpp`,
`tests/workspace/test_pixel_runs.cpp`):
`ObjectOverlap.HalfOverlappingSquares`,
`ObjectOverlap.TheBestOfUnequalCandidatesAndTheirUnionCount`,
`ObjectOverlap.AHoleIsNotIntersection`,
`ObjectOverlap.ADiagonalPolygonMatchesItself`,
`ObjectOverlap.MinimumIoUGatesTheBestFigures`,
`ObjectOverlap.AssignParentKeepsAnExistingParent`,
`ObjectOverlap.OnlyTheLabelledClassCounts`,
`ObjectOverlap.Refusals`,
`ObjectOverlap.StaleWithTheOtherLayer`,
`ObjectOverlap.ALargeCandidateStaysCachedAmongManySmallOnes`,
`PixelRuns.RandomPolygonsMatchContains` and
`PixelsCache.AnObjectBeyondTheBudgetIsNotKept`, among others.

**Correctness reference:** analytic, counts of the level-0 pixels whose centre lies inside
the outlines, under the even-odd rule (`docs/algorithms/overlap.md`).
