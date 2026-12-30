/* Compile-time implementation choices. No bit relaxes observation,
   acceptance, diagnostics or the on-disk format. Zero is the reference. */
#ifndef SF_BUILD_SEARCH_MASK
#define SF_BUILD_SEARCH_MASK 0
#endif
#ifndef SF_BUILD_REDUCTION_MASK
#define SF_BUILD_REDUCTION_MASK 0
#endif
#if SF_BUILD_SEARCH_MASK < 0 || SF_BUILD_SEARCH_MASK > 7
#error "SF_BUILD_SEARCH_MASK must be in 0..7"
#endif
#if SF_BUILD_REDUCTION_MASK < 0 || SF_BUILD_REDUCTION_MASK > 3
#error "SF_BUILD_REDUCTION_MASK must be in 0..3"
#endif
enum {
    SFZ_LOCAL_PREFIX = SF_BUILD_SEARCH_MASK & 1,
    SFZ_INDEX_THRESHOLD = (SF_BUILD_SEARCH_MASK & 2) ? 32 : 8,
    SFZ_DENSE_MAP = SF_BUILD_SEARCH_MASK & 4,
    SFZ_RESERVE_MAP = SF_BUILD_REDUCTION_MASK & 1,
    SFZ_COMPACT_VECTOR = SF_BUILD_REDUCTION_MASK & 2
};
