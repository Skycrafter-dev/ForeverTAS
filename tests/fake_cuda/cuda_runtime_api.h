// The few CUDA runtime calls ForeverTAS itself makes, answered by the pretend
// card of tests/gpu_memory_fault_tests.cpp (no CUDA toolkit, no GPU).
#ifndef FOREVERTAS_TESTS_FAKE_CUDA_RUNTIME_API_H
#define FOREVERTAS_TESTS_FAKE_CUDA_RUNTIME_API_H

#include <cstddef>

enum cudaError_t { cudaSuccess = 0, cudaErrorMemoryAllocation = 2 };
enum cudaDeviceAttr { cudaDevAttrKernelExecTimeout = 17 };
struct cudaDeviceProp {
    int maxThreadsPerBlock = 1024;
    int maxGridSize[3] = {2147483647, 65535, 65535};
    int regsPerBlock = 65536;
    int regsPerMultiprocessor = 65536;
    int maxThreadsPerMultiProcessor = 2048;
    int maxBlocksPerMultiProcessor = 24;
    int multiProcessorCount = 30;
};

cudaError_t cudaMemGetInfo(std::size_t *free, std::size_t *total);
inline cudaError_t cudaGetDevice(int *device) { return *device = 0, cudaSuccess; }
inline cudaError_t cudaGetDeviceProperties(cudaDeviceProp *p, int) { return *p = {}, cudaSuccess; }
inline cudaError_t cudaDeviceGetAttribute(int *value, cudaDeviceAttr, int) { return *value = 0, cudaSuccess; }
inline cudaError_t cudaGetLastError() { return cudaSuccess; }
inline cudaError_t cudaDeviceSynchronize() { return cudaSuccess; }
inline const char *cudaGetErrorName(cudaError_t) { return "cudaError"; }
inline const char *cudaGetErrorString(cudaError_t) { return "pretend error"; }

#endif
