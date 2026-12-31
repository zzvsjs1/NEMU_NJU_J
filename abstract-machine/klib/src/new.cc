#include <new>
#include <klib.h>

namespace
{
static_assert(sizeof(void *) <= KLIB_MALLOC_ALIGNMENT && __STDCPP_DEFAULT_NEW_ALIGNMENT__ <= KLIB_MALLOC_ALIGNMENT,
              "klib malloc must satisfy the target's default new alignment");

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

// Weak definitions let an AM application replace individual allocation
// functions even when the linker pulls in this object for another overload.
__attribute__((weak)) void *operator new(size_t size)
{
    return allocate(size, KLIB_MALLOC_ALIGNMENT);
}

__attribute__((weak)) void *operator new[](size_t size)
{
    return ::operator new(size);
}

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

__attribute__((weak)) void *operator new[](size_t size, const std::nothrow_t &tag) noexcept
{
    return ::operator new(size, tag);
}

__attribute__((weak)) void *operator new(size_t size, std::align_val_t alignment)
{
    return allocate(size, static_cast<size_t>(alignment));
}

__attribute__((weak)) void *operator new[](size_t size, std::align_val_t alignment)
{
    return ::operator new(size, alignment);
}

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

__attribute__((weak)) void *operator new[](size_t size, std::align_val_t alignment, const std::nothrow_t &tag) noexcept
{
    return ::operator new(size, alignment, tag);
}

__attribute__((weak)) void operator delete(void *ptr) noexcept
{
    free(ptr);
}

__attribute__((weak)) void operator delete[](void *ptr) noexcept
{
    ::operator delete(ptr);
}

__attribute__((weak)) void operator delete(void *ptr, size_t) noexcept
{
    ::operator delete(ptr);
}

__attribute__((weak)) void operator delete[](void *ptr, size_t) noexcept
{
    ::operator delete[](ptr);
}

__attribute__((weak)) void operator delete(void *ptr, const std::nothrow_t &) noexcept
{
    ::operator delete(ptr);
}

__attribute__((weak)) void operator delete[](void *ptr, const std::nothrow_t &) noexcept
{
    ::operator delete[](ptr);
}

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

__attribute__((weak)) void operator delete[](void *ptr, std::align_val_t alignment) noexcept
{
    ::operator delete(ptr, alignment);
}

__attribute__((weak)) void operator delete(void *ptr, size_t, std::align_val_t alignment) noexcept
{
    ::operator delete(ptr, alignment);
}

__attribute__((weak)) void operator delete[](void *ptr, size_t, std::align_val_t alignment) noexcept
{
    ::operator delete[](ptr, alignment);
}

__attribute__((weak)) void operator delete(void *ptr, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    ::operator delete(ptr, alignment);
}

__attribute__((weak)) void operator delete[](void *ptr, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    ::operator delete[](ptr, alignment);
}
