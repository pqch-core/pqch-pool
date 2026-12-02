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

#include "common.h" // MSVC warning settings (/Wall /WX) and <windows.h>, as every other file of the project
#include "pqch_cpu.h"

#include <algorithm>
#include <map>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <fstream>
#include <sched.h>
#include <sstream>
#include <unistd.h>
#include <thread>
#endif

namespace p2pool {
namespace pqch {

namespace {

#ifdef _WIN32
// The project builds for _WIN32_WINNT 0x0600 (Vista), whose headers do not declare these Windows 7 functions:
// take them from kernel32 at run time (every supported Windows has them).
typedef BOOL(WINAPI* GetLpiEx)(LOGICAL_PROCESSOR_RELATIONSHIP, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, PDWORD);
typedef BOOL(WINAPI* SetGroupAff)(HANDLE, const GROUP_AFFINITY*, PGROUP_AFFINITY);

template<typename T>
T kernel32(const char* name)
{
	HMODULE k = GetModuleHandleW(L"kernel32.dll");
	return k ? reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(k, name))) : nullptr;
}
#endif

// For each physical core, its logical CPUs in increasing order; cores ordered by their first logical CPU.
std::vector<std::vector<unsigned>> cores()
{
	std::vector<std::vector<unsigned>> out;
#ifdef _WIN32
	// Windows numbers logical CPUs inside processor groups (64 per group); this miner uses group 0 only,
	// which covers every desktop and laptop CPU (up to 64 logical CPUs).
	const GetLpiEx get_info = kernel32<GetLpiEx>("GetLogicalProcessorInformationEx");
	if (!get_info) return out;
	DWORD len = 0;
	get_info(RelationProcessorCore, nullptr, &len);
	if (len == 0) return out;
	std::vector<char> buf(len);
	auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
	if (!get_info(RelationProcessorCore, info, &len)) return out;
	for (DWORD off = 0; off < len;) {
		auto* p = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + off);
		if ((p->Relationship == RelationProcessorCore) && (p->Processor.GroupCount >= 1) && (p->Processor.GroupMask[0].Group == 0)) {
			std::vector<unsigned> c;
			const KAFFINITY m = p->Processor.GroupMask[0].Mask;
			for (unsigned i = 0; i < 64; ++i) {
				if (m & (static_cast<KAFFINITY>(1) << i)) c.push_back(i);
			}
			if (!c.empty()) out.push_back(c);
		}
		if (p->Size == 0) break;
		off += p->Size;
	}
#elif defined(__linux__)
	cpu_set_t allowed;
	CPU_ZERO(&allowed);
	const bool have_mask = (sched_getaffinity(0, sizeof(allowed), &allowed) == 0);
	std::map<unsigned, std::vector<unsigned>> by_first; // first sibling -> siblings this process may use
	const unsigned n = std::max(1u, std::thread::hardware_concurrency());
	for (unsigned cpu = 0; cpu < std::max(n, 1024u) && cpu < CPU_SETSIZE; ++cpu) {
		if (have_mask && !CPU_ISSET(cpu, &allowed)) continue;
		std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology/thread_siblings_list");
		std::string list;
		if (!f || !std::getline(f, list)) {
			if (!have_mask && cpu >= n) break;
			continue;
		}
		// "0,8" or "0-1": the first number is the core's first logical CPU
		unsigned first = 0;
		std::istringstream s(list);
		if (!(s >> first)) first = cpu;
		by_first[first].push_back(cpu);
	}
	for (auto& kv : by_first) {
		std::sort(kv.second.begin(), kv.second.end());
		out.push_back(kv.second);
	}
#endif
	std::sort(out.begin(), out.end(), [](const std::vector<unsigned>& a, const std::vector<unsigned>& b) { return a[0] < b[0]; });
	return out;
}

} // namespace

std::vector<unsigned> mining_cpu_order()
{
	const std::vector<std::vector<unsigned>> c = cores();
	std::vector<unsigned> order;
	size_t depth = 0;
	for (const auto& v : c) depth = std::max(depth, v.size());
	for (size_t k = 0; k < depth; ++k) {
		for (const auto& v : c) {
			if (k < v.size()) order.push_back(v[k]);
		}
	}
	return order;
}

unsigned physical_core_count()
{
	return static_cast<unsigned>(cores().size());
}

bool pin_current_thread(unsigned cpu)
{
#ifdef _WIN32
	if (cpu >= 64) return false;
	const SetGroupAff set_aff = kernel32<SetGroupAff>("SetThreadGroupAffinity");
	if (!set_aff) return false;
	GROUP_AFFINITY a{};
	a.Group = 0;
	a.Mask = static_cast<KAFFINITY>(1) << cpu;
	return set_aff(GetCurrentThread(), &a, nullptr) != 0;
#elif defined(__linux__)
	if (cpu >= CPU_SETSIZE) return false;
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	return sched_setaffinity(0, sizeof(set), &set) == 0; // 0: the calling thread
#else
	(void)cpu;
	return false;
#endif
}

void unpin_current_thread()
{
#ifdef _WIN32
	DWORD_PTR process = 0, system = 0;
	if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && process) {
		SetThreadAffinityMask(GetCurrentThread(), process);
	}
#elif defined(__linux__)
	// The main thread (its id is the process id) is never pinned: take its CPUs.
	cpu_set_t set;
	CPU_ZERO(&set);
	if (sched_getaffinity(getpid(), sizeof(set), &set) == 0) {
		sched_setaffinity(0, sizeof(set), &set);
	}
#endif
}

std::string large_pages_hint()
{
#ifdef _WIN32
	return "on Windows, give your account the right 'Lock pages in memory' (secpol.msc, Local Policies, "
		"User Rights Assignment), sign out and in again, and run the miner as administrator";
#elif defined(__linux__)
	return "on Linux, reserve them once: sudo sysctl -w vm.nr_hugepages=1100 (about 2.2 GB; add 1 per miner "
		"thread beyond 60), and to keep it: echo vm.nr_hugepages=1100 | sudo tee /etc/sysctl.d/90-pqch-hugepages.conf";
#else
	return "large pages are not available on this system";
#endif
}

} // namespace pqch
} // namespace p2pool
