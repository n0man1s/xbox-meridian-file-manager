// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/partition_table.h"
#include "core/volume.h"

// Recognizes and mounts whatever file system a partition holds. `scheme` is how findPartitions()
// found it. `type` is set even when mounting fails, so that the user can be told what was found.
Status mountPartition(std::shared_ptr<BlockDevice> disk, const Partition& partition, PartitionScheme scheme,
                      FileSystemType& type, std::unique_ptr<Volume>& volume);
