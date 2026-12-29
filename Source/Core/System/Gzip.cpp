#include "Core/System/Gzip.hpp"

#include <zlib.h>

#include <limits>
#include <memory>

std::expected<std::string, std::string> Gzip::Compress(const std::string_view data)
{
	constexpr int gzipWindowBits = 16 + MAX_WBITS;
	constexpr int memoryLevel = 8;

	if (data.size() > std::numeric_limits<uLong>::max())
		return std::unexpected("The data is too big to compress");

	z_stream stream{};
	if (deflateInit2(&stream, Z_BEST_COMPRESSION, Z_DEFLATED, gzipWindowBits, memoryLevel, Z_DEFAULT_STRATEGY) != Z_OK)
		return std::unexpected("zlib couldn't be initialized");

	const std::unique_ptr<z_stream, decltype(&deflateEnd)> streamGuard(&stream, deflateEnd);

	std::string compressed(deflateBound(&stream, static_cast<uLong>(data.size())), '\0');

	stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
	stream.avail_in = static_cast<uInt>(data.size());
	stream.next_out = reinterpret_cast<Bytef*>(compressed.data());
	stream.avail_out = static_cast<uInt>(compressed.size());

	if (deflate(&stream, Z_FINISH) != Z_STREAM_END)
		return std::unexpected("Compressing the data failed");

	compressed.resize(stream.total_out);

	return compressed;
}
