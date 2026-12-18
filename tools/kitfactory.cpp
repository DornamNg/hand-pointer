// Asks each vendor engine for its interface object and reports whether the
// factory hands back a non-null pointer. No method on the returned object is
// ever called: instantiating the module is the question, driving it is not.
//
// The factory signature was read off the disassembly of GetVR6DofInterface:
// it checks arg0 for null, strcmp's it against a table of module names, and
// writes the object pointer through arg1, returning -1 on miss.
#include <dlfcn.h>
#include <cstdio>

using Factory = int (*)(const char* name, void** out);

namespace {

void probe(const char* lib, const char* symbol, const char* const* names, int count) {
    void* handle = dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
    if (handle == nullptr) {
        std::printf("%s: dlopen failed: %s\n", lib, dlerror());
        return;
    }
    auto factory = reinterpret_cast<Factory>(dlsym(handle, symbol));
    if (factory == nullptr) {
        std::printf("%s: no %s\n", lib, symbol);
        return;
    }
    std::printf("%s -> %s\n", lib, symbol);
    for (int i = 0; i < count; ++i) {
        void* out = nullptr;
        const int rc = factory(names[i], &out);
        std::printf("   %-24s rc=%d  object=%s\n", names[i], rc,
                    out != nullptr ? "non-null" : "null");
    }
}

}  // namespace

int main() {
    const char* module_names[] = {
        "HANDLER_FRAMEWORK",
        "HANDLER_BLOBDETECTION",
        "HANDLER_VIO",
        "HANDLER_PNP",
        "HANDLER_SMOOTH",
    };
    probe("libVR6Dof.so", "GetVR6DofInterface", module_names, 5);

    const char* slam_names[] = {"HW_SLAM", "SLAM", "slam"};
    probe("libarvr_slam.so", "GetSlamInterface", slam_names, 3);
    return 0;
}
