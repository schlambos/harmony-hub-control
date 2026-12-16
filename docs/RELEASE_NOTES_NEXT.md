# Changes since 2.6.0-rc3

Collected here for the next release notes.

- The Companion's + and − keys work again (#618, broken in 2.6.0-rc4): a reload the hub asks for after saving buttons went out in a form that skipped the engine loading step the home-key handling rides on, so + and − did nothing while the light and plug buttons themselves kept working. The leftover-binding clearing from #599 is unchanged.

- A hub that cannot finish loading a saved change no longer answers "try again in a minute" for ever. The hub now waits 90 seconds for the load and then gives it 3 more minutes to finish; after that every save gives one clear answer, that nothing was saved and the hub must be restarted, and the editors show it next to Save and keep the edits. The Backup view's readiness check gives the same answer instead of saying the hub is ready while the load is still running. (Measured on a 32 MB hub with a large restore or save.)
- Sequences show as themselves everywhere a key's assignment is listed (#547, #548, #542): the Advanced Editor names a sequence press, long press or double press by the sequence's name and offers every sequence and device command to reassign it to; the On-screen buttons page lists a key's press, hold and double press together (a key with only a hold no longer reads as unassigned, and changing its press keeps its hold); and the app's remote view lights a key that has any action, including one that only runs a sequence on a press or a hold. The Android remote view does the same for hold-only keys.
- Long names are no longer cut off in the Advanced Editor or the button lists (#546): activity names and key assignments wrap onto the next line, and a long assignment is also written out in full under its field.
- Saving a device's remote screen rows, keys or screen (#310) shows "Saving…" (with the engine-reload note) until the hub answers, about 20 seconds, instead of looking idle.
