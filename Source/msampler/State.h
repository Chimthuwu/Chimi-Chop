#pragma once

#include <juce_data_structures/juce_data_structures.h>

#include "msampler/Types.h"

// The multisampler's part of a saved project: one element beside the chopper's, with a text
// attribute per section.
//
//   <Multisampler format="1" engine="chopper" instrument=".." assets=".." groups=".." zones=".."/>
//
// A section is "count;record;record...", a record is comma-separated fields in a fixed order. Every
// number is a whole one (decimals are stored as steps, see Types.h), so neither the locale nor the
// platform matters. Names and paths are base64url: JUCE writes each character beyond ASCII as an XML
// entity, and the project loader only accepts so many. Fields are only ever added at the end of a
// record, with a new format number.
namespace chop::ms
{
constexpr int kStateFormat = 1;
// The project loader refuses a project over 256 KB outright, the chopper's part included.
constexpr int kStateQuota = 208 * 1024;
extern const juce::Identifier kStateTag;

enum class Engine { Chopper, Multisampler };

// The state in at most `quota` bytes of text. If paths don't fit, the longest are left out, those
// with a library copy first (they can be found again by content). Their number goes to `pathsLeftOut`.
juce::ValueTree encodeState (const Model&, Engine, int quota = kStateQuota, int* pathsLeftOut = nullptr);

enum class StateResult
{
    None,      // the project has no multisampler
    Ok,
    Malformed, // nothing was taken from it
    Newer      // written by a later version in a format this one doesn't know
};

// Untrusted: every count and field is checked, and counts are checked before anything is allocated.
// `model` and `engine` are only written when the result is Ok. Records that contradict each other are
// repaired (a repeated ID dropped, a missing reference cleared) and described in `notes`.
StateResult decodeState (const juce::ValueTree&, Model& model, Engine& engine, juce::StringArray& notes);

// A state this version can't use, reduced to what may safely be saved back unchanged; invalid if that
// isn't possible.
juce::ValueTree preservableState (const juce::ValueTree&);
int stateTextSize (const juce::ValueTree&);
} // namespace chop::ms
