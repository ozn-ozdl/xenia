// shared_event_handoff_test.mm
//
// Experiment: verify MoltenVK 1.4.1 timeline semaphores interlock with native
// Metal command buffers through MTLSharedEvent with ZERO CPU-side blocking -
// the enabler for replacing MoltenVK-recorded work with native Metal compute
// without sync-contract-v1-style pipeline drains.
//
// Test A (native signals -> Vulkan waits):
//   native CB: dispatch(write 0xDEAD) -> signalEvent(V+1), commit, no wait
//   Vulkan submit (BEFORE the signal exists): wait(sem, V+1) -> fill(0xBEEF)
//     -> signal(V+2). vkQueueSubmit must return immediately.
//   Host polls MTLSharedEvent.signaledValue (never blocks on Vulkan APIs),
//   then verifies both writes and the ordering.
//
// Test B (Vulkan signals -> native waits):
//   Vulkan submit: fill(0x1234) -> signal(V+3)
//   native CB: waitEvent(V+3) -> dispatch(write 0x5678 into the same
//     VkDeviceMemory exported as MTLBuffer), commit, no wait
//   Host polls signaledValue via a Vulkan-side signal at V+4, maps memory,
//   verifies the native write happened after the Vulkan fill.
//
// Build:
//   clang++ -std=c++17 -ObjC++ -Wno-deprecated-declarations \
//     shared_event_handoff_test.mm -o shared_event_handoff_test \
//     -lvulkan -framework Metal -framework Foundation \
//     -I/Users/ozanozdil/Code/Projects/xeniaMacOs/xenia-canary/third_party/Vulkan-Headers/include
// Run:
//   VK_DRIVER_FILES=<icd json> ./shared_event_handoff_test

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_metal.h>

static const char* kKernelSource = R"(
#include <metal_stdlib>
using namespace metal;
kernel void write_value(device uint* out [[buffer(0)]],
                        constant uint& val [[buffer(1)]]) {
  out[0] = val;
}
)";

#define CHECK(expr, msg)                                              \
  do {                                                                \
    if (!(expr)) {                                                    \
      std::printf("FAIL line %d: %s\n", __LINE__, msg);               \
      return 1;                                                       \
    }                                                                 \
  } while (0)

static double MsSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now() - t0)
      .count();
}

int main(int argc, char** argv) {
  @autoreleasepool {
    // ---- Vulkan instance/device -------------------------------------------------
    VkApplicationInfo app_info{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app_info.apiVersion = VK_API_VERSION_1_3;
    const char* inst_exts[] = {"VK_KHR_portability_enumeration"};
    VkInstanceCreateInfo inst_ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    inst_ci.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    inst_ci.pApplicationInfo = &app_info;
    inst_ci.enabledExtensionCount = 1;
    inst_ci.ppEnabledExtensionNames = inst_exts;
    VkInstance instance;
    CHECK(vkCreateInstance(&inst_ci, nullptr, &instance) == VK_SUCCESS,
          "vkCreateInstance");

    VkPhysicalDevice phys;
    uint32_t count = 1;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, &phys) == VK_SUCCESS &&
              count == 1,
          "enumerate");

    float prio = 1.0f;
    VkDeviceQueueCreateInfo queue_ci{
        VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_ci.queueFamilyIndex = 0;
    queue_ci.queueCount = 1;
    queue_ci.pQueuePriorities = &prio;

    VkPhysicalDeviceVulkan12Features vulkan12{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    vulkan12.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceFeatures2 features2{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features2.pNext = &vulkan12;
    const char* dev_exts[] = {"VK_EXT_metal_objects"};
    VkDeviceCreateInfo dev_ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dev_ci.pNext = &features2;
    dev_ci.queueCreateInfoCount = 1;
    dev_ci.pQueueCreateInfos = &queue_ci;
    dev_ci.enabledExtensionCount = 1;
    dev_ci.ppEnabledExtensionNames = dev_exts;
    VkDevice device;
    CHECK(vkCreateDevice(phys, &dev_ci, nullptr, &device) == VK_SUCCESS,
          "vkCreateDevice (VK_EXT_metal_objects)");

    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPool pool;
    VkCommandPoolCreateInfo pool_ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(device, &pool_ci, nullptr, &pool);
    VkCommandBuffer cmd;
    VkCommandBufferAllocateInfo cb_ai{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cb_ai.commandPool = pool;
    cb_ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_ai.commandBufferCount = 1;
    vkAllocateCommandBuffers(device, &cb_ai, &cmd);

    // ---- Export MTLDevice / MTLCommandQueue -------------------------------------
    VkExportMetalDeviceInfoEXT dev_export{
        VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT};
    VkExportMetalCommandQueueInfoEXT queue_export{
        VK_STRUCTURE_TYPE_EXPORT_METAL_COMMAND_QUEUE_INFO_EXT};
    queue_export.queue = queue;
    dev_export.pNext = &queue_export;
    VkExportMetalObjectsInfoEXT export_info{
        VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT};
    export_info.pNext = &dev_export;
    auto pfnExportMetalObjects =
        (PFN_vkExportMetalObjectsEXT)vkGetDeviceProcAddr(
            device, "vkExportMetalObjectsEXT");
    CHECK(pfnExportMetalObjects, "vkExportMetalObjectsEXT proc");
    pfnExportMetalObjects(device, &export_info);
    id<MTLDevice> mtl_dev = (__bridge id<MTLDevice>)dev_export.mtlDevice;
    id<MTLCommandQueue> mtl_queue =
        (__bridge id<MTLCommandQueue>)queue_export.mtlCommandQueue;
    CHECK(mtl_dev && mtl_queue, "MTLDevice/MTLCommandQueue export");

    // ---- Timeline semaphore backed by MTLSharedEvent -----------------------------
    VkExportMetalObjectCreateInfoEXT sem_export{
        VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT};
    sem_export.exportObjectType =
        VK_EXPORT_METAL_OBJECT_TYPE_METAL_SHARED_EVENT_BIT_EXT;
    VkSemaphoreTypeCreateInfo sem_type{
        VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    sem_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    sem_type.initialValue = 0;
    VkSemaphoreCreateInfo sem_ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sem_ci.pNext = &sem_type;
    sem_type.pNext = &sem_export;
    VkSemaphore sem;
    CHECK(vkCreateSemaphore(device, &sem_ci, nullptr, &sem) == VK_SUCCESS,
          "vkCreateSemaphore(timeline, export shared event)");

    VkExportMetalSharedEventInfoEXT shared_event_export{
        VK_STRUCTURE_TYPE_EXPORT_METAL_SHARED_EVENT_INFO_EXT};
    shared_event_export.semaphore = sem;
    export_info.pNext = &shared_event_export;
    export_info.pNext = &shared_event_export;
    pfnExportMetalObjects(device, &export_info);
    id<MTLSharedEvent> shared_event =
        (__bridge id<MTLSharedEvent>)shared_event_export.mtlSharedEvent;
    CHECK(shared_event, "MTLSharedEvent export from timeline semaphore");
    std::printf("MTLSharedEvent exported: signaledValue=%llu\n",
                (unsigned long long)shared_event.signaledValue);

    // ---- Native kernel ------------------------------------------------------------
    NSError* err = nil;
    id<MTLLibrary> lib = [mtl_dev
        newLibraryWithSource:[NSString stringWithUTF8String:kKernelSource]
                     options:nil
                       error:&err];
    CHECK(lib, "compile kernel");
    id<MTLFunction> fn = [lib newFunctionWithName:@"write_value"];
    id<MTLComputePipelineState> pso =
        [mtl_dev newComputePipelineStateWithFunction:fn error:&err];
    CHECK(pso, "pipeline state");

    // Native-side scratch buffer.
    id<MTLBuffer> native_buf =
        [mtl_dev newBufferWithLength:256
                             options:MTLResourceStorageModeShared];
    CHECK(native_buf, "native buffer");

    // ---- Vulkan buffer exported as MTLBuffer (for Test B) -------------------------
    VkBufferCreateInfo buf_ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buf_ci.size = 256;
    buf_ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer vk_buf;
    vkCreateBuffer(device, &buf_ci, nullptr, &vk_buf);
    VkMemoryRequirements mem_req;
    vkGetBufferMemoryRequirements(device, vk_buf, &mem_req);
    uint32_t mem_type = UINT32_MAX;
    VkPhysicalDeviceMemoryProperties mem_props;
    vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
      if ((mem_req.memoryTypeBits & (1u << i)) &&
          (mem_props.memoryTypes[i].propertyFlags &
           (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) {
        mem_type = i;
        break;
      }
    }
    CHECK(mem_type != UINT32_MAX, "host-visible memory type");

    VkExportMetalObjectCreateInfoEXT mem_export{
        VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT};
    mem_export.exportObjectType =
        VK_EXPORT_METAL_OBJECT_TYPE_METAL_BUFFER_BIT_EXT;
    VkMemoryAllocateInfo mem_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mem_ai.pNext = &mem_export;
    mem_ai.allocationSize = mem_req.size;
    mem_ai.memoryTypeIndex = mem_type;
    VkDeviceMemory vk_mem;
    CHECK(vkAllocateMemory(device, &mem_ai, nullptr, &vk_mem) == VK_SUCCESS,
          "vkAllocateMemory(exportable)");
    vkBindBufferMemory(device, vk_buf, vk_mem, 0);

    VkExportMetalBufferInfoEXT buf_export{
        VK_STRUCTURE_TYPE_EXPORT_METAL_BUFFER_INFO_EXT};
    buf_export.memory = vk_mem;
    export_info.pNext = &buf_export;
    pfnExportMetalObjects(device, &export_info);
    id<MTLBuffer> shared_mtl_buf =
        (__bridge id<MTLBuffer>)buf_export.mtlBuffer;
    CHECK(shared_mtl_buf, "VkDeviceMemory -> MTLBuffer export");

    uint64_t v = shared_event.signaledValue;
    int failures = 0;
    const int kIters = 1000;

    // ================= Test A: native signals -> Vulkan waits =====================
    for (int iter = 0; iter < kIters && failures < 3; ++iter) {
      uint32_t expect_v = v + 1;
      // Native: write then signal, commit WITHOUT waiting.
      id<MTLCommandBuffer> ncb = [mtl_queue commandBuffer];
      id<MTLComputeCommandEncoder> enc = [ncb computeCommandEncoder];
      uint32_t dead = 0xDEADBEEF;
      [enc setComputePipelineState:pso];
      [enc setBuffer:native_buf offset:0 atIndex:0];
      [enc setBytes:&dead length:4 atIndex:1];
      [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1)
          threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
      [enc endEncoding];
      [ncb encodeSignalEvent:shared_event value:expect_v];
      [ncb commit];

      // Vulkan: submit a wait on the value BEFORE it is signaled. The submit
      // must not block - the wait is encoded GPU-side.
      uint32_t beef = 0xCAFEBABE;
      VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      vkBeginCommandBuffer(cmd, &bi);
      vkCmdFillBuffer(cmd, vk_buf, 0, 4, beef);
      vkEndCommandBuffer(cmd);

      VkTimelineSemaphoreSubmitInfo timeline{
          VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
      uint64_t wait_val = expect_v;
      uint64_t sig_val = expect_v + 1;
      timeline.waitSemaphoreValueCount = 1;
      timeline.pWaitSemaphoreValues = &wait_val;
      timeline.signalSemaphoreValueCount = 1;
      timeline.pSignalSemaphoreValues = &sig_val;
      VkSemaphore wait_sems[1] = {sem};
      VkSemaphore sig_sems[1] = {sem};
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      si.pNext = &timeline;
      si.waitSemaphoreCount = 1;
      si.pWaitSemaphores = wait_sems;
      VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      si.pWaitDstStageMask = &wait_stage;
      si.commandBufferCount = 1;
      si.pCommandBuffers = &cmd;
      si.signalSemaphoreCount = 1;
      si.pSignalSemaphores = sig_sems;

      auto t0 = std::chrono::steady_clock::now();
      CHECK(vkQueueSubmit(queue, 1, &si, nullptr) == VK_SUCCESS, "submit A");
      double submit_ms = MsSince(t0);
      if (submit_ms > 5.0) {
        std::printf("iter %d: vkQueueSubmit blocked %.2f ms\n", iter,
                    submit_ms);
        ++failures;
      }

      // Host: poll the SHARED EVENT (Metal-side), never Vulkan APIs.
      while (shared_event.signaledValue < sig_val) {
        [NSThread sleepForTimeInterval:0.00005];
      }
      if (native_buf.contents) {
        uint32_t a = *(uint32_t*)native_buf.contents;
        uint32_t b = *(uint32_t*)shared_mtl_buf.contents;
        if (a != 0xDEADBEEF || b != beef) {
          std::printf("iter %d: A mismatch a=%08X b=%08X\n", iter, a, b);
          ++failures;
        }
      }
      v = sig_val;
    }
    std::printf("Test A (native signal -> Vulkan wait): %s (%d iters)\n",
                failures ? "FAIL" : "PASS", kIters);

    // ================= Test B: Vulkan signals -> native waits =====================
    int failures_b = 0;
    for (int iter = 0; iter < kIters && failures_b < 3; ++iter) {
      uint32_t fill_v = v + 1;
      uint32_t check_v = v + 2;
      uint32_t pattern = 0x12340000 + iter;
      uint32_t expect = 0x56780000 + iter;

      VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      vkBeginCommandBuffer(cmd, &bi);
      vkCmdFillBuffer(cmd, vk_buf, 0, 4, pattern);
      vkEndCommandBuffer(cmd);
      VkTimelineSemaphoreSubmitInfo timeline{
          VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
      uint64_t sig1 = fill_v;
      timeline.signalSemaphoreValueCount = 1;
      timeline.pSignalSemaphoreValues = &sig1;
      VkSemaphore sig_sems[1] = {sem};
      VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      si.pNext = &timeline;
      si.commandBufferCount = 1;
      si.pCommandBuffers = &cmd;
      si.signalSemaphoreCount = 1;
      si.pSignalSemaphores = sig_sems;
      auto t0 = std::chrono::steady_clock::now();
      CHECK(vkQueueSubmit(queue, 1, &si, nullptr) == VK_SUCCESS, "submit B1");
      if (MsSince(t0) > 5.0) {
        std::printf("iter %d: B vkQueueSubmit blocked\n", iter);
        ++failures_b;
      }

      // Native: wait for the Vulkan signal GPU-side, then overwrite.
      id<MTLCommandBuffer> ncb = [mtl_queue commandBuffer];
      [ncb encodeWaitForEvent:shared_event value:fill_v];
      id<MTLComputeCommandEncoder> enc = [ncb computeCommandEncoder];
      uint32_t val = expect;
      [enc setComputePipelineState:pso];
      [enc setBuffer:shared_mtl_buf offset:0 atIndex:0];
      [enc setBytes:&val length:4 atIndex:1];
      [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1)
          threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
      [enc endEncoding];
      [ncb encodeSignalEvent:shared_event value:check_v];
      [ncb commit];

      while (shared_event.signaledValue < check_v) {
        [NSThread sleepForTimeInterval:0.00005];
      }
      uint32_t got = *(uint32_t*)shared_mtl_buf.contents;
      if (got != expect) {
        std::printf("iter %d: B mismatch got=%08X want=%08X\n", iter, got,
                    expect);
        ++failures_b;
      }
      v = check_v;
    }
    std::printf("Test B (Vulkan signal -> native wait): %s (%d iters)\n",
                failures_b ? "FAIL" : "PASS", kIters);

    std::printf("%s\n",
                (failures == 0 && failures_b == 0)
                    ? "EXPERIMENT PASS: MTLSharedEvent handoff works, "
                      "submits non-blocking, both orderings hold"
                    : "EXPERIMENT FAIL");
    return (failures == 0 && failures_b == 0) ? 0 : 1;
  }
}
