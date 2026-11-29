#include "app/update_hardware.h"

#include <QDir>
#include <QFile>
#include <QLibrary>
#include <QRegularExpression>
#include <QString>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <dxgi.h>
#endif

namespace forevertas::app {
namespace {

int NvidiaComputeCapability() {
#if defined(Q_OS_WIN)
    QLibrary cudaDriver(QStringLiteral("nvcuda"));
#else
    QLibrary cudaDriver(QStringLiteral("libcuda.so.1"));
#endif
    if (!cudaDriver.load()) return 0;
    using Init = int (*)(unsigned int);
    using GetCount = int (*)(int *);
    using GetDevice = int (*)(int *, int);
    using GetAttribute = int (*)(int *, int, int);
    const auto init = reinterpret_cast<Init>(cudaDriver.resolve("cuInit"));
    const auto count = reinterpret_cast<GetCount>(cudaDriver.resolve("cuDeviceGetCount"));
    const auto device = reinterpret_cast<GetDevice>(cudaDriver.resolve("cuDeviceGet"));
    const auto attribute = reinterpret_cast<GetAttribute>(cudaDriver.resolve("cuDeviceGetAttribute"));
    int deviceCount = 0;
    int firstDevice = 0;
    int major = 0;
    int minor = 0;
    if (init && count && device && attribute &&
        init(0) == 0 && count(&deviceCount) == 0 && deviceCount > 0 &&
        device(&firstDevice, 0) == 0 &&
        attribute(&major, 75, firstDevice) == 0 &&
        attribute(&minor, 76, firstDevice) == 0) {
        return major * 10 + minor;
    }
    return 0;
}

// An AMD card the HIP module is built for (RX 7000: gfx1100-1102, RX 9000:
// gfx1200-1201). Asked without a graphics API: Vulkan loads every driver
// installed, which can take minutes.
bool AmdRadeonRx7000Or9000() {
#if defined(Q_OS_WIN)
    // the adapters' names, from DXGI (no device is created)
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    if (dxgi == nullptr) return false;
    using CreateFactory = HRESULT(WINAPI *)(REFIID, void **);
    const auto create = reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
    bool found = false;
    IDXGIFactory1 *factory = nullptr;
    if (create != nullptr &&
        SUCCEEDED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory)))) {
        static const QRegularExpression supportedName(
                QStringLiteral("\\bRadeon\\s+RX\\s+[79][0-9]{3}\\b"),
                QRegularExpression::CaseInsensitiveOption);
        IDXGIAdapter1 *adapter = nullptr;
        for (UINT i = 0; !found && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 description{};
            if (SUCCEEDED(adapter->GetDesc1(&description)) && description.VendorId == 0x1002 &&
                supportedName.match(QString::fromWCharArray(description.Description)).hasMatch()) {
                found = true;
            }
            adapter->Release();
        }
        factory->Release();
    }
    FreeLibrary(dxgi);
    return found;
#elif defined(Q_OS_LINUX)
    // the amdgpu driver's compute nodes: "gfx_target_version 120001" is gfx1201
    const QDir nodes(QStringLiteral("/sys/class/kfd/kfd/topology/nodes"));
    static const QRegularExpression version(QStringLiteral("^gfx_target_version\\s+(\\d+)\\s*$"),
                                            QRegularExpression::MultilineOption);
    for (const QString &node : nodes.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile properties(nodes.filePath(node + QStringLiteral("/properties")));
        if (!properties.open(QIODevice::ReadOnly)) continue;
        const auto match = version.match(QString::fromLatin1(properties.readAll()));
        if (!match.hasMatch()) continue;
        switch (match.captured(1).toInt()) {
        case 110000: case 110001: case 110002: case 120000: case 120001:
            return true;
        default:
            break;
        }
    }
    return false;
#else
    return false;
#endif
}

}  // namespace

UpdateHardware DetectUpdateHardware() {
    UpdateHardware hardware;
    hardware.nvidiaComputeCapability = NvidiaComputeCapability();
    hardware.amdRadeonRx7000Or9000 = AmdRadeonRx7000Or9000();
    return hardware;
}

} // namespace forevertas::app
