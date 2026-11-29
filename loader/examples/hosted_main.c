#include <stdint.h>

/* wand2c emits the Wand entry point as wand_generated_main in the hosted
 * prototype. The C main supplies the normal process ABI entry. */
extern uint64_t wand_generated_main(uint64_t argc, uint64_t argv, uint64_t envp);

int main(int argc, char** argv, char** envp) {
    return (int)wand_generated_main((uint64_t)argc, (uint64_t)argv, (uint64_t)envp);
}
