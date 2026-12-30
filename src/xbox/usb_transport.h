// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/status.h"

#include <usbh_lib.h>
#include <xboxkrnl/xboxkrnl.h>

#include <memory>
#include <vector>

// A SCSI command on its way to a USB drive.
struct ScsiCommand {
    enum class Direction : uint8_t { None, FromDevice, ToDevice };

    uint8_t bytes[16] = {};
    uint8_t length = 6;
    Direction direction = Direction::None;
    void* data = nullptr;
    uint32_t dataLength = 0; // at most UsbTransport::MAX_TRANSFER_BYTES
};

// Talks to one USB mass storage device: the "Bulk-Only Transport" that every
// flash drive, card reader, USB hard drive and Xbox memory unit speaks.
//
// nxdk has a driver for these too. It assumes 512-byte sectors, does not recover
// from errors and turns memory units away, which is why the app brings its own.
//
// Threads: the USB thread creates and detaches transports, the storage worker
// executes commands. Everything that belongs to the USB stack is only touched
// with the UsbLock held and after checking that the device is still there.
class UsbTransport {
public:
    static constexpr uint32_t MAX_TRANSFER_BYTES = 64 * 1024;

    enum class Result : uint8_t {
        Passed,
        Rejected,    // the drive processed the command and reported an error: ask for sense data
        LinkError,   // the drive did not respond properly, even after a reset
        Disconnected,
    };

    static void registerDriver();

    // All devices that are plugged in at the moment. The storage worker should be the
    // only one to hold on to them. Others keep their ids, which are never given to another device.
    static std::vector<std::shared_ptr<UsbTransport>> attachedDevices();
    static std::vector<uint32_t> attachedIds();

    // Grows whenever a device comes or goes.
    static uint32_t attachmentRevision();

    UsbTransport(IFACE_T* interface, EP_INFO_T* endpointIn, EP_INFO_T* endpointOut);
    ~UsbTransport();
    UsbTransport(const UsbTransport&) = delete;
    UsbTransport& operator=(const UsbTransport&) = delete;

    uint32_t id() const { return id_; }
    bool isAttached() const { return interface_ != nullptr; }

    // Number of independent drives in the device, such as the slots of a card reader.
    uint8_t unitCount();

    // `transferred` receives the number of data bytes that the device handled.
    Result execute(uint8_t unit, const ScsiCommand& command, uint32_t& transferred);

private:
    static int onProbe(IFACE_T* interface);
    static void onDisconnect(IFACE_T* interface);
    static void onTransferDone(UTR_T* transfer);

    Result executeOnce(uint8_t unit, const ScsiCommand& command, uint32_t& transferred);
    Result readCommandStatus(uint32_t tag, uint32_t dataLength, uint32_t& transferred);
    Result transfer(EP_INFO_T* endpoint, uint8_t* buffer, uint32_t size, uint32_t& transferred);
    bool waitForTransfer(UTR_T* transfer);
    Result clearStall(EP_INFO_T* endpoint);
    Result resetDevice();

    const uint32_t id_;

    // Null once the device is gone. The USB stack frees it right after that.
    IFACE_T* volatile interface_;
    EP_INFO_T* endpointIn_;
    EP_INFO_T* endpointOut_;

    uint8_t* dataBuffer_;    // the USB controller can only reach contiguous, uncached memory
    uint8_t* wrapperBuffer_; // for command and status blocks
    KEVENT transferDone_;
    uint32_t nextTag_ = 1;
};
