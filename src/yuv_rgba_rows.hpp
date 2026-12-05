#pragma once

#include "yuv.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

#if (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(__SSE2__)
#include <emmintrin.h>
#define AUTOFRAMING_YUV_RGBA_SSE2 1
#else
#define AUTOFRAMING_YUV_RGBA_SSE2 0
#endif

namespace autoframing {

inline constexpr bool source_frame_rgba_sse2_compiled = AUTOFRAMING_YUV_RGBA_SSE2;

namespace yuv_rgba_rows {

#if AUTOFRAMING_YUV_RGBA_SSE2

inline __m128i fixed_to_u8(__m128i low, __m128i high) {
    const __m128i bias = _mm_set1_epi32(128);
    low = _mm_srai_epi32(_mm_add_epi32(low, bias), 8);
    high = _mm_srai_epi32(_mm_add_epi32(high, bias), 8);
    // The shifted results fit in int16_t. Only the unsigned pack clamps them.
    const __m128i words = _mm_packs_epi32(low, high);
    return _mm_packus_epi16(words, words);
}

inline void convert_eight(__m128i y, __m128i u, __m128i v, uint8_t* dst) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i c = _mm_sub_epi16(y, _mm_set1_epi16(16));
    const __m128i d = _mm_sub_epi16(u, _mm_set1_epi16(128));
    const __m128i e = _mm_sub_epi16(v, _mm_set1_epi16(128));
    const __m128i ce_lo = _mm_unpacklo_epi16(c, e);
    const __m128i ce_hi = _mm_unpackhi_epi16(c, e);
    const __m128i cd_lo = _mm_unpacklo_epi16(c, d);
    const __m128i cd_hi = _mm_unpackhi_epi16(c, d);
    const __m128i e_lo = _mm_unpacklo_epi16(e, zero);
    const __m128i e_hi = _mm_unpackhi_epi16(e, zero);

    const __m128i red_coefficients = _mm_set_epi16(409, 298, 409, 298, 409, 298, 409, 298);
    const __m128i blue_coefficients = _mm_set_epi16(516, 298, 516, 298, 516, 298, 516, 298);
    const __m128i green_cd = _mm_set_epi16(-100, 298, -100, 298, -100, 298, -100, 298);
    const __m128i green_e = _mm_set_epi16(0, -208, 0, -208, 0, -208, 0, -208);
    const __m128i r = fixed_to_u8(_mm_madd_epi16(ce_lo, red_coefficients), _mm_madd_epi16(ce_hi, red_coefficients));
    const __m128i g = fixed_to_u8(_mm_add_epi32(_mm_madd_epi16(cd_lo, green_cd), _mm_madd_epi16(e_lo, green_e)),
                                  _mm_add_epi32(_mm_madd_epi16(cd_hi, green_cd), _mm_madd_epi16(e_hi, green_e)));
    const __m128i b = fixed_to_u8(_mm_madd_epi16(cd_lo, blue_coefficients), _mm_madd_epi16(cd_hi, blue_coefficients));
    const __m128i rg = _mm_unpacklo_epi8(r, g);
    const __m128i ba = _mm_unpacklo_epi8(b, _mm_set1_epi8(-1));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_unpacklo_epi16(rg, ba));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), _mm_unpackhi_epi16(rg, ba));
}

inline __m128i load_eight_bytes(const uint8_t* src) {
    return _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(src)), _mm_setzero_si128());
}

inline __m128i load_four_chroma_samples(const uint8_t* src) {
    int32_t bytes;
    std::memcpy(&bytes, src, sizeof(bytes));
    const __m128i samples = _mm_unpacklo_epi8(_mm_cvtsi32_si128(bytes), _mm_setzero_si128());
    return _mm_unpacklo_epi16(samples, samples);
}

inline __m128i duplicate_chroma_pairs(__m128i samples) { return _mm_or_si128(samples, _mm_slli_epi32(samples, 16)); }

inline __m128i even_chroma_samples(__m128i samples) {
    return duplicate_chroma_pairs(_mm_and_si128(samples, _mm_set1_epi32(0xffff)));
}

inline __m128i odd_chroma_samples(__m128i samples) { return duplicate_chroma_pairs(_mm_srli_epi32(samples, 16)); }

inline void convert_nv12_eight(const uint8_t* y, const uint8_t* uv, uint8_t* dst) {
    const __m128i chroma = load_eight_bytes(uv);
    convert_eight(load_eight_bytes(y), even_chroma_samples(chroma), odd_chroma_samples(chroma), dst);
}

inline void convert_i444_eight(const uint8_t* y, const uint8_t* u, const uint8_t* v, uint8_t* dst) {
    convert_eight(load_eight_bytes(y), load_eight_bytes(u), load_eight_bytes(v), dst);
}

// I420 and I422 use the same horizontal layout. The caller selects the chroma row.
inline void convert_i42x_eight(const uint8_t* y, const uint8_t* u, const uint8_t* v, uint8_t* dst) {
    convert_eight(load_eight_bytes(y), load_four_chroma_samples(u), load_four_chroma_samples(v), dst);
}

template <PackedYuvFormat Format> inline void convert_packed_groups(const uint8_t* src, uint32_t width, uint8_t* dst) {
    const __m128i low_byte = _mm_set1_epi16(0xff);
    for (uint32_t x = 0; x < width; x += 8) {
        const __m128i packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + static_cast<size_t>(x) * 2));
        const __m128i low = _mm_and_si128(packed, low_byte);
        const __m128i high = _mm_srli_epi16(packed, 8);
        uint8_t* const pixel = dst + static_cast<size_t>(x) * 4;
        if constexpr (Format == PackedYuvFormat::Uyvy) {
            convert_eight(high, even_chroma_samples(low), odd_chroma_samples(low), pixel);
        } else if constexpr (Format == PackedYuvFormat::Yvyu) {
            convert_eight(low, odd_chroma_samples(high), even_chroma_samples(high), pixel);
        } else {
            convert_eight(low, even_chroma_samples(high), odd_chroma_samples(high), pixel);
        }
    }
}

#endif

template <bool UseSse2>
inline void nv12(const uint8_t* y_plane, const uint8_t* uv_plane, uint32_t width, uint8_t* dst) {
    uint32_t x = 0;
#if AUTOFRAMING_YUV_RGBA_SSE2
    if constexpr (UseSse2) {
        const uint32_t vector_width = width - width % 8;
        for (; x < vector_width; x += 8) {
            convert_nv12_eight(y_plane + x, uv_plane + x, dst + static_cast<size_t>(x) * 4);
        }
    }
#endif
    for (; x < width; ++x) {
        const size_t chroma_offset = static_cast<size_t>(x / 2) * 2;
        yuv_to_rgba(y_plane[x], uv_plane[chroma_offset], uv_plane[chroma_offset + 1], dst + static_cast<size_t>(x) * 4);
    }
}

template <bool UseSse2>
inline void planar(const uint8_t* y_plane, const uint8_t* u_plane, const uint8_t* v_plane, bool full_chroma,
                   uint32_t width, uint8_t* dst) {
    uint32_t x = 0;
#if AUTOFRAMING_YUV_RGBA_SSE2
    if constexpr (UseSse2) {
        const uint32_t vector_width = width - width % 8;
        if (full_chroma) {
            for (; x < vector_width; x += 8) {
                convert_i444_eight(y_plane + x, u_plane + x, v_plane + x, dst + static_cast<size_t>(x) * 4);
            }
        } else {
            for (; x < vector_width; x += 8) {
                convert_i42x_eight(y_plane + x, u_plane + x / 2, v_plane + x / 2, dst + static_cast<size_t>(x) * 4);
            }
        }
    }
#endif
    for (; x < width; ++x) {
        const uint32_t chroma_x = full_chroma ? i444_chroma_index(x) : i422_chroma_index(x);
        yuv_to_rgba(y_plane[x], u_plane[chroma_x], v_plane[chroma_x], dst + static_cast<size_t>(x) * 4);
    }
}

template <bool UseSse2> inline void packed(const uint8_t* src, PackedYuvFormat format, uint32_t width, uint8_t* dst) {
    uint32_t x = 0;
#if AUTOFRAMING_YUV_RGBA_SSE2
    if constexpr (UseSse2) {
        x = width - width % 8;
        switch (format) {
        case PackedYuvFormat::Yuy2:
            convert_packed_groups<PackedYuvFormat::Yuy2>(src, x, dst);
            break;
        case PackedYuvFormat::Uyvy:
            convert_packed_groups<PackedYuvFormat::Uyvy>(src, x, dst);
            break;
        case PackedYuvFormat::Yvyu:
            convert_packed_groups<PackedYuvFormat::Yvyu>(src, x, dst);
            break;
        }
    }
#endif
    for (; x < width; x += 2) {
        const bool has_second_pixel = x + 1 < width;
        const PackedYuvGroup group =
            decode_packed_yuv_group(src + static_cast<size_t>(x) * 2, format, has_second_pixel);
        yuv_to_rgba(group.y0, group.u, group.v, dst + static_cast<size_t>(x) * 4);
        if (group.has_second_pixel) {
            yuv_to_rgba(group.y1, group.u, group.v, dst + static_cast<size_t>(x + 1) * 4);
        }
    }
}

} // namespace yuv_rgba_rows
} // namespace autoframing

#undef AUTOFRAMING_YUV_RGBA_SSE2
