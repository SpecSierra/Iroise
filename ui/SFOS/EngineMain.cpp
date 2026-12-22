/*
 * Iroise: the Sailfish OS front end for the Ladybird engine.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The whole engine as one library, for an app that may ship a single executable (the Jolla Store's rule). That
// executable loads this library and calls iroise_engine_main() with the role it was started for: "Ladybird" (the
// engine the interface talks to, see main.cpp) or one of the helper processes. Each role's ladybird_main() is
// compiled in under its own name (see CMakeLists.txt).

#include <AK/Format.h>
#include <AK/LexicalPath.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibCore/System.h>
#include <LibMain/Main.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <UI/SFOS/EngineMain.h>
#include <UI/SFOS/MemoryGuard.h>

// The helpers come from CMakeLists.txt (IROISE_HELPERS), which compiles their main.cpp in.
#include <EngineHelperRoles.h>

#define ENUMERATE_ENGINE_ROLES(X) \
    X(Ladybird)                   \
    ENUMERATE_HELPER_ROLES(X)

#define DECLARE_ROLE(role) ErrorOr<int> ladybird_main_##role(Main::Arguments);
ENUMERATE_ENGINE_ROLES(DECLARE_ROLE)
#undef DECLARE_ROLE

namespace Main {

int return_code_for_errors() { return 1; }

}

// The helpers are started as `<executable> --engine-role <name> ...` (LADYBIRD_HELPER_LAUNCHER), and find the
// engine's resources from LADYBIRD_APPLICATION_DIRECTORY: share/harbour-iroise/libexec for this library in
// share/harbour-iroise/lib/engine (Build/release/libexec on the build host), as the engine's executables would be laid
// out. Both pass on to every helper.
static void describe_installation()
{
    Dl_info info {};
    if (dladdr(reinterpret_cast<void*>(&describe_installation), &info) && info.dli_fname) {
        // NB: On the build host the library is in Build/release/lib, beside libexec, not in lib/engine.
        auto library_directory = LexicalPath(info.dli_fname).parent();
        auto prefix = library_directory.basename() == "engine"sv ? library_directory.parent().parent() : library_directory.parent();
        setenv("LADYBIRD_APPLICATION_DIRECTORY", prefix.append("libexec"sv).string().characters(), 0);
    }
    if (auto executable = Core::System::current_executable_path(); !executable.is_error())
        setenv("LADYBIRD_HELPER_LAUNCHER", executable.value().characters(), 0);
}

// The system names its time zone with a link, /etc/localtime, that ends at a file of /usr/share/zoneinfo (through
// /var/lib/timed on Sailfish OS). The engine's sandboxed processes may read neither, and without them a page's clock
// is UTC. TZ, which every helper inherits, names the zone instead, and the C library reads its file below, before any
// sandbox. A zone the user changes is followed when the app next starts.
static void name_the_time_zone()
{
    char path[PATH_MAX];
    if (getenv("TZ") || !realpath("/etc/localtime", path))
        return;
    static constexpr char directory[] = "/zoneinfo/";
    if (auto const* name = strstr(path, directory))
        setenv("TZ", name + sizeof(directory) - 1, 0);
}

// NB: NO_STACK_PROTECTOR: a WebContent forked from the zygote (Core::Zygote) has a stack guard of its own, and returns
//     through here with the zygote's on the stack. So do the mains that call this (EngineLauncher.cpp, launcher.c).
NO_STACK_PROTECTOR int iroise_engine_main(char const* role, int argc, char** argv)
{
    name_the_time_zone();
    tzset();
    describe_installation();
    // A document with thousands of images, or many tabs, holds a shared-memory descriptor for each.
    if (auto result = Core::System::set_resource_limits(RLIMIT_NOFILE, 65536); result.is_error())
        warnln("Unable to increase open file limit: {}", result.error());

    Vector<StringView> strings;
    strings.ensure_capacity(argc);
    for (int i = 0; i < argc; ++i)
        strings.unchecked_append({ argv[i], strlen(argv[i]) });
    Main::Arguments arguments { .argc = argc, .argv = argv, .strings = strings.span() };

    auto role_name = StringView { role, strlen(role) };
    // Upstream names a helper by its executable (ladybird-net), which it used to name by its target (RequestServer).
    static constexpr struct {
        StringView executable;
        StringView role;
    } executable_roles[] = {
        { "ladybird-audio"sv, "AudioServer"sv },
        { "ladybird-gpu"sv, "Compositor"sv },
        { "ladybird-image"sv, "ImageDecoder"sv },
        { "ladybird-media"sv, "MediaServer"sv },
        { "ladybird-net"sv, "RequestServer"sv },
        { "ladybird-render"sv, "WebContent"sv },
        { "ladybird-video"sv, "VideoDecoderServer"sv },
    };
    for (auto const& entry : executable_roles) {
        if (role_name == entry.executable)
            role_name = entry.role;
    }
    // The audio client names itself "Ladybird" (pa_context_new in PulseAudioWrappers.cpp); the system shows the app's
    // name instead. libpulse applies PULSE_PROP_OVERRIDE over the client's own properties. The engine passes only an
    // allowlist of variables to its helpers, so this is set here, in the helper itself.
    if (role_name == "AudioServer"sv)
        setenv("PULSE_PROP_OVERRIDE", "application.name=\"Iroise\" application.icon_name=\"harbour-iroise\"", 1);
    // NB: Before the role's sandbox, which may keep it from /proc/self.
    Ladybird::raise_out_of_memory_priority(role_name);
    ErrorOr<int> result = Error::from_string_literal("Unknown engine role");
#define RUN_ROLE(name)              \
    if (role_name == #name##sv)     \
        result = ladybird_main_##name(arguments);
    ENUMERATE_ENGINE_ROLES(RUN_ROLE)
#undef RUN_ROLE

    if (result.is_error()) {
        warnln("\033[31;1mRuntime error\033[0m ({}): {}", role_name, result.error());
        return Main::return_code_for_errors();
    }
    return result.value();
}
