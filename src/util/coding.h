#ifndef LSMKV_UTIL_CODING_H_
#define LSMKV_UTIL_CODING_H_

#include <cstdint>
#include <string>

#include "lsmkv/slice.h"

namespace lsmkv::coding {

// Put operations append bytes to output and can throw on string growth.
void PutFixed32(std::string& output, std::uint32_t value);
void PutFixed64(std::string& output, std::uint64_t value);
void PutVarint32(std::string& output, std::uint32_t value);
void PutVarint64(std::string& output, std::uint64_t value);

// Consume operations only change input and value on success. Varints must use
// the shortest possible encoding and fit their declared integer type.
bool ConsumeFixed32(Slice& input, std::uint32_t& value) noexcept;
bool ConsumeFixed64(Slice& input, std::uint64_t& value) noexcept;
bool ConsumeVarint32(Slice& input, std::uint32_t& value) noexcept;
bool ConsumeVarint64(Slice& input, std::uint64_t& value) noexcept;

// Returns false if the bytes exceed max_size or the encoded field cannot fit
// output. On false or a growth exception, output is unchanged. value's
// storage must not alias output's storage.
bool PutLengthPrefixedSlice(std::string& output, Slice value,
                            std::uint32_t max_size);

// The resulting value borrows input's backing bytes. Passing the same Slice
// object as both cursor and result fails without changing it.
bool ConsumeLengthPrefixedSlice(Slice& input, std::uint32_t max_size,
                                Slice& value) noexcept;

}  // namespace lsmkv::coding

#endif  // LSMKV_UTIL_CODING_H_
