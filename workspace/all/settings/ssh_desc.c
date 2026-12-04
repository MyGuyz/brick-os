/*
 * ssh_desc.c - Formatter for the Developer page's "Enable SSH / SFTP" hint.
 *
 * Kept free of SDL/api.h so it can be unit-tested on the host
 * (see tests/test_ssh_desc.c).
 */

#include "ssh_desc.h"

#include <stdio.h>

// Brick OS: the UI language table (common/i18n.c); the host tests link no table, so this weak one passes English.
__attribute__((weak)) const char* I18N_text(const char* s) {
	return s;
}

int dev_format_ssh_desc(char* buf, size_t len, int running, int no_password, const char* ip) {
	if (!buf || len == 0)
		return -1;

	int has_ip = (ip && ip[0] != '\0');

	if (!running)
		return snprintf(buf, len, "%s", I18N_text("Start SSH/SFTP server for remote access and file transfer."));

	if (has_ip) {
		if (no_password)
			return snprintf(buf, len, I18N_text("SSH/SFTP active. root@%s  No password"), ip);
		return snprintf(buf, len, I18N_text("SSH/SFTP active. root@%s  Password: tina"), ip);
	}

	if (no_password)
		return snprintf(buf, len, "%s", I18N_text("SSH/SFTP active. Login: root, no password (no network)"));
	return snprintf(buf, len, "%s", I18N_text("SSH/SFTP active. Login: root / tina (no network)"));
}
