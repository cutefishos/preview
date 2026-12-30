// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "pdfwriter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>
#include <zlib.h>

using namespace cutefish;

namespace {

// --- zlib helpers ---

bool flateDecompress(const uint8_t* data, size_t size, std::string& out)
{
    if (size == 0) {
        out.clear();
        return true;
    }
    z_stream strm {};
    if (inflateInit(&strm) != Z_OK)
        return false;
    strm.next_in = const_cast<Bytef*>(data);
    strm.avail_in = uInt(size);

    char buf[16384];
    int ret = Z_OK;
    out.clear();
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buf);
        strm.avail_out = sizeof(buf);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&strm);
            return false;
        }
        out.append(buf, sizeof(buf) - strm.avail_out);
    } while (ret != Z_STREAM_END);

    inflateEnd(&strm);
    return true;
}

std::string flateCompress(const uint8_t* data, size_t size)
{
    z_stream strm {};
    if (deflateInit(&strm, Z_DEFAULT_COMPRESSION) != Z_OK)
        return {};
    strm.next_in = const_cast<Bytef*>(data);
    strm.avail_in = uInt(size);

    std::string out;
    char buf[16384];
    int ret = Z_OK;
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buf);
        strm.avail_out = sizeof(buf);
        ret = deflate(&strm, Z_FINISH);
        if (ret == Z_STREAM_ERROR) {
            deflateEnd(&strm);
            return {};
        }
        out.append(buf, sizeof(buf) - strm.avail_out);
    } while (ret != Z_STREAM_END);

    deflateEnd(&strm);
    return out;
}

std::string flateCompress(const std::string& s)
{
    return flateCompress(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// --- Minimal PDF parser for incremental updates ---

struct XRefEntry
{
    int type = 0; // 0=free, 1=uncompressed offset, 2=compressed in ObjStm
    size_t field1 = 0; // offset (type 1) or objStm number (type 2)
    int field2 = 0; // gen (type 1) or index in objStm (type 2)
};

bool isWhitespace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\0';
}

bool isDelimiter(char c)
{
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}'
           || c == '/' || c == '%';
}

size_t skipWsAndComments(const std::string& data, size_t pos)
{
    while (pos < data.size()) {
        if (isWhitespace(data[pos])) {
            ++pos;
        } else if (data[pos] == '%') {
            while (pos < data.size() && data[pos] != '\n' && data[pos] != '\r')
                ++pos;
        } else {
            break;
        }
    }
    return pos;
}

std::string readToken(const std::string& data, size_t& pos)
{
    pos = skipWsAndComments(data, pos);
    if (pos >= data.size())
        return {};
    if (data[pos] == '<' && pos + 1 < data.size() && data[pos + 1] == '<') {
        pos += 2;
        return "<<";
    }
    if (data[pos] == '>' && pos + 1 < data.size() && data[pos + 1] == '>') {
        pos += 2;
        return ">>";
    }
    if (isDelimiter(data[pos])) {
        return std::string(1, data[pos++]);
    }
    const size_t start = pos;
    while (pos < data.size() && !isWhitespace(data[pos]) && !isDelimiter(data[pos]))
        ++pos;
    return data.substr(start, pos - start);
}

// Skips one complete PDF value (scalar, array, dict, string, hex string, or indirect ref `N G R`).
void skipValue(const std::string& data, size_t& pos)
{
    pos = skipWsAndComments(data, pos);
    if (pos >= data.size())
        return;
    const char c = data[pos];
    if (c == '(') {
        int depth = 1;
        ++pos;
        while (pos < data.size() && depth > 0) {
            if (data[pos] == '\\') {
                pos += 2;
                continue;
            }
            if (data[pos] == '(')
                ++depth;
            else if (data[pos] == ')')
                --depth;
            ++pos;
        }
        return;
    }
    if (c == '<') {
        if (pos + 1 < data.size() && data[pos + 1] == '<') {
            pos += 2;
            while (pos < data.size()) {
                pos = skipWsAndComments(data, pos);
                if (pos >= data.size())
                    break;
                if (pos + 1 < data.size() && data[pos] == '>' && data[pos + 1] == '>') {
                    pos += 2;
                    break;
                }
                if (data[pos] == '>') {
                    ++pos;
                    continue;
                }
                const size_t before = pos;
                skipValue(data, pos);
                if (pos == before)
                    ++pos;
            }
            return;
        }
        while (pos < data.size() && data[pos] != '>')
            ++pos;
        if (pos < data.size())
            ++pos;
        return;
    }
    if (c == '[') {
        ++pos;
        while (pos < data.size()) {
            pos = skipWsAndComments(data, pos);
            if (pos >= data.size())
                break;
            if (data[pos] == ']') {
                ++pos;
                break;
            }
            const size_t before = pos;
            skipValue(data, pos);
            if (pos == before)
                ++pos;
        }
        return;
    }
    if (c == '/') {
        ++pos;
        while (pos < data.size() && !isWhitespace(data[pos]) && !isDelimiter(data[pos]))
            ++pos;
        return;
    }
    const std::string t1 = readToken(data, pos);
    if (!t1.empty() && (std::isdigit(static_cast<unsigned char>(t1[0])) || t1[0] == '+' || t1[0] == '-')) {
        size_t save = pos;
        const std::string t2 = readToken(data, save);
        const std::string t3 = readToken(data, save);
        if (!t2.empty() && std::isdigit(static_cast<unsigned char>(t2[0])) && t3 == "R")
            pos = save;
    }
}

// Extracts raw key -> value-substring from a `<< ... >>` dictionary at `pos`.
std::map<std::string, std::string> parseDict(const std::string& data, size_t pos)
{
    std::map<std::string, std::string> dict;
    pos = skipWsAndComments(data, pos);
    if (readToken(data, pos) != "<<")
        return dict;
    while (pos < data.size()) {
        pos = skipWsAndComments(data, pos);
        if (pos + 1 < data.size() && data[pos] == '>' && data[pos + 1] == '>')
            break;
        const std::string key = readToken(data, pos);
        if (key.empty() || key == ">>")
            break;
        if (key != "/")
            continue;
        const size_t nameStart = pos;
        while (pos < data.size() && !isWhitespace(data[pos]) && !isDelimiter(data[pos]))
            ++pos;
        const std::string name = data.substr(nameStart, pos - nameStart);
        pos = skipWsAndComments(data, pos);
        const size_t valStart = pos;
        skipValue(data, pos);
        if (!name.empty())
            dict[name] = data.substr(valStart, pos - valStart);
    }
    return dict;
}

std::string extractName(const std::string& val)
{
    size_t pos = skipWsAndComments(val, 0);
    if (pos >= val.size() || val[pos] != '/')
        return {};
    ++pos;
    const size_t start = pos;
    while (pos < val.size() && !isWhitespace(val[pos]) && !isDelimiter(val[pos]))
        ++pos;
    return val.substr(start, pos - start);
}

bool decodePredictor(const std::string& raw, int predictor, int columns, int colors, int bpc, std::string& out)
{
    if (predictor <= 1) {
        out = raw;
        return true;
    }
    if (columns <= 0 || colors <= 0 || (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16))
        return false;

    const size_t rowBits = size_t(columns) * size_t(colors) * size_t(bpc);
    const size_t rowBytes = (rowBits + 7) / 8;
    if (rowBytes == 0)
        return false;

    if (predictor == 2) {
        out = raw;
        if (bpc == 8) {
            for (size_t off = 0; off < out.size(); off += rowBytes) {
                const size_t end = std::min(rowBytes, out.size() - off);
                for (size_t i = size_t(colors); i < end; ++i) {
                    out[off + i] = char(uint8_t(out[off + i]) + uint8_t(out[off + i - size_t(colors)]));
                }
            }
        } else if (bpc == 16) {
            const size_t stride16 = size_t(colors) * 2;
            for (size_t off = 0; off < out.size(); off += rowBytes) {
                const size_t end = std::min(rowBytes, out.size() - off);
                for (size_t i = stride16; i + 1 < end; i += 2) {
                    const uint16_t cur = (uint16_t(uint8_t(out[off + i])) << 8) | uint8_t(out[off + i + 1]);
                    const uint16_t prev =
                        (uint16_t(uint8_t(out[off + i - stride16])) << 8) | uint8_t(out[off + i - stride16 + 1]);
                    const uint16_t sum = uint16_t(cur + prev);
                    out[off + i] = char((sum >> 8) & 0xff);
                    out[off + i + 1] = char(sum & 0xff);
                }
            }
        }
        return true;
    }

    if (predictor < 10 || predictor > 15)
        return false;

    const size_t bpp = std::max<size_t>(1, (size_t(colors) * size_t(bpc) + 7) / 8);
    const size_t stride = rowBytes + 1;
    out.clear();
    out.reserve((raw.size() / stride + 1) * rowBytes);
    std::vector<uint8_t> prevRow(rowBytes, 0);
    std::vector<uint8_t> curRow(rowBytes, 0);

    auto paeth = [](int a, int b, int c) -> uint8_t {
        const int p = a + b - c;
        const int pa = std::abs(p - a);
        const int pb = std::abs(p - b);
        const int pc = std::abs(p - c);
        if (pa <= pb && pa <= pc)
            return uint8_t(a);
        if (pb <= pc)
            return uint8_t(b);
        return uint8_t(c);
    };

    for (size_t off = 0; off < raw.size(); off += stride) {
        const uint8_t filter = static_cast<uint8_t>(raw[off]);
        const size_t avail = std::min(rowBytes, raw.size() - off - 1);
        for (size_t i = 0; i < avail; ++i) {
            const uint8_t x = static_cast<uint8_t>(raw[off + 1 + i]);
            const uint8_t left = i >= bpp ? curRow[i - bpp] : 0;
            const uint8_t up = prevRow[i];
            const uint8_t upLeft = i >= bpp ? prevRow[i - bpp] : 0;
            uint8_t decoded = x;
            switch (filter) {
            case 1:
                decoded = uint8_t(x + left);
                break;
            case 2:
                decoded = uint8_t(x + up);
                break;
            case 3:
                decoded = uint8_t(x + ((int(left) + int(up)) >> 1));
                break;
            case 4:
                decoded = uint8_t(x + paeth(left, up, upLeft));
                break;
            default:
                break;
            }
            curRow[i] = decoded;
        }
        out.append(reinterpret_cast<const char*>(curRow.data()), avail);
        std::fill(curRow.begin() + std::ptrdiff_t(avail), curRow.end(), 0);
        prevRow.swap(curRow);
    }
    return true;
}

bool parseIntToken(const std::string& tok, int& out)
{
    size_t pos = 0;
    const std::string t = readToken(tok, pos);
    if (t.empty() || !readToken(tok, pos).empty())
        return false;
    try {
        size_t idx = 0;
        const int v = std::stoi(t, &idx);
        if (idx != t.size())
            return false;
        out = v;
        return true;
    } catch (...) {
        return false;
    }
}

bool parseSizeToken(const std::string& tok, size_t& out)
{
    size_t pos = 0;
    const std::string t = readToken(tok, pos);
    if (t.empty() || t[0] == '-' || !readToken(tok, pos).empty())
        return false;
    try {
        size_t idx = 0;
        const unsigned long long v = std::stoull(t, &idx);
        if (idx != t.size())
            return false;
        out = size_t(v);
        return true;
    } catch (...) {
        return false;
    }
}

bool parseRef(const std::string& val, int& objNum)
{
    size_t pos = 0;
    const std::string t1 = readToken(val, pos);
    const std::string t2 = readToken(val, pos);
    const std::string t3 = readToken(val, pos);
    if (t1.empty() || t2.empty() || t3 != "R")
        return false;
    try {
        objNum = std::stoi(t1);
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<int> parseIntArray(const std::string& val)
{
    std::vector<int> out;
    size_t pos = 0;
    if (readToken(val, pos) != "[")
        return out;
    while (pos < val.size()) {
        const std::string tok = readToken(val, pos);
        if (tok.empty() || tok == "]")
            break;
        try {
            out.push_back(std::stoi(tok));
        } catch (...) {
        }
    }
    return out;
}

std::vector<double> parseNumberArray(const std::string& val)
{
    std::vector<double> out;
    size_t pos = 0;
    if (readToken(val, pos) != "[")
        return out;
    while (pos < val.size()) {
        const std::string tok = readToken(val, pos);
        if (tok.empty() || tok == "]")
            break;
        try {
            out.push_back(std::stod(tok));
        } catch (...) {
        }
    }
    return out;
}

std::vector<int> parseRefArray(const std::string& val)
{
    std::vector<int> out;
    size_t pos = 0;
    if (readToken(val, pos) != "[")
        return out;
    while (pos < val.size()) {
        pos = skipWsAndComments(val, pos);
        if (pos >= val.size() || val[pos] == ']')
            break;
        const size_t start = pos;
        skipValue(val, pos);
        int objNum = 0;
        if (parseRef(val.substr(start, pos - start), objNum))
            out.push_back(objNum);
    }
    return out;
}

class PdfDocReader
{
public:
    explicit PdfDocReader(const std::string& bytes)
        : m_bytes(bytes)
    {
    }

    bool parseXRef()
    {
        // Find `startxref` near the end of the file.
        const size_t searchFrom = m_bytes.size() > 65536 ? m_bytes.size() - 65536 : 0;
        size_t sxref = m_bytes.rfind("startxref", m_bytes.size());
        if (sxref != std::string::npos && sxref < searchFrom) {
            const size_t fallback = m_bytes.rfind("startxref");
            if (fallback == std::string::npos)
                return false;
            sxref = fallback;
        }
        if (sxref == std::string::npos)
            return false;
        size_t pos = sxref + 9;
        const std::string offTok = readToken(m_bytes, pos);
        size_t xrefOffset = 0;
        if (!parseSizeToken(offTok, xrefOffset))
            return false;
        return parseXRefAt(xrefOffset, true);
    }

    std::string objectBody(int objNum)
    {
        const auto it = m_xref.find(objNum);
        if (it == m_xref.end())
            return {};
        const XRefEntry& e = it->second;
        if (e.type == 1) {
            size_t pos = e.field1;
            readToken(m_bytes, pos); // objNum
            readToken(m_bytes, pos); // gen
            if (readToken(m_bytes, pos) != "obj")
                return {};
            pos = skipWsAndComments(m_bytes, pos);
            const size_t start = pos;
            skipValue(m_bytes, pos);
            return m_bytes.substr(start, pos - start);
        }
        if (e.type == 2) {
            return objectFromObjStm(int(e.field1), e.field2);
        }
        return {};
    }

    std::map<std::string, std::string> objectDict(int objNum)
    {
        const std::string body = objectBody(objNum);
        if (body.empty())
            return {};
        return parseDict(body, 0);
    }

    bool usesXRefStream() const { return m_usesXRefStream; }
    bool isEncrypted() const { return m_encrypted; }
    int rootObj() const { return m_rootObj; }
    int maxObjNum() const { return m_maxObjNum; }
    size_t lastXRefOffset() const { return m_lastXRefOffset; }
    const std::string& trailerInfo() const { return m_trailerInfo; }
    const std::string& trailerId() const { return m_trailerId; }

    std::vector<int> collectPages()
    {
        std::vector<int> pages;
        if (m_rootObj <= 0)
            return pages;
        const auto root = objectDict(m_rootObj);
        const auto pagesIt = root.find("Pages");
        if (pagesIt == root.end())
            return pages;
        int pagesObj = 0;
        if (!parseRef(pagesIt->second, pagesObj))
            return pages;
        std::set<int> visited;
        collectPagesRecursive(pagesObj, pages, visited);
        return pages;
    }

    // Resolves an inheritable attribute (MediaBox, CropBox, Rotate, Resources) up the /Parent chain.
    std::string pageAttribute(int pageObj, const std::string& key)
    {
        int cur = pageObj;
        for (int guard = 0; guard < 64 && cur > 0; ++guard) {
            const auto dict = objectDict(cur);
            const auto it = dict.find(key);
            if (it != dict.end())
                return it->second;
            const auto parentIt = dict.find("Parent");
            if (parentIt == dict.end() || !parseRef(parentIt->second, cur))
                break;
        }
        return {};
    }

private:
    bool resolveInt(const std::string& val, int& out, int depth = 0)
    {
        int refObj = 0;
        if (parseRef(val, refObj)) {
            if (depth >= 4)
                return false;
            return resolveInt(objectBody(refObj), out, depth + 1);
        }
        return parseIntToken(val, out);
    }

    std::map<std::string, std::string> resolveDict(const std::string& val, int depth = 0)
    {
        int refObj = 0;
        if (parseRef(val, refObj)) {
            if (depth >= 4)
                return {};
            return objectDict(refObj);
        }
        return parseDict(val, 0);
    }

    bool readStreamData(size_t dictPos, const std::map<std::string, std::string>& dict, std::string& out)
    {
        size_t afterDict = skipWsAndComments(m_bytes, dictPos);
        skipValue(m_bytes, afterDict);
        const size_t streamKw = skipWsAndComments(m_bytes, afterDict);
        if (m_bytes.compare(streamKw, 6, "stream") != 0)
            return false;
        size_t dataStart = streamKw + 6;
        if (dataStart + 1 < m_bytes.size() && m_bytes[dataStart] == '\r' && m_bytes[dataStart + 1] == '\n')
            dataStart += 2;
        else if (dataStart < m_bytes.size() && (m_bytes[dataStart] == '\n' || m_bytes[dataStart] == '\r'))
            ++dataStart;

        int length = 0;
        const auto lenIt = dict.find("Length");
        if (lenIt == dict.end() || !resolveInt(lenIt->second, length) || length < 0
            || size_t(length) > m_bytes.size() - dataStart) {
            return false;
        }

        std::vector<std::string> filters;
        if (const auto filterIt = dict.find("Filter"); filterIt != dict.end()) {
            const std::string single = extractName(filterIt->second);
            if (!single.empty()) {
                filters.push_back(single);
            } else {
                size_t p = skipWsAndComments(filterIt->second, 0);
                if (readToken(filterIt->second, p) == "[") {
                    while (p < filterIt->second.size()) {
                        p = skipWsAndComments(filterIt->second, p);
                        if (p >= filterIt->second.size() || filterIt->second[p] == ']')
                            break;
                        if (filterIt->second[p] == '/') {
                            const size_t start = p;
                            skipValue(filterIt->second, p);
                            const std::string n = extractName(filterIt->second.substr(start, p - start));
                            if (!n.empty())
                                filters.push_back(n);
                        } else {
                            const size_t before = p;
                            skipValue(filterIt->second, p);
                            if (p == before)
                                ++p;
                        }
                    }
                }
            }
        }

        std::string raw;
        if (filters.empty()) {
            raw.assign(m_bytes.data() + dataStart, size_t(length));
        } else if (filters.size() == 1 && filters[0] == "FlateDecode") {
            if (!flateDecompress(reinterpret_cast<const uint8_t*>(m_bytes.data() + dataStart), size_t(length), raw))
                return false;
        } else {
            return false;
        }

        std::map<std::string, std::string> parms;
        if (const auto dpIt = dict.find("DecodeParms"); dpIt != dict.end()) {
            size_t dpPos = skipWsAndComments(dpIt->second, 0);
            if (dpPos < dpIt->second.size() && dpIt->second[dpPos] == '[') {
                ++dpPos;
                while (dpPos < dpIt->second.size()) {
                    dpPos = skipWsAndComments(dpIt->second, dpPos);
                    if (dpPos >= dpIt->second.size() || dpIt->second[dpPos] == ']')
                        break;
                    const size_t start = dpPos;
                    skipValue(dpIt->second, dpPos);
                    const std::string elem = dpIt->second.substr(start, dpPos - start);
                    auto candidate = resolveDict(elem);
                    if (!candidate.empty()) {
                        parms = std::move(candidate);
                        break;
                    }
                }
            } else {
                parms = resolveDict(dpIt->second);
            }
        }

        int predictor = 1;
        if (auto it = parms.find("Predictor"); it != parms.end())
            resolveInt(it->second, predictor);
        if (predictor > 1) {
            int columns = 1;
            int colors = 1;
            int bpc = 8;
            if (auto it = parms.find("Columns"); it != parms.end())
                resolveInt(it->second, columns);
            if (auto it = parms.find("Colors"); it != parms.end())
                resolveInt(it->second, colors);
            if (auto it = parms.find("BitsPerComponent"); it != parms.end())
                resolveInt(it->second, bpc);
            return decodePredictor(raw, predictor, columns, colors, bpc, out);
        }

        out = std::move(raw);
        return true;
    }

    bool parseXRefAt(size_t offset, bool isLatest)
    {
        if (offset >= m_bytes.size() || !m_visitedXRefs.insert(offset).second)
            return false;
        if (isLatest)
            m_lastXRefOffset = offset;
        size_t pos = skipWsAndComments(m_bytes, offset);
        if (m_bytes.compare(pos, 4, "xref") == 0) {
            pos += 4;
            std::vector<std::pair<int, int>> localFree;
            while (pos < m_bytes.size()) {
                pos = skipWsAndComments(m_bytes, pos);
                if (m_bytes.compare(pos, 7, "trailer") == 0) {
                    pos += 7;
                    break;
                }
                int startObj = 0;
                int count = 0;
                if (!parseIntToken(readToken(m_bytes, pos), startObj)
                    || !parseIntToken(readToken(m_bytes, pos), count) || count < 0) {
                    return false;
                }
                for (int i = 0; i < count; ++i) {
                    size_t off = 0;
                    int gen = 0;
                    if (!parseSizeToken(readToken(m_bytes, pos), off)
                        || !parseIntToken(readToken(m_bytes, pos), gen)) {
                        return false;
                    }
                    const std::string kind = readToken(m_bytes, pos);
                    if (kind.empty())
                        return false;
                    const int objNum = startObj + i;
                    m_maxObjNum = std::max(m_maxObjNum, objNum);
                    if (kind == "n")
                        m_xref.try_emplace(objNum, XRefEntry {1, off, gen});
                    else if (kind == "f")
                        localFree.emplace_back(objNum, gen);
                }
            }
            const auto trailer = parseDict(m_bytes, pos);
            if (isLatest || m_rootObj <= 0) {
                if (auto it = trailer.find("Root"); it != trailer.end())
                    parseRef(it->second, m_rootObj);
            }
            if (isLatest) {
                if (auto it = trailer.find("Info"); it != trailer.end())
                    m_trailerInfo = it->second;
                if (auto it = trailer.find("ID"); it != trailer.end())
                    m_trailerId = it->second;
                if (trailer.find("Encrypt") != trailer.end())
                    m_encrypted = true;
            }
            // In hybrid-reference PDFs, objects in XRefStm are marked 'f' in the same revision's xref table.
            if (auto it = trailer.find("XRefStm"); it != trailer.end()) {
                size_t xstmOffset = 0;
                if (parseSizeToken(it->second, xstmOffset))
                    parseXRefAt(xstmOffset, false);
            }
            for (const auto& [objNum, gen] : localFree)
                m_xref.try_emplace(objNum, XRefEntry {0, 0, gen});
            if (auto it = trailer.find("Prev"); it != trailer.end()) {
                size_t prevOffset = 0;
                if (parseSizeToken(it->second, prevOffset))
                    parseXRefAt(prevOffset, false);
            }
            return true;
        }

        // PDF 1.5+ Cross-Reference Stream
        if (isLatest)
            m_usesXRefStream = true;
        readToken(m_bytes, pos); // objNum
        readToken(m_bytes, pos); // gen
        if (readToken(m_bytes, pos) != "obj")
            return false;
        const size_t dictPos = skipWsAndComments(m_bytes, pos);
        const auto dict = parseDict(m_bytes, dictPos);
        if (isLatest || m_rootObj <= 0) {
            if (auto it = dict.find("Root"); it != dict.end())
                parseRef(it->second, m_rootObj);
        }
        if (isLatest) {
            if (auto it = dict.find("Info"); it != dict.end())
                m_trailerInfo = it->second;
            if (auto it = dict.find("ID"); it != dict.end())
                m_trailerId = it->second;
            if (dict.find("Encrypt") != dict.end())
                m_encrypted = true;
        }
        std::string raw;
        if (!readStreamData(dictPos, dict, raw))
            return false;

        const auto wIt = dict.find("W");
        if (wIt == dict.end())
            return false;
        const auto w = parseIntArray(wIt->second);
        if (w.size() != 3 || w[0] < 0 || w[1] < 0 || w[2] < 0 || w[0] > 8 || w[1] > 8 || w[2] > 8)
            return false;
        const int entrySize = w[0] + w[1] + w[2];
        if (entrySize <= 0)
            return false;

        int sizeVal = 0;
        if (auto it = dict.find("Size"); it != dict.end()) {
            if (!resolveInt(it->second, sizeVal) || sizeVal < 0)
                return false;
        }
        std::vector<int> indexArr;
        if (auto it = dict.find("Index"); it != dict.end())
            indexArr = parseIntArray(it->second);
        else
            indexArr = {0, sizeVal};

        auto readUint = [&](size_t off, int width) -> size_t {
            size_t v = 0;
            for (int i = 0; i < width; ++i)
                v = (v << 8) | static_cast<uint8_t>(raw[off + size_t(i)]);
            return v;
        };

        size_t cursor = 0;
        for (size_t k = 0; k + 1 < indexArr.size(); k += 2) {
            const int startObj = indexArr[k];
            const int count = indexArr[k + 1];
            if (count < 0)
                return false;
            for (int i = 0; i < count && cursor + size_t(entrySize) <= raw.size(); ++i) {
                const int type = w[0] > 0 ? int(readUint(cursor, w[0])) : 1;
                const size_t f1 = readUint(cursor + size_t(w[0]), w[1]);
                const int f2 = int(readUint(cursor + size_t(w[0] + w[1]), w[2]));
                cursor += size_t(entrySize);
                const int objNum = startObj + i;
                m_maxObjNum = std::max(m_maxObjNum, objNum);
                m_xref.try_emplace(objNum, XRefEntry {type, f1, f2});
            }
        }
        if (auto it = dict.find("Prev"); it != dict.end()) {
            size_t prevOffset = 0;
            if (parseSizeToken(it->second, prevOffset))
                parseXRefAt(prevOffset, false);
        }
        return true;
    }

    std::string objectFromObjStm(int stmObjNum, int indexInStm)
    {
        auto it = m_objStmCache.find(stmObjNum);
        if (it == m_objStmCache.end()) {
            const auto stmIt = m_xref.find(stmObjNum);
            if (stmIt == m_xref.end() || stmIt->second.type != 1)
                return {};
            size_t pos = stmIt->second.field1;
            readToken(m_bytes, pos);
            readToken(m_bytes, pos);
            if (readToken(m_bytes, pos) != "obj")
                return {};
            const size_t dictPos = skipWsAndComments(m_bytes, pos);
            const auto dict = parseDict(m_bytes, dictPos);
            int first = 0;
            int n = 0;
            const auto firstIt = dict.find("First");
            const auto nIt = dict.find("N");
            if (firstIt == dict.end() || nIt == dict.end()
                || !resolveInt(firstIt->second, first) || first < 0
                || !resolveInt(nIt->second, n) || n < 0) {
                return {};
            }
            std::string raw;
            if (!readStreamData(dictPos, dict, raw))
                return {};
            ObjStmData parsed;
            parsed.data = std::move(raw);
            size_t hpos = 0;
            for (int i = 0; i < n; ++i) {
                readToken(parsed.data, hpos); // objNum
                int off = 0;
                if (!parseIntToken(readToken(parsed.data, hpos), off) || off < 0
                    || size_t(first) + size_t(off) >= parsed.data.size()) {
                    return {};
                }
                parsed.offsets.push_back(size_t(first) + size_t(off));
            }
            it = m_objStmCache.emplace(stmObjNum, std::move(parsed)).first;
        }
        const ObjStmData& stm = it->second;
        if (indexInStm < 0 || size_t(indexInStm) >= stm.offsets.size())
            return {};
        size_t pos = stm.offsets[size_t(indexInStm)];
        const size_t start = pos;
        skipValue(stm.data, pos);
        return stm.data.substr(start, pos - start);
    }

    void collectPagesRecursive(int nodeObj, std::vector<int>& pages, std::set<int>& visited)
    {
        if (nodeObj <= 0 || !visited.insert(nodeObj).second)
            return;
        const auto dict = objectDict(nodeObj);
        if (dict.empty())
            return;
        const auto typeIt = dict.find("Type");
        const std::string typeName = typeIt != dict.end() ? extractName(typeIt->second) : std::string {};
        if (typeName == "Page") {
            pages.push_back(nodeObj);
            return;
        }
        const auto kidsIt = dict.find("Kids");
        if (kidsIt == dict.end()) {
            if (typeName.empty() && dict.count("Parent"))
                pages.push_back(nodeObj);
            return;
        }
        std::vector<int> kids;
        int kidsObj = 0;
        if (parseRef(kidsIt->second, kidsObj))
            kids = parseRefArray(objectBody(kidsObj));
        else
            kids = parseRefArray(kidsIt->second);
        for (const int kid : kids)
            collectPagesRecursive(kid, pages, visited);
    }

    struct ObjStmData
    {
        std::string data;
        std::vector<size_t> offsets;
    };

    const std::string& m_bytes;
    std::unordered_map<int, XRefEntry> m_xref;
    std::unordered_map<int, ObjStmData> m_objStmCache;
    std::set<size_t> m_visitedXRefs;
    bool m_usesXRefStream = false;
    bool m_encrypted = false;
    int m_rootObj = 0;
    int m_maxObjNum = 0;
    size_t m_lastXRefOffset = 0;
    std::string m_trailerInfo;
    std::string m_trailerId;
};

struct PageTransform
{
    double llx = 0;
    double lly = 0;
    double urx = 612;
    double ury = 792;
    int rotate = 0;

    ui::PointF toPdf(ui::PointF p) const
    {
        switch ((rotate % 360 + 360) % 360) {
        case 90:
            return {llx + p.y, lly + p.x};
        case 180:
            return {urx - p.x, lly + p.y};
        case 270:
            return {urx - p.y, ury - p.x};
        default:
            return {llx + p.x, ury - p.y};
        }
    }
};

std::string escapePdfString(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    auto appendOctal = [&](uint8_t byte) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\%03o", unsigned(byte));
        out.append(buf);
    };
    for (size_t i = 0; i < s.size();) {
        const uint8_t c0 = static_cast<uint8_t>(s[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if (c0 < 0x80) {
            cp = c0;
        } else if ((c0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c0 & 0x1F) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3F);
            len = 2;
        } else if ((c0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c0 & 0x0F) << 12) | ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 6)
                 | (static_cast<uint8_t>(s[i + 2]) & 0x3F);
            len = 3;
        } else if ((c0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c0 & 0x07) << 18) | ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 12)
                 | ((static_cast<uint8_t>(s[i + 2]) & 0x3F) << 6)
                 | (static_cast<uint8_t>(s[i + 3]) & 0x3F);
            len = 4;
        }
        i += len;

        if (cp == '(' || cp == ')' || cp == '\\') {
            out.push_back('\\');
            out.push_back(char(cp));
        } else if (cp >= 32 && cp < 127) {
            out.push_back(char(cp));
        } else if (cp == '\n' || cp == '\r' || cp == '\t') {
            out.push_back(' ');
        } else if (cp == 0x2022) {
            appendOctal(0x95); // Bullet in WinAnsiEncoding
        } else if (cp == 0x20AC) {
            appendOctal(0x80);
        } else if (cp == 0x2018) {
            appendOctal(0x91);
        } else if (cp == 0x2019) {
            appendOctal(0x92);
        } else if (cp == 0x201C) {
            appendOctal(0x93);
        } else if (cp == 0x201D) {
            appendOctal(0x94);
        } else if (cp == 0x2013) {
            appendOctal(0x96);
        } else if (cp == 0x2014) {
            appendOctal(0x97);
        } else if (cp >= 0xA0 && cp <= 0xFF) {
            appendOctal(uint8_t(cp));
        }
    }
    return out;
}

std::vector<std::string> wrapPdfLines(const std::string& text, double maxWidth, double fontSize)
{
    std::vector<std::string> result;
    const double avgCharW = std::max(1.0, fontSize * 0.52);
    const size_t maxChars = maxWidth > 0 ? std::max<size_t>(4, size_t(std::floor(maxWidth / avgCharW))) : 1000;

    auto utf8Count = [](std::string_view sv) {
        size_t n = 0;
        for (unsigned char c : sv) {
            if ((c & 0xC0) != 0x80)
                ++n;
        }
        return n;
    };

    size_t start = 0;
    while (start <= text.size()) {
        const size_t nl = text.find('\n', start);
        const std::string para = nl == std::string::npos ? text.substr(start) : text.substr(start, nl - start);
        if (para.empty() || utf8Count(para) <= maxChars) {
            result.push_back(para);
        } else {
            std::string cur;
            size_t curChars = 0;
            size_t pos = 0;
            while (pos < para.size()) {
                size_t sp = para.find(' ', pos);
                std::string word = sp == std::string::npos ? para.substr(pos) : para.substr(pos, sp - pos + 1);
                const size_t wChars = utf8Count(word);
                if (!cur.empty() && curChars + wChars > maxChars) {
                    result.push_back(cur);
                    cur.clear();
                    curChars = 0;
                }
                cur += word;
                curChars += wChars;
                if (sp == std::string::npos)
                    break;
                pos = sp + 1;
            }
            if (!cur.empty())
                result.push_back(cur);
        }
        if (nl == std::string::npos)
            break;
        start = nl + 1;
    }
    return result;
}

std::string fmt(double v)
{
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(3) << v;
    std::string s = ss.str();
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0')
            s.pop_back();
        if (!s.empty() && s.back() == '.')
            s.pop_back();
    }
    return s.empty() ? "0" : s;
}

std::string fmtColor(ui::Color c)
{
    return fmt(c.r / 255.0) + " " + fmt(c.g / 255.0) + " " + fmt(c.b / 255.0);
}

void appendRoundedRectPath(std::ostringstream& cs, double rx, double ry, double rw, double rh, double radius)
{
    const double rad = std::min({radius, rw * 0.5, rh * 0.5});
    const double k = rad * 0.5522847498;
    cs << fmt(rx + rad) << " " << fmt(ry) << " m\n"
       << fmt(rx + rw - rad) << " " << fmt(ry) << " l\n"
       << fmt(rx + rw - rad + k) << " " << fmt(ry) << " " << fmt(rx + rw) << " " << fmt(ry + rad - k) << " "
       << fmt(rx + rw) << " " << fmt(ry + rad) << " c\n"
       << fmt(rx + rw) << " " << fmt(ry + rh - rad) << " l\n"
       << fmt(rx + rw) << " " << fmt(ry + rh - rad + k) << " " << fmt(rx + rw - rad + k) << " " << fmt(ry + rh)
       << " " << fmt(rx + rw - rad) << " " << fmt(ry + rh) << " c\n"
       << fmt(rx + rad) << " " << fmt(ry + rh) << " l\n"
       << fmt(rx + rad - k) << " " << fmt(ry + rh) << " " << fmt(rx) << " " << fmt(ry + rh - rad + k) << " "
       << fmt(rx) << " " << fmt(ry + rh - rad) << " c\n"
       << fmt(rx) << " " << fmt(ry + rad) << " l\n"
       << fmt(rx) << " " << fmt(ry + rad - k) << " " << fmt(rx + rad - k) << " " << fmt(ry) << " " << fmt(rx + rad)
       << " " << fmt(ry) << " c\n";
}

} // namespace

bool PdfWriter::save(const std::string& sourcePath, const std::string& destPath,
                     const PdfAnnotations& annotations, std::string* errorMessage)
{
    std::ifstream in(sourcePath, std::ios::binary);
    if (!in) {
        if (errorMessage)
            *errorMessage = "Could not open source PDF.";
        return false;
    }
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    return saveBytes(bytes, destPath, annotations, errorMessage);
}

bool PdfWriter::saveBytes(const std::string& bytes, const std::string& destPath,
                          const PdfAnnotations& annotations, std::string* errorMessage)
{

    PdfDocReader reader(bytes);
    if (!reader.parseXRef()) {
        if (errorMessage)
            *errorMessage = "Could not parse PDF cross-reference table.";
        return false;
    }

    const std::vector<int> pageObjs = reader.collectPages();
    if (pageObjs.empty()) {
        if (errorMessage) {
            *errorMessage = reader.isEncrypted() ? "Saving encrypted PDFs is not supported."
                                                 : "No pages found in PDF.";
        }
        return false;
    }

    // Group annotations by page.
    std::map<int, std::vector<const PdfAnnotation*>> byPage;
    for (const PdfAnnotation& ann : annotations.all()) {
        if (ann.page >= 0 && size_t(ann.page) < pageObjs.size())
            byPage[ann.page].push_back(&ann);
    }

    // Prepare appended objects.
    int nextObj = reader.maxObjNum() + 1;
    struct NewObj
    {
        int num = 0;
        std::string body;
    };
    std::vector<NewObj> newObjs;

    auto addObj = [&](std::string body) -> int {
        const int num = nextObj++;
        newObjs.push_back({num, std::move(body)});
        return num;
    };

    // Shared standard Helvetica fonts & alpha ExtGStates.
    const int helvFontObj = addObj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    const int helvBoldFontObj =
        addObj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>");
    std::map<int, int> alphaGsObjs;
    auto getAlphaGs = [&](int alphaByte) -> int {
        auto it = alphaGsObjs.find(alphaByte);
        if (it != alphaGsObjs.end())
            return it->second;
        const double a = std::clamp(alphaByte / 255.0, 0.0, 1.0);
        const int obj = addObj("<< /Type /ExtGState /CA " + fmt(a) + " /ca " + fmt(a) + " >>");
        alphaGsObjs[alphaByte] = obj;
        return obj;
    };

    for (const auto& [pageIndex, pageAnns] : byPage) {
        const int pageObjNum = pageObjs[size_t(pageIndex)];
        auto pageDict = reader.objectDict(pageObjNum);

        PageTransform xf;
        std::string boxStr = reader.pageAttribute(pageObjNum, "CropBox");
        if (boxStr.empty())
            boxStr = reader.pageAttribute(pageObjNum, "MediaBox");
        const auto box = parseNumberArray(boxStr);
        if (box.size() == 4) {
            xf.llx = std::min(box[0], box[2]);
            xf.lly = std::min(box[1], box[3]);
            xf.urx = std::max(box[0], box[2]);
            xf.ury = std::max(box[1], box[3]);
        }
        const std::string rotStr = reader.pageAttribute(pageObjNum, "Rotate");
        if (!rotStr.empty()) {
            try {
                xf.rotate = std::stoi(rotStr);
            } catch (...) {
            }
        }

        std::ostringstream cs;
        std::map<std::string, int> xobjects;
        std::map<std::string, int> gsMap;
        bool usesFont = false;
        bool usesBoldFont = false;
        int sigCounter = 1;

        for (const PdfAnnotation* ann : pageAnns) {
            std::visit(
                    [&](const auto& item) {
                        using T = std::decay_t<decltype(item)>;
                        if constexpr (std::is_same_v<T, InkAnnotation>) {
                            if (item.points.empty())
                                return;
                            cs << "q\n";
                            if (item.color.a < 255) {
                                const int gsObj = getAlphaGs(item.color.a);
                                const std::string gsName = "GS" + std::to_string(item.color.a);
                                gsMap[gsName] = gsObj;
                                cs << "/" << gsName << " gs\n";
                            }
                            cs << fmtColor(item.color) << " RG\n";
                            cs << fmt(item.strokeWidth) << " w 1 J 1 j\n";
                            const ui::PointF p0 = xf.toPdf(item.points[0]);
                            cs << fmt(p0.x) << " " << fmt(p0.y) << " m\n";
                            if (item.points.size() == 1) {
                                cs << fmt(p0.x + 0.01) << " " << fmt(p0.y) << " l\n";
                            } else {
                                for (size_t i = 1; i < item.points.size(); ++i) {
                                    const ui::PointF p = xf.toPdf(item.points[i]);
                                    cs << fmt(p.x) << " " << fmt(p.y) << " l\n";
                                }
                            }
                            cs << "S\nQ\n";
                        } else if constexpr (std::is_same_v<T, HighlightAnnotation>) {
                            if (item.rects.empty())
                                return;
                            cs << "q\n";
                            const int alpha = item.color.a < 255 ? item.color.a : 96;
                            const int gsObj = getAlphaGs(alpha);
                            const std::string gsName = "GS" + std::to_string(alpha);
                            gsMap[gsName] = gsObj;
                            cs << "/" << gsName << " gs\n";
                            cs << fmtColor(item.color) << " rg\n";
                            for (const ui::RectF& r : item.rects) {
                                const ui::PointF p1 = xf.toPdf({r.x, r.y});
                                const ui::PointF p2 = xf.toPdf({r.right(), r.bottom()});
                                const double rx = std::min(p1.x, p2.x);
                                const double ry = std::min(p1.y, p2.y);
                                const double rw = std::abs(p2.x - p1.x);
                                const double rh = std::abs(p2.y - p1.y);
                                cs << fmt(rx) << " " << fmt(ry) << " " << fmt(rw) << " " << fmt(rh) << " re f\n";
                            }
                            cs << "Q\n";
                        } else if constexpr (std::is_same_v<T, ShapeAnnotation>) {
                            cs << "q\n";
                            if (item.color.a < 255) {
                                const int gsObj = getAlphaGs(item.color.a);
                                const std::string gsName = "GS" + std::to_string(item.color.a);
                                gsMap[gsName] = gsObj;
                                cs << "/" << gsName << " gs\n";
                            }
                            cs << fmtColor(item.color) << " RG " << fmtColor(item.color) << " rg\n";
                            cs << fmt(item.strokeWidth) << " w 1 J 1 j\n";
                            if (item.kind == ShapeAnnotation::Kind::Rectangle) {
                                const ui::PointF p1 = xf.toPdf(item.start);
                                const ui::PointF p2 = xf.toPdf(item.end);
                                const double rx = std::min(p1.x, p2.x);
                                const double ry = std::min(p1.y, p2.y);
                                cs << fmt(rx) << " " << fmt(ry) << " " << fmt(std::abs(p2.x - p1.x)) << " "
                                   << fmt(std::abs(p2.y - p1.y)) << (item.filled ? " re f\n" : " re S\n");
                            } else if (item.kind == ShapeAnnotation::Kind::Ellipse) {
                                const ui::PointF p1 = xf.toPdf(item.start);
                                const ui::PointF p2 = xf.toPdf(item.end);
                                const double cx = (p1.x + p2.x) * 0.5;
                                const double cy = (p1.y + p2.y) * 0.5;
                                const double rx = std::abs(p2.x - p1.x) * 0.5;
                                const double ry = std::abs(p2.y - p1.y) * 0.5;
                                constexpr double kKappa = 0.5522847498;
                                const double kx = rx * kKappa;
                                const double ky = ry * kKappa;
                                cs << fmt(cx + rx) << " " << fmt(cy) << " m\n"
                                   << fmt(cx + rx) << " " << fmt(cy + ky) << " " << fmt(cx + kx) << " "
                                   << fmt(cy + ry) << " " << fmt(cx) << " " << fmt(cy + ry) << " c\n"
                                   << fmt(cx - kx) << " " << fmt(cy + ry) << " " << fmt(cx - rx) << " "
                                   << fmt(cy + ky) << " " << fmt(cx - rx) << " " << fmt(cy) << " c\n"
                                   << fmt(cx - rx) << " " << fmt(cy - ky) << " " << fmt(cx - kx) << " "
                                   << fmt(cy - ry) << " " << fmt(cx) << " " << fmt(cy - ry) << " c\n"
                                   << fmt(cx + kx) << " " << fmt(cy - ry) << " " << fmt(cx + rx) << " "
                                   << fmt(cy - ky) << " " << fmt(cx + rx) << " " << fmt(cy) << " c\n"
                                   << (item.filled ? "f\n" : "S\n");
                            } else if (item.kind == ShapeAnnotation::Kind::Triangle) {
                                const double minX = std::min(item.start.x, item.end.x);
                                const double maxX = std::max(item.start.x, item.end.x);
                                const double minY = std::min(item.start.y, item.end.y);
                                const double maxY = std::max(item.start.y, item.end.y);
                                const ui::PointF v0 = xf.toPdf({(minX + maxX) * 0.5, minY});
                                const ui::PointF v1 = xf.toPdf({maxX, maxY});
                                const ui::PointF v2 = xf.toPdf({minX, maxY});
                                cs << fmt(v0.x) << " " << fmt(v0.y) << " m " << fmt(v1.x) << " " << fmt(v1.y) << " l "
                                   << fmt(v2.x) << " " << fmt(v2.y) << " l h " << (item.filled ? "f\n" : "S\n");
                            } else {
                                const ui::PointF a = xf.toPdf(item.start);
                                const ui::PointF b = xf.toPdf(item.end);
                                const double dx = b.x - a.x;
                                const double dy = b.y - a.y;
                                const double len = std::hypot(dx, dy);
                                if (item.filled && len > 1.0) {
                                    const double ux = dx / len;
                                    const double uy = dy / len;
                                    const double head = std::max(8.0, item.strokeWidth * 3.5);
                                    const double wing = head * 0.5;
                                    const ui::PointF shaftEnd {len > head ? b.x - ux * head * 0.85 : a.x,
                                                               len > head ? b.y - uy * head * 0.85 : a.y};
                                    cs << fmt(a.x) << " " << fmt(a.y) << " m " << fmt(shaftEnd.x) << " "
                                       << fmt(shaftEnd.y) << " l S\n";
                                    const ui::PointF h1 {b.x - ux * head - uy * wing, b.y - uy * head + ux * wing};
                                    const ui::PointF h2 {b.x - ux * head + uy * wing, b.y - uy * head - ux * wing};
                                    cs << fmt(b.x) << " " << fmt(b.y) << " m " << fmt(h1.x) << " " << fmt(h1.y)
                                       << " l " << fmt(h2.x) << " " << fmt(h2.y) << " l h f\n";
                                } else {
                                    cs << fmt(a.x) << " " << fmt(a.y) << " m " << fmt(b.x) << " " << fmt(b.y)
                                       << " l S\n";
                                    if (len > 1.0) {
                                        const double ux = dx / len;
                                        const double uy = dy / len;
                                        const double head = std::max(8.0, item.strokeWidth * 3.5);
                                        const double wing = head * 0.5;
                                        const ui::PointF h1 {b.x - ux * head - uy * wing, b.y - uy * head + ux * wing};
                                        const ui::PointF h2 {b.x - ux * head + uy * wing, b.y - uy * head - ux * wing};
                                        cs << fmt(b.x) << " " << fmt(b.y) << " m " << fmt(h1.x) << " " << fmt(h1.y)
                                           << " l " << fmt(b.x) << " " << fmt(b.y) << " m " << fmt(h2.x) << " "
                                           << fmt(h2.y) << " l S\n";
                                    }
                                }
                            }
                            cs << "Q\n";
                        } else if constexpr (std::is_same_v<T, TextAnnotation>) {
                            if (item.text.empty())
                                return;
                            if (item.bold)
                                usesBoldFont = true;
                            else
                                usesFont = true;

                            const ui::Color effectiveBorder = item.borderColor.a > 0
                                    ? item.borderColor
                                    : (item.backgroundStyle == TextAnnotation::BackgroundStyle::Bordered
                                               ? item.color
                                               : ui::Color {0, 0, 0, 0});
                            if (item.backgroundStyle != TextAnnotation::BackgroundStyle::None
                                || effectiveBorder.a > 0) {
                                const ui::PointF p1 = xf.toPdf({item.rect.x, item.rect.y});
                                const ui::PointF p2 = xf.toPdf({item.rect.right(), item.rect.bottom()});
                                const double rx = std::min(p1.x, p2.x);
                                const double ry = std::min(p1.y, p2.y);
                                const double rw = std::abs(p2.x - p1.x);
                                const double rh = std::abs(p2.y - p1.y);
                                const bool rounded = item.backgroundStyle == TextAnnotation::BackgroundStyle::Rounded;
                                cs << "q\n";
                                if (item.backgroundStyle != TextAnnotation::BackgroundStyle::None
                                    && item.backgroundColor.a > 0) {
                                    if (item.backgroundColor.a < 255) {
                                        const int gsObj = getAlphaGs(item.backgroundColor.a);
                                        const std::string gsName = "GS" + std::to_string(item.backgroundColor.a);
                                        gsMap[gsName] = gsObj;
                                        cs << "/" << gsName << " gs\n";
                                    }
                                    cs << fmtColor(item.backgroundColor) << " rg\n";
                                    if (rounded) {
                                        appendRoundedRectPath(cs, rx, ry, rw, rh, 6.0);
                                        cs << "f\n";
                                    } else {
                                        cs << fmt(rx) << " " << fmt(ry) << " " << fmt(rw) << " " << fmt(rh)
                                           << " re f\n";
                                    }
                                }
                                if (effectiveBorder.a > 0) {
                                    if (effectiveBorder.a < 255) {
                                        const int gsObj = getAlphaGs(effectiveBorder.a);
                                        const std::string gsName = "GS" + std::to_string(effectiveBorder.a);
                                        gsMap[gsName] = gsObj;
                                        cs << "/" << gsName << " gs\n";
                                    }
                                    cs << fmtColor(effectiveBorder) << " RG 1.5 w\n";
                                    if (rounded) {
                                        appendRoundedRectPath(cs, rx, ry, rw, rh, 6.0);
                                        cs << "S\n";
                                    } else {
                                        cs << fmt(rx) << " " << fmt(ry) << " " << fmt(rw) << " " << fmt(rh)
                                           << " re S\n";
                                    }
                                }
                                cs << "Q\n";
                            }

                            cs << "q\n";
                            if (item.color.a < 255) {
                                const int gsObj = getAlphaGs(item.color.a);
                                const std::string gsName = "GS" + std::to_string(item.color.a);
                                gsMap[gsName] = gsObj;
                                cs << "/" << gsName << " gs\n";
                            }
                            cs << fmtColor(item.color) << " rg\n";
                            const ui::PointF p0 = xf.toPdf({item.rect.x + 4, item.rect.y + item.fontSize + 4});
                            const ui::PointF px = xf.toPdf({item.rect.x + 5, item.rect.y + item.fontSize + 4});
                            const ui::PointF py = xf.toPdf({item.rect.x + 4, item.rect.y + item.fontSize + 3});
                            const double ax = px.x - p0.x;
                            const double ay = px.y - p0.y;
                            const double bx = py.x - p0.x;
                            const double by = py.y - p0.y;
                            cs << "BT\n" << (item.bold ? "/FHelvB " : "/FHelv ") << fmt(item.fontSize) << " Tf\n";
                            cs << fmt(ax) << " " << fmt(ay) << " " << fmt(bx) << " " << fmt(by) << " " << fmt(p0.x)
                               << " " << fmt(p0.y) << " Tm\n";
                            cs << fmt(item.fontSize * 1.25) << " TL\n";
                            const auto wrapped = wrapPdfLines(item.text, std::max(10.0, item.rect.width - 8.0),
                                                              item.fontSize);
                            for (size_t li = 0; li < wrapped.size(); ++li) {
                                if (li > 0)
                                    cs << "T*\n";
                                cs << "(" << escapePdfString(wrapped[li]) << ") Tj\n";
                            }
                            cs << "ET\nQ\n";
                        } else if constexpr (std::is_same_v<T, SignatureAnnotation>) {
                            if (item.image.isNull())
                                return;
                            const int w = item.image.width();
                            const int h = item.image.height();
                            std::string rgbData;
                            std::string alphaData;
                            rgbData.resize(size_t(w) * size_t(h) * 3);
                            alphaData.resize(size_t(w) * size_t(h));
                            bool hasAlpha = false;
                            const uint32_t* pixels = item.image.bits();
                            for (int i = 0; i < w * h; ++i) {
                                const uint32_t px = pixels[i];
                                const uint8_t a = uint8_t((px >> 24) & 0xff);
                                const uint8_t r = uint8_t((px >> 16) & 0xff);
                                const uint8_t g = uint8_t((px >> 8) & 0xff);
                                const uint8_t b = uint8_t(px & 0xff);
                                rgbData[size_t(i) * 3 + 0] = char(r);
                                rgbData[size_t(i) * 3 + 1] = char(g);
                                rgbData[size_t(i) * 3 + 2] = char(b);
                                alphaData[size_t(i)] = char(a);
                                if (a < 255)
                                    hasAlpha = true;
                            }
                            int smaskObj = 0;
                            if (hasAlpha) {
                                const std::string compA = flateCompress(alphaData);
                                std::ostringstream sm;
                                sm << "<< /Type /XObject /Subtype /Image /Width " << w << " /Height " << h
                                   << " /ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode /Length "
                                   << compA.size() << " >>\nstream\n"
                                   << compA << "\nendstream";
                                smaskObj = addObj(sm.str());
                            }
                            const std::string compRgb = flateCompress(rgbData);
                            std::ostringstream im;
                            im << "<< /Type /XObject /Subtype /Image /Width " << w << " /Height " << h
                               << " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode /Length "
                               << compRgb.size();
                            if (smaskObj > 0)
                                im << " /SMask " << smaskObj << " 0 R";
                            im << " >>\nstream\n" << compRgb << "\nendstream";
                            const int imgObj = addObj(im.str());
                            const std::string imName = "ImSig" + std::to_string(sigCounter++);
                            xobjects[imName] = imgObj;

                            const ui::RectF r = item.rect;
                            const ui::PointF p0 = xf.toPdf({r.x, r.bottom()});
                            const ui::PointF pX = xf.toPdf({r.right(), r.bottom()});
                            const ui::PointF pY = xf.toPdf({r.x, r.y});
                            cs << "q\n"
                               << fmt(pX.x - p0.x) << " " << fmt(pX.y - p0.y) << " " << fmt(pY.x - p0.x) << " "
                               << fmt(pY.y - p0.y) << " " << fmt(p0.x) << " " << fmt(p0.y) << " cm\n"
                               << "/" << imName << " Do\nQ\n";
                        }
                    },
                    ann->payload);
        }

        const std::string streamStr = cs.str();
        if (streamStr.empty())
            continue;

        const std::string compStream = flateCompress(streamStr);
        std::ostringstream overlay;
        overlay << "<< /Filter /FlateDecode /Length " << compStream.size() << " >>\nstream\n"
                << compStream << "\nendstream";
        const int overlayObj = addObj(overlay.str());

        // Update /Contents
        std::string newContents;
        const auto contentsIt = pageDict.find("Contents");
        if (contentsIt == pageDict.end()) {
            newContents = std::to_string(overlayObj) + " 0 R";
        } else {
            int singleRef = 0;
            if (parseRef(contentsIt->second, singleRef)) {
                newContents = "[ " + std::to_string(singleRef) + " 0 R " + std::to_string(overlayObj) + " 0 R ]";
            } else {
                const auto arr = parseRefArray(contentsIt->second);
                newContents = "[ ";
                for (int r : arr)
                    newContents += std::to_string(r) + " 0 R ";
                newContents += std::to_string(overlayObj) + " 0 R ]";
            }
        }
        pageDict["Contents"] = newContents;

        // Update /Resources (resolving indirect Resources dict if necessary)
        std::map<std::string, std::string> resDict;
        const std::string resAttr = reader.pageAttribute(pageObjNum, "Resources");
        if (!resAttr.empty()) {
            int resRef = 0;
            if (parseRef(resAttr, resRef))
                resDict = reader.objectDict(resRef);
            else
                resDict = parseDict(resAttr, 0);
        }

        auto mergeSubDict = [&](const std::string& key, const std::map<std::string, int>& additions) {
            if (additions.empty())
                return;
            std::map<std::string, std::string> sub;
            if (auto it = resDict.find(key); it != resDict.end()) {
                int ref = 0;
                if (parseRef(it->second, ref))
                    sub = reader.objectDict(ref);
                else
                    sub = parseDict(it->second, 0);
            }
            for (const auto& [name, obj] : additions)
                sub[name] = std::to_string(obj) + " 0 R";
            std::ostringstream ss;
            ss << "<< ";
            for (const auto& [k, v] : sub)
                ss << "/" << k << " " << v << " ";
            ss << ">>";
            resDict[key] = ss.str();
        };

        mergeSubDict("ExtGState", gsMap);
        mergeSubDict("XObject", xobjects);
        std::map<std::string, int> fontAdditions;
        if (usesFont)
            fontAdditions["FHelv"] = helvFontObj;
        if (usesBoldFont)
            fontAdditions["FHelvB"] = helvBoldFontObj;
        mergeSubDict("Font", fontAdditions);

        std::ostringstream resOut;
        resOut << "<< ";
        for (const auto& [k, v] : resDict)
            resOut << "/" << k << " " << v << " ";
        resOut << ">>";
        pageDict["Resources"] = resOut.str();

        std::ostringstream pageOut;
        pageOut << "<< ";
        for (const auto& [k, v] : pageDict)
            pageOut << "/" << k << " " << v << " ";
        pageOut << ">>";
        newObjs.push_back({pageObjNum, pageOut.str()});
    }

    // Build incremental update output.
    std::string out = bytes;
    if (!out.empty() && out.back() != '\n')
        out.push_back('\n');

    struct WrittenObj
    {
        int num;
        size_t offset;
    };
    std::vector<WrittenObj> written;
    written.reserve(newObjs.size() + 1);
    for (const NewObj& obj : newObjs) {
        written.push_back({obj.num, out.size()});
        out += std::to_string(obj.num) + " 0 obj\n" + obj.body + "\nendobj\n";
    }

    const int totalSize = std::max(reader.maxObjNum() + 1, nextObj);
    const size_t xrefPos = out.size();

    if (!reader.usesXRefStream()) {
        // Standard xref table + trailer
        out += "xref\n";
        std::sort(written.begin(), written.end(), [](const WrittenObj& a, const WrittenObj& b) { return a.num < b.num; });
        for (size_t i = 0; i < written.size();) {
            size_t j = i + 1;
            while (j < written.size() && written[j].num == written[j - 1].num + 1)
                ++j;
            out += std::to_string(written[i].num) + " " + std::to_string(j - i) + "\n";
            for (size_t k = i; k < j; ++k) {
                char line[32];
                std::snprintf(line, sizeof(line), "%010zu 00000 n \n", written[k].offset);
                out += line;
            }
            i = j;
        }
        out += "trailer\n<< /Size " + std::to_string(totalSize) + " /Root " + std::to_string(reader.rootObj()) + " 0 R /Prev "
               + std::to_string(reader.lastXRefOffset());
        if (!reader.trailerInfo().empty())
            out += " /Info " + reader.trailerInfo();
        if (!reader.trailerId().empty())
            out += " /ID " + reader.trailerId();
        out += " >>\nstartxref\n" + std::to_string(xrefPos) + "\n%%EOF\n";
    } else {
        // PDF 1.5+ Cross-Reference Stream
        const int xrefObj = nextObj;
        const int finalSize = xrefObj + 1;
        written.push_back({xrefObj, xrefPos});
        std::sort(written.begin(), written.end(), [](const WrittenObj& a, const WrittenObj& b) { return a.num < b.num; });

        std::string xrefRaw;
        std::ostringstream indexStr;
        indexStr << "[ ";
        auto appendEntry = [&](uint8_t type, size_t f1, uint8_t f2) {
            xrefRaw.push_back(char(type));
            for (int shift = 56; shift >= 0; shift -= 8)
                xrefRaw.push_back(char((f1 >> shift) & 0xff));
            xrefRaw.push_back(char(f2));
        };
        for (size_t i = 0; i < written.size();) {
            size_t j = i + 1;
            while (j < written.size() && written[j].num == written[j - 1].num + 1)
                ++j;
            indexStr << written[i].num << " " << (j - i) << " ";
            for (size_t k = i; k < j; ++k)
                appendEntry(1, written[k].offset, 0);
            i = j;
        }
        indexStr << "]";
        const std::string compXRef = flateCompress(xrefRaw);
        std::ostringstream xstm;
        xstm << xrefObj << " 0 obj\n<< /Type /XRef /Size " << finalSize << " /W [1 8 1] /Index " << indexStr.str()
             << " /Root " << reader.rootObj() << " 0 R /Prev " << reader.lastXRefOffset();
        if (!reader.trailerInfo().empty())
            xstm << " /Info " << reader.trailerInfo();
        if (!reader.trailerId().empty())
            xstm << " /ID " << reader.trailerId();
        xstm << " /Filter /FlateDecode /Length " << compXRef.size() << " >>\nstream\n"
             << compXRef << "\nendstream\nendobj\nstartxref\n"
             << xrefPos << "\n%%EOF\n";
        out += xstm.str();
    }

    // Atomic write via temp file in destination directory.
    const std::filesystem::path dest(destPath);
    const std::filesystem::path tmp = dest.parent_path() / (dest.filename().string() + ".tmp.cutefish-preview");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            if (errorMessage)
                *errorMessage = "Could not open destination file for writing.";
            return false;
        }
        f.write(out.data(), std::streamsize(out.size()));
        f.flush();
        if (!f) {
            if (errorMessage)
                *errorMessage = "Failed writing PDF data.";
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, dest, ec);
    if (ec) {
        if (errorMessage)
            *errorMessage = ec.message();
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}
