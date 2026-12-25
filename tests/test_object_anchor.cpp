#include "minish_object_anchor.h"

#include <cstdio>
#include <cstdlib>

namespace {
int resolve(minish::ObjectPiece piece, minish::ObjectView view) {
    // Entities of the yard outside Link's house where Link lost his body.
    constexpr minish::EntityAnchor entities[] = {
        {120, 80, 0x160, 6}, {158, -58, 0x180, 7}, {-410, 67, 0x1A0, 8},
        {430, 91, 0x1E0, 4}, {-10, -77, 0x200, 9}, {214, -165, 0x1F0, 4}};
    minish::ObjectAnchorMatch match(piece, view);
    for (const auto& entity : entities) match.consider(entity);
    return match.matched() ? match.x() : 0x7FFF;
}

void expect(int got, int want, const char* label) {
    if (got == want) return;
    std::fprintf(stderr, "%s: expected %d, got %d\n", label, want, got);
    std::exit(1);
}
}

int main() {
    // 31: a 1818x960 window. 520: the largest zoomed-out view, where the
    // object 512 pixels to the west is on screen too.
    for (int margin : {31, 164, 520}) {
        const minish::ObjectView view{margin, margin, margin == 520};
        expect(resolve({104, 75, 0x168, 6}, view), 104, "Link piece 1");
        expect(resolve({104, 59, 0x160, 6}, view), 104, "Link piece 2");
        expect(resolve({120, 59, 0x164, 6}, view), 120, "Link piece 3");
        expect(resolve({112, 51, 0x16C, 6}, view), 112, "Link piece 4");
        expect(resolve({112, 77, 0x001, 5}, view), 112, "Link shadow");
    }
    // Both readings still resolve where they are really meant.
    expect(resolve({424, 83, 0x1E0, 4}, {520, 520, true}), 424, "right margin object");
    expect(resolve({94, 59, 0x1A0, 8}, {520, 520, true}), -418, "far left object");
    expect(resolve({502, 180 - 256, 0x200, 9}, {31, 31, false}), -10, "left edge object");
    std::puts("object anchors ok");
}
