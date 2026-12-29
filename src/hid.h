//
// The PlayStation pads on this PC, as Windows' own HID gives them, over USB and Bluetooth.
#pragma once

#include "bytes.h"

#include <memory>

struct HidFound {
    std::wstring path;
    uint16_t vendor = 0, product = 0;
    bool bluetooth = false;
};

// One open device. Feature may be called on one thread, and only then the rest on another.
class HidDevice {
public:
    virtual ~HidDevice() = default;
    // How long the next waiting report is; 0: none waits; -1: the device is gone.
    virtual int Read(uint8_t *to, size_t room) = 0;
    // False: it cannot be taken now.
    virtual bool Write(const Bytes &report) = 0;
    // Empty where there is none.
    virtual Bytes Feature(uint8_t id) = 0;
};

namespace Hid {

// What the name of a device says of it; false: it is of no kind known here.
bool OfPath(const std::wstring &path, HidFound *to);
// Sony's, all that are plugged in or linked now.
std::vector<HidFound> List();
// Beside other programs that read it. Nothing where it is no gamepad, or cannot be opened;
// `held`: another program keeps it for itself, so that it is worth another try.
std::unique_ptr<HidDevice> Open(const HidFound &f, bool *held);
// One over a handle that is open for overlapped use, and is closed with it; the lengths of its longest reports.
std::unique_ptr<HidDevice> Over(void *handle, size_t in, size_t out, size_t feature);

} // namespace Hid
