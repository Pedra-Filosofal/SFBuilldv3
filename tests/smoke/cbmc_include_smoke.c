#include <assert.h>
int main(void) { unsigned x = 5u; __CPROVER_assert(x == 5u, "smoke: constant value"); return 0; }
