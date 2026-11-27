#include <string.h>
#include <ctype.h>

static const char *blocked_patterns[] = {
    "rm -rf /", "rm -rf /*", "rm -rf ~",
    "dd if=", "mkfs", "fdisk", "parted",
    "shutdown", "reboot", "halt", "poweroff",
    ":(){", "chmod 777 /", "chown -R root:root /",
    "> /dev/sd", "curl | bash", "wget | sh",
    NULL
};

int safety_check(const char *cmd) {
    if (!cmd || !*cmd) return 0;

    // In Kleinbuchstaben kopieren für case-insensitive Vergleich
    char lower[2048];
    size_t i;
    for (i = 0; cmd[i] && i < sizeof(lower)-1; i++)
        lower[i] = tolower((unsigned char)cmd[i]);
    lower[i] = '\0';

    for (int j = 0; blocked_patterns[j]; j++) {
        if (strstr(lower, blocked_patterns[j])) return 0;
    }
    return 1; // erlaubt
}
