// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/usb_transport.h"

#include "xbox/usb_host.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace {

constexpr uint8_t PROTOCOL_BULK_ONLY = 0x50;
constexpr uint8_t REQUEST_GET_MAX_LUN = 0xFE;
constexpr uint8_t REQUEST_BULK_ONLY_RESET = 0xFF;
constexpr uint8_t MAX_UNITS = 16;

constexpr uint32_t CONTROL_TIMEOUT_TICKS = 100; // of 10 ms
constexpr uint32_t WAIT_SLICE_MS = 50;
constexpr uint32_t TRANSFER_TIMEOUT_MS = 20000; // cheap drives pause for seconds while they erase
constexpr uint32_t ABORT_TIMEOUT_MS = 200;
constexpr int ATTEMPTS = 3;

constexpr uint32_t WRAPPER_BUFFER_BYTES = 512;
constexpr uint32_t PAGE_BYTES = 4096;

#pragma pack(push, 1)
struct CommandBlockWrapper {
    static constexpr uint32_t SIGNATURE = 0x43425355;
    static constexpr uint8_t FLAG_FROM_DEVICE = 0x80;

    uint32_t signature;
    uint32_t tag;
    uint32_t dataLength;
    uint8_t flags;
    uint8_t unit;
    uint8_t commandLength;
    uint8_t command[16];
};

struct CommandStatusWrapper {
    static constexpr uint32_t SIGNATURE = 0x53425355;
    static constexpr uint8_t STATUS_PASSED = 0;
    static constexpr uint8_t STATUS_REJECTED = 1;

    uint32_t signature;
    uint32_t tag;
    uint32_t residue; // part of dataLength that was not transferred
    uint8_t status;
};
#pragma pack(pop)
static_assert(sizeof(CommandBlockWrapper) == 31 && sizeof(CommandStatusWrapper) == 13,
              "must match the USB specification");

// The devices that are plugged in. They have a lock of their own, because the
// UsbLock can be taken for a long time while a device is being set up.
std::mutex transportsMutex;
std::vector<std::shared_ptr<UsbTransport>> transports;
std::atomic<uint32_t> transportsRevision{0};

bool waitForEvent(KEVENT& event, uint32_t milliseconds)
{
    LARGE_INTEGER timeout;
    timeout.QuadPart = -10000LL * milliseconds; // negative means relative, in units of 100 ns
    return KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, &timeout) == STATUS_SUCCESS;
}

} // namespace

// ---- Devices coming and going (USB thread, UsbLock held) --------------------

void UsbTransport::registerDriver()
{
    static UDEV_DRV_T driver = {onProbe, onDisconnect, nullptr, nullptr};
    usbh_register_driver(&driver);
}

int UsbTransport::onProbe(IFACE_T* interface)
{
    const DESC_IF_T& descriptor = *interface->aif->ifd;
    // The subclass names the command set. Drives use half a dozen different
    // values, memory units 0x42, and all of them understand the same commands.
    if (descriptor.bInterfaceClass != USB_CLASS_MASS_STORAGE || descriptor.bInterfaceProtocol != PROTOCOL_BULK_ONLY)
        return USBH_ERR_NOT_MATCHED;

    EP_INFO_T* const endpointIn = usbh_iface_find_ep(interface, 0, EP_ADDR_DIR_IN | EP_ATTR_TT_BULK);
    EP_INFO_T* const endpointOut = usbh_iface_find_ep(interface, 0, EP_ADDR_DIR_OUT | EP_ATTR_TT_BULK);
    if (!endpointIn || !endpointOut)
        return USBH_ERR_NOT_MATCHED;

    auto transport = std::make_shared<UsbTransport>(interface, endpointIn, endpointOut);
    if (!transport->dataBuffer_ || !transport->wrapperBuffer_)
        return USBH_ERR_MEMORY_OUT;

    interface->context = transport.get();
    std::lock_guard<std::mutex> lock(transportsMutex);
    transports.push_back(std::move(transport));
    ++transportsRevision;
    return USBH_OK;
}

void UsbTransport::onDisconnect(IFACE_T* interface)
{
    std::shared_ptr<UsbTransport> transport;
    {
        std::lock_guard<std::mutex> lock(transportsMutex);
        const auto match = std::find_if(transports.begin(), transports.end(), [interface](const auto& candidate) {
            return candidate.get() == interface->context;
        });
        if (match == transports.end())
            return;

        transport = std::move(*match);
        transports.erase(match);
        ++transportsRevision;
    }

    transport->interface_ = nullptr;
    // Completes whatever the storage worker is waiting for.
    usbh_quit_xfer(interface->udev, transport->endpointIn_);
    usbh_quit_xfer(interface->udev, transport->endpointOut_);
}

// ---- The list of devices (any thread) ---------------------------------------

std::vector<std::shared_ptr<UsbTransport>> UsbTransport::attachedDevices()
{
    std::lock_guard<std::mutex> lock(transportsMutex);
    return transports;
}

std::vector<uint32_t> UsbTransport::attachedIds()
{
    std::vector<uint32_t> ids;
    std::lock_guard<std::mutex> lock(transportsMutex);

    for (const std::shared_ptr<UsbTransport>& transport : transports)
        ids.push_back(transport->id());

    return ids;
}

uint32_t UsbTransport::attachmentRevision()
{
    return transportsRevision;
}

// ---- Creating and releasing -------------------------------------------------

UsbTransport::UsbTransport(IFACE_T* interface, EP_INFO_T* endpointIn, EP_INFO_T* endpointOut)
    : id_(transportsRevision + 1), // unique, as every device that is added raises it, and never 0
      interface_(interface),
      endpointIn_(endpointIn),
      endpointOut_(endpointOut),
      dataBuffer_(static_cast<uint8_t*>(usbh_allocate_memory_pool(MAX_TRANSFER_BYTES, PAGE_BYTES))),
      wrapperBuffer_(static_cast<uint8_t*>(usbh_allocate_memory_pool(WRAPPER_BUFFER_BYTES, WRAPPER_BUFFER_BYTES)))
{
    KeInitializeEvent(&transferDone_, SynchronizationEvent, FALSE);
}

// Runs on the thread that lets go of the transport last. It needs no UsbLock, because the kernel frees the memory.
UsbTransport::~UsbTransport()
{
    if (dataBuffer_)
        usbh_free_memory_pool(dataBuffer_);

    if (wrapperBuffer_)
        usbh_free_memory_pool(wrapperBuffer_);
}

// ---- Commands (storage worker) ----------------------------------------------

uint8_t UsbTransport::unitCount()
{
    UsbLock lock;
    IFACE_T* const interface = interface_;
    if (!interface)
        return 0;

    uint32_t received = 0;
    const int result = usbh_ctrl_xfer(interface->udev, REQ_TYPE_IN | REQ_TYPE_CLASS_DEV | REQ_TYPE_TO_IFACE,
                                      REQUEST_GET_MAX_LUN, 0, interface->if_num, 1, wrapperBuffer_, &received,
                                      CONTROL_TIMEOUT_TICKS);

    // Devices with a single unit may refuse the question.
    const bool hasAnswer = result == USBH_OK && received == 1 && wrapperBuffer_[0] < MAX_UNITS;
    return hasAnswer ? uint8_t(wrapperBuffer_[0] + 1) : 1;
}

UsbTransport::Result UsbTransport::execute(uint8_t unit, const ScsiCommand& command, uint32_t& transferred)
{
    for (int attempt = 1;; ++attempt) {
        const Result result = executeOnce(unit, command, transferred);
        if (result != Result::LinkError)
            return result;

        if (resetDevice() == Result::Disconnected)
            return Result::Disconnected;

        if (attempt == ATTEMPTS)
            return result;
    }
}

UsbTransport::Result UsbTransport::executeOnce(uint8_t unit, const ScsiCommand& command, uint32_t& transferred)
{
    transferred = 0;
    const bool isFromDevice = command.direction == ScsiCommand::Direction::FromDevice;
    const uint32_t tag = nextTag_++;

    CommandBlockWrapper wrapper = {};
    wrapper.signature = CommandBlockWrapper::SIGNATURE;
    wrapper.tag = tag;
    wrapper.dataLength = command.dataLength;
    wrapper.flags = isFromDevice ? CommandBlockWrapper::FLAG_FROM_DEVICE : 0;
    wrapper.unit = unit;
    wrapper.commandLength = command.length;
    std::memcpy(wrapper.command, command.bytes, command.length);
    std::memcpy(wrapperBuffer_, &wrapper, sizeof wrapper);

    uint32_t sent = 0;
    if (const Result result = transfer(endpointOut_, wrapperBuffer_, sizeof wrapper, sent); result != Result::Passed)
        return result;

    if (command.dataLength > 0) {
        if (!isFromDevice)
            std::memcpy(dataBuffer_, command.data, command.dataLength);

        EP_INFO_T* const endpoint = isFromDevice ? endpointIn_ : endpointOut_;
        uint32_t moved = 0;
        const Result result = transfer(endpoint, dataBuffer_, command.dataLength, moved);
        if (result == Result::Disconnected)
            return result;

        // A drive that has less to say than it was asked for stalls the data
        // phase. The status block that follows tells what happened.
        if (result == Result::LinkError) {
            if (const Result cleared = clearStall(endpoint); cleared != Result::Passed)
                return cleared;
        }

        if (isFromDevice)
            std::memcpy(command.data, dataBuffer_, std::min(moved, command.dataLength));
    }

    return readCommandStatus(tag, command.dataLength, transferred);
}

UsbTransport::Result UsbTransport::readCommandStatus(uint32_t tag, uint32_t dataLength, uint32_t& transferred)
{
    uint32_t received = 0;
    Result result = transfer(endpointIn_, wrapperBuffer_, sizeof(CommandStatusWrapper), received);
    if (result == Result::LinkError) { // the specification allows one stall here
        if (result = clearStall(endpointIn_); result == Result::Passed)
            result = transfer(endpointIn_, wrapperBuffer_, sizeof(CommandStatusWrapper), received);
    }

    if (result != Result::Passed)
        return result;

    CommandStatusWrapper wrapper;
    std::memcpy(&wrapper, wrapperBuffer_, sizeof wrapper);
    if (received != sizeof wrapper || wrapper.signature != CommandStatusWrapper::SIGNATURE || wrapper.tag != tag)
        return Result::LinkError;

    transferred = dataLength - std::min(wrapper.residue, dataLength);

    switch (wrapper.status) {
    case CommandStatusWrapper::STATUS_PASSED:   return Result::Passed;
    case CommandStatusWrapper::STATUS_REJECTED: return Result::Rejected;
    default:                                    return Result::LinkError; // "phase error": only a reset helps
    }
}

// ---- Single transfers -------------------------------------------------------

// Runs in the USB interrupt's deferred routine.
void UsbTransport::onTransferDone(UTR_T* transfer)
{
    KeSetEvent(&static_cast<UsbTransport*>(transfer->context)->transferDone_, IO_NO_INCREMENT, FALSE);
}

UsbTransport::Result UsbTransport::transfer(EP_INFO_T* endpoint, uint8_t* buffer, uint32_t size, uint32_t& transferred)
{
    UTR_T* transfer;
    {
        UsbLock lock;
        IFACE_T* const interface = interface_;
        if (!interface)
            return Result::Disconnected;

        transfer = alloc_utr(interface->udev);
        if (!transfer)
            return Result::LinkError;

        transfer->ep = endpoint;
        transfer->buff = buffer;
        transfer->data_len = size;
        transfer->func = onTransferDone;
        transfer->context = this;
        KeResetEvent(&transferDone_);

        if (usbh_bulk_xfer(transfer) != USBH_OK) {
            free_utr(transfer);
            return Result::LinkError;
        }
    }

    const bool isFinished = waitForTransfer(transfer);
    const bool isSuccessful = isFinished && transfer->status == 0;
    transferred = transfer->xfer_len;

    UsbLock lock;

    // An unfinished transfer still belongs to the controller. Losing a few bytes
    // is better than letting it write to memory that has a new owner.
    if (isFinished)
        free_utr(transfer);

    if (!interface_)
        return Result::Disconnected;

    return isSuccessful ? Result::Passed : Result::LinkError;
}

// Returns false in the unlikely case that the controller does not let go of the transfer.
bool UsbTransport::waitForTransfer(UTR_T* transfer)
{
    for (uint32_t waited = 0; waited < TRANSFER_TIMEOUT_MS; waited += WAIT_SLICE_MS) {
        if (waitForEvent(transferDone_, WAIT_SLICE_MS))
            return true;

        // An error in the middle stops the endpoint without completing the transfer.
        if (transfer->status < 0 || !interface_)
            break;
    }

    {
        UsbLock lock;

        if (interface_)
            usbh_quit_utr(transfer);
    }

    return waitForEvent(transferDone_, ABORT_TIMEOUT_MS);
}

UsbTransport::Result UsbTransport::clearStall(EP_INFO_T* endpoint)
{
    UsbLock lock;
    IFACE_T* const interface = interface_;
    if (!interface)
        return Result::Disconnected;

    // Clearing the stall makes the device start over with data packet 0. Dropping
    // the controller's endpoint makes it do the same.
    usbh_quit_xfer(interface->udev, endpoint);
    return usbh_clear_halt(interface->udev, endpoint->bEndpointAddress) == USBH_OK ? Result::Passed : Result::LinkError;
}

UsbTransport::Result UsbTransport::resetDevice()
{
    {
        UsbLock lock;
        IFACE_T* const interface = interface_;
        if (!interface)
            return Result::Disconnected;

        uint32_t transferred = 0;
        usbh_ctrl_xfer(interface->udev, REQ_TYPE_OUT | REQ_TYPE_CLASS_DEV | REQ_TYPE_TO_IFACE, REQUEST_BULK_ONLY_RESET,
                       0, interface->if_num, 0, nullptr, &transferred, CONTROL_TIMEOUT_TICKS);
    }

    if (const Result result = clearStall(endpointIn_); result == Result::Disconnected)
        return result;

    return clearStall(endpointOut_);
}
