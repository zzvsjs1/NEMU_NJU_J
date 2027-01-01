/// @file
/// @brief Replaceable C++ allocation and deallocation functions backed by klib.

#include <new>
#include <klib.h>

namespace
{
static_assert(sizeof(void *) <= KLIB_MALLOC_ALIGNMENT && __STDCPP_DEFAULT_NEW_ALIGNMENT__ <= KLIB_MALLOC_ALIGNMENT,
              "klib malloc must satisfy the target's default new alignment");

/**
 * @brief Attempt one allocation without invoking the current new handler.
 * @param size Non-zero payload size in bytes.
 * @param alignment Non-zero power-of-two alignment in bytes.
 * @return Storage for the matching delete overload, or nullptr on overflow or exhaustion.
 *
 * Only over-aligned allocations carry a saved malloc pointer immediately
 * before the payload. The caller must preserve the alignment for deletion.
 */
void *try_allocate(size_t size, size_t alignment) noexcept
{
    if (alignment <= KLIB_MALLOC_ALIGNMENT)
    {
        return malloc(size);
    }

    if (size > SIZE_MAX - alignment)
    {
        return nullptr;
    }

    auto *base = static_cast<unsigned char *>(malloc(size + alignment));
    if (!base)
    {
        return nullptr;
    }

    // Advance to the next aligned address even when base is already aligned.
    // Both addresses are at least pointer-aligned, so the gap always has room
    // for the original malloc pointer and never exceeds one alignment unit.
    size_t offset = alignment - (reinterpret_cast<uintptr_t>(base) & (alignment - 1));
    unsigned char *result = base + offset;
    memcpy(result - sizeof(base), &base, sizeof(base));
    return result;
}

/**
 * @brief Apply the throwing allocation policy shared by the scalar new overloads.
 * @param size Requested byte count, promoted to one when zero.
 * @param alignment Required alignment in bytes.
 * @return A non-null pointer satisfying the requested alignment.
 * @throws std::bad_alloc If the alignment is invalid or allocation fails with
 *         no handler installed. Exceptions from a custom handler propagate.
 */
void *allocate(size_t size, size_t alignment)
{
    if (!alignment || (alignment & (alignment - 1)))
    {
        throw std::bad_alloc{};
    }

    // Even a zero-length allocation needs its own live, deletable address.
    if (!size)
    {
        size = 1;
    }

    for (;;)
    {
        if (void *ptr = try_allocate(size, alignment))
        {
            return ptr;
        }

        // The handler may free memory, replace itself or unregister itself.
        auto handler = std::get_new_handler();
        if (!handler)
        {
            throw std::bad_alloc{};
        }

        handler();
    }
}
}

/**
 * @brief Allocate ordinary storage using klib's guaranteed alignment.
 *
 * Weak definitions let an AM application replace individual allocation
 * functions even when the linker pulls in this object for another overload.
 */
__attribute__((weak)) void *operator new(size_t size)
{
    return allocate(size, KLIB_MALLOC_ALIGNMENT);
}

/** @brief Forward the compiler's full array byte count, including any cookie, to scalar new. */
__attribute__((weak)) void *operator new[](size_t size)
{
    return ::operator new(size);
}

/**
 * @brief Use the active throwing overload so application replacements take effect.
 * @return Allocated storage, or nullptr if allocation or the new handler throws.
 */
__attribute__((weak)) void *operator new(size_t size, const std::nothrow_t &) noexcept
{
    try
    {
        return ::operator new(size);
    }
    catch (...)
    {
        return nullptr;
    }
}

/** @brief Apply the scalar nothrow allocation policy to the entire array. */
__attribute__((weak)) void *operator new[](size_t size, const std::nothrow_t &tag) noexcept
{
    return ::operator new(size, tag);
}

/**
 * @brief Allocate storage with an explicit byte alignment.
 * @param size Payload size in bytes.
 * @param alignment Alignment to pass back to the matching delete overload.
 * @return Storage aligned to the requested boundary.
 */
__attribute__((weak)) void *operator new(size_t size, std::align_val_t alignment)
{
    return allocate(size, static_cast<size_t>(alignment));
}

/** @brief Preserve the element alignment when allocating an array through scalar new. */
__attribute__((weak)) void *operator new[](size_t size, std::align_val_t alignment)
{
    return ::operator new(size, alignment);
}

/** @brief Convert exceptions from the aligned allocation overload to nullptr. */
__attribute__((weak)) void *operator new(size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    try
    {
        return ::operator new(size, alignment);
    }
    catch (...)
    {
        return nullptr;
    }
}

/** @brief Forward the array size and alignment to the aligned nothrow overload. */
__attribute__((weak)) void *operator new[](size_t size, std::align_val_t alignment, const std::nothrow_t &tag) noexcept
{
    return ::operator new(size, alignment, tag);
}

/** @brief Release an ordinary allocation whose address is the original malloc result. */
__attribute__((weak)) void operator delete(void *ptr) noexcept
{
    free(ptr);
}

/** @brief Release array storage after the compiler has accounted for any cookie. */
__attribute__((weak)) void operator delete[](void *ptr) noexcept
{
    ::operator delete(ptr);
}

/** @brief Delegate sized deletion to the unsized replacement. The allocator tracks its own sizes. */
__attribute__((weak)) void operator delete(void *ptr, size_t) noexcept
{
    ::operator delete(ptr);
}

/** @brief Keep sized array deletion paired with the application's array deallocator. */
__attribute__((weak)) void operator delete[](void *ptr, size_t) noexcept
{
    ::operator delete[](ptr);
}

/** @brief Reclaim storage if construction throws after a successful nothrow new. */
__attribute__((weak)) void operator delete(void *ptr, const std::nothrow_t &) noexcept
{
    ::operator delete(ptr);
}

/** @brief Reclaim the array allocation if an element constructor throws after nothrow new[]. */
__attribute__((weak)) void operator delete[](void *ptr, const std::nothrow_t &) noexcept
{
    ::operator delete[](ptr);
}

/**
 * @brief Recover and free the original klib allocation for an aligned request.
 * @param ptr Allocation address returned by aligned new, or nullptr.
 * @param alignment Original alignment. Only values above KLIB_MALLOC_ALIGNMENT
 *        permit reading a saved pointer before the payload.
 */
__attribute__((weak)) void operator delete(void *ptr, std::align_val_t alignment) noexcept
{
    if (ptr && static_cast<size_t>(alignment) > KLIB_MALLOC_ALIGNMENT)
    {
        unsigned char *base;
        memcpy(&base, static_cast<unsigned char *>(ptr) - sizeof(base), sizeof(base));
        ptr = base;
    }

    free(ptr);
}

/** @brief Use the same saved-pointer layout as aligned scalar deletion. */
__attribute__((weak)) void operator delete[](void *ptr, std::align_val_t alignment) noexcept
{
    ::operator delete(ptr, alignment);
}

/** @brief Retain the alignment needed to locate the base allocation when discarding the size. */
__attribute__((weak)) void operator delete(void *ptr, size_t, std::align_val_t alignment) noexcept
{
    ::operator delete(ptr, alignment);
}

/** @brief Route sized array deletion through the aligned array deallocator. */
__attribute__((weak)) void operator delete[](void *ptr, size_t, std::align_val_t alignment) noexcept
{
    ::operator delete[](ptr, alignment);
}

/** @brief Release aligned storage if construction throws after aligned nothrow new. */
__attribute__((weak)) void operator delete(void *ptr, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    ::operator delete(ptr, alignment);
}

/** @brief Preserve the original alignment when unwinding failed nothrow array construction. */
__attribute__((weak)) void operator delete[](void *ptr, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    ::operator delete[](ptr, alignment);
}
