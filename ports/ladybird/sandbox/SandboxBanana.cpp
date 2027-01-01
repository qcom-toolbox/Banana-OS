/*
 * Ladybird on Banana OS (ports/ladybird): a helper confines itself with the
 * system's confine() - it gives up every file, device, process and address of
 * the network but what its policy names, for good. A page that takes its
 * renderer over gets what the renderer has: the browser's own resources.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/LexicalPath.h>
#include <LibSandbox/Sandbox.h>
#include <confine.h>
#include <errno.h>
#include <stdlib.h>

namespace Sandbox {

ErrorOr<void> enter(Policy const& policy)
{
    TRY(configure_runtime());

    // confine()'s paths: a letter, what may be done there, and the path
    Vector<ByteString> rules;
    unsigned keep = 0;
    for (auto const& path : policy.paths) {
        auto letter = path.access == Access::ReadWrite ? 'w' : path.access == Access::ReadAndExecute ? 'x' : 'r';
        rules.append(ByteString::formatted("{}{}", letter, path.path));
    }
    for (auto const& executable : policy.child_executables)
        rules.append(ByteString::formatted("x{}", executable));
    if (!policy.child_executables.is_empty()) {
        rules.append("x/lib");
        keep |= CONFINE_EXEC;
    }

    switch (policy.network_access) {
    case NetworkAccess::Denied:
        break;
    case NetworkAccess::Allowed:
        keep |= CONFINE_NET;
        break;
    case NetworkAccess::Datagrams:
        keep |= CONFINE_UDP;
        break;
    }

    if (has_flag(policy.system_services, SystemService::Fonts)) {
        // The fonts are files beside fontconfig's configuration (ui/main.cpp), and it keeps what it found out about them.
        if (auto const* config = getenv("FONTCONFIG_FILE"); config && *config == '/') {
            auto folder = LexicalPath { config }.parent();
            rules.append(ByteString::formatted("r{}", folder.string()));
            rules.append(ByteString::formatted("r{}", folder.parent().append("fonts"sv).string()));
        }
        auto const* cache = getenv("XDG_CACHE_HOME");
        auto const* home = getenv("HOME");
        if (cache && *cache == '/')
            rules.append(ByteString::formatted("r{}/fontconfig", cache));
        else if (home && *home == '/')
            rules.append(ByteString::formatted("r{}/.cache/fontconfig", home));
    }
    // NB: No SystemService::GPU: pages are drawn on the processor here. Shared pictures are memory files, which every
    //     process may make and hand on; displays, and decoding, are not the system's.
    if (has_flag(policy.system_services, SystemService::Audio))
        keep |= CONFINE_AUDIO | CONFINE_MIC;
    if (has_flag(policy.system_services, SystemService::Camera))
        keep |= CONFINE_CAMERA;
    if (has_flag(policy.system_services, SystemService::JIT))
        keep |= CONFINE_JIT;

    Vector<char const*> list;
    for (auto const& rule : rules)
        list.append(rule.characters());
    list.append(nullptr);
    if (confine(keep, list.data()) < 0) {
        // (an older Banana OS, where this ran without a sandbox too)
        if (errno == ENOSYS)
            return {};
        return Error::from_syscall("confine"sv, errno);
    }
    return {};
}

}
