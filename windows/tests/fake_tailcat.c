/* Stands in for the Tailcat helper. The link tells test_assist_host.cpp what it got. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int main(void) {
    char port[16], secret[80], key[80];
    const char *mode = getenv("FAKE_TAILCAT");
    if (scanf("%15s %79s %79s", port, secret, key) != 3) return 1;
    if (mode && !strcmp(mode, "unreachable")) printf("!Relay <a href=\"calc\">gone</a>\n");
    else if (!mode || strcmp(mode, "silent"))
        printf("page/#%s/%lu/%s/%s %s%s\n", port, GetCurrentProcessId(), secret, key, key, strchr(key, ':') ? "" : ":7");
    fflush(stdout);
    if (scanf("%79s", key) == 1) printf("page/#%s/%lu key\n", key, GetCurrentProcessId()); /* the link has ended */
    fflush(stdout);
    while (getchar() != EOF) {}
    return 0;
}
