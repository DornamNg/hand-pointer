// Loads each vendor library in dependency order and reports what the loader
// says. Deliberately never calls a symbol: the question is only whether the
// dependency graph resolves on a non-Huawei device, which decides whether the
// 6DoF kit SDK is portable or Kirin-bound.
#include <dlfcn.h>
#include <cstdio>

namespace {

void try_load(const char* name) {
    void* handle = dlopen(name, RTLD_NOW | RTLD_GLOBAL);
    if (handle != nullptr) {
        std::printf("  OK    %s\n", name);
        return;
    }
    const char* why = dlerror();
    std::printf("  FAIL  %s\n          %s\n", name, why != nullptr ? why : "(no message)");
}

}  // namespace

int main() {
    std::printf("dlopen probe, no symbols called\n");
    const char* order[] = {
        "libc++_shared.so",
        "libhiai_ir.so",
        "libhcl.so",
        "libhiai.so",
        "libhiai_hcl_model_runtime.so",
        "libmindspore-lite.so",
        "libminddata-lite.so",
        "libarvr_slam.so",
        "libVR6Dof.so",
    };
    for (const char* name : order) {
        try_load(name);
    }
    return 0;
}
