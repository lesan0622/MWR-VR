#include "component/gfl_model_zone.hpp"
#include <algorithm>
#include <sstream>
#include <string>

namespace
{
	void check(bool value)
	{
		if (!value) throw std::runtime_error("Campaign model-zone regression");
	}

	std::string source_zone(const std::string& raw)
	{
		uLongf size = compressBound(static_cast<uLong>(raw.size()));
		std::string stream(size, 0);
		check(compress(reinterpret_cast<Bytef*>(stream.data()), &size,
			reinterpret_cast<const Bytef*>(raw.data()), static_cast<uLong>(raw.size())) == Z_OK);
		const auto length = sizeof(gfl_models::zone_header) + size;
		gfl_models::zone_header header{{'S','1','f','f','u','1','0','0'}, 66, 1, 1, 8, 4, {}, length, length};
		return std::string(reinterpret_cast<const char*>(&header), sizeof(header)) + stream.substr(0, size);
	}

	std::string convert(const std::string& zone, std::uint64_t limit = gfl_models::max_zone_size)
	{
		std::istringstream input(zone);
		std::ostringstream output;
		gfl_models::convert_zone(input, output, zone.size(), limit);
		return output.str();
	}

	template<typename T>
	T read(std::istream& input)
	{
		T value{};
		input.read(reinterpret_cast<char*>(&value), sizeof(value));
		check(input.good());
		return value;
	}

	void round_trip(size_t size)
	{
		std::string raw(size, 0);
		for (size_t i = 0; i < size; ++i) raw[i] = static_cast<char>((i * 13 + i / 4096) & 255);
		const auto encoded = convert(source_zone(raw));
		std::istringstream input(encoded);
		const auto header = read<gfl_models::zone_header>(input);
		check(header.codec == 4 && header.size == encoded.size() && header.size_without_external_files == header.size);
		check(read<std::uint64_t>(input) == size && read<std::uint32_t>(input) == 0x04010000);
		size_t offset = 0;
		while (offset < size)
		{
			const auto packed = read<int>(input);
			const auto count = read<int>(input);
			check(count == static_cast<int>(std::min(size_t{65536}, size - offset)) &&
				packed > 0 && packed <= LZ4_compressBound(count));
			std::string data(packed, 0), decoded(count, 0);
			input.read(data.data(), packed);
			check(LZ4_decompress_safe(data.data(), decoded.data(), packed, count) == count);
			check(raw.compare(offset, count, decoded) == 0);
			for (int i = 0; i < (4 - packed % 4) % 4; ++i) check(input.get() == 0);
			offset += count;
		}
		check(input.peek() == std::istream::traits_type::eof());
	}

	void rejects(const std::string& zone, std::uint64_t limit = gfl_models::max_zone_size)
	{
		try { convert(zone, limit); }
		catch (const std::runtime_error&) { return; }
		throw std::runtime_error("Invalid campaign model stream accepted");
	}

	void set_zone_size(std::string& zone)
	{
		gfl_models::zone_header header{};
		std::memcpy(&header, zone.data(), sizeof(header));
		header.size = header.size_without_external_files = zone.size();
		std::memcpy(zone.data(), &header, sizeof(header));
	}
}

int main()
{
	round_trip(7);
	round_trip(65536);
	round_trip(2 * 65536 + 7);
	const auto zone = source_zone("payload");
	rejects(zone, 6);
	check(convert(zone, 7) == convert(zone, 8));
	rejects(source_zone(""));
	auto broken = zone;
	broken.back() ^= 1;
	rejects(broken);
	broken = zone.substr(0, zone.size() - 1);
	set_zone_size(broken);
	rejects(broken);
	broken = zone + "trailing";
	set_zone_size(broken);
	rejects(broken);
	for (const size_t offset : {size_t{0}, offsetof(gfl_models::zone_header, version),
		offsetof(gfl_models::zone_header, codec), offsetof(gfl_models::zone_header, external_files),
		offsetof(gfl_models::zone_header, size_without_external_files)})
	{
		broken = zone;
		broken[offset] ^= 1;
		rejects(broken);
	}
}
