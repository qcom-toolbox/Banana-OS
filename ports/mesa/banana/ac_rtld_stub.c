/* SPDX-License-Identifier: MIT
 * Banana OS: Mesa's AMD ELF loader (ac_rtld.c) where there is no libelf.
 * radeonsi only loads ELF shader binaries from LLVM (and compute kernels
 * given as native ELF, which OpenGL never gives); built without LLVM, every
 * shader is ACO's, a raw binary (SI_SHADER_BINARY_RAW), so none of this is
 * reached - an ELF binary is turned down.
 */
#include <string.h>
#include "ac_rtld.h"

bool ac_rtld_open(struct ac_rtld_binary* binary, struct ac_rtld_open_info i) {
    (void)i;
    memset(binary, 0, sizeof(*binary));
    return false;
}
void ac_rtld_close(struct ac_rtld_binary* binary) { (void)binary; }
bool ac_rtld_get_section_by_name(struct ac_rtld_binary* binary, const char* name, const char** data, size_t* nbytes) {
    (void)binary; (void)name;
    *data = NULL;
    *nbytes = 0;
    return false;
}
bool ac_rtld_read_config(const struct radeon_info* info, struct ac_rtld_binary* binary, struct ac_shader_config* config) {
    (void)info; (void)binary; (void)config;
    return false;
}
int ac_rtld_upload(struct ac_rtld_upload_info* u) {
    (void)u;
    return -1;
}
