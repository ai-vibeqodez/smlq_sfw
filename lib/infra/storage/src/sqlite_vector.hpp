/** @file sqlite_vector.hpp the float32 BLOB and the cosine every semantic search in this module ranks with */

#ifndef STORAGE_SQLITE_VECTOR_HPP
#define STORAGE_SQLITE_VECTOR_HPP

/* Shared by the message search and the note search: one encoding of a vector, one decoder that refuses a BLOB of
   another length, and one cosine. The functions live here instead of in sqlite_memory_store.cpp so a second store half
   ranks with the same arithmetic without a second copy. */

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

namespace aw::smlq_sfw::infra::storage {

/* The BLOB is the hash-free float32 array of the host's own order. Both supported platforms are little-endian; a
   big-endian port would have to byte-swap here, and the assertion is what says so instead of silently misreading. */
static_assert(std::endian::native == std::endian::little);

inline std::optional<std::vector<std::uint8_t>> encode_vector(const std::vector<float>& vector) {
    if (vector.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) / sizeof(float)) return std::nullopt;
    std::vector<std::uint8_t> bytes(vector.size() * sizeof(float));
    if (!vector.empty()) std::memcpy(bytes.data(), vector.data(), bytes.size());
    return bytes;
}

/* A row that is not exactly `dimension` floats is a BLOB this store did not write: skipped, never reinterpreted. */
inline std::optional<std::vector<float>> decode_vector(const void* blob, int bytes, std::size_t dimension) {
    if (blob == nullptr || bytes < 0) return std::nullopt;
    if (static_cast<std::size_t>(bytes) != dimension * sizeof(float)) return std::nullopt;
    std::vector<float> vector(dimension);
    if (!vector.empty()) std::memcpy(vector.data(), blob, static_cast<std::size_t>(bytes));
    return vector;
}

/* Cosine similarity, or nullopt for a pair that cannot be compared: a non-finite component or a zero-norm vector has
   no direction, and a NaN score cannot be ranked. Not one division per component: the norms are summed and there are
   two roots, because a 32x768 dot product runs on every message and this is the one arithmetic in that path. */
inline std::optional<double> cosine(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size() || a.empty()) return std::nullopt;
    double dot = 0.0;
    double norm_a = 0.0;
    double norm_b = 0.0;
    for (std::size_t index = 0; index < a.size(); ++index) {
        if (!std::isfinite(a.at(index)) || !std::isfinite(b.at(index))) return std::nullopt;
        dot += static_cast<double>(a.at(index)) * static_cast<double>(b.at(index));
        norm_a += static_cast<double>(a.at(index)) * static_cast<double>(a.at(index));
        norm_b += static_cast<double>(b.at(index)) * static_cast<double>(b.at(index));
    }
    if (norm_a == 0.0 || norm_b == 0.0) return std::nullopt;
    return dot / (std::sqrt(norm_a) * std::sqrt(norm_b));
}

} // namespace aw::smlq_sfw::infra::storage

#endif // STORAGE_SQLITE_VECTOR_HPP
