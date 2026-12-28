// Requirements: UR-ALG-9
#pragma once

/**
 * @file parameter_descriptor.hpp
 * @brief ParameterDescriptor: the declaration of one operation parameter.
 */

#include <slideio/processor/pipeline/export.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

/**
 * @brief The type of an operation parameter.
 * @par Requirements
 * UR-ALG-9
 */
enum class ParameterType : int32_t {
    Int, ///< A 64-bit integer.
    Double, ///< A finite floating-point number.
    Bool, ///< A boolean.
    String, ///< Free text.
    Enum, ///< One of a fixed set of spellings.
    DoubleArray, ///< An array of finite floating-point numbers.
    MeasurementSelection, ///< A comma-separated MeasurementKind list.
    LayerBinding, ///< The name of a layer bound to the stage.
    RasterBinding, ///< The name of an auxiliary raster binding.
    StringArray ///< An array of strings.
};

/**
 * @brief The declaration of one operation parameter: name, type, default,
 * range, enum spellings, unit and description, written as a JSON Schema
 * property.
 *
 * Made by one of the static factories and completed by chaining the builder
 * calls. The builder calls validate as they go, in whatever order they are
 * made: a descriptor never holds a default outside its range, or a required
 * parameter with a default. A call that sets something already set replaces
 * it. A refused call leaves the descriptor unchanged.
 *
 * Returned strings are owned by the descriptor: they stay valid for its life,
 * or until the builder call that replaces them. A moved-from descriptor reads
 * as an unnamed Int parameter with nothing set, and may be assigned to or
 * destroyed; its builder calls throw InvalidArgumentError.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-ALG-9
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ParameterDescriptor {
public:
    /**
     * @brief Declares an integer parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor integer(const char* name);
    /**
     * @brief Declares a floating-point parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor real(const char* name);
    /**
     * @brief Declares a boolean parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor boolean(const char* name);
    /**
     * @brief Declares a string parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor text(const char* name);
    /**
     * @brief Declares a parameter that takes one of a fixed set of spellings.
     * @param name UTF-8 name, non-null and non-empty.
     * @param spellings The accepted values, copied; none may be null.
     * @param count The number of spellings, at least 1.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty, @p spellings or
     * one of its elements is null, or @p count is less than 1.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor enumeration(const char* name, const char* const* spellings, int32_t count);
    /**
     * @brief Declares an array-of-double parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor realArray(const char* name);
    /**
     * @brief Declares an array-of-string parameter. It takes no default and no
     * range.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor stringArray(const char* name);
    /**
     * @brief Declares a measurement-selection parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor measurementSelection(const char* name);
    /**
     * @brief Declares a layer-binding parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor layerBinding(const char* name);
    /**
     * @brief Declares a raster-binding parameter.
     * @param name UTF-8 name, non-null and non-empty.
     * @return The declaration.
     * @throws InvalidArgumentError When the name is null or empty; the message
     * names the factory.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    static ParameterDescriptor rasterBinding(const char* name);
    /**
     * @brief Copies a descriptor; the copy shares nothing with the original.
     * @param other The descriptor to copy.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Reads @p other; ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor(const ParameterDescriptor& other);
    /**
     * @brief Moves a descriptor.
     * @param other The descriptor to move from.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor(ParameterDescriptor&& other) noexcept;
    /**
     * @brief Replaces this descriptor with a copy of another.
     * @param other The descriptor to copy.
     * @return This descriptor.
     * @throws std::bad_alloc When allocation fails; this descriptor is then unchanged.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& operator=(const ParameterDescriptor& other);
    /**
     * @brief Replaces this descriptor by moving another.
     * @param other The descriptor to move from.
     * @return This descriptor.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& operator=(ParameterDescriptor&& other) noexcept;
    ~ParameterDescriptor();

    /**
     * @brief Sets the description.
     * @param text One sentence, UTF-8; null reads as empty.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When this descriptor is moved-from. The message
     * names the parameter and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& description(const char* text);
    /**
     * @brief Sets the unit of the value.
     * @param unit UTF-8, such as "px" or "um"; null reads as empty.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When this descriptor is moved-from. The message
     * names the parameter and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& unit(const char* unit);
    /**
     * @brief Marks the parameter as having no default: the caller must give it.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter has a default. The message
     * names the parameter and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& required();
    /**
     * @brief Sets the default of an Int parameter.
     * @param v The default.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is required or of another
     * type, or the value is outside the range. The message names the parameter and
     * the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& defaultInt(int64_t v);
    /**
     * @brief Sets the default of a Double parameter.
     * @param v The default; finite.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is required or of another
     * type, or the value is not finite or outside the range. The message names the
     * parameter and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& defaultReal(double v);
    /**
     * @brief Sets the default of a Bool parameter.
     * @param v The default.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is required or of another
     * type. The message names the parameter and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& defaultBool(bool v);
    /**
     * @brief Sets the default of a String, Enum, MeasurementSelection, LayerBinding or
     * RasterBinding parameter.
     * @param v UTF-8 default; null reads as empty.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is required or of another
     * type, or an Enum default is not among the spellings. The message names the
     * parameter and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& defaultText(const char* v);
    /**
     * @brief Sets the default of a DoubleArray parameter.
     * @param values The elements, copied; may be null only when @p count is 0.
     * @param count The element count.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is required or of another
     * type, @p count is negative, @p values is null with a positive @p count, or
     * an element is not finite. The message names the parameter and the descriptor
     * is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& defaultRealArray(const double* values, int32_t count);
    /**
     * @brief Sets the lower bound of an Int or Double parameter.
     * @param v The bound; finite.
     * @param exclusive True when the bound itself is not allowed.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is not numeric, the bound is
     * not finite, or the default is outside it. The message names the parameter
     * and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& minimum(double v, bool exclusive = false);
    /**
     * @brief Sets the upper bound of an Int or Double parameter.
     * @param v The bound; finite.
     * @param exclusive True when the bound itself is not allowed.
     * @return This descriptor, for chaining.
     * @throws InvalidArgumentError When the parameter is not numeric, the bound is
     * not finite, or the default is outside it. The message names the parameter
     * and the descriptor is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterDescriptor& maximum(double v, bool exclusive = false);

    /**
     * @brief Returns the parameter's name.
     * @return The UTF-8 name.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    const char* name() const noexcept;
    /**
     * @brief Returns the parameter's type.
     * @return The type.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    ParameterType type() const noexcept;
    /**
     * @brief Returns the description.
     * @return UTF-8 text, empty when unset. Never null.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    const char* description() const noexcept;
    /**
     * @brief Returns the unit.
     * @return UTF-8 text, empty when unset. Never null.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    const char* unit() const noexcept;
    /**
     * @brief Tells whether the caller must give the parameter.
     * @return True after required().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    bool isRequired() const noexcept;
    /**
     * @brief Tells whether a default is declared.
     * @return True after a default setter.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    bool hasDefault() const noexcept;
    /**
     * @brief Returns the default as JSON text, in the form OperationParameters::toJson
     * writes the value: 1.5, 2.0, 3, true, "Otsu" (quoted) or [1.0,2.0].
     * @return The text, empty when there is no default. Never null.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    const char* defaultJson() const noexcept;
    /**
     * @brief Tells whether a minimum is declared.
     * @return True after minimum().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    bool hasMinimum() const noexcept;
    /**
     * @brief Returns the minimum.
     * @return The bound, 0 when there is none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    double minimum() const noexcept;
    /**
     * @brief Tells whether the minimum is exclusive.
     * @return False when there is none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    bool minimumExclusive() const noexcept;
    /**
     * @brief Tells whether a maximum is declared.
     * @return True after maximum().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    bool hasMaximum() const noexcept;
    /**
     * @brief Returns the maximum.
     * @return The bound, 0 when there is none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    double maximum() const noexcept;
    /**
     * @brief Tells whether the maximum is exclusive.
     * @return False when there is none.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    bool maximumExclusive() const noexcept;
    /**
     * @brief Returns the number of enum spellings.
     * @return The count, 0 unless the type is Enum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    int32_t enumCount() const noexcept;
    /**
     * @brief Returns an enum spelling, in the order given.
     * @param index Zero-based, in [0, enumCount()).
     * @return The UTF-8 spelling.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    const char* enumAt(int32_t index) const;
    /**
     * @brief Writes the parameter's JSON Schema property: "type", then "items",
     * "enum", "x-kind", "default", "minimum" or "exclusiveMinimum", "maximum"
     * or "exclusiveMaximum", "description" and "x-unit", each only when it
     * applies. UTF-8, no insignificant whitespace. The name and whether the
     * parameter is required belong to the enclosing schema and are not written.
     *
     * A bound of an Int parameter that is a whole number is written as an
     * integer; other numbers are written as OperationParameters::toJson writes
     * them.
     * @param buffer Receives the text and a terminator; null queries the length.
     * @param capacity The buffer capacity in bytes, terminator included. A
     * shorter buffer receives a truncated, terminated text.
     * @return The text length in bytes excluding the terminator.
     * @throws InternalError When serialisation fails.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-ALG-9
     */
    int32_t toJson(char* buffer, int32_t capacity) const;

private:
    class Impl;
    explicit ParameterDescriptor(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
