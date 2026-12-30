#include "greeting.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--check-greeting"))
        return strcmp(greeting(), "Olá, SFBuild V3!") != 0;
    puts(greeting());
    return 0;
}
