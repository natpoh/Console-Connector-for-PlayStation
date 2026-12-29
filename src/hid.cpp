#include "hid.h"

#include <windows.h>
#include <winioctl.h>

#include <cfgmgr32.h>
#include <hidclass.h>
#include <hidsdi.h>

#include <algorithm>
#include <cwctype>

#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "hid.lib")

namespace {

constexpr uint16_t kSony = 0x054c;

// A request of Windows that goes on by itself.
struct Pending {
    OVERLAPPED o = {};
    bool runs = false;
    Pending() { o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~Pending() { CloseHandle(o.hEvent); }
    void Start() {
        ResetEvent(o.hEvent);
        o.Offset = o.OffsetHigh = 0;
        runs = true;
    }
    // Its memory must outlive it.
    void Drop(HANDLE h) {
        DWORD n;
        if (!runs)
            return;
        CancelIoEx(h, &o);
        GetOverlappedResult(h, &o, &n, TRUE);
        runs = false;
    }
};

class Device : public HidDevice {
public:
    Device(HANDLE h, size_t in, size_t out, size_t feature) : m_h(h), m_in(in), m_out(out), m_feature(std::max<size_t>(feature, 64)) {}
    ~Device() override {
        m_reading.Drop(m_h);
        if (m_writing.runs)
            WaitForSingleObject(m_writing.o.hEvent, 100);   // (it may be the one that stops the motors)
        m_writing.Drop(m_h);
        CloseHandle(m_h);
    }

    int Read(uint8_t *to, size_t room) override {
        DWORD n = 0;
        if (!m_reading.runs) {
            m_reading.Start();
            if (!ReadFile(m_h, m_in.data(), static_cast<DWORD>(m_in.size()), nullptr, &m_reading.o) && GetLastError() != ERROR_IO_PENDING)
                return m_reading.runs = false, -1;
        }
        if (!GetOverlappedResult(m_h, &m_reading.o, &n, FALSE)) {
            if (GetLastError() == ERROR_IO_INCOMPLETE)
                return 0;
            return m_reading.runs = false, -1;
        }
        m_reading.runs = false;
        const size_t took = std::min<size_t>(n, room);
        std::copy_n(m_in.begin(), took, to);
        return static_cast<int>(took);
    }

    bool Write(const Bytes &report) override {
        DWORD n = 0;
        if (m_writing.runs && !GetOverlappedResult(m_h, &m_writing.o, &n, FALSE) && GetLastError() == ERROR_IO_INCOMPLETE)
            return false;
        // (Windows wants as many bytes as the device's longest report has)
        std::fill(m_out.begin(), m_out.end(), static_cast<uint8_t>(0));
        std::copy_n(report.begin(), std::min(report.size(), m_out.size()), m_out.begin());
        m_writing.Start();
        if (!WriteFile(m_h, m_out.data(), static_cast<DWORD>(m_out.size()), nullptr, &m_writing.o) && GetLastError() != ERROR_IO_PENDING)
            m_writing.runs = false;   // (it does not take any: no reason to ask again and again)
        return true;
    }

    Bytes Feature(uint8_t id) override {
        Bytes b(m_feature);
        b[0] = id;
        Pending asked;
        asked.Start();
        DWORD n = 0;
        const DWORD size = static_cast<DWORD>(b.size());
        if (!DeviceIoControl(m_h, IOCTL_HID_GET_FEATURE, b.data(), size, b.data(), size, nullptr, &asked.o) && GetLastError() != ERROR_IO_PENDING)
            return {};
        if (WaitForSingleObject(asked.o.hEvent, 300) != WAIT_OBJECT_0)
            return asked.Drop(m_h), Bytes();
        if (!GetOverlappedResult(m_h, &asked.o, &n, FALSE))
            return {};
        b.resize(std::min<size_t>(n, b.size()));
        return b;
    }

private:
    const HANDLE m_h;
    Bytes m_in, m_out;
    const size_t m_feature;
    Pending m_reading, m_writing;
};

} // namespace

// USB:       \\?\hid#vid_054c&pid_09cc&mi_03#...
// Bluetooth: \\?\hid#{00001124-0000-1000-8000-00805f9b34fb}_vid&0002054c_pid&09cc#...
bool Hid::OfPath(const std::wstring &path, HidFound *to) {
    std::wstring s = path;
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const auto number = [&](const wchar_t *name) {   // the last four hex digits after the name
        const size_t at = s.find(name);
        if (at == std::wstring::npos)
            return 0ul;
        const size_t from = at + 4;
        const size_t end = std::min(s.find_first_not_of(L"0123456789abcdef", from), s.size());
        return end - from < 4 ? 0ul : std::wcstoul(s.substr(end - 4, 4).c_str(), nullptr, 16);
    };
    HidFound f;
    f.path = path;
    f.bluetooth = s.find(L"{00001124-") != std::wstring::npos;   // Bluetooth's number for HID
    f.vendor = static_cast<uint16_t>(number(f.bluetooth ? L"vid&" : L"vid_"));
    f.product = static_cast<uint16_t>(number(f.bluetooth ? L"pid&" : L"pid_"));
    if (!f.vendor || !f.product)
        return false;
    *to = f;
    return true;
}

std::vector<HidFound> Hid::List() {
    GUID hid;
    HidD_GetHidGuid(&hid);
    std::vector<wchar_t> names;
    CONFIGRET r = CR_BUFFER_SMALL;
    for (int i = 0; i < 5 && r == CR_BUFFER_SMALL; i++) {   // (one may come in between)
        ULONG size = 0;
        if (CM_Get_Device_Interface_List_SizeW(&size, &hid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
            return {};
        names.assign(size + 1, 0);
        r = CM_Get_Device_Interface_ListW(&hid, nullptr, names.data(), size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    }
    std::vector<HidFound> l;
    HidFound f;
    if (r == CR_SUCCESS)
        for (const wchar_t *p = names.data(); *p; p += std::wcslen(p) + 1)
            if (OfPath(p, &f) && f.vendor == kSony)
                l.push_back(f);
    return l;
}

std::unique_ptr<HidDevice> Hid::Open(const HidFound &f, bool *held) {
    *held = false;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (const DWORD want : {GENERIC_READ | GENERIC_WRITE, GENERIC_READ})   // (without writing it cannot shake)
        if (h == INVALID_HANDLE_VALUE)
            h = CreateFileW(f.path.c_str(), want, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        *held = GetLastError() == ERROR_SHARING_VIOLATION || GetLastError() == ERROR_ACCESS_DENIED;
        return nullptr;
    }
    PHIDP_PREPARSED_DATA about = nullptr;
    HIDP_CAPS caps = {};
    if (HidD_GetPreparsedData(h, &about)) {
        HidP_GetCaps(about, &caps);
        HidD_FreePreparsedData(about);
    }
    const bool gamepad = caps.UsagePage == HID_USAGE_PAGE_GENERIC &&
                         (caps.Usage == HID_USAGE_GENERIC_GAMEPAD || caps.Usage == HID_USAGE_GENERIC_JOYSTICK);
    if (!gamepad || !caps.InputReportByteLength) {
        CloseHandle(h);
        return nullptr;
    }
    return Over(h, caps.InputReportByteLength, caps.OutputReportByteLength, caps.FeatureReportByteLength);
}

std::unique_ptr<HidDevice> Hid::Over(void *handle, size_t in, size_t out, size_t feature) {
    return std::make_unique<Device>(handle, in, out, feature);
}
