# A thumb keyboard for the Disc

**Design proposal · Emilio Flores · 3 December 2026**

[View the search and spelling study in Dark Mode and Light Mode](02_keyboard_study.html). The eight drawings show a proposed interaction with an illustrative library.

## Start with the song

A listener holds the 65 mm player in the right hand and can reach across its 55 mm display with the right thumb. Search accounts for about nine out of ten keyboard uses. Usually the listener knows the first three to five letters of a track or artist. For that task, make a letter group a complete keystroke. The listener can recognize the intended name among library matches before resolving each letter individually.

Keep the existing eight alphabetical groups. Spread them along the lower half of the face, from ABC at the left to WXYZ at the right, with upright labels. The upper half belongs to the text and the current match. At a radius of 140 px each group is about 55 px wide along its arc, or 8.4 mm. Its 65 px depth is about 10 mm. The narrower inner edge is about 6.5 mm across. Those dimensions are starting points for a thumb test.

## Three taps to Radiohead

1. Tap **PQRS** for R, **ABC** for A and **DEF** for D. Each release adds one group. The query reads “PQRS · ABC · DEF”. It never prints a guessed spelling as if the listener entered it. For a longer query the strip scrolls to keep the latest complete group visible.
2. Match groups against consecutive letters at the beginning of a track or artist name, ignoring case. “Radiohead” qualifies, as does “Sad…” if present. Rank matching names by their displayed spelling with a stable tie break for duplicate titles. The top card shows the original spelling and enough context to distinguish an artist from a track. Pin the card from touch-down to release so a delayed update cannot change the selected destination.
3. Tap the card to open the track or artist, or tap **All** to browse matching entries. Returning restores the same query. An empty query shows a typing prompt. Zero matches shows “No matches” and leaves Delete and Spell available.
4. On the rim, touch-down highlights the group and pulls it inward 8 px. Sliding around the rim revises the group. Release in a sector commits once. Release in the center or outside the ring cancels. Delete removes one group per tap. Two consecutive taps on the same sector count as two positions, so repeated letters need no waiting.

**Spell** opens literal search for collisions, punctuation, spaces and numbers. On entry, preserve the grouped query separately and start an empty literal field, so no ambiguous group is converted into a guessed character. Back restores the grouped search. Literal results update after each committed character. Group searches with many collisions are the main risk of this proposal.

## Exact text across DialOS

Track metadata, playlist names, Wi-Fi fields and Bluetooth text prompts open directly in spelling mode. A numeric Bluetooth prompt starts on the digit page. The caller supplies the initial value, title, length limit and submit action. Search opens a result, Save returns edited text, and Join submits Wi-Fi credentials. Back discards draft edits and returns to the caller.

Tap DEF and three large letter keys occupy the readout beneath the field. Tap the intended letter to commit it and return to the groups. A four-letter group uses four keys in the same row. While the group is open, touching a letter previews it above the finger. Sliding to another key revises the preview. Lifting outside the row cancels the letter. No timing or hold is required. In this mode the upper readout normally carries the field and the caller action. The center carries Shift, Space, Delete and the page selector. The letter row temporarily takes priority over the caller action.

Reuse the existing ABC, number and symbol layouts for all 95 printable ASCII characters. Shift applies to the next letter; a second tap locks uppercase and another restores lowercase. Space inserts one literal space. Tap the field to place the caret, keep it in view as long text scrolls, and delete immediately before it. At the field limit keep the draft intact and show the limit. Preserve existing artist spelling on display. Additional writing systems are a later design effort.

Passwords open masked. The keyboard offers no library matches in a secret field and writes no credentials, query text or key traces to logs. Historical discovery, pairing and metadata storage remain responsibilities of their respective screens.

## Why this shape

- **Reference 09, optical disc.** The arc groups characters into one readable instrument. Its divisions are actual touch boundaries. The labels stay horizontal so reading the far side takes no wrist rotation.
- **Reference 02, stepped planes, and the manifesto’s Home transition.** The touched sector keeps its silhouette as it shifts inward. A listener who missed the motion can still read the selected group above the thumb.
- **References 04 and 13, signal plates and mixer controls.** The face stays quiet until touch. The active sector takes the signal color. Its displacement and echoed label identify it in both modes. Light Mode uses dark lettering on the orange control.
- **Reference 15, 00:12–00:39, and the manifesto’s Boot sequence.** Keep a stable visual destination throughout the gesture. Here that destination is the result card. Only the pressed sector and the committed text need motion.

The existing Dial Iris already supplies the groups, page maps and an exact-letter chooser in the keyboard controller. The lower arc, one-tap grouped search and result card are proposed changes. QWERTY gives familiar letter positions and exact entry in one tap, but a ten-letter row through the widest chord allows at most 5.5 mm per key. Exact Dial Iris entry avoids ambiguity at the cost of selecting a letter after each group. Both make useful comparisons.

## What the physical study must settle

On stock V2.57 hardware, use the same library and right-hand grip for the proposed layout and the current Dial Iris. Try three- and five-letter prefixes, a collision, a doubled letter, and an absent artist. Record elapsed time to the intended result, wrong sectors, corrections and whether the thumb hides the card. Then correct a character inside a playlist name and enter a disposable mixed-case password with punctuation. Check both appearances at the measured 55 mm diameter. If collisions or scanning the arc erase the time saved, keep exact search as the default. This document records a design hypothesis. Hardware performance and typing accuracy still require measurement.
