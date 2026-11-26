/* The graphics cards Vulkan offers the renderer, asked by the launcher. */
#ifndef ALN_GPU_PROBE_H
#define ALN_GPU_PROBE_H

#ifdef __cplusplus
extern "C" {
#endif

#define ALN_GPU_PROBE_MAX 16

typedef struct {
    int status;           /* AlnVulkanProbe::Status (gpu/shim/aln_vulkan_probe.h) */
    unsigned api_version; /* the instance's Vulkan version when it was asked, else 0 */
    int code;             /* the VkResult of the step that failed, 0 otherwise */
    int count;            /* usable cards in names */
    char names[ALN_GPU_PROBE_MAX][256];
} AlnGpuProbe;

/* Never asserts and never ends the process for what Vulkan lacks: a missing loader, an old runtime, a failing driver or
 * no usable card all come back in `status` with no names. Enumerates only; no device is created and the shared Vulkan
 * dispatcher is left as it was. */
void aln_gpu_probe(AlnGpuProbe *out);

#ifdef __cplusplus
}
#endif

#endif
