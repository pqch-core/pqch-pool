/*
 * This file is part of pqch-pool, a fork of the p2pool project for PQCH (PostQuantum Cash).
 * Copyright (c) 2026 The PQCH developers
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

// PQCH: where the miner threads run. RandomX is fastest with one thread per physical core, each thread
// staying on its core (its scratchpad stays in that core's caches). This file pins the miner threads.

#include <string>
#include <vector>

namespace p2pool {
namespace pqch {

// Logical CPUs this process may use, ordered for mining: first one logical CPU of each physical core,
// then the second logical CPU of each core (hyper-threading / SMT), and so on. Empty if unknown.
std::vector<unsigned> mining_cpu_order();

// Pin the calling thread to one logical CPU. False if not supported or refused (the thread keeps running).
bool pin_current_thread(unsigned cpu);

// Let the calling thread run again on every CPU the process may use. A thread starts with the CPUs of
// the thread that created it, so helpers started by a pinned miner thread (the dataset build) call this.
void unpin_current_thread();

// Number of physical cores (0 if unknown), for the log and the hints.
unsigned physical_core_count();

// One line for the log: how to reserve large pages on this system.
std::string large_pages_hint();

} // namespace pqch
} // namespace p2pool
