// The exact ordering algorithms the C# code uses, so that items which compare equal end
// up in the same order as in the original:
//  - SortedThreadSafeObservableCollection.InsertItem (recursive binary search insert)
//  - SortedThreadSafeObservableCollection.Sort (its own quicksort)
//  - List<T>.Sort (ArraySortHelper introspective sort)
#pragma once

#include "text.hpp"

#include <utility>
#include <vector>

namespace fomod
{
    enum class SortOrder;
}

namespace fomod::netsort
{
    // StringComparer<T>.StringCompare / DoStringCompare. Strings may be null.
    int StringCompare(SortOrder order, const nstr &x, const nstr &y);

    // SortedThreadSafeObservableCollection<T>.BinarySearch + InsertItem
    template <typename T, typename Cmp>
    void SortedInsert(std::vector<T> &items, T item, Cmp cmp)
    {
        std::ptrdiff_t left = 0, right = static_cast<std::ptrdiff_t>(items.size()) - 1;
        std::ptrdiff_t index;
        while (true)
        {
            if (right < left)
            {
                index = left;
                break;
            }
            const std::ptrdiff_t middle = (right + left) / 2;
            const int r = cmp(item, items[static_cast<std::size_t>(middle)]);
            if (r == 0)
            {
                index = middle;
                break;
            }
            if (r < 0)
                right = middle - 1;
            else
                left = middle + 1;
        }
        items.insert(items.begin() + index, std::move(item));
    }

    // SortedThreadSafeObservableCollection<T>.Quicksort
    template <typename T, typename Cmp>
    void Quicksort(std::vector<T> &a, std::ptrdiff_t left, std::ptrdiff_t right, Cmp &cmp)
    {
        if (right > left)
        {
            const std::ptrdiff_t pivotIndex = (right + left) / 2;
            // Partition
            std::swap(a[pivotIndex], a[right]);
            std::ptrdiff_t store = left;
            for (std::ptrdiff_t i = left; i < right; ++i)
            {
                if (cmp(a[i], a[right]) < 1)
                {
                    std::swap(a[i], a[store]);
                    ++store;
                }
            }
            std::swap(a[store], a[right]);
            Quicksort(a, left, store - 1, cmp);
            Quicksort(a, store + 1, right, cmp);
        }
    }

    template <typename T, typename Cmp>
    void CollectionSort(std::vector<T> &a, Cmp cmp)
    {
        Quicksort(a, 0, static_cast<std::ptrdiff_t>(a.size()) - 1, cmp);
    }

    // ArraySortHelper<T>.IntrospectiveSort
    namespace detail
    {
        template <typename T, typename Cmp>
        void SwapIfGreater(T *keys, Cmp &cmp, int i, int j)
        {
            if (cmp(keys[i], keys[j]) > 0) std::swap(keys[i], keys[j]);
        }

        template <typename T, typename Cmp>
        void InsertionSort(T *keys, int n, Cmp &cmp)
        {
            for (int i = 0; i < n - 1; ++i)
            {
                T t = std::move(keys[i + 1]);
                int j = i;
                while (j >= 0 && cmp(t, keys[j]) < 0)
                {
                    keys[j + 1] = std::move(keys[j]);
                    --j;
                }
                keys[j + 1] = std::move(t);
            }
        }

        template <typename T, typename Cmp>
        void DownHeap(T *keys, int i, int n, Cmp &cmp)
        {
            T d = std::move(keys[i - 1]);
            while (i <= n >> 1)
            {
                int child = 2 * i;
                if (child < n && cmp(keys[child - 1], keys[child]) < 0) ++child;
                if (!(cmp(d, keys[child - 1]) < 0)) break;
                keys[i - 1] = std::move(keys[child - 1]);
                i = child;
            }
            keys[i - 1] = std::move(d);
        }

        template <typename T, typename Cmp>
        void HeapSort(T *keys, int n, Cmp &cmp)
        {
            for (int i = n >> 1; i >= 1; --i) DownHeap(keys, i, n, cmp);
            for (int i = n; i > 1; --i)
            {
                std::swap(keys[0], keys[i - 1]);
                DownHeap(keys, 1, i - 1, cmp);
            }
        }

        template <typename T, typename Cmp>
        int PickPivotAndPartition(T *keys, int n, Cmp &cmp)
        {
            const int hi = n - 1;
            const int middle = hi >> 1;
            SwapIfGreater(keys, cmp, 0, middle);
            SwapIfGreater(keys, cmp, 0, hi);
            SwapIfGreater(keys, cmp, middle, hi);
            T pivot = keys[middle];
            std::swap(keys[middle], keys[hi - 1]);
            int left = 0, right = hi - 1;
            while (left < right)
            {
                while (cmp(keys[++left], pivot) < 0) {}
                while (cmp(pivot, keys[--right]) < 0) {}
                if (left >= right) break;
                std::swap(keys[left], keys[right]);
            }
            if (left != hi - 1) std::swap(keys[left], keys[hi - 1]);
            return left;
        }

        template <typename T, typename Cmp>
        void IntroSort(T *keys, int n, int depthLimit, Cmp &cmp)
        {
            int partitionSize = n;
            while (partitionSize > 1)
            {
                if (partitionSize <= 16)
                {
                    if (partitionSize == 2)
                    {
                        SwapIfGreater(keys, cmp, 0, 1);
                        return;
                    }
                    if (partitionSize == 3)
                    {
                        SwapIfGreater(keys, cmp, 0, 1);
                        SwapIfGreater(keys, cmp, 0, 2);
                        SwapIfGreater(keys, cmp, 1, 2);
                        return;
                    }
                    InsertionSort(keys, partitionSize, cmp);
                    return;
                }
                if (depthLimit == 0)
                {
                    HeapSort(keys, partitionSize, cmp);
                    return;
                }
                --depthLimit;
                const int p = PickPivotAndPartition(keys, partitionSize, cmp);
                IntroSort(keys + p + 1, partitionSize - (p + 1), depthLimit, cmp);
                partitionSize = p;
            }
        }

        inline int Log2(unsigned v)
        {
            int r = 0;
            while (v >>= 1) ++r;
            return r;
        }
    }

    template <typename T, typename Cmp>
    void ListSort(std::vector<T> &items, Cmp cmp)
    {
        const int n = static_cast<int>(items.size());
        if (n > 1)
            detail::IntroSort(items.data(), n, 2 * (detail::Log2(static_cast<unsigned>(n)) + 1), cmp);
    }
}
