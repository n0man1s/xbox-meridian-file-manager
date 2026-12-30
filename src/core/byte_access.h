// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

// Byte-addressed access to a device. Whole sectors move directly between the
// device and the caller's buffer; only the ragged edges take a detour.
Status readBytes(BlockDevice& device, uint64_t offset, void* buffer, uint32_t size);
Status writeBytes(BlockDevice& device, uint64_t offset, const void* buffer, uint32_t size);

// Like writeBytes(), but for the end of a new file. The rest of its last sector belongs to nobody,
// so it is filled with zeros instead of being read before.
Status appendBytes(BlockDevice& device, uint64_t offset, const void* buffer, uint32_t size);
