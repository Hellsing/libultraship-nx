// Minimal game-independent Nintendo Switch consumer/link smoke fixture.
// Calls a public libultraship symbol so the final link must resolve the SDK
// static library and its Switch dependency graph without any game code.

#include <libultraship/libultraship.h>
#include <ship/Context.h>

int main() {
    Ship::Context* context = Ship::Context::GetRawInstance();
    return context == nullptr ? 0 : 0;
}
