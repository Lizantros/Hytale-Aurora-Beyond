#include "horizon_place.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct {
    int file, tried;
    time_t retry;
    char path[1024];
    char line[4096];
    int length;
    char owner[64];  // of the single player server, as "(uuid)"
    char place[256]; // save folder, or address of the server
    char world[256]; // solo: the world the player was last put in
    int solo, connecting;
    HpPlace now;
} hp = {.file = -1};

void hp_open(const char *path)
{
    if (hp.file >= 0)
        close(hp.file);
    memset(&hp, 0, sizeof hp);
    snprintf(hp.path, sizeof hp.path, "%s", path);
    hp.file = open(path, O_RDONLY | O_CLOEXEC);
    hp.now.known = hp.file >= 0;
    hp.tried = 1;
}

// The log is one of the files the game itself holds open.
static void find_log(void)
{
    time_t now = time(NULL);
    if (hp.tried && now < hp.retry)
        return;
    hp.tried = 1;
    hp.retry = now + 5;
    DIR *d = opendir("/proc/self/fd");
    char path[1024] = "";
    for (struct dirent *e; d && (e = readdir(d));) {
        char link[300], target[1024];
        snprintf(link, sizeof link, "/proc/self/fd/%s", e->d_name);
        ssize_t n = readlink(link, target, sizeof target - 1);
        static const char end[] = "_client.log";
        if (n < (ssize_t)sizeof end)
            continue;
        target[n] = 0;
        if (!strcmp(target + n - (sizeof end - 1), end))
            memcpy(path, target, (size_t)n + 1);
    }
    if (d)
        closedir(d);
    if (path[0])
        hp_open(path);
}

static void copy_until(char *out, size_t size, const char *from, const char *stop)
{
    size_t n = strcspn(from, stop);
    if (n >= size)
        n = size - 1;
    memcpy(out, from, n);
    out[n] = 0;
}

// The identifier in the settings of a saved world: another world of the same name has another.
static void world_id(char *out, size_t size)
{
    out[0] = 0;
    char path[1700], text[8192];
    const char *logs = strstr(hp.path, "/Logs/");
    if (!logs || strstr(hp.place, "..") || strchr(hp.world, '/'))
        return;
    snprintf(path, sizeof path, "%.*s/Saves/%s/universe/worlds/%s/config.json", (int)(logs - hp.path), hp.path, hp.place, hp.world);
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    text[fread(text, 1, sizeof text - 1, f)] = 0;
    fclose(f);
    const char *at = strstr(text, "\"UUID\"");
    if (at && (at = strstr(at, "\"$binary\"")) && (at = strchr(at + 9, '"')))
        copy_until(out, size, at + 1, "\"");
}

static void arrive(void)
{
    hp.connecting = 0;
    if (!hp.place[0])
        return; // nowhere known: better no distant terrain than that of another world
    char id[64] = "", key[700], world[256];
    snprintf(world, sizeof world, "%s", hp.solo ? hp.world : "");
    hp.now.vague = !hp.solo || !world[0];
    if (hp.solo && !strncmp(world, "instance-", 9)) {
        // Instances are made anew for each visit, with an identifier at the end.
        size_t n = strlen(world);
        if (n > 37 && world[n - 37] == '-')
            world[n - 37] = 0;
        hp.now.vague = 1;
    } else if (hp.solo && world[0])
        world_id(id, sizeof id);
    snprintf(key, sizeof key, "%s|%s|%s|%s", hp.solo ? "solo" : "server", hp.place, world, id);
    uint32_t hash = 2166136261u;
    for (const char *c = key; *c; c++)
        hash = (hash ^ (unsigned char)*c) * 16777619u;
    char *out = hp.now.name;
    int n = snprintf(out, sizeof hp.now.name, "%s-%.48s%s%.48s", hp.solo ? "solo" : "server", hp.place, world[0] ? "-" : "", world);
    for (int i = 0; i < n; i++)
        if (!((out[i] >= 'a' && out[i] <= 'z') || (out[i] >= 'A' && out[i] <= 'Z') || (out[i] >= '0' && out[i] <= '9') || out[i] == '-'))
            out[i] = '_';
    snprintf(out + n, sizeof hp.now.name - (size_t)n, "-%08x", hash);
    hp.now.visit++;
    hp.now.ready = 1;
}

static int starts(const char *text, const char *with) { return !strncmp(text, with, strlen(with)); }

// "time|LEVEL|Logger.Name|message"
static void read_line(char *line)
{
    char *logger = strchr(line, '|');
    if (!logger || !(logger = strchr(logger + 1, '|')))
        return;
    char *text = strchr(++logger, '|');
    if (!text)
        return;
    *text++ = 0;
    const char *from = strrchr(logger, '.');
    from = from ? from + 1 : logger;
    if (!strcmp(from, "SingleplayerServer")) {
        char *at = strstr(text, "Singleplayer mode, owner: ");
        if (at && (at = strchr(at, '('))) {
            copy_until(hp.owner, sizeof hp.owner - 1, at, ")");
            strcat(hp.owner, ")");
        }
        // "[World|name] Adding player 'who' to world 'name' at location ... (uuid)"
        static const char adding[] = "] Adding player '";
        char *world = strstr(text, "[World|"), *end = world ? strchr(world, ']') : NULL;
        if (end && starts(end, adding) && hp.owner[0] && strstr(end, hp.owner)) {
            *end = 0;
            snprintf(hp.world, sizeof hp.world, "%s", world + 7);
        }
    } else if (starts(text, "Connecting to singleplayer world \"")) {
        copy_until(hp.place, sizeof hp.place, strchr(text, '"') + 1, "/\"");
        hp.solo = hp.connecting = 1;
        hp.world[0] = hp.now.ready = 0;
    } else if (starts(text, "Connecting to server ") || starts(text, "Connecting to multiplayer server ") ||
               starts(text, "Connecting to the assigned match at ")) {
        // Written from several places of the game. The address comes last.
        char *end = text + strlen(text);
        while (end > text && (end[-1] == ' ' || end[-1] == '\r' || end[-1] == '.'))
            *--end = 0;
        char *address = strrchr(text, ' ');
        snprintf(hp.place, sizeof hp.place, "%s", address ? address + 1 : "");
        hp.solo = 0;
        hp.connecting = 1;
        hp.now.ready = 0;
    } else if (!strcmp(from, "PacketHandler") && starts(text, "Received JoinWorldPacket"))
        hp.now.ready = 0;
    else if (!strcmp(from, "Program") && starts(text, "Changing from Stage ")) {
        // On the way to another world without a word about which one: the old one is over.
        if (!strstr(text, " to InGame")) {
            hp.now.ready = 0;
            if (!hp.connecting || !strstr(text, " to GameLoading"))
                hp.place[0] = hp.connecting = 0;
        }
    }
    if (!strcmp(from, "AppGameLoading") && starts(text, "GameInstance.OnWorldJoined"))
        arrive();
}

const HpPlace *hp_poll(void)
{
    if (hp.file < 0)
        find_log();
    if (hp.file < 0)
        return &hp.now;
    char data[65536];
    for (ssize_t n; (n = read(hp.file, data, sizeof data)) > 0;)
        for (ssize_t i = 0; i < n; i++) {
            if (data[i] == '\n') {
                hp.line[hp.length] = 0;
                read_line(hp.line);
                hp.length = 0;
            } else if (hp.length < (int)sizeof hp.line - 1)
                hp.line[hp.length++] = data[i];
        }
    return &hp.now;
}
