#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Both Newlib ID fields are unsigned short. Check before narrowing so a
 * malformed entry cannot wrap around and match a different account. */
static bool parse_id(const char *text, unsigned short *id)
{
    if (!*text)
    {
        return false;
    }

    /* Skip malformed records without letting a conversion overflow change
     * the caller's errno when a name is absent from an otherwise good file. */
    unsigned value = 0;
    for (; *text; ++text)
    {
        unsigned digit = (unsigned)(*text - '0');
        if (digit > 9 || value > (USHRT_MAX - digit) / 10)
        {
            return false;
        }

        value = value * 10 + digit;
    }

    *id = (unsigned short)value;
    return true;
}

static struct passwd *read_entry(FILE *stream)
{
    /* The non-reentrant APIs share their result until this thread's next
     * lookup. Accept up to Newlib's 1023 data bytes per record. */
    static _Thread_local struct passwd entry;
    static _Thread_local char line[1024];

    for (;;)
    {
        /* Each stream is private or protected by the enumeration mutex.
         * Consume even malformed lines in full so neither a NUL nor an
         * oversized field can manufacture a second record. */
        size_t length = 0;
        bool invalid = false;
        int c;
        while ((c = getc_unlocked(stream)) != EOF && c != '\n')
        {
            if (!c || length == sizeof(line) - 1)
            {
                invalid = true;
                continue;
            }

            line[length++] = (char)c;
        }

        if (c == EOF && (!length || ferror(stream)))
        {
            return NULL;
        }

        if (invalid)
        {
            continue;
        }

        if (length && line[length - 1] == '\r')
        {
            --length;
        }

        line[length] = '\0';
        char *rest = line;
        entry.pw_name = strsep(&rest, ":");
        entry.pw_passwd = strsep(&rest, ":");
        const char *uid = strsep(&rest, ":");
        const char *gid = strsep(&rest, ":");
        entry.pw_comment = "";
        entry.pw_gecos = strsep(&rest, ":");
        entry.pw_dir = strsep(&rest, ":");
        entry.pw_shell = rest;

        if (rest && !strchr(rest, ':') && *entry.pw_name && parse_id(uid, &entry.pw_uid) && parse_id(gid, &entry.pw_gid))
        {
            return &entry;
        }
    }
}

static struct passwd *lookup(const char *name, uid_t uid)
{
    FILE *stream = fopen(_PATH_PASSWD, "r");
    if (!stream)
    {
        return NULL;
    }

    struct passwd *entry;
    while ((entry = read_entry(stream)))
    {
        if (name ? strcmp(entry->pw_name, name) == 0 : entry->pw_uid == uid)
        {
            break;
        }
    }

    fclose(stream);
    return entry;
}

struct passwd *getpwnam(const char *name)
{
    return lookup(name, 0);
}

struct passwd *getpwuid(uid_t uid)
{
    return lookup(NULL, uid);
}

enum EnumerationAction
{
    START,
    NEXT,
    END
};

/* Enumeration has a single process-wide cursor. Protect both the stream
 * lifetime and the complete record read, including skipped lines. */
static struct passwd *enumerate(enum EnumerationAction action)
{
    static FILE *stream;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

    int error = pthread_mutex_lock(&lock);
    if (error)
    {
        errno = error;
        return NULL;
    }

    struct passwd *entry = NULL;
    if (action == NEXT)
    {
        if (stream)
        {
            entry = read_entry(stream);
        }
    }
    else
    {
        if (stream)
        {
            fclose(stream);
        }

        stream = action == START ? fopen(_PATH_PASSWD, "r") : NULL;
    }

    pthread_mutex_unlock(&lock);
    return entry;
}

void setpwent(void)
{
    enumerate(START);
}

struct passwd *getpwent(void)
{
    return enumerate(NEXT);
}

void endpwent(void)
{
    enumerate(END);
}
