#include <string.h>
#include <ctype.h>
#include "safety.h"

static const char *blocked_patterns[] = {
    /* destructive filesystem */
    "rm -rf /", "rm -rf /*", "rm -rf ~", "rm -f /",
    "sudo rm",
    /* disk / partition */
    "dd if=", "mkfs", "fdisk", "parted",
    /* system control */
    "shutdown", "reboot", "halt", "poweroff",
    /* fork bomb */
    ":(){",
    /* dangerous permission changes */
    "chmod 777 /", "chown -R root:root /",
    /* device writes */
    "> /dev/sd", "> /dev/nvme",
    /* pipe-to-shell patterns */
    "curl | bash", "curl | sh", "wget | bash", "wget | sh",
    "curl|bash", "curl|sh", "wget|bash", "wget|sh",
    /* etc overwrites */
    "> /etc/", "echo > /etc/",
    /* encoded payloads */
    "base64 -d",
    /* reverse shells */
    "nc -e", "/bin/sh -i", "/bin/bash -i",
    /* eval-exec one-liners */
    "python -c", "python3 -c", "perl -e", "ruby -e",
    "node -e", "php -r",
    NULL
};

int safety_check(const char *cmd) {
    if (!cmd || !*cmd) return 0;

    char lower[2048];
    size_t i;
    for (i = 0; cmd[i] && i < sizeof(lower) - 1; i++)
        lower[i] = tolower((unsigned char)cmd[i]);
    lower[i] = '\0';

    for (int j = 0; blocked_patterns[j]; j++) {
        if (strstr(lower, blocked_patterns[j])) return 0;
    }
    return 1;
}
