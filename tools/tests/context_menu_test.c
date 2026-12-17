#include <assert.h>
#include <limits.h>
#include <kos/context_menu.h>

int main(void) {
    kos_context_menu_t menu = {0};
    assert(!kos_menu_open(&menu, 0, 0, 80, INT_MAX, 10, 100, 100));
    assert(!kos_menu_open(&menu, 0, 0, 101, 2, 1, 100, 100));
    assert(kos_menu_open(&menu, 99, 99, 80, 16, 3, 100, 100));
    assert(menu.x == 20 && menu.y == 52);
    assert(kos_menu_item_at(&menu, 19, 53) == -1);
    assert(kos_menu_item_at(&menu, 20, 52) == 0);
    assert(kos_menu_item_at(&menu, 99, 99) == 2);
    assert(kos_menu_item_at(&menu, 100, 99) == -1);
    menu.pressed = 0;
    assert(kos_menu_release(&menu, 20, 68) == -1 && !menu.open);
    assert(kos_menu_open(&menu, -10, -20, 80, 16, 3, 100, 100));
    assert(menu.x == 0 && menu.y == 0);
    menu.pressed = 1;
    assert(kos_menu_release(&menu, 10, 19) == 1 && !menu.open);
    return 0;
}
