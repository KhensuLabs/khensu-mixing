// desktop-app/Source/session/RenderNaming.h
// The short form of a finding id used in a fix render's file name and
// description ("song_fix_true_peak_<stamp>.wav"). AUD-UI-003: the id used to
// be cut at 8 characters, mid-word ("_fix_true_pea_").
#pragma once
#include <JuceHeader.h>

namespace khensu::render_naming {

/// The id's leading whole words (split on '_'), at most `maxChars` long. A
/// first word longer than that is cut, since there is no boundary to keep.
inline juce::String idToken(const juce::String& id, int maxChars = 16)
{
    if (id.length() <= maxChars) return id;
    if (id[maxChars] == '_') return id.substring(0, maxChars);
    const int cut = id.substring(0, maxChars).lastIndexOfChar('_');
    return cut > 0 ? id.substring(0, cut) : id.substring(0, maxChars);
}

} // namespace khensu::render_naming
