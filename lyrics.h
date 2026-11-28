#ifndef LYRICS_H
#define LYRICS_H

#include <string>

// Finds a sidecar .lrc file alongside `audio_path` (same directory and base
// filename, checking .lrc, .LRC, and .Lrc). Returns an empty string if none
// exists.
std::string find_lrc_for_audio(const std::string& audio_path);

// Parses raw .lrc text into plain, readable lyrics with timestamps, metadata
// tags ([ti:...], [ar:...], etc.), and inline word timings (<mm:ss.xx>) removed.
std::string parse_lrc_content(const std::string& raw);

// Loads and parses the sidecar .lrc file for `audio_path`.
// Returns true if a .lrc file was found and opened (even if empty after
// stripping tags), setting `out_lyrics` and `out_lrc_path` when non-null.
bool load_lrc_lyrics(const std::string& audio_path,
                     std::string* out_lyrics,
                     std::string* out_lrc_path = NULL);

#endif // LYRICS_H
