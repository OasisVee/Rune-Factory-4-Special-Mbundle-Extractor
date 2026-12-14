#include <iconv.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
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
        return static_cast<std::uint32_t>(read_be_uint(4));
    }

    std::uint64_t read_be64() {
        return read_be_uint(8);
    }

    std::uint64_t read_be_uint(unsigned int bytes) {
        if (bytes == 0 || bytes > 8) {
            throw std::runtime_error("Invalid integer width in mbundle.");
        }
        std::uint64_t value = 0;
        for (unsigned int i = 0; i < bytes; ++i) {
            value = (value << 8) | read_byte();
        }
        return value;
    }

    std::string read_string_bytes(std::uint64_t length) {
        if (length > size_ || position() > size_ - length ||
            length > std::string().max_size()) {
            throw std::runtime_error("Invalid string length in mbundle.");
        }
        std::string value(length, '\0');
        input_.read(value.data(), static_cast<std::streamsize>(length));
        if (!input_) {
            throw std::runtime_error("Unexpected end of mbundle.");
        }
        return value;
    }

    void copy_bytes_to(std::ostream& output, std::uint64_t length) {
        if (length > size_ || position() > size_ - length) {
            throw std::runtime_error("File data extends beyond the end of the mbundle.");
        }
        char buffer[64 * 1024];
        while (length > 0) {
            const auto chunk = static_cast<std::streamsize>(std::min<std::uint64_t>(
                length, static_cast<std::uint64_t>(sizeof(buffer))));
            input_.read(buffer, chunk);
            if (!input_) {
                throw std::runtime_error("Unexpected end of mbundle.");
            }
            output.write(buffer, chunk);
            if (!output) {
                throw std::runtime_error("Could not write extracted file.");
            }
            length -= static_cast<std::uint64_t>(chunk);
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

static std::uint64_t read_plist_length(BundleReader& reader, std::uint8_t marker) {
    const auto length_code = marker & 0x0f;
    if (length_code != 0x0f) {
        return length_code;
    }
    const auto integer_marker = reader.read_byte();
    if ((integer_marker >> 4) != 0x01) {
        throw std::runtime_error("Invalid extended length in binary plist.");
    }
    const auto width_code = integer_marker & 0x0f;
    if (width_code > 3) {
        throw std::runtime_error("Unsupported extended length width in binary plist.");
    }
    return reader.read_be_uint(1u << width_code);
}

static std::string convert_encoding(const std::string& encoded,
                                    const char* from_encoding,
                                    const char* to_encoding) {
    iconv_t converter = iconv_open(to_encoding, from_encoding);
    if (converter == reinterpret_cast<iconv_t>(-1)) {
        throw std::runtime_error(std::string("Could not initialize ") + from_encoding +
                                 " filename conversion.");
    }

    std::string decoded(encoded.size() * 4 + 16, '\0');
    char* input = const_cast<char*>(encoded.data());
    std::size_t input_left = encoded.size();
    char* output = decoded.data();
    std::size_t output_left = decoded.size();
    const auto result = iconv(converter, &input, &input_left, &output, &output_left);
    iconv_close(converter);
    if (result == static_cast<std::size_t>(-1) || input_left != 0) {
        throw std::runtime_error(std::string("Could not decode a filename from ") +
                                 from_encoding + " to " + to_encoding + ".");
    }
    decoded.resize(decoded.size() - output_left);
    return decoded;
}

static std::string decode_encoding(const std::string& encoded, const char* encoding) {
    return convert_encoding(encoded, encoding, "UTF-8");
}

static void write_be_uint(std::ostream& output, std::uint64_t value, unsigned int width) {
    for (unsigned int i = 0; i < width; ++i) {
        const auto shift = (width - i - 1) * 8;
        output.put(static_cast<char>((value >> shift) & 0xff));
    }
    if (!output) {
        throw std::runtime_error("Could not write binary plist data.");
    }
}

static unsigned int unsigned_width(std::uint64_t value) {
    if (value <= 0xff) return 1;
    if (value <= 0xffff) return 2;
    if (value <= 0xffffffff) return 4;
    return 8;
}

static void write_plist_length(std::ostream& output,
                               std::uint8_t type,
                               std::uint64_t length) {
    if (length < 15) {
        output.put(static_cast<char>((type << 4) | length));
    } else {
        output.put(static_cast<char>((type << 4) | 0x0f));
        const auto width = unsigned_width(length);
        unsigned int width_code = 0;
        for (auto current = width; current > 1; current >>= 1) {
            ++width_code;
        }
        output.put(static_cast<char>(0x10 | width_code));
        write_be_uint(output, length, width);
    }
    if (!output) {
        throw std::runtime_error("Could not write binary plist length.");
    }
}

static void write_file_bytes(std::ostream& output,
                             const fs::path& path,
                             std::uint64_t expected_size) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Could not open input file: " + path.string());
    }
    char buffer[64 * 1024];
    auto remaining = expected_size;
    while (remaining > 0) {
        const auto chunk = static_cast<std::streamsize>(std::min<std::uint64_t>(
            remaining, static_cast<std::uint64_t>(sizeof(buffer))));
        input.read(buffer, chunk);
        if (!input) {
            throw std::runtime_error("Could not read all bytes from: " + path.string());
        }
        output.write(buffer, chunk);
        if (!output) {
            throw std::runtime_error("Could not write repackaged bundle.");
        }
        remaining -= static_cast<std::uint64_t>(chunk);
    }
    if (input.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Input file changed while being repackaged: " + path.string());
    }
}

static std::string read_plist_string(BundleReader& reader,
                                    const std::vector<std::uint64_t>& offsets,
                                    std::uint32_t object_ref) {
    if (object_ref >= offsets.size()) {
        throw std::runtime_error("Invalid string reference in binary plist.");
    }
    reader.seek(offsets[object_ref]);
    const auto marker = reader.read_byte();
    const auto type = marker >> 4;
    if (type != 0x05 && type != 0x06) {
        throw std::runtime_error("Expected a string key in binary plist.");
    }
    const auto character_count = read_plist_length(reader, marker);
    if (type == 0x06 && character_count > std::numeric_limits<std::uint64_t>::max() / 2) {
        throw std::runtime_error("Invalid UTF-16 string length in binary plist.");
    }
    const auto byte_count = type == 0x06 ? character_count * 2 : character_count;
    const auto encoded = reader.read_string_bytes(byte_count);
    return type == 0x06 ? decode_encoding(encoded, "UTF-16BE") : encoded;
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

static void extract_plist(BundleReader& reader, const fs::path& input_path) {
    constexpr std::uint64_t trailer_size = 26;
    if (reader.size() < 8 + trailer_size) {
        throw std::runtime_error("Input is too small to be an RF4Special binary plist bundle.");
    }

    reader.seek(reader.size() - trailer_size);
    const auto offset_width = reader.read_byte();
    const auto reference_width = reader.read_byte();
    const auto object_count = reader.read_be64();
    const auto top_object = reader.read_be64();
    const auto offset_table = reader.read_be64();
    if (offset_width == 0 || offset_width > 8 || reference_width == 0 ||
        reference_width > 8 || object_count == 0 || object_count > 1000000 ||
        offset_table > reader.size() - trailer_size ||
        object_count > (reader.size() - trailer_size - offset_table) / offset_width) {
        throw std::runtime_error("Invalid binary plist trailer in mbundle.");
    }

    std::vector<std::uint64_t> offsets;
    offsets.reserve(static_cast<std::size_t>(object_count));
    reader.seek(offset_table);
    for (std::uint64_t i = 0; i < object_count; ++i) {
        const auto offset = reader.read_be_uint(offset_width);
        if (offset < 8 || offset >= offset_table) {
            throw std::runtime_error("Invalid object offset in binary plist.");
        }
        offsets.push_back(offset);
    }

    if (top_object > reader.size() - 8 - trailer_size) {
        throw std::runtime_error("Invalid root object offset in binary plist.");
    }
    reader.seek(top_object + 8);
    const auto root_marker = reader.read_byte();
    if ((root_marker >> 4) != 0x0d) {
        throw std::runtime_error("Expected a dictionary at the root of the mbundle.");
    }
    const auto entry_count = read_plist_length(reader, root_marker);
    if (entry_count == 0 || entry_count > 1000000) {
        throw std::runtime_error("The mbundle dictionary contains no files or too many files.");
    }

    std::vector<std::uint32_t> key_refs;
    std::vector<std::uint32_t> value_refs;
    key_refs.reserve(static_cast<std::size_t>(entry_count));
    value_refs.reserve(static_cast<std::size_t>(entry_count));
    // Muteki dictionaries use 4-byte object references regardless of trailer ref size.
    for (std::uint64_t i = 0; i < entry_count; ++i) {
        key_refs.push_back(reader.read_be32());
    }
    for (std::uint64_t i = 0; i < entry_count; ++i) {
        value_refs.push_back(reader.read_be32());
    }

    const auto output_dir = fs::path(input_path.stem().string());
    fs::create_directories(output_dir);
    for (std::uint64_t i = 0; i < entry_count; ++i) {
        const auto name = read_plist_string(reader, offsets, key_refs[i]);
        const auto value_ref = value_refs[i];
        if (value_ref >= offsets.size()) {
            throw std::runtime_error("Invalid data reference in binary plist.");
        }
        reader.seek(offsets[value_ref]);
        const auto data_marker = reader.read_byte();
        if ((data_marker >> 4) != 0x04) {
            throw std::runtime_error("Expected a data blob in binary plist.");
        }
        const auto data_size = read_plist_length(reader, data_marker);
        const auto data_offset = reader.position();
        if (data_size > reader.size() - data_offset) {
            throw std::runtime_error("Data blob extends beyond the end of the mbundle.");
        }

        const auto relative = safe_relative_path(name);
        const auto output_path = output_dir / relative;
        fs::create_directories(output_path.parent_path());
        std::ofstream output(output_path, std::ios::binary);
        if (!output) {
            throw std::runtime_error("Could not create output file: " + output_path.string());
        }
        reader.copy_bytes_to(output, data_size);
        std::cout << (i + 1) << " / " << entry_count << " Extracting File: " << name << '\n';
    }
    std::cout << "Extraction completed: " << output_dir.string() << '\n';
}

static void extract_legacy(BundleReader& reader, const fs::path& input_path) {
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
        names.push_back(decode_encoding(reader.read_string_bytes(length), "CP932"));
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

static void extract(const fs::path& input_path) {
    BundleReader reader(input_path);
    reader.seek(0);
    if (reader.size() >= 8 && reader.read_string_bytes(8) == "bplist00") {
        extract_plist(reader, input_path);
    } else {
        extract_legacy(reader, input_path);
    }
}

struct RepackEntry {
    fs::path path;
    std::string name;
    std::uint64_t size;
};

static void repack(const fs::path& input_dir) {
    if (!fs::is_directory(input_dir)) {
        throw std::runtime_error("Input is not a directory: " + input_dir.string());
    }
    const auto source_dir = fs::canonical(input_dir);
    const auto bundle_name = source_dir.filename().string();
    if (bundle_name.empty() || bundle_name == "." || bundle_name == "..") {
        throw std::runtime_error("Could not determine output bundle name from directory.");
    }

    std::vector<RepackEntry> entries;
    for (fs::recursive_directory_iterator it(source_dir), end; it != end; ++it) {
        const auto status = it->symlink_status();
        if (fs::is_symlink(status)) {
            throw std::runtime_error("Refusing to repackage symbolic link: " +
                                     it->path().string());
        }
        if (!fs::is_regular_file(status)) {
            continue;
        }
        const auto relative = it->path().lexically_relative(source_dir);
        const auto name = relative.generic_u8string();
        safe_relative_path(name);
        entries.push_back({it->path(), name, fs::file_size(it->path())});
    }
    std::sort(entries.begin(), entries.end(), [](const RepackEntry& left,
                                                 const RepackEntry& right) {
        return left.name < right.name;
    });
    if (entries.empty()) {
        throw std::runtime_error("No regular files found in input directory.");
    }
    if (entries.size() > 1000000) {
        throw std::runtime_error("Unreasonable file count in input directory.");
    }

    const auto output_dir = fs::current_path() / "out";
    fs::create_directories(output_dir);
    const auto output_path = output_dir / (bundle_name + ".mbundle");
    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("Could not create output bundle: " + output_path.string());
    }
    output.write("bplist00", 8);

    std::vector<std::uint64_t> object_offsets;
    std::vector<std::uint32_t> key_refs;
    std::vector<std::uint32_t> value_refs;
    object_offsets.reserve(entries.size() * 2 + 1);
    key_refs.reserve(entries.size());
    value_refs.reserve(entries.size());

    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        key_refs.push_back(static_cast<std::uint32_t>(object_offsets.size()));
        object_offsets.push_back(static_cast<std::uint64_t>(output.tellp()));

        const bool ascii = std::all_of(entry.name.begin(), entry.name.end(),
                                       [](unsigned char ch) { return ch < 0x80; });
        if (ascii) {
            write_plist_length(output, 0x05, entry.name.size());
            output.write(entry.name.data(), static_cast<std::streamsize>(entry.name.size()));
        } else {
            const auto utf16 = convert_encoding(entry.name, "UTF-8", "UTF-16BE");
            if (utf16.size() % 2 != 0) {
                throw std::runtime_error("Invalid UTF-16 filename: " + entry.name);
            }
            write_plist_length(output, 0x06, utf16.size() / 2);
            output.write(utf16.data(), static_cast<std::streamsize>(utf16.size()));
        }
        if (!output) {
            throw std::runtime_error("Could not write filename to repackaged bundle.");
        }

        value_refs.push_back(static_cast<std::uint32_t>(object_offsets.size()));
        object_offsets.push_back(static_cast<std::uint64_t>(output.tellp()));
        write_plist_length(output, 0x04, entry.size);
        write_file_bytes(output, entry.path, entry.size);
        std::cout << (i + 1) << " / " << entries.size() << " Adding File: " << entry.name
                  << '\n';
    }

    const auto root_offset = static_cast<std::uint64_t>(output.tellp());
    object_offsets.push_back(root_offset);
    write_plist_length(output, 0x0d, entries.size());
    for (const auto ref : key_refs) {
        write_be_uint(output, ref, 4);
    }
    for (const auto ref : value_refs) {
        write_be_uint(output, ref, 4);
    }

    const auto offset_table = static_cast<std::uint64_t>(output.tellp());
    const auto offset_width = offset_table <= 0xffffffff ? 4u : 8u;
    for (const auto offset : object_offsets) {
        write_be_uint(output, offset, offset_width);
    }

    output.put(static_cast<char>(offset_width));
    output.put(4);
    write_be_uint(output, object_offsets.size(), 8);
    write_be_uint(output, root_offset - 8, 8);
    write_be_uint(output, offset_table, 8);
    output.close();
    if (!output) {
        throw std::runtime_error("Could not finish writing bundle: " + output_path.string());
    }
    std::cout << "Repackaging completed: " << output_path.string() << '\n';
}

static bool is_within(const fs::path& candidate, const fs::path& directory) {
    auto candidate_part = candidate.begin();
    auto directory_part = directory.begin();
    for (; directory_part != directory.end(); ++directory_part, ++candidate_part) {
        if (candidate_part == candidate.end() || *candidate_part != *directory_part) {
            return false;
        }
    }
    return true;
}

static void validate_source_cleanup(const fs::path& source_dir) {
    const auto current_dir = fs::canonical(fs::current_path());
    if (source_dir == current_dir || source_dir == source_dir.root_path()) {
        throw std::runtime_error(
            "Refusing to delete the current working directory or a filesystem root.");
    }
    auto output_dir = current_dir / "out";
    if (fs::exists(output_dir)) {
        output_dir = fs::canonical(output_dir);
    }
    if (is_within(output_dir, source_dir)) {
        throw std::runtime_error(
            "Refusing to delete the source because it contains the output directory.");
    }
}

static void delete_repacked_source(const fs::path& source_dir) {
    const auto removed = fs::remove_all(source_dir);
    if (removed == 0) {
        throw std::runtime_error("Could not remove source directory: " + source_dir.string());
    }
    std::cout << "Deleted extracted directory: " << source_dir.string() << '\n';
}

int main(int argc, char* argv[]) {
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--repack" &&
        (argc == 3 || std::string(argv[3]) == "--delete-source")) {
        try {
            const auto source_dir = fs::canonical(fs::u8path(argv[2]));
            if (argc == 4) {
                validate_source_cleanup(source_dir);
            }
            repack(source_dir);
            if (argc == 4) {
                delete_repacked_source(source_dir);
            }
        } catch (const std::exception& error) {
            std::cerr << "Error: " << error.what() << '\n';
            return 1;
        }
        return 0;
    }
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0]
                  << " <file.mbundle> | --repack <extracted-directory> [--delete-source]\n";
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
