#include <iconv.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

class BundleReader {
public:
    explicit BundleReader(const fs::path& path) : input_(path, std::ios::binary) {
        if (!input_) {
            throw std::runtime_error("Could not open input file: " + path.string());
        }
        input_.seekg(0, std::ios::end);
        const auto end = input_.tellg();
        if (end < 0) {
            throw std::runtime_error("Could not determine input file size.");
        }
        size_ = static_cast<std::uint64_t>(end);
    }

    std::uint64_t size() const { return size_; }

    void seek(std::uint64_t offset) {
        if (offset > size_) {
            throw std::runtime_error("Invalid offset in mbundle.");
        }
        input_.clear();
        input_.seekg(static_cast<std::streamoff>(offset));
        if (!input_) {
            throw std::runtime_error("Could not seek in mbundle.");
        }
    }

    std::uint8_t read_byte() {
        char value;
        input_.read(&value, 1);
        if (!input_) {
            throw std::runtime_error("Unexpected end of mbundle.");
        }
        return static_cast<std::uint8_t>(value);
    }

    std::uint32_t read_be32() {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value = (value << 8) | read_byte();
        }
        return value;
    }

    std::uint64_t read_be64() {
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value = (value << 8) | read_byte();
        }
        return value;
    }

    std::string read_string_bytes(std::uint32_t length) {
        if (length > size_ || position() > size_ - length) {
            throw std::runtime_error("Invalid string length in mbundle.");
        }
        std::string value(length, '\0');
        input_.read(value.data(), static_cast<std::streamsize>(length));
        if (!input_) {
            throw std::runtime_error("Unexpected end of mbundle.");
        }
        return value;
    }

    void copy_bytes_to(std::ostream& output, std::uint32_t length) {
        if (length > size_ || position() > size_ - length) {
            throw std::runtime_error("File data extends beyond the end of the mbundle.");
        }
        char buffer[64 * 1024];
        while (length > 0) {
            const auto chunk = static_cast<std::streamsize>(
                std::min<std::uint32_t>(length, static_cast<std::uint32_t>(sizeof(buffer))));
            input_.read(buffer, chunk);
            if (!input_) {
                throw std::runtime_error("Unexpected end of mbundle.");
            }
            output.write(buffer, chunk);
            if (!output) {
                throw std::runtime_error("Could not write extracted file.");
            }
            length -= static_cast<std::uint32_t>(chunk);
        }
    }

    std::uint64_t position() {
        const auto pos = input_.tellg();
        if (pos < 0) {
            throw std::runtime_error("Could not read position in mbundle.");
        }
        return static_cast<std::uint64_t>(pos);
    }

private:
    std::ifstream input_;
    std::uint64_t size_ = 0;
};

static std::uint32_t read_record_length(BundleReader& reader) {
    const auto code = reader.read_byte() & 0x0f;
    if (code == 0x0f) {
        reader.read_byte();
        return reader.read_be32();
    }
    return code;
}

static std::string decode_cp932(const std::string& encoded) {
    iconv_t converter = iconv_open("UTF-8", "CP932");
    if (converter == reinterpret_cast<iconv_t>(-1)) {
        throw std::runtime_error("Could not initialize CP932 filename conversion.");
    }

    std::string decoded(encoded.size() * 4 + 16, '\0');
    char* input = const_cast<char*>(encoded.data());
    std::size_t input_left = encoded.size();
    char* output = decoded.data();
    std::size_t output_left = decoded.size();
    const auto result = iconv(converter, &input, &input_left, &output, &output_left);
    iconv_close(converter);
    if (result == static_cast<std::size_t>(-1) || input_left != 0) {
        throw std::runtime_error("Could not decode a filename from CP932.");
    }
    decoded.resize(decoded.size() - output_left);
    return decoded;
}

static fs::path safe_relative_path(const std::string& name) {
    const fs::path path(name);
    if (path.empty() || path.is_absolute() || path.has_root_name()) {
        throw std::runtime_error("Unsafe absolute or empty filename in mbundle.");
    }
    for (const auto& part : path) {
        if (part == ".." || part == ".") {
            throw std::runtime_error("Unsafe relative filename in mbundle: " + name);
        }
    }
    return path;
}

static void copy_record(BundleReader& reader, std::uint64_t offset, std::ostream& output) {
    reader.seek(offset);
    const auto length = read_record_length(reader);
    reader.copy_bytes_to(output, length);
}

static void extract(const fs::path& input_path) {
    BundleReader reader(input_path);
    if (reader.size() < 26) {
        throw std::runtime_error("Input is too small to be a valid mbundle.");
    }

    reader.seek(reader.size() - 16);
    const auto first_table_offset = reader.read_be64();
    const auto second_table_offset = reader.read_be64();
    if (first_table_offset > reader.size() - 14 || second_table_offset >= reader.size() - 26) {
        throw std::runtime_error("Invalid table offset in mbundle.");
    }

    reader.seek(first_table_offset + 10);
    const auto file_count = reader.read_be32();
    if (file_count == 0) {
        throw std::runtime_error(
            "The bundle index reports zero files at offset " +
            std::to_string(first_table_offset + 10) +
            "; no files were extracted. The input may use an unsupported bundle layout.");
    }
    if (file_count > 1000000) {
        throw std::runtime_error("Unreasonable file count in mbundle.");
    }
    const auto first_table = reader.position();
    const auto end_second_table = reader.size() - 26;

    std::vector<std::string> names;
    names.reserve(file_count);
    reader.seek(8);
    for (std::uint32_t i = 0; i < file_count; ++i) {
        const auto length = read_record_length(reader);
        names.push_back(decode_cp932(reader.read_string_bytes(length)));
    }

    reader.seek(second_table_offset);
    const bool use_64_bit_offsets = reader.read_be32() == 0;
    reader.seek(second_table_offset);
    const auto offset_width = use_64_bit_offsets ? 8u : 4u;
    std::vector<std::uint64_t> file_offsets;
    while (reader.position() < end_second_table) {
        if (end_second_table - reader.position() < offset_width) {
            throw std::runtime_error("Invalid offset table size in mbundle.");
        }
        file_offsets.push_back(use_64_bit_offsets ? reader.read_be64() : reader.read_be32());
    }

    if (first_table > second_table_offset ||
        static_cast<std::uint64_t>(file_count) * 8 > second_table_offset - first_table) {
        throw std::runtime_error("Invalid first table in mbundle.");
    }

    std::vector<std::uint64_t> data_offsets;
    data_offsets.reserve(file_count);
    reader.seek(first_table + static_cast<std::uint64_t>(file_count) * 4);
    for (std::uint32_t i = 0; i < file_count; ++i) {
        const auto index = reader.read_be32();
        if (index >= file_offsets.size()) {
            throw std::runtime_error("Invalid file offset index in mbundle.");
        }
        data_offsets.push_back(file_offsets[index]);
    }

    const auto output_dir = fs::path(input_path.stem().string());
    fs::create_directories(output_dir);
    for (std::uint32_t i = 0; i < file_count; ++i) {
        const auto relative = safe_relative_path(names[i]);
        const auto output_path = output_dir / relative;
        fs::create_directories(output_path.parent_path());
        std::ofstream output(output_path, std::ios::binary);
        if (!output) {
            throw std::runtime_error("Could not create output file: " + output_path.string());
        }
        copy_record(reader, data_offsets[i], output);
        std::cout << (i + 1) << " / " << file_count << " Extracting File: " << names[i] << '\n';
    }
    std::cout << "Extraction completed: " << output_dir.string() << '\n';
}

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <file.mbundle>\n";
        return 2;
    }
    try {
        extract(fs::u8path(argv[1]));
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
