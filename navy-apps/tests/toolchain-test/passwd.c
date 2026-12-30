#include <assert.h>
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>

FILE *__real_fopen(const char *path, const char *mode);

/* Feed the linked Newlib lookup functions a private, repeatable fixture
 * without installing an account database in the guest image. */
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (strcmp(path, _PATH_PASSWD) != 0)
    {
        return __real_fopen(path, mode);
    }

    static char accounts[] = "excess:x:18446744073709551616:1::/invalid:/bin/sh\n"
                             "nul:x:7:1::/invalid:/bin/sh\0truncated\n"
                             "baduid:x:65536:1::/invalid:/bin/sh\n"
                             "badgid:x:1:65536::/invalid:/bin/sh\n"
                             "longusername:x:65535:32769:Test User:/home/user:/bin/sh\n"
                             "root::0:0::/root:";
    return fmemopen(accounts, sizeof(accounts) - 1, mode);
}

void check_passwd(void)
{
    /* Skipped records are not I/O errors. In particular, an out-of-range
     * ID must not set ERANGE for a later lookup that found no match. */
    errno = 0;
    assert(!getpwnam("absent") && errno == 0);
    assert(!getpwnam("nul"));

    setpwent();
    struct passwd *entry = getpwent();
    assert(entry && entry->pw_uid == 65535 && entry->pw_gid == 32769);
    assert(strcmp(entry->pw_name, "longusername") == 0 && strcmp(entry->pw_gecos, "Test User") == 0);

    /* Independent lookups must leave the enumeration cursor untouched. */
    entry = getpwuid(0);
    assert(entry && strcmp(entry->pw_name, "root") == 0 && !*entry->pw_shell);
    entry = getpwnam("longusername");
    assert(entry && strcmp(entry->pw_dir, "/home/user") == 0);
    entry = getpwent();
    assert(entry && entry->pw_uid == 0 && !getpwent());

    endpwent();
    endpwent();
    assert(!getpwent());
}
