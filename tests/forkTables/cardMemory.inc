// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The functions of cardMemory.h's BufferCache (included by the tests inside Libs::Graphics, behind engine.h).

// --- What the card writes, and how it gets into guest memory -------------------------------------------------------

void BufferCache::CardWrites(uint64_t address, std::span<const uint32_t> values, uint32_t before, uint32_t after) {
	// (Bound: the card's copy of what it has not written is guest memory's.)
	const auto begin = address - before * 4u;
	const auto size  = (values.size() + before + after) * 4u;
	{
		const std::shared_lock lock(g_memory.lock);
		for (auto at = begin; at < begin + size; at += 4u) {
			if (!m_card.contains(at)) {
				m_card[at] = *reinterpret_cast<const uint32_t*>(at);
			}
		}
	}
	for (size_t i = 0; i < values.size(); i++) {
		m_card[address + i * 4u] = values[i];
	}
	ForkNote("written range");
	if (m_gpu_modified_ranges.Add(begin, size)) {
		m_gpu_dirty_generation++;
	}
	NoteGpuWrite(begin, size);
	const std::lock_guard lock(g_memory.tracker);
	(void)g_memory.AllPages(begin, size, [](uint32_t page) {
		g_memory.token[page]      = 0; // A download that is on its way does not let the page go any more.
		g_memory.held[page]       = true;
		g_memory.game_wrote[page] = false;
		return true;
	});
}

void BufferCache::CardStores(uint64_t address, uint32_t value) {
	NoteAddressWrites(1);
	m_card[address] = value;
}

void BufferCache::StartDownload(uint64_t address, uint64_t size, bool own_queue) {
	ForkNote("readback");
	const auto first = g_memory.Address(g_memory.Page(address) * GuestMemory::PageWords);
	const auto end   = g_memory.Address(g_memory.Page(address + size - 1u) * GuestMemory::PageWords) + TRACKER_PAGE_SIZE;
	Download   download;
	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	(void)InflightWriteTick(first, end, m_scheduler.CurrentTick() - 1u); // (Drops what is done from the write log.)
	uint64_t total = 0;
	m_gpu_modified_ranges.ForEachInRange(first, end - first, [&](uint64_t begin, uint64_t last) {
		ranges.emplace_back(begin, last - begin);
		auto& words = download.bytes.emplace_back(begin, std::vector<uint32_t> {}).second;
		for (auto at = begin; at < last; at += 4u) {
			words.push_back(m_card.at(at));
		}
		total += last - begin;
	});
	if (ranges.empty()) {
		return;
	}
	m_gpu_modified_ranges.Subtract(first, end - first);
	download.token = ++m_readback_token;
	EXIT_IF(download.token >= m_scheduler.published.size());
	{
		const std::lock_guard lock(g_memory.tracker);
		for (uint32_t page = g_memory.Page(first); page <= g_memory.Page(end - 1u); page++) {
			if (g_memory.held[page]) {
				g_memory.token[page] = download.token;
				download.pages.emplace_back(g_memory.Address(page * GuestMemory::PageWords), TRACKER_PAGE_SIZE);
			}
		}
	}
	PruneInFlight();
	m_gpu_dirty_generation++;
	auto& inflight  = m_inflight_downloads.emplace_back();
	inflight.tick   = download.token;
	inflight.ranges = std::move(ranges);
#ifdef FORK_TABLES_COUNTED
	NoteDownload(inflight, download.token);
#endif
	if (own_queue) {
		auto request            = std::make_shared<QueuedReadback>();
		request->download       = std::make_unique<Buffer>(total);
		request->buffer_address = first;
		request->token          = download.token;
		request->total_size     = total;
		request->pages          = download.pages;
		uint64_t to             = 0;
		for (const auto& [at, words]: download.bytes) {
			request->copies.push_back({at - first, to, words.size() * 4u});
			std::memcpy(request->download->Mapped().data() + to, words.data(), words.size() * 4u);
			to += words.size() * 4u;
		}
		inflight.queued = download.queued = request;
	}
	const std::lock_guard lock(m_downloads_lock);
	m_downloads.push_back(std::move(download));
}

void BufferCache::Tracker::FinalizeReadback(uint64_t address, uint64_t size, uint64_t token) {
	const std::lock_guard lock(g_memory.tracker);
	(void)g_memory.AllPages(address, size, [&](uint32_t page) {
		if (g_memory.token[page] == token) {
			g_memory.token[page] = 0;
			g_memory.held[page]  = false;
		}
		return true;
	});
}

bool BufferCache::Arrives() {
	const std::lock_guard lock(m_downloads_lock);
	if (m_downloads.empty()) {
		return false;
	}
	const auto download = std::move(m_downloads.front());
	m_downloads.pop_front();
	if (download.queued != nullptr) {
		PublishQueuedReadback(*download.queued);
	} else { // DownloadBufferMemory's order: the bytes, the pages, the kept tables; the tick is the scheduler's.
		std::vector<vk::BufferCopy> copies;
		std::vector<uint32_t>       all;
		for (const auto& [address, words]: download.bytes) {
			LibKernel::Memory::WriteBacking(address, words.data(), words.size() * 4u);
			copies.push_back({address - g_memory.Address(0), all.size() * 4u, words.size() * 4u});
			all.insert(all.end(), words.begin(), words.end());
		}
		for (const auto& [address, bytes]: download.pages) {
			Tracker::FinalizeReadback(address, bytes, download.token);
		}
#ifdef FORK_TABLES_COUNTED
		TellOldTables(download.token, copies, g_memory.Address(0), reinterpret_cast<const uint8_t*>(all.data()));
#endif
	}
	m_scheduler.published[download.token] = true;
	return true;
}

void BufferCache::ReadOnGpuThread(uint64_t address, uint32_t* data, uint64_t size) {
	const bool held = !g_memory.AllPages(address, size, [](uint32_t page) { return !g_memory.held[page]; });
	if (held && HasGpuDirtyBytes(address, size)) {
		StartDownload(address, size, true);
		while (HasGpuDirtyBytes(address, size)) {
			(void)Arrives();
		}
	}
	const std::shared_lock lock(g_memory.lock);
	std::memcpy(data, reinterpret_cast<const void*>(address), size);
}

void BufferCache::GameWrites(uint64_t address, uint32_t value) {
	const auto page = g_memory.Page(address);
	if (g_memory.held[page]) {
		StartDownload(address, 4u, true);
		while (g_memory.held[page]) {
			(void)Arrives();
		}
	}
	m_card.erase(address); // (Uploaded again before the card uses it.)
	g_memory.game_wrote[page] = true;
	const std::lock_guard lock(g_memory.lock);
	*reinterpret_cast<uint32_t*>(address) = value;
}

void BufferCache::LabelWrite(uint64_t address, uint32_t value) {
	ForkNote("label write");
	while (InFlightIntersects(address, 4u)) { // (CanOverwriteGpuBytes is false, and the write waits as the game's does.)
		(void)Arrives();
	}
	m_gpu_modified_ranges.Subtract(address, 4u);
	m_gpu_dirty_generation++;
	LibKernel::Memory::WriteBacking(address, &value, 4u);
	m_card[address] = value;
	const auto page = g_memory.Address(g_memory.Page(address) * GuestMemory::PageWords);
	if (!m_gpu_modified_ranges.Intersects(page, TRACKER_PAGE_SIZE) && !InFlightIntersects(page, TRACKER_PAGE_SIZE)) {
		g_memory.held[g_memory.Page(address)] = false;
	}
}

void BufferCache::DownloadAll() {
	StartDownload(g_memory.Address(0), g_memory.words.size() * 4u, true);
	while (Arrives()) {
	}
}
