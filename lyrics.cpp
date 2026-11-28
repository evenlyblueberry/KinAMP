#include "lyrics.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <vector>

namespace {

bool is_regular_file(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    return S_ISREG(st.st_mode);
}

void append_utf8(std::string* out, uint32_t cp) {
    if (cp <= 0x7F) {
        out->push_back((char)cp);
    } else if (cp <= 0x7FF) {
        out->push_back((char)(0xC0 | (cp >> 6)));
        out->push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out->push_back((char)(0xE0 | (cp >> 12)));
        out->push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out->push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out->push_back((char)(0xF0 | (cp >> 18)));
        out->push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out->push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out->push_back((char)(0x80 | (cp & 0x3F)));
    }
}

std::string decode_bom_and_normalize_newlines(const std::string& raw) {
    std::string utf8;
    const std::string* src = &raw;
    size_t start = 0;

    if (raw.size() >= 2 &&
        (((unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) ||
         ((unsigned char)raw[0] == 0xFE && (unsigned char)raw[1] == 0xFF))) {
        bool little_endian = ((unsigned char)raw[0] == 0xFF);
        utf8.reserve(raw.size());
        for (size_t i = 2; i + 1 < raw.size(); i += 2) {
            uint16_t b0 = (unsigned char)raw[i];
            uint16_t b1 = (unsigned char)raw[i + 1];
            uint16_t u1 = little_endian ? (b0 | (b1 << 8)) : ((b0 << 8) | b1);
            if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                if (i + 3 < raw.size()) {
                    uint16_t b2 = (unsigned char)raw[i + 2];
                    uint16_t b3 = (unsigned char)raw[i + 3];
                    uint16_t u2 = little_endian ? (b2 | (b3 << 8)) : ((b2 << 8) | b3);
                    if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                        uint32_t cp = 0x10000u + (((uint32_t)(u1 - 0xD800) << 10) | (uint32_t)(u2 - 0xDC00));
                        append_utf8(&utf8, cp);
                        i += 2;
                    }
                }
            } else if (u1 < 0xDC00 || u1 > 0xDFFF) {
                append_utf8(&utf8, u1);
            }
        }
        src = &utf8;
    } else if (raw.size() >= 3 &&
               (unsigned char)raw[0] == 0xEF &&
               (unsigned char)raw[1] == 0xBB &&
               (unsigned char)raw[2] == 0xBF) {
        start = 3;
    }

    std::string out;
    out.reserve(src->size() - start);
    for (size_t i = start; i < src->size(); ++i) {
        if ((*src)[i] == '\r') {
            if (i + 1 < src->size() && (*src)[i + 1] == '\n') {
                continue;
            }
            out.push_back('\n');
        } else {
            out.push_back((*src)[i]);
        }
    }
    return out;
}

std::string trim_spaces(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
    return s.substr(b, e - b);
}

int64_t scale_frac_to_ms(int frac, int digits) {
    if (digits == 1) return (int64_t)frac * 100;
    if (digits == 2) return (int64_t)frac * 10;
    if (digits == 3) return (int64_t)frac;
    while (digits > 3) {
        frac /= 10;
        --digits;
    }
    return frac;
}

// Parses a timestamp inside brackets, e.g. "01:23", "01:23.45", "01:23:45",
// "01:23.456", or "1:02:03.40". Returns true and sets milliseconds if valid.
bool parse_timestamp_inner(const std::string& inner, int64_t* out_ms) {
    size_t pos = 0;
    auto read_uint = [&](int* val, int* digits) -> bool {
        if (pos >= inner.size() || !std::isdigit((unsigned char)inner[pos])) return false;
        int v = 0;
        int d = 0;
        while (pos < inner.size() && std::isdigit((unsigned char)inner[pos])) {
            v = v * 10 + (inner[pos] - '0');
            ++pos;
            ++d;
            if (d > 6) return false;
        }
        *val = v;
        *digits = d;
        return true;
    };

    int first = 0, first_d = 0;
    if (!read_uint(&first, &first_d)) return false;
    if (pos >= inner.size() || inner[pos] != ':') return false;
    ++pos;

    int second = 0, second_d = 0;
    if (!read_uint(&second, &second_d)) return false;

    int64_t total_sec = 0;
    int64_t ms = 0;
    if (pos < inner.size() && inner[pos] == ':') {
        ++pos;
        int third = 0, third_d = 0;
        if (!read_uint(&third, &third_d)) return false;
        if (pos < inner.size() && inner[pos] == '.') {
            // hh:mm:ss.frac
            total_sec = (int64_t)first * 3600 + (int64_t)second * 60 + third;
            ++pos;
            int frac = 0, frac_d = 0;
            if (!read_uint(&frac, &frac_d)) return false;
            ms = scale_frac_to_ms(frac, frac_d);
        } else {
            // mm:ss:cc (colon-separated centiseconds/milliseconds, standard in LRC)
            total_sec = (int64_t)first * 60 + second;
            ms = scale_frac_to_ms(third, third_d);
        }
    } else {
        total_sec = (int64_t)first * 60 + second;
        if (pos < inner.size()) {
            if (inner[pos] != '.') return false;
            ++pos;
            int frac = 0, frac_d = 0;
            if (!read_uint(&frac, &frac_d)) return false;
            ms = scale_frac_to_ms(frac, frac_d);
        }
    }

    if (pos != inner.size()) return false;
    *out_ms = total_sec * 1000 + ms;
    return true;
}

// Strips inline enhanced-LRC tags like <00:12.34> or [00:12.34] from lyric text.
std::string strip_inline_timestamps(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '<' || text[i] == '[') {
            char closer = (text[i] == '<') ? '>' : ']';
            size_t close = text.find(closer, i + 1);
            if (close != std::string::npos) {
                int64_t dummy = 0;
                if (parse_timestamp_inner(text.substr(i + 1, close - i - 1), &dummy)) {
                    i = close + 1;
                    bool had_space_before =
                        (!out.empty() && (out[out.size() - 1] == ' ' || out[out.size() - 1] == '\t'));
                    bool had_space_after = false;
                    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) {
                        had_space_after = true;
                        ++i;
                    }
                    if (had_space_before) {
                        while (!out.empty() && (out[out.size() - 1] == ' ' || out[out.size() - 1] == '\t')) {
                            out.erase(out.size() - 1);
                        }
                    }
                    if (!out.empty() && (had_space_before || had_space_after) && i < text.size()) {
                        out.push_back(' ');
                    }
                    continue;
                }
            }
        }
        out.push_back(text[i]);
        ++i;
    }
    return trim_spaces(out);
}

bool equals_ignore_case(const std::string& a, const char* b) {
    size_t i = 0;
    while (i < a.size() && b[i] != '\0') {
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
        ++i;
    }
    return i == a.size() && b[i] == '\0';
}

// True when `inner` is a standard LRC metadata tag such as "ti:Title", "ar:Artist",
// "offset:+500", "id:...", etc. Avoids stripping lyric markers like "[Chorus: x2]".
bool is_metadata_tag_inner(const std::string& inner) {
    size_t colon = inner.find(':');
    if (colon == std::string::npos || colon == 0) return false;
    std::string key = inner.substr(0, colon);
    const char* known_keys[] = {
        "ti", "ar", "al", "au", "by", "offset", "re", "ve",
        "length", "la", "tool", "id", "id3", "lyricist"
    };
    for (size_t i = 0; i < sizeof(known_keys) / sizeof(known_keys[0]); ++i) {
        if (equals_ignore_case(key, known_keys[i])) return true;
    }
    return false;
}

struct TimedLine {
    int64_t ms;
    size_t order;
    bool is_timed;
    std::string text;
};

static bool timed_line_less(const TimedLine& a, const TimedLine& b) {
    if (a.ms != b.ms) return a.ms < b.ms;
    return a.order < b.order;
}

bool should_collapse_duplicated_pairs(const std::vector<std::string>& lines) {
    const size_t npos = static_cast<size_t>(-1);
    size_t non_empty_count = 0;
    size_t matched_pairs = 0;
    std::string distinct_samples[3];
    size_t distinct_count = 0;
    size_t prev_idx = npos;

    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].empty()) continue;
        ++non_empty_count;
        if (prev_idx != npos && lines[i] == lines[prev_idx]) {
            ++matched_pairs;
            if (distinct_count < 3) {
                bool seen = false;
                for (size_t k = 0; k < distinct_count; ++k) {
                    if (distinct_samples[k] == lines[i]) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    distinct_samples[distinct_count++] = lines[i];
                }
            }
            prev_idx = npos;
        } else {
            prev_idx = i;
        }
    }

    return non_empty_count >= 6 && matched_pairs >= 3 && distinct_count >= 3 &&
           matched_pairs * 2 * 5 >= non_empty_count * 4;
}

std::string join_clean_lines(const std::vector<std::string>& lines) {
    bool collapse_pairs = should_collapse_duplicated_pairs(lines);
    const size_t npos = static_cast<size_t>(-1);
    size_t prev_non_empty = npos;

    size_t start = 0;
    size_t end = lines.size();
    while (start < end && lines[start].empty()) ++start;
    while (end > start && lines[end - 1].empty()) --end;

    std::string result;
    bool prev_empty = false;
    for (size_t i = start; i < end; ++i) {
        if (lines[i].empty()) {
            if (!prev_empty) {
                result.push_back('\n');
                prev_empty = true;
            }
        } else {
            if (collapse_pairs && prev_non_empty != npos && lines[i] == lines[prev_non_empty]) {
                prev_non_empty = npos;
                continue;
            }
            if (!result.empty()) result.push_back('\n');
            result += lines[i];
            prev_empty = false;
            prev_non_empty = i;
        }
    }
    return result;
}

} // namespace

std::string find_lrc_for_audio(const std::string& audio_path) {
    if (audio_path.empty()) return "";

    size_t slash = audio_path.find_last_of('/');
    size_t dot = audio_path.find_last_of('.');
    std::string stem = (dot != std::string::npos && (slash == std::string::npos || dot > slash))
        ? audio_path.substr(0, dot)
        : audio_path;

    const char* exts[] = { ".lrc", ".LRC", ".Lrc" };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); ++i) {
        std::string candidate = stem + exts[i];
        if (is_regular_file(candidate)) return candidate;
    }
    return "";
}

std::string parse_lrc_content(const std::string& raw) {
    std::string normalized = decode_bom_and_normalize_newlines(raw);
    std::istringstream stream(normalized);
    std::string line;

    std::vector<TimedLine> entries;
    int64_t last_ms = -1;
    bool saw_timed = false;

    while (std::getline(stream, line)) {
        std::string cur = trim_spaces(line);
        if (cur.empty()) {
            TimedLine blank;
            blank.ms = last_ms;
            blank.order = entries.size();
            blank.is_timed = false;
            entries.push_back(blank);
            continue;
        }

        std::vector<int64_t> line_timestamps;
        bool saw_metadata_only = false;
        size_t pos = 0;

        while (pos < cur.size() && cur[pos] == '[') {
            size_t close = cur.find(']', pos + 1);
            if (close == std::string::npos) break;

            std::string inner = cur.substr(pos + 1, close - pos - 1);
            int64_t ts_ms = 0;
            if (parse_timestamp_inner(inner, &ts_ms)) {
                line_timestamps.push_back(ts_ms);
                pos = close + 1;
                while (pos < cur.size() && (cur[pos] == ' ' || cur[pos] == '\t')) ++pos;
            } else if (is_metadata_tag_inner(inner)) {
                saw_metadata_only = true;
                pos = close + 1;
                while (pos < cur.size() && (cur[pos] == ' ' || cur[pos] == '\t')) ++pos;
            } else {
                break;
            }
        }

        std::string body = strip_inline_timestamps(cur.substr(pos));

        if (saw_metadata_only && line_timestamps.empty() && body.empty()) {
            continue;
        }

        if (!line_timestamps.empty()) {
            saw_timed = true;
            for (size_t i = 0; i < line_timestamps.size(); ++i) {
                TimedLine entry;
                entry.ms = line_timestamps[i];
                entry.order = entries.size();
                entry.is_timed = true;
                entry.text = body;
                entries.push_back(entry);
            }
            last_ms = line_timestamps[0];
        } else {
            TimedLine entry;
            entry.ms = last_ms;
            entry.order = entries.size();
            entry.is_timed = false;
            entry.text = body;
            entries.push_back(entry);
        }
    }

    if (saw_timed) {
        std::sort(entries.begin(), entries.end(), timed_line_less);
    }

    std::vector<std::string> out_lines;
    int64_t prev_ms = 0;
    bool prev_is_timed = false;
    for (size_t i = 0; i < entries.size(); ++i) {
        // Collapse duplicate timed lines emitted at the same (or near-same) timestamp,
        // e.g. line-synced + word-synced tracks or dual-block LRC files.
        if (prev_is_timed && entries[i].is_timed && !entries[i].text.empty() &&
            entries[i].text == out_lines.back() &&
            entries[i].ms - prev_ms <= 50) {
            continue;
        }
        out_lines.push_back(entries[i].text);
        if (entries[i].is_timed) {
            prev_ms = entries[i].ms;
            prev_is_timed = true;
        } else if (!entries[i].text.empty()) {
            prev_is_timed = false;
        }
    }
    return join_clean_lines(out_lines);
}

bool load_lrc_lyrics(const std::string& audio_path,
                     std::string* out_lyrics,
                     std::string* out_lrc_path) {
    std::string lrc_path = find_lrc_for_audio(audio_path);
    if (lrc_path.empty()) return false;

    std::ifstream infile(lrc_path.c_str(), std::ios::binary);
    if (!infile.is_open()) return false;

    std::ostringstream ss;
    ss << infile.rdbuf();
    if (out_lrc_path) *out_lrc_path = lrc_path;
    if (out_lyrics) *out_lyrics = parse_lrc_content(ss.str());
    return true;
}
