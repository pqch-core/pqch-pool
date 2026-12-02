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

#include "common.h"
#include "pqch_pow.h"
#include "pqch_cpu.h"
#include "randomx.h"
#include <algorithm>
#include <atomic>
#include <thread>

LOG_CATEGORY(PqchPoW)

namespace p2pool {
namespace pqch {

namespace {

// Same flags as pqchd (pow_randomx.cpp): light mode; V2 only affects the virtual machine.
randomx_flags cache_flags(bool jit)
{
	int f = randomx_get_flags();
	f &= ~(RANDOMX_FLAG_FULL_MEM | RANDOMX_FLAG_LARGE_PAGES | RANDOMX_FLAG_V2);
	if (!jit) f &= ~(RANDOMX_FLAG_JIT | RANDOMX_FLAG_SECURE);
	return static_cast<randomx_flags>(f);
}

std::atomic<unsigned> g_vms{ 0 };       // fast-mode VMs alive
std::atomic<unsigned> g_vmsLarge{ 0 };  // ... with the scratchpad in large pages

} // namespace

void PowHasher::vm_counts(unsigned& with_large_pages, unsigned& total)
{
	with_large_pages = g_vmsLarge.load();
	total = g_vms.load();
}

PowDataset::~PowDataset()
{
	if (m_dataset) randomx_release_dataset(m_dataset);
	if (m_cache) randomx_release_cache(m_cache);
}

bool PowDataset::prepare(const hash& key, unsigned threads)
{
	if (m_ready && (key == m_key)) return true;
	m_ready = false;

	if (!m_cache) {
		m_cache = randomx_alloc_cache(cache_flags(true));
		if (!m_cache) m_cache = randomx_alloc_cache(cache_flags(false));
	}
	if (!m_dataset) {
		int f = randomx_get_flags() | RANDOMX_FLAG_FULL_MEM | RANDOMX_FLAG_LARGE_PAGES;
		m_dataset = randomx_alloc_dataset(static_cast<randomx_flags>(f));
		m_largePages = (m_dataset != nullptr);
		if (!m_dataset) m_dataset = randomx_alloc_dataset(static_cast<randomx_flags>(f & ~RANDOMX_FLAG_LARGE_PAGES));
		if (m_dataset) {
			if (m_largePages) {
				LOGINFO(0, "RandomX dataset in large pages");
			}
			else {
				LOGWARN(0, "RandomX dataset NOT in large pages (slower); " << large_pages_hint());
			}
		}
	}
	if (!m_cache || !m_dataset) {
		LOGERR(0, "RandomX fast mode: cannot allocate the dataset (about 2 GiB of memory)");
		return false;
	}

	const uint64_t t0 = microseconds_since_epoch();
	randomx_init_cache(m_cache, key.h, HASH_SIZE);
	const unsigned long items = randomx_dataset_item_count();
	threads = std::max(1u, threads);
	std::vector<std::thread> workers;
	for (unsigned i = 0; i < threads; ++i) {
		const unsigned long start = items * i / threads;
		const unsigned long end = items * (i + 1) / threads;
		workers.emplace_back([this, start, end]() {
			// started by a miner thread pinned to one CPU: without this every builder would share that CPU
			unpin_current_thread();
			randomx_init_dataset(m_dataset, m_cache, start, end - start);
		});
	}
	for (std::thread& w : workers) w.join();

	m_key = key;
	m_ready = true;
	++m_generation;
	LOGINFO(1, "RandomX dataset ready in " << (microseconds_since_epoch() - t0) / 1000 << " ms");
	return true;
}

bool PowHasher::use_dataset(const PowDataset& d)
{
	if (m_vm && (m_datasetGeneration == d.generation())) return true;
	release();
	// The scratchpad (2 MiB per thread) in large pages when the system has them, as the dataset.
	const int base = cache_flags(true) | RANDOMX_FLAG_FULL_MEM | RANDOMX_FLAG_V2;
	for (int f : { base | RANDOMX_FLAG_LARGE_PAGES, base, (base & ~(RANDOMX_FLAG_JIT | RANDOMX_FLAG_SECURE)) }) {
		m_vm = randomx_create_vm(static_cast<randomx_flags>(f), nullptr, d.dataset());
		if (m_vm) {
			m_vmLargePages = (f & RANDOMX_FLAG_LARGE_PAGES) != 0;
			break;
		}
	}
	if (!m_vm) {
		LOGERR(0, "RandomX fast mode: cannot create a virtual machine");
		return false;
	}
	++g_vms;
	if (m_vmLargePages) ++g_vmsLarge;
	m_datasetGeneration = d.generation();
	return true;
}

PowHasher::~PowHasher()
{
	release();
}

void PowHasher::release()
{
	if (m_vm && m_datasetGeneration) {
		--g_vms;
		if (m_vmLargePages) --g_vmsLarge;
	}
	m_vmLargePages = false;
	if (m_vm) randomx_destroy_vm(m_vm);
	if (m_cache) randomx_release_cache(m_cache);
	m_vm = nullptr;
	m_cache = nullptr;
	m_haveKey = false;
	m_datasetGeneration = 0;
}

bool PowHasher::set_key(const void* key, size_t size)
{
	const uint8_t* k = static_cast<const uint8_t*>(key);
	if (m_haveKey && (m_key.size() == size) && std::equal(m_key.begin(), m_key.end(), k)) {
		return true;
	}
	release();

	for (bool jit : { true, false }) {
		m_cache = randomx_alloc_cache(cache_flags(jit));
		if (!m_cache) continue;
		randomx_init_cache(m_cache, key, size);
		m_vm = randomx_create_vm(static_cast<randomx_flags>(cache_flags(jit) | RANDOMX_FLAG_V2), m_cache, nullptr);
		if (m_vm) break;
		randomx_release_cache(m_cache);
		m_cache = nullptr;
	}
	if (!m_vm) {
		LOGERR(0, "RandomX: could not allocate a cache and a virtual machine");
		return false;
	}
	m_key.assign(k, k + size);
	m_haveKey = true;
	return true;
}

hash PowHasher::calculate(const void* data, size_t size)
{
	hash h;
	if (m_vm) {
		randomx_calculate_hash(m_vm, data, size, h.h);
	}
	return h;
}

} // namespace pqch
} // namespace p2pool
