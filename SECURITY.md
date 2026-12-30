# Protecting installation data

Use the controller on an isolated, trusted network. The dashboard uses HTTP and controls physical equipment. Keep its ports off the public internet. For remote operation, use a private VPN with access limited to the people authorized to operate the equipment.

## Before sharing a report

Include the Solstice version, board model, connection type, the action you took and the message that appeared. Reproduce display issues using the offline preview when possible.

Keep the following information private.

- Network names, passwords, VPN profiles, addresses and router exports
- Bluetooth addresses, device serials, pairing codes and Instant Readout keys
- Controller settings files, management keys and dashboard signing keys
- Raw logs, card backups, location data and photographs that identify your installation

Report a security issue privately to the maintainer. Avoid posting credentials or private captures in public issues. If a credential is disclosed, change it at the issuing device or service. Removing a file from the current branch does not remove earlier copies.

## Release checks

Check the file hashes in **SHA256SUMS.txt** against your downloads. The Windows executable is unsigned. Install only from a source you trust. Before publishing changes, review the complete tracked file list and history and scan the unpacked release files. Ignore rules apply to new untracked files only.
