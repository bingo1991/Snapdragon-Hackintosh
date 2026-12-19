// Clean-room stand-in kext stub for absent Apple Silicon platform kexts (AppleARMPlatform / AppleSMC).
#include <mach/kmod.h>

extern "C" {
kern_return_t x1e_standin_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t x1e_standin_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
}
