#pragma once

#include <cstdint>
#include <cstring>
#include <istream>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <vector>
#include <lz4.h>
#include <zlib.h>

namespace gfl_models
{
	// H1/PC on Windows. These campaign zones store one zlib stream; MWR expects
	// independently compressed, four-byte-aligned native LZ4 blocks.
#pragma pack(push, 1)
	struct zone_header
	{
		char magic[8];
		std::uint32_t version;
		std::uint8_t flags, codec, pointer_size, field_size;
		std::uint32_t external_files[3];
		std::uint64_t size, size_without_external_files;
	};
#pragma pack(pop)
	static_assert(sizeof(zone_header) == 44);

	// Each side of the campaign resource arena reserves 4 GiB.
	constexpr std::uint64_t max_zone_size = 4ull << 30;

	inline std::optional<zone_header> read_source_header(std::istream& source, const std::uint64_t input_size)
	{
		zone_header header{};
		source.read(reinterpret_cast<char*>(&header), sizeof(header));
		if (!source || input_size <= sizeof(header) || input_size > max_zone_size ||
			std::memcmp(header.magic, "S1ffu100", 8) || header.version != 66 ||
			header.flags != 1 || header.codec != 1 || header.pointer_size != 8 || header.field_size != 4 ||
			header.external_files[0] || header.external_files[1] || header.external_files[2] ||
			header.size != input_size || header.size_without_external_files != input_size)
			return {};
		return header;
	}

	inline void convert_zone(std::istream& source, std::ostream& output,
		const std::uint64_t input_size, const std::uint64_t decoded_limit = max_zone_size)
	{
		const auto original = read_source_header(source, input_size);
		if (!original) throw std::runtime_error("Campaign mod: expected an H1 v66 zlib zone with no external files (up to 4 GiB).");
		auto header = *original;
		header.codec = 4;
		constexpr std::uint32_t block_format = 0x04010000;
		std::uint64_t decoded_size = 0;
		output.write(reinterpret_cast<const char*>(&header), sizeof(header));
		output.write(reinterpret_cast<const char*>(&decoded_size), sizeof(decoded_size));
		output.write(reinterpret_cast<const char*>(&block_format), sizeof(block_format));

		constexpr unsigned block_size = 65536;
		std::vector<unsigned char> input(block_size), raw(block_size);
		std::vector<char> encoded(LZ4_compressBound(block_size));
		z_stream decoder{};
		if (inflateInit(&decoder) != Z_OK) throw std::runtime_error("Campaign mod: cannot initialize zlib.");
		struct inflater_cleanup
		{
			z_stream& decoder;
			~inflater_cleanup() { inflateEnd(&decoder); }
		} cleanup{decoder};
		decoder.next_out = raw.data();
		decoder.avail_out = block_size;
		int result;
		do
		{
			if (!decoder.avail_in)
			{
				source.read(reinterpret_cast<char*>(input.data()), input.size());
				decoder.avail_in = static_cast<unsigned>(source.gcount());
				decoder.next_in = input.data();
			}
			result = inflate(&decoder, Z_NO_FLUSH);
			if (result != Z_OK && result != Z_STREAM_END)
				throw std::runtime_error("Campaign mod: invalid or incomplete zlib stream.");
			if (!decoder.avail_out || result == Z_STREAM_END)
			{
				const std::uint32_t count = block_size - decoder.avail_out;
				decoded_size += count;
				if (decoded_size > decoded_limit)
					throw std::runtime_error("Campaign mod: decoded zone exceeds the resource arena.");
				if (count)
				{
					const int packed = LZ4_compress_default(reinterpret_cast<const char*>(raw.data()),
						encoded.data(), static_cast<int>(count), static_cast<int>(encoded.size()));
					if (!packed) throw std::runtime_error("Campaign mod: cannot encode zone block.");
					output.write(reinterpret_cast<const char*>(&packed), sizeof(packed));
					output.write(reinterpret_cast<const char*>(&count), sizeof(count));
					output.write(encoded.data(), packed);
					output.write("\0\0\0", (4 - packed % 4) % 4);
					if (!output) throw std::runtime_error("Campaign mod: cannot write the zone cache. Check free space and permissions.");
				}
				decoder.next_out = raw.data();
				decoder.avail_out = block_size;
			}
		} while (result != Z_STREAM_END);
		if (!decoded_size || decoder.avail_in || source.bad() ||
			source.peek() != std::istream::traits_type::eof())
			throw std::runtime_error("Campaign mod: empty zone or trailing bytes after the zlib stream.");

		header.size = header.size_without_external_files = static_cast<std::uint64_t>(output.tellp());
		output.seekp(0);
		output.write(reinterpret_cast<const char*>(&header), sizeof(header));
		output.write(reinterpret_cast<const char*>(&decoded_size), sizeof(decoded_size));
		if (!output) throw std::runtime_error("Campaign mod: cannot finalize the zone cache.");
	}
}
