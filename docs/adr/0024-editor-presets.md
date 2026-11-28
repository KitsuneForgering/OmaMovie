# ADR-0024 — Shortcut and panel-layout presets for people coming from other editors

**Status:** Accepted 2026-11-28 (nothing implemented yet).

## Context

People who know another editor bring its key habits and expect the familiar panels in familiar
places. The targets are Premiere Pro, DaVinci Resolve, iMovie, Final Cut Pro and OmaMovie's own
arrangement. The project guide takes ideas from other editors without copying their interfaces.

Today the defaults already follow the iMovie/Final Cut convention
([UI design §8.1](../ui-design-8-1.md)). `ActionRegistry` gives every action a stable id, saves
overrides to `shortcuts.ini` and refuses a duplicate sequence. `Main.qml` fixes panel positions
with anchors, and the adjustment drawers live inside the viewer column. The source viewer is a
band in the preview panel, not a second monitor.

## Decision

- Two independent settings: **shortcut preset** and **panel layout**. Neither changes colours,
  icons, wording or editing behaviour, which stay OmaMovie's.
- A preset is data: action id → sequence. Effective keys are OmaMovie default, then preset,
  then the person's own override. Reset returns to the active preset. An action a preset does
  not name keeps its OmaMovie key unless the preset gave that key to another action.
- An override that takes a key from the active preset wins, and the preset's action is left
  without a shortcut and shown as such.
- Every preset passes the same conflict check as the defaults. OmaMovie never uses `SUPER`.
- Each sequence and panel arrangement is checked against the other program's own documentation,
  with source and date recorded. Features OmaMovie lacks get no placeholder.
- Presets are named for what they ease ("Premiere Pro-style shortcuts") and claim no
  compatibility.
- A layout says where the library, viewer, inspector and timeline go. It does not skin them.
- In the compact (narrow window) mode all layouts use the one compact arrangement.

## Order of work

1. Premiere Pro shortcut preset, which proves layering, persistence and conflicts.
2. Separate each panel from its position in `Main.qml`, with no visible change.
3. A side inspector as the first alternative layout (Final Cut Pro and Resolve have one).
4. The Premiere Pro arrangement (library beside the timeline).
5. Separate source and program monitors only if still wanted. It may need two pictures decoded
   and shown at once, so it needs its own measurement first.

Further shortcut presets are added after step 1, one at a time.

## Alternatives

- **Replicate each editor's whole interface:** rejected. It contradicts the project guide,
  multiplies what has to be tested and promises behaviour OmaMovie does not have.
- **Named workspaces of our own ("Simple", "Detailed")** without reference to other editors:
  avoids the expectation problem but does not help someone find the habits they bring.
- **Only manual remapping:** already available; it leaves each person to rebuild a table.

## Consequences

- GUI smoke, text scales and keyboard access must be checked per layout, so layouts are added
  only as they can be tested.
- Tips, the welcome tour and the docs must show the active keys and not assume the defaults or
  positions.
- Legal exposure of imitating a product's arrangement has not been researched.
