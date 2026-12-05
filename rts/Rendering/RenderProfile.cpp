/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "RenderProfile.h"

#include <array>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <unordered_map>
#include <vector>

#include "Rendering/GL/myGL.h"
#include "System/Platform/Threading.h"
#include "System/Log/ILog.h"

namespace RenderProfile {
thread_local Work* currentWork = nullptr;

namespace {
constexpr size_t PassCount = static_cast<size_t>(Pass::Count);
constexpr size_t QueryBudget = 128;
constexpr size_t PendingLimit = 8;
constexpr size_t HistoryLimit = 64;
constexpr uint32_t ReadDelay = 3;

using Clock = std::chrono::steady_clock;

struct Row {
	// Parent is recorded from the actual scope stack. Zero means the Draw row.
	Pass parent = Pass::Draw;
	uint32_t visits = 0;
	uint64_t cpuNs = 0;
	uint64_t gpuNs = 0;
	uint64_t selfCpuNs = 0;
	uint64_t selfGpuNs = 0;
	Work work;
};

struct Sample {
	uint32_t sequence = 0;
	uint32_t drawFrame = 0;
	int32_t simFrame = 0;
	bool gpu = false;
	std::array<Row, PassCount> rows;
	// Dense by (pass, kind, LOD) during collection. Publish only nonzero bins.
	std::array<std::array<std::vector<uint32_t>, 2>, PassCount> models;
};

struct Boundary {
	Pass nextPass; // owns the interval following this timestamp
	Pass begins;
	Pass ends;
	Clock::time_point time;
};

struct PendingFrame {
	Sample sample;
	std::array<GLuint, QueryBudget> queries{};
	std::array<Boundary, QueryBudget> boundaries;
	size_t boundaryCount = 0;
};

bool enabled = false;
uint32_t sequence = 0;
std::array<PendingFrame, PendingLimit> pending;
std::array<Sample, HistoryLimit> history;
size_t historyStart = 0;
size_t historyCount = 0;
size_t pendingStart = 0;
size_t pendingCount = 0;
PendingFrame* frame = nullptr;
bool extraStats = false;
std::array<Work, static_cast<size_t>(WorkPass::Count)> extraWork;
uint64_t decals = 0;
uint64_t nanoParticles = 0;
std::array<uint64_t, 2> legacyParticles;
uint64_t overlapCaptureUs = 0;

std::array<Pass, PassCount> stack;
size_t depth = 0;
std::array<std::array<std::vector<uint32_t>, 2>, PassCount> modelStamps;
std::unordered_map<uint32_t, Work> displayLists;
Work* previousWork = nullptr;
Work listWork;
uint32_t recordingList = 0;
unsigned listDepth = 0;

Row& GetRow(Sample& sample, Pass pass)
{
	return sample.rows[static_cast<size_t>(pass)];
}

void BoundaryAt(Pass nextPass, Pass begins, Pass ends)
{
	if (frame->boundaryCount == QueryBudget) {
		// Never reuse pending queries or publish a partially timed frame as complete.
		return;
	}

	const auto index = frame->boundaryCount++;
	frame->boundaries[index] = {nextPass, begins, ends, Clock::now()};
	if (frame->sample.gpu)
		glQueryCounter(frame->queries[index], GL_TIMESTAMP);
}

void Publish(PendingFrame& slot)
{
	auto& sample = slot.sample;
	const auto count = slot.boundaryCount;
	std::array<GLuint64, QueryBudget> gpuTimes;
	if (sample.gpu) {
		for (size_t i = 0; i < count; ++i)
			glGetQueryObjectui64v(slot.queries[i], GL_QUERY_RESULT, &gpuTimes[i]);
	}

	if (count == QueryBudget || sample.rows[0].visits == 0)
		return; // the sequence gap tells the reader

	const auto cpuTime = [&](size_t start, size_t end) {
		return std::chrono::duration_cast<std::chrono::nanoseconds>(
			slot.boundaries[end].time - slot.boundaries[start].time).count();
	};
	const auto gpuTime = [&](size_t start, size_t end) {
		return sample.gpu ? gpuTimes[end] - gpuTimes[start] : 0;
	};

	std::array<size_t, PassCount> begins;
	for (size_t i = 0; i < count; ++i) {
		const auto& boundary = slot.boundaries[i];
		if (i != 0) {
			auto& owner = GetRow(sample, slot.boundaries[i - 1].nextPass);
			owner.selfCpuNs += cpuTime(i - 1, i);
			owner.selfGpuNs += gpuTime(i - 1, i);
		}
		if (boundary.begins != Pass::Count)
			begins[static_cast<size_t>(boundary.begins)] = i;
		if (boundary.ends != Pass::Count) {
			auto& row = GetRow(sample, boundary.ends);
			const auto start = begins[static_cast<size_t>(boundary.ends)];
			row.cpuNs += cpuTime(start, i);
			row.gpuNs += gpuTime(start, i);
		}
	}

	const auto index = (historyStart + historyCount) % HistoryLimit;
	std::swap(history[index], sample);
	if (historyCount == HistoryLimit)
		historyStart = (historyStart + 1) % HistoryLimit;
	else
		++historyCount;
}

void Collect(uint32_t drawFrame)
{
	while (pendingCount != 0) {
		auto& slot = pending[pendingStart];
		if (slot.sample.gpu) {
			if (drawFrame - slot.sample.drawFrame < ReadDelay)
				break;
			GLint ready = GL_FALSE;
			glGetQueryObjectiv(slot.queries[slot.boundaryCount - 1], GL_QUERY_RESULT_AVAILABLE, &ready);
			if (ready == GL_FALSE)
				break;
		}

		Publish(slot);
		pendingStart = (pendingStart + 1) % PendingLimit;
		--pendingCount;
	}
}
}

WorkScope::WorkScope(WorkPass pass): pass(pass), work(extraStats ? currentWork : nullptr)
{
	if (work != nullptr)
		before = *work;
}

WorkScope::~WorkScope()
{
	if (work == nullptr)
		return;

	auto& total = extraWork[static_cast<size_t>(pass)];
	total.drawCalls += work->drawCalls - before.drawCalls;
	total.drawCommands += work->drawCommands - before.drawCommands;
	total.triangles += work->triangles - before.triangles;
}

void CountDecals(uint64_t count)
{
	if (extraStats)
		decals += count;
}

void CountNanoParticles(uint64_t count)
{
	if (extraStats)
		nanoParticles += count;
}

void CountLegacyParticles(uint64_t count, bool shadow)
{
	if (extraStats)
		legacyParticles[shadow] += count;
}

bool CollectOverlapStep()
{
	return extraStats;
}

void RecordOverlapCapture(uint64_t captureUs)
{
	overlapCaptureUs = captureUs;
}

void RecordOverlapStep(uint32_t simFrames, uint64_t stepUs, uint64_t publishUs, uint64_t joinUs)
{
	if (!extraStats)
		return;

	LOG("[overlap-step] draw=%u sim=%d capture_us=%llu steps=%u step_us=%llu publish_us=%llu join_us=%llu",
		frame->sample.drawFrame, frame->sample.simFrame, static_cast<unsigned long long>(overlapCaptureUs),
		simFrames, static_cast<unsigned long long>(stepUs),
		static_cast<unsigned long long>(publishUs), static_cast<unsigned long long>(joinUs));
}

bool SetEnabled(bool enable)
{
	if (!Threading::IsMainThread())
		return false;
#ifdef HEADLESS
	(void)enable;
	return false;
#else
	enabled = enable;
	return enabled;
#endif
}

Frame::Frame(uint32_t drawFrame, int32_t simFrame) : started(false)
{
	if (enabled || pendingCount != 0)
		Collect(drawFrame);
	if (!enabled)
		return;

	++sequence;
	if (pendingCount == PendingLimit)
		return;

	started = true;
	static const bool workLog = std::getenv("SPRING_RENDER_WORK_LOG") != nullptr;
	extraStats = workLog;
	extraWork = {};
	decals = 0;
	nanoParticles = 0;
	legacyParticles = {};
	overlapCaptureUs = 0;
	frame = &pending[(pendingStart + pendingCount) % PendingLimit];
	frame->sample.sequence = sequence;
	frame->sample.drawFrame = drawFrame;
	frame->sample.simFrame = simFrame;
	frame->sample.gpu = GLAD_GL_ARB_timer_query;
	frame->sample.rows = {};
	for (auto& row : frame->sample.models) {
		for (auto& bins : row)
			bins.clear();
	}
	frame->boundaryCount = 0;
	if (frame->sample.gpu && frame->queries.front() == 0)
		glGenQueries(frame->queries.size(), frame->queries.data());

	depth = 1;
	stack[0] = Pass::Draw;
	auto& root = GetRow(frame->sample, Pass::Draw);
	root.visits = 1;
	currentWork = &root.work;
	BoundaryAt(Pass::Draw, Pass::Draw, Pass::Count);
}

Frame::~Frame()
{
	// Early returns from Draw do not represent completed rendered frames.
	if (started) {
		// Keep this slot in the queue until its existing queries are ready.
		frame->sample.rows[0].visits = 0;
		Finish();
	}
}

void Frame::Finish()
{
	if (!started)
		return;

	if (extraStats && frame->sample.rows[0].visits != 0) {
		const auto& opaque = extraWork[static_cast<size_t>(WorkPass::ProjectileShadows)];
		const auto& transparent = extraWork[static_cast<size_t>(WorkPass::TransparentProjectileShadows)];
		const auto& flashes = extraWork[static_cast<size_t>(WorkPass::GroundFlashes)];
		const auto& ghosts = extraWork[static_cast<size_t>(WorkPass::Ghosts)];
		const auto& flying = extraWork[static_cast<size_t>(WorkPass::FlyingPieces)];
		const auto& flyingShadows = extraWork[static_cast<size_t>(WorkPass::FlyingPieceShadows)];
		LOG("[render-work] draw=%u sim=%d projectile_shadow_draws=%llu projectile_shadow_triangles=%llu "
			"transparent_shadow_draws=%llu transparent_shadow_triangles=%llu flash_draws=%llu flash_triangles=%llu "
			"decals=%llu nano_particles=%llu legacy_particles=%llu shadow_particles=%llu ghost_draws=%llu ghost_triangles=%llu "
			"flying_piece_draws=%llu flying_piece_triangles=%llu flying_piece_shadow_draws=%llu flying_piece_shadow_triangles=%llu",
			frame->sample.drawFrame, frame->sample.simFrame,
			static_cast<unsigned long long>(opaque.drawCalls), static_cast<unsigned long long>(opaque.triangles),
			static_cast<unsigned long long>(transparent.drawCalls), static_cast<unsigned long long>(transparent.triangles),
			static_cast<unsigned long long>(flashes.drawCalls), static_cast<unsigned long long>(flashes.triangles),
			static_cast<unsigned long long>(decals), static_cast<unsigned long long>(nanoParticles),
			static_cast<unsigned long long>(legacyParticles[false]), static_cast<unsigned long long>(legacyParticles[true]),
			static_cast<unsigned long long>(ghosts.drawCalls), static_cast<unsigned long long>(ghosts.triangles),
			static_cast<unsigned long long>(flying.drawCalls), static_cast<unsigned long long>(flying.triangles),
			static_cast<unsigned long long>(flyingShadows.drawCalls), static_cast<unsigned long long>(flyingShadows.triangles));
	}
	extraStats = false;

	assert(depth == 1);
	BoundaryAt(Pass::Draw, Pass::Count, Pass::Draw);
	currentWork = nullptr;
	frame = nullptr;
	++pendingCount;
	depth = 0;
	started = false;
}

Scope::Scope(Pass pass) : Scope(pass, Pass::Count) {}

Scope::Scope(Pass pass, Pass requiredParent)
	: started(frame != nullptr && (requiredParent == Pass::Count || requiredParent == stack[depth - 1]))
{
	if (!started)
		return;

	auto& row = GetRow(frame->sample, pass);
	const auto parent = stack[depth - 1];
	assert(row.visits == 0 || row.parent == parent);
	row.parent = parent;
	++row.visits;
	BoundaryAt(pass, pass, Pass::Count);
	stack[depth++] = pass;
	currentWork = &row.work;
}

Scope::~Scope()
{
	if (!started)
		return;
	const auto pass = stack[--depth];
	const auto parent = stack[depth - 1];
	BoundaryAt(parent, Pass::Count, pass);
	currentWork = &GetRow(frame->sample, parent).work;
}

void AddModel(ModelKind kind, int32_t id, uint32_t lod)
{
	if (frame == nullptr || listDepth != 0 || id < 0)
		return;

	const auto pass = static_cast<size_t>(stack[depth - 1]);
	const auto type = static_cast<size_t>(kind);
	auto& stamps = modelStamps[pass][type];
	const auto index = static_cast<size_t>(id);
	if (index >= stamps.size())
		stamps.resize(index + 1);
	if (stamps[index] == sequence)
		return;
	stamps[index] = sequence;

	auto& bins = frame->sample.models[pass][type];
	if (lod >= bins.size())
		bins.resize(lod + 1);
	++bins[lod];
}

void BeginDisplayList(uint32_t list)
{
	if (listDepth++ != 0)
		return;
	previousWork = currentWork;
	recordingList = list;
	listWork = {};
	currentWork = &listWork;
}

void EndDisplayList()
{
	if (--listDepth == 0) {
		displayLists[recordingList] = listWork;
		currentWork = previousWork;
	}
}

void DeleteDisplayList(uint32_t list)
{
	displayLists.erase(list);
}

void AddDisplayList(uint32_t list)
{
	auto* work = currentWork;
	if (list == 0 || work == nullptr)
		return;

	++work->listCalls;
	const auto it = displayLists.find(list);
	// GL resolves nested list IDs at replay time. They can be deleted or rebuilt.
	if (listDepth != 0 || it == displayLists.end()) {
		++work->unknownLists;
		return;
	}
	const Work& recorded = it->second;
	work->drawCommands += recorded.drawCommands;
	work->triangles += recorded.triangles;
	work->listCalls += recorded.listCalls;
	work->unknownLists += recorded.unknownLists;
}

std::span<const uint8_t> Read(uint32_t afterSequence)
{
	if (!Threading::IsMainThread())
		return {};

	const Sample* next = nullptr;
	for (size_t i = 0; i < historyCount; ++i) {
		const auto& sample = history[(historyStart + i) % HistoryLimit];
		if (sample.sequence > afterSequence) {
			next = &sample;
			break;
		}
	}
	if (next == nullptr)
		return {};

	static std::vector<uint8_t> bytes;
	bytes.clear();
	const auto append = [](auto value) {
		using T = decltype(value);
		for (size_t i = 0; i < sizeof(T); ++i)
			bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
	};
	append(uint32_t{1}); // Wire version
	append(next->sequence);
	append(next->drawFrame);
	append(static_cast<uint32_t>(next->simFrame));
	append(static_cast<uint32_t>(next->gpu));
	append(static_cast<uint32_t>(PassCount));
	for (const auto& row : next->rows) {
		append(static_cast<uint32_t>(row.parent));
		append(row.visits);
		append(row.cpuNs);
		append(row.gpuNs);
		append(row.selfCpuNs);
		append(row.selfGpuNs);
		append(row.work.drawCalls);
		append(row.work.drawCommands);
		append(row.work.triangles);
		append(row.work.listCalls);
		append(row.work.unknownLists);
	}
	for (uint32_t pass = 0; pass < PassCount; ++pass) {
		for (uint32_t kind = 0; kind < 2; ++kind) {
			const auto& bins = next->models[pass][kind];
			for (uint32_t lod = 0; lod < bins.size(); ++lod) {
				if (bins[lod] == 0)
					continue;
				append(pass);
				append(kind);
				append(lod);
				append(bins[lod]);
			}
		}
	}
	return bytes;
}

void Reset()
{
	for (auto& slot : pending) {
		if (slot.queries.front() != 0)
			glDeleteQueries(slot.queries.size(), slot.queries.data());
		slot = {};
	}
	pendingStart = pendingCount = 0;
	historyStart = historyCount = 0;
	enabled = false;
}
}
