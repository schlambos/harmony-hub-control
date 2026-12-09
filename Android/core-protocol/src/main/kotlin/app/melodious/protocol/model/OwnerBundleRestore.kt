package app.melodious.protocol.model

/**
 * What the hub did with a restored backup (`POST /api/import?target=bundle`).
 *
 * [source] is `same-hub`, `other-hub`, or `unknown` (an older backup that doesn't say which
 * hub it came from). [restored] and [skipped] are the hub's own one-line descriptions, ready to
 * show; [skipped] says why, for example Bluetooth pairings from another hub.
 */
data class OwnerBundleRestoreResult(
    val message: String,
    val source: String,
    val restored: List<String>,
    val skipped: List<String>,
    val rebootRecommended: Boolean,
)
