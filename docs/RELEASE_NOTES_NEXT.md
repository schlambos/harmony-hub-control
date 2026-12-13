# Changes since 2.6.0-rc3

Collected here for the next release notes.

- Sequences show as themselves everywhere a key's assignment is listed (#547, #548, #542): the Advanced Editor names a sequence press, long press or double press by the sequence's name and offers every sequence and device command to reassign it to; the On-screen buttons page lists a key's press, hold and double press together (a key with only a hold no longer reads as unassigned, and changing its press keeps its hold); and the app's remote view lights a key that has any action, including one that only runs a sequence on a press or a hold. The Android remote view does the same for hold-only keys.
- Long names are no longer cut off in the Advanced Editor or the button lists (#546): activity names and key assignments wrap onto the next line, and a long assignment is also written out in full under its field.
- Saving a device's remote screen rows, keys or screen (#310) shows "Saving…" (with the engine-reload note) until the hub answers, about 20 seconds, instead of looking idle.
