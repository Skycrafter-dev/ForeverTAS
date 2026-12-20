#pragma once
// Frame matcher: spoken request -> one catalog command phrase, or nothing.
//
// The words are normalized, the arguments (numbers, times, ordinals, names)
// are taken out as typed slots, the remaining words are tagged with concepts
// from a lexicon, and every command's frame says which concepts it needs and
// which it allows. A frame matches only when every content word is explained
// by the frame: an unknown word, an unsupported condition or an extra request
// means no action. When different commands match equally, nothing runs and the
// caller asks which one was meant. The result is the command's catalog phrase
// with the spoken arguments filled in; the authoritative grammar parses it.
//
// Data: src/app/voice_frames/*.inc (one file per command family), format in
// src/app/voice_frames/README.md.
#include <QString>
#include <QStringList>

namespace forevertas::language {

struct FrameMatch {
    QString canonical;     // the command phrase to parse, empty if none
    QStringList competing; // two or more different phrases: ask, run nothing
    QString id;            // the matched frame's catalog id (diagnostics)
};

FrameMatch MatchFrames(const QString &spoken);

// The matcher's normalization: lower case, spoken numbers as digits ("twelve
// point five" -> 12.5, "half a second" -> 0.5 seconds), contractions expanded,
// ordinal words as ordinals, punctuation dropped (a decimal point stays) or,
// with keepPunctuation, kept as tokens of their own (" , ", " . ").
QString PrepareSpoken(const QString &spoken, bool keepPunctuation = false);

// Discourse around a request removed: leading interjections, speaker frames
// ("Coach says:"), uncertainty prefaces ("I'm not sure what it's called, but"),
// leading context clauses ("While I have the editor up, ...") and trailing
// reason sentences ("...? I'm lining up the next attempt."). A removed piece
// never holds a number, a retraction or a condition on the request.
QString StripDiscourse(const QString &spoken);

// For tests and tools: the normalized text and its tags, e.g.
// "show(show) inputs(N_INPUTS) #t0=5000ms".
QString ExplainFrames(const QString &spoken);

// For the lexicon lint: the chosen phrase spans, "tag/tag=words|...".
QString SpansFrames(const QString &spoken);

}  // namespace forevertas::language
