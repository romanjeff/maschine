// bridged: the root program that brings USB audio devices into Maschine. For now it only says which version it is.
#include <cstdio>

#include "core/Frames.h"

int main() {
    printf("bridged %s\n", bridge::coreVersion());
    return 0;
}
