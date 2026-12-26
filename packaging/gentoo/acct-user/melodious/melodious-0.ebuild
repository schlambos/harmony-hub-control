# Copyright 2026 Nick Andrade
# Distributed under the terms of the GNU General Public License v2

EAPI=8

inherit acct-user

DESCRIPTION="User for the app-misc/melodious web gateway"
# Overlay: allocate the UID dynamically.
ACCT_USER_ID=-1
ACCT_USER_GROUPS=( melodious )
# The gateway keeps no state, so the user has no home directory.

acct-user_add_deps
