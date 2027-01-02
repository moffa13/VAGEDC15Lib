#include "EDC15File.h"
#include "vagedc15/Logging/Logger.h"
#include "vagedc15/Core/Utilities.h"
#include <fstream>
#include <charconv>
#include <cstdint>
#include <vector>
#include <optional>
#include <ranges>
#include <regex>
#include <string_view>
#include <span>
#include <format>
#include <set>

EDC15File::EDC15File(std::filesystem::path const& path) : _flash(readFile(path)), _sizeAsWord(_flash.size() / 2)
{
    if (_flash.size() != EDC15File::flashSize)
        throw std::runtime_error{"Flash size for an EDC15 is wrong, error was thrown as a security measure."};

    _oldECU = isOldECU();
    
    Logger::debug("Opening file with software {}", getFirmwareInfos());
}

/// <summary>
/// Tells if it is using different DPPs
/// "Old ECUs" have codeblocks of size 0xC000 and not 0x10000
/// This function finds common patterns to decide if that's if the binary has smaller codeblocks or not
/// </summary>
/// <returns></returns>
bool EDC15File::isOldECU() const {

    if (_oldECU) return *_oldECU;

    const auto pattern = findPattern("C1 02 00 68 00 25 03 00 00 10 27", 0);
    const auto patternVM = findPattern("04 00 00 00 68 00 25 03 FF 03", 0);

    const auto isCodeblockAddress = [](std::optional<size_t> addr, size_t offset, size_t patternOffset) {
        return addr && (*addr - patternOffset) == offset;
    };

    if (isCodeblockAddress(pattern, 0x4C000, 1) ||
        isCodeblockAddress(pattern, 0x5C000, 1) ||
        isCodeblockAddress(pattern, 0x6C000, 1) ||
        isCodeblockAddress(patternVM, 0x4C000, 2) ||
        isCodeblockAddress(patternVM, 0x5C000, 2) ||
        isCodeblockAddress(patternVM, 0x6C000, 2)) {
        _oldECU = false;
        return false;
    }

    _oldECU = true;
    return true;
}

std::vector<PatternByte> EDC15File::parsePattern(std::string_view pattern)
{
    std::vector<PatternByte> out;

    for (size_t i = 0; i < pattern.size(); ) {
        if (pattern[i] == ' ') { ++i; continue; }

        if (i + 1 >= pattern.size()) {
            throw std::invalid_argument{ "Pattern has an odd number of hex digits" };
        }

        const std::string_view pair = pattern.substr(i, 2);

        if (pair == "XX" || pair == "xx" || pair == "??") {
            out.push_back({ 0, true });
        }
        else {
            uint8_t value{};
            const auto [ptr, err] = std::from_chars(
                pair.data(), pair.data() + 2, value, 16);
            if (err != std::errc{} || ptr != pair.data() + 2) {
                throw std::invalid_argument{ std::format("Invalid hex pair '{}'", pair) };
            }
            out.push_back({ value, false });
        }
        i += 2;
    }

    return out;
}

std::vector<PatternByte> EDC15File::containerToPatternByte(std::span<uint8_t> span)
{
    std::vector<PatternByte> bytes;
    for (auto e : span)
    {
        bytes.emplace_back(PatternByte{ e, false });
    }
    return bytes;
}

std::vector<size_t> EDC15File::findPatterns(
    std::string_view pattern, size_t from, std::optional<size_t> to, SearchDirection dir
) const
{
    auto pat = parsePattern(pattern);
    return findPatterns(pat, from, to, dir);
}

std::vector<size_t> EDC15File::findPatterns(
    const std::vector<PatternByte>& pat, size_t from, std::optional<size_t> to, SearchDirection dir
) const
{
    std::vector<size_t> positions;
    size_t startOffset{ from };

    while (startOffset < _flash.size()) {
        auto pos = findPattern(pat, startOffset, to, dir);
        if (!pos) break;
        if (pos) {
            positions.push_back(*pos);
            if (dir == SearchDirection::Forward) {
                startOffset = (*pos) + 1;
                // The next start would be past the bound, nothing left to search
                if (to && startOffset > *to) {
                    break;
                }
            }
            else {
                startOffset = (*pos);
            }
        }
        else {
            break;
        }
    }

    return positions;
}

std::optional<size_t> EDC15File::findPattern(
    std::string_view pattern, size_t from, std::optional<size_t> to, SearchDirection dir
) const
{
    auto pat = parsePattern(pattern);
    return findPattern(pat, from, to, dir);
}

/// <summary>
/// Find a pattern from a position in byte and to an optional position.
/// The resulting pattern positions are within the from<->to bounds.
/// </summary>
/// <param name="pattern"></param>
/// <param name="from"></param>
/// <param name="to"></param>
/// <param name="dir"></param>
/// <returns></returns>
std::optional<size_t> EDC15File::findPattern(
    const std::vector<PatternByte>& pat, size_t from, std::optional<size_t> to, SearchDirection dir
) const
{
    const size_t n = _flash.size();


    if (pat.empty()) {
        throw std::invalid_argument{ "Pattern is empty" };
    }
    else if (pat.size() > n) {
        throw std::invalid_argument{ "Pattern is greater than data" };
    }
    else if (from >= n) {
        throw std::invalid_argument{ "<From> has invalid value" };
    }
    else if (to && to >= n) {
        throw std::invalid_argument{ "<To> has invalid value" };
    }



    const auto match = [&](size_t pos) {
        for (size_t k = 0; k < pat.size(); ++k)
            if (!pat[k].wildcard && _flash[pos + k] != pat[k].value)
                return false;
        return true;
        };

    if (dir == SearchDirection::Forward) {
        const size_t last = n - pat.size();
        if (from > last) return std::nullopt;
        const size_t stop = std::min(to.value_or(last), last);
        if (from > stop)
            throw std::invalid_argument{ "findPattern: from > bound (forward)" };
        for (size_t pos = from; pos <= stop; ++pos)
            if (match(pos)) return pos;
    }
    else {
        const size_t stop = to.value_or(0);
        if (stop > from)
            throw std::invalid_argument{ "findPattern: bound > from (backward)" };
        // Window too small to hold the pattern, same as forward: no match
        if (from < pat.size() || from - pat.size() < stop) return std::nullopt;
        const size_t start = from - pat.size();
        for (size_t pos = start + 1; pos-- > stop; )
            if (match(pos)) return pos;
    }

    return std::nullopt;
}

std::string_view EDC15File::getFirmwareInfos() const
{
    auto edcPatternPos = findPattern("45 44 43 20 20", 0x40000); // "EDC__"
    if (!edcPatternPos) {
        return {};
    }

    auto posBase = _flash.data() + *edcPatternPos;
    auto flashBegin = _flash.data();
    auto flashEnd = _flash.data() + _flash.size();

    auto first = reinterpret_cast<const char*>(std::find(std::reverse_iterator{posBase}, std::reverse_iterator{ flashBegin }, 0).base());
    auto last = reinterpret_cast<const char*>(std::find(posBase, flashEnd, 0));

    // the first match will give the offset of the first sequence not made of not allowed chars
    static const std::regex reg{"[0-9]{6,}"};

    std::cmatch m;

    if (!std::regex_search(first, last, m, reg))
        return {};

    return { first + m.position(), last};
}

std::string_view EDC15File::getVAGPartnumber() const
{
    return getVAGPartnumber(getFirmwareInfos());
}

std::string_view EDC15File::getVAGPartnumber(std::string_view text)
{
    static const std::regex reg{ "[0-9]{9}[A-Z]{1,2}" };
    std::cmatch m;

    if (!std::regex_search(text.data(), text.data() + text.size(), m, reg))
        return {};

    return text.substr(m.position(), m.length());
}

bool EDC15File::isEmptyBlock(size_t addr, size_t len, uint8_t emptyChar) {
    auto block = getBlock(addr, len);
    for (size_t i{ 0 }; i < len; ++i) {
        if (block[i] != emptyChar)
            return false;
    }
    return true;
}

std::span<const uint8_t> EDC15File::getBlock(size_t addr, size_t len) {
    return std::span{ _flash }.subspan(addr, len);
}

std::vector<uint16_t> EDC15File::getWordBlock(size_t addr, size_t len)
{
    return getBlock(addr, len) | std::views::chunk(2) | std::views::transform([](auto c) {
        return static_cast<uint16_t>(c[0] | (c[1] << 8));
    }) | std::ranges::to<std::vector>();

}

std::vector<uint8_t> EDC15File::readFile(const std::filesystem::path& path)
{
    std::ifstream file{ path, std::ios::binary | std::ios::ate };
    if (!file) {
        throw std::runtime_error{ std::format("Cannot open {}", path.string()) };
    }

    const auto size = file.tellg();
    file.seekg(0);

    std::vector<uint8_t> data(static_cast<size_t>(size));
    file.read(reinterpret_cast<char*>(data.data()), size);

    return data;
}

void EDC15File::writeFile(const std::filesystem::path& path, const std::vector<uint8_t>& content)
{
    std::ofstream file{ path, std::ios::binary | std::ios::out | std::ios::trunc };
    if (!file) {
        throw std::runtime_error{ std::format("Cannot open {} for writing", path.string()) };
    }

    file.write(reinterpret_cast<const char*>(content.data()), content.size());
}

void EDC15File::writeFile(const std::filesystem::path& path)
{
    writeFile(path, _flash);
}

/// <summary>
/// Reads a 16-bit little-endian word by word index (not byte address).
/// Index 0 reads bytes 0-1, index 1 reads bytes 2-3, etc., so the access
/// is always aligned on an even byte address.
/// </summary>
/// <param name="pos">Word index in the file (byte offset / 2).</param>
/// <returns>The 16-bit value at the given word index.</returns>
/// <exception cref="std::invalid_argument">Thrown if the index is out of range.</exception>
uint16_t EDC15File::readWordAligned(size_t pos) const {

    if (pos >= _flash.size() / 2) {
        throw std::invalid_argument{std::format("Trying to access out of range address 0x{:05X} from file ", pos)};
    }

    size_t posBase = pos * 2;

    return (static_cast<uint16_t>(_flash[posBase + 1]) << 8) | _flash[posBase];
  
}

/// <summary>
/// Reads a 16-bit little-endian word by byte offset.
/// Odd (unaligned) offsets are allowed.
/// </summary>
/// <param name="pos">Byte offset of the word in the file.</param>
/// <returns>The 16-bit value at the given byte offset.</returns>
/// <exception cref="std::invalid_argument">Thrown if the word does not fit in the file.</exception>
uint16_t EDC15File::readWord(size_t pos) const {

    if (pos + 2 > _flash.size()) {
        throw std::invalid_argument{ std::format("Trying to access out of range address 0x{:05X} from file ", pos) };
    }

    return (static_cast<uint16_t>(_flash[pos + 1]) << 8) | _flash[pos];

}

void EDC15File::writeLittleEndian(size_t pos, uint16_t data)
{
    if (pos + 2 > _flash.size()) {
        throw std::invalid_argument{
            std::format("Trying to write at out of range address 0x{:05X}", pos)
        };
    }

    _flash[pos] = static_cast<uint8_t>(data);
    _flash[pos + 1] = static_cast<uint8_t>(data >> 8);
} 

void EDC15File::showAllMaps()
{

    auto maps = findMaps();
    addAxisRamAddresses(maps);

    for (const auto& map : maps.maps) {
        Logger::info("address: 0x{:04X} size: {}x{} ({}) XID: {:04X} XRam: 0x{:04X} YID: {:04X} YRam: 0x{:04X}", map.address, map.XSize, map.YSize, map.size, map.XID, map.XRamAddr, map.YID, map.YRamAddr);
    }

}

bool EDC15File::isLikelyEmptyCodeblock(uint32_t addr, size_t len) {
    auto block = getBlock(addr, len);
    size_t numberOfEmptyBytes{ 0 };
    for (size_t i{ 0 }; i < len; ++i) {
        if (block[i] == 0xC3)
            numberOfEmptyBytes++;
    }
    return (static_cast<float>(numberOfEmptyBytes) / len) > 0.9;
}

std::pair<uint32_t, std::vector<uint16_t>> EDC15File::getValidCodeBlockSpan() {

    auto codeBlockSize = getCodeblockSize();
    for (auto address : getCodeblocksAddresses()) {
        if (!isLikelyEmptyCodeblock(address, codeBlockSize)) {
            return { address, getWordBlock(address, codeBlockSize) };
        }
    }

    throw std::runtime_error{ "File has no valid codeblock" };

}

Map2DList EDC15File::findMaps()
{
    Map2DList allMaps;
    std::vector<Map2D> allMapsVector{};
    std::set<uint16_t> IDs{};
    auto codeblock = getValidCodeBlockSpan();
    allMaps.baseAddress = codeblock.first;
    size_t offset = 0;
    while (offset < codeblock.second.size()) {
        uint16_t w = codeblock.second[offset];
        if (isProbableBoschID(w)) {
            try {
                Map2D map = find2DMap(std::span(codeblock.second).subspan(offset), codeblock.first + offset * 2);
                IDs.insert(map.XID);
                IDs.insert(map.YID);
                offset += map.size;
                allMapsVector.push_back(std::move(map));
            }
            catch (const std::runtime_error& e) {
                offset += 1;
            }
            catch (const std::out_of_range& e) {
                offset += 1;
            }
        }
        else {
            offset++;
        }

    }

    allMaps.maps = std::move(allMapsVector);

    return allMaps;

}

void EDC15File::addAxisRamAddresses(Map2DList& maps) {

    uint32_t minAddrForSearch{ maps.baseAddress };
    uint32_t maxAddrForSearch{ maps.baseAddress + static_cast<uint32_t>(getCodeblockSize()) };

    Logger::debug("Found {} 2D maps", maps.maps.size());

    int totalNumberOfFoundMov{ 0 };

    for (auto& map : maps.maps) {
        Logger::debug("Looking for map at address 0x{:05X}", map.address);

        uint16_t offset = static_cast<uint16_t>(map.address);


        if ((map.address & 0xFFFF) >= 0xC000) {
            // Addresses from 0x4C000 - 0x50000
            // Addresses from 0x5C000 - 0x60000
            // Addresses from 0x6C000 - 0x70000
            // DPP2 = 0x33 or 0x37 or 0x3B
            offset = static_cast<uint16_t>(map.address) - 0x4000;
        }

        // This code is correct and kept to understand the logic but offset is always the same
        /*else if ((map.address & 0xFFFF) <= 0x3FFF) {
            // Addresses from 0x50000 - 0x53FFF
            // Addresses from 0x60000 - 0x63FFF
            // Addresses from 0x70000 - 0x73FFF
            // DPP0 = 0x34 or 0x38 or 0x3C
            offset = static_cast<uint16_t>(map.address);
        }
        else if ((map.address & 0xFFFF) <= 0x7FFF) {
            // Addresses from 0x54000 - 0x57FFF
            // Addresses from 0x64000 - 0x67FFF
            // Addresses from 0x74000 - 0x77FFF
            // DPP1 = 0x35 or 0x39 or 0x3D
            offset = static_cast<uint16_t>(map.address);
        }
        else if ((map.address & 0xFFFF) <= 0xBFFF) {
            // Addresses from 0x58000 - 0x5BFFF
            // Addresses from 0x68000 - 0x6BFFF
            // Addresses from 0x78000 - 0x7BFFF
            // DPP2 = 0x36 or 0x3A or 0x3E
            offset = static_cast<uint16_t>(map.address);
        }*/



        Logger::debug("Offset to look at: 0x{:04X}", offset);
        std::string mapAddressOffsetPattern = toPattern(reverseIndianness(offset));
        Logger::debug("Pattern to look at: {}", mapAddressOffsetPattern);

        uint32_t offsetP = minAddrForSearch;
        while (offsetP < maxAddrForSearch) {
            // Only search in codeblock
            auto mapPattern = findPattern(mapAddressOffsetPattern, offsetP, minAddrForSearch + getCodeblockSize());

            if (mapPattern) {

                Logger::debug("Found Pattern {} at 0x{:05X}", mapAddressOffsetPattern, *mapPattern);
                uint16_t offsetFromPatternAddr = reverseIndianness(*mapPattern);
                auto r12MovPattern = std::format("F2 XX {}", toPattern(offsetFromPatternAddr));
                Logger::debug("Looking for map call r12 with pattern {}", r12MovPattern);

                uint32_t offsetP2{ 0 };

                int nbOfFoundMovSameMap{ 0 };
                while (offsetP2 < maxAddrForSearch) {

                    // Only look before maps
                    auto r12MovPatternsAddr = findPattern(r12MovPattern, offsetP2, getCodeblocksAddresses()[0]);
                    if (r12MovPatternsAddr) {
                        Logger::debug("Found Mov at 0x{:05X}", *r12MovPatternsAddr);


                        uint16_t r13Buff = readWord((*r12MovPatternsAddr) + 6);
                        uint16_t r14Buff = readWord((*r12MovPatternsAddr) + 10);

                        auto r13BuffAssign = findPattern(std::format("F6 XX {}", toPattern(reverseIndianness(r13Buff))), *r12MovPatternsAddr, 0, SearchDirection::Backward);
                        if (r13BuffAssign) {
                            map.YRamAddr = readWord((*r13BuffAssign) - 2);
                        }



                        auto r14BuffAssign = findPattern(std::format("F6 XX {}", toPattern(reverseIndianness(r14Buff))), *r12MovPatternsAddr, 0, SearchDirection::Backward);
                        if (r14BuffAssign) {
                            map.XRamAddr = readWord((*r14BuffAssign) - 2);
                        }


                        totalNumberOfFoundMov++;
                        nbOfFoundMovSameMap++;
                        offsetP2 = (*r12MovPatternsAddr) + 1;
                    }
                    else {
                        break;
                    }

                }

                if (nbOfFoundMovSameMap == 0) {
                    Logger::debug("No places found where this map is called");
                }
                if (nbOfFoundMovSameMap > 1) {
                    Logger::debug("Warning, this map call was found multiple times ({})", nbOfFoundMovSameMap);
                }




                offsetP = (*mapPattern) + 1;
            }
            else {
                break;
            }
        }

    }

    Logger::debug("Found {} 2D maps", maps.maps.size());
    Logger::debug("Found {} 2D maps with calling address found", totalNumberOfFoundMov);

}

Map2D EDC15File::find2DMap(std::span<const uint16_t> block, uint32_t baseAddr) {

    Map2D map{};
    map.address = baseAddr;

    size_t offset = 0;

    // We find an id, this should be the id of axis Y
    map.YID = block[0];
    Logger::trace("Possible Bosch id {} at address 0x{:05X}", map.YID, baseAddr);

    // This should be the size of the Y axis
    map.YSize = read(block, ++offset);
    if (!isProbableAxisSize(map.YSize)) {
        Logger::trace("Y axis size was invalid ({})", map.YSize);
        throw std::runtime_error{ "No map at this address" };
    }

    // Increment offset by the size of Y axis
    offset += map.YSize;

    map.XID = read(block, ++offset);

    // First test that tells it's not a 2D map
    if (!isProbableBoschID(map.XID)) {
        Logger::trace("Second Bosch ID was invalid ({})", map.XID);
        throw std::runtime_error{ "No map at this address" };
    }

    map.XSize = read(block, ++offset);

    if (!isProbableAxisSize(map.XSize)) {
        Logger::trace("X axis size was invalid ({})", map.XSize);
        throw std::runtime_error{ "No map at this address" };
    }

    map.size = 1 + 1 + map.XSize + 1 + 1 + map.YSize + map.XSize * map.YSize;
    offset += map.XSize;
    offset += map.XSize * map.YSize;

    Logger::trace("Map at addr {:05X}-{:05X} is probably a 2D map", baseAddr, baseAddr + offset * 2);

    return map;

}

std::vector<uint32_t> EDC15File::getCodeblocksAddresses() const {
    if (isOldECU()) {
        return { 0x58000, 0x64000, 0x70000 };
    }
    else {
        return { 0x4C000, 0x5C000, 0x6C000 };
    }
}

size_t EDC15File::getCodeblockSize() const {
    if (isOldECU()) return 0xC000;
    return static_cast<size_t>(0x10000);
}

bool EDC15File::isProbableAxisSize(uint16_t s)
{
    return s < 50;
}

bool EDC15File::isProbableBoschID(uint16_t id)
{
    return id > 30000;
}

uint16_t EDC15File::reverseIndianness(uint16_t v) {
    uint16_t vle = (v << 8) | (v >> 8);
    return vle;
}

std::string EDC15File::toPattern(uint16_t v) {
    return std::string{ std::format("{:02X} {:02X}", v >> 8, v & 0xFF) };
}

uint16_t EDC15File::read(const std::span<const uint16_t>& span, uint32_t offset)
{
    if (offset >= span.size())
        throw std::out_of_range{ "Offset is out of range" };

    return span[offset];
}


