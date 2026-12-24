/*
 * The public key of the release signature: the "RW..." line of a minisign key.
 *
 * This is the one place for it. "Install now" of the update notice exists only while a key stands here, and the app
 * installs a release only when its SHA256SUMS carries a valid signature of this key (SHA256SUMS.minisig). While the
 * string is empty the notice names the release page, as before.
 *
 * Once, by the owner: python tools/minisign.py keygen SHRUGTV_MINISIGN_KEY keeps the secret key and prints this line.
 * tools/publish.py signs every release with that secret key and stops when it does not belong to the key below.
 * After a change of the key, apps with the old one refuse the new releases: their users install once by hand.
 */
#ifndef SHRUG_UPDATE_KEY_H
#define SHRUG_UPDATE_KEY_H

#define UPDATE_PUBKEY "RWQwBWlPQJilYx/T3BmrP5/2bTFy0CiO0RpR2nnCWueAQ3s5M5g3fEq2"

#endif
