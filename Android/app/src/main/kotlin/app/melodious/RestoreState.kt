package app.melodious

import app.melodious.protocol.model.HubRestoreSupport
import app.melodious.protocol.model.OwnerBundlePlan
import app.melodious.protocol.model.OwnerBundleRestore
import app.melodious.protocol.model.OwnerBundleRestoreResult

/**
 * Settings › Back up and restore. [support] is null until the hub has said what it offers;
 * [bundle] is the picked backup's text, kept only while the screen is open.
 */
data class RestoreUiState(
    val support: HubRestoreSupport? = null,
    val fileName: String = "",
    val bundle: String? = null,
    /** Why the picked file can't be restored (not a backup, too large, unreadable). */
    val fileProblem: String? = null,
    /** "Also bring the Logitech account files": off unless the user turns it on. */
    val accounts: Boolean = false,
    val devicesOnly: Boolean = false,
    val busy: Boolean = false,
    /** Why the hub refused the restore, in its own words where it gave any. */
    val error: String? = null,
    val result: OwnerBundleRestoreResult? = null,
    val savingBackup: Boolean = false,
) {
    /** What the restore will do on this hub; null with no usable file picked. */
    val plan: OwnerBundlePlan?
        get() = bundle?.takeIf { fileProblem == null }?.let {
            OwnerBundleRestore.describe(it, support?.hubId.orEmpty(), accounts, devicesOnly)
        }

    /** The account option is offered only for another hub's backup that carries the files. */
    val offersAccounts: Boolean get() = plan?.offersAccounts(devicesOnly) == true

    /** What is really sent: the option counts only while it is offered. */
    val sendAccounts: Boolean get() = accounts && offersAccounts

    /** A hub that has answered and takes no raw restore can't be restored from the app. */
    val hubTooOld: Boolean get() = support?.rawImport == false

    val canRestore: Boolean get() = plan != null && !busy && support?.rawImport == true
}
