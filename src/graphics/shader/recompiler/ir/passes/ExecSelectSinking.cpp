// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/shader/recompiler/ir/passes/ExecSelectSinking.h"

#include "common/switches.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {
namespace {

bool IsSelect(ValueOpcode op) {
	return op == ValueOpcode::SelectU1 || op == ValueOpcode::SelectU32 ||
	       op == ValueOpcode::SelectF32;
}

// Reads another lane's value (or neighbouring lanes, for implicit derivatives), or merges control
// flow: what an inactive lane holds must not reach it.
bool IsBarrierToSinking(ValueOpcode op, bool is_compute) {
	switch (op) {
		case ValueOpcode::Ballot:
		case ValueOpcode::ReadFirstLane:
		case ValueOpcode::ReadLane:
		case ValueOpcode::WriteLane:
		case ValueOpcode::Permlane16U32:
		case ValueOpcode::PermuteU32:
		case ValueOpcode::BpermuteU32:
		case ValueOpcode::SwizzleU32:
		case ValueOpcode::DppMoveU32:
		case ValueOpcode::DppUpdateU32:
		case ValueOpcode::WqmU64:
		case ValueOpcode::ImageQueryLod: return true;
		case ValueOpcode::ImageSampleRaw: return !is_compute;
		default: return false;
	}
}

// Returns true if inner == true implies outer == true (so !outer => !inner).
bool ImpliesExec(const Value& inner, const Value& outer, int depth = 8) {
	const auto a = inner.Resolve();
	const auto b = outer.Resolve();
	if (a == b) return true;
	if (depth <= 0 || a.IsImmediate()) return false;
	const auto* inst = a.TryInstruction();
	if (inst == nullptr) return false;
	if (inst->GetOpcode() == ValueOpcode::LogicalAnd) {
		return ImpliesExec(inst->Arg(0), b, depth - 1) ||
		       ImpliesExec(inst->Arg(1), b, depth - 1);
	}
	if (inst->GetOpcode() == ValueOpcode::SelectU1 && inst->Arg(2).IsImmediate() &&
	    !inst->Arg(2).U1()) {
		return ImpliesExec(inst->Arg(0), b, depth - 1) ||
		       ImpliesExec(inst->Arg(1), b, depth - 1);
	}
	return false;
}

class Sinking {
public:
	explicit Sinking(bool is_compute) : m_is_compute(is_compute) {}

	ExecSelectSinkingStats Run(const BlockList& blocks) {
		InitCfgAnalysis(blocks);
		std::vector<Inst*> selects;
		for (auto* block: blocks) {
			for (auto& inst: *block) {
				if (IsSelect(inst.GetOpcode())) selects.push_back(&inst);
			}
		}
		for (auto* select: selects) {
			m_stats.selects++;
			TrySink(*select);
		}
		if (m_report) {
			PrintReasons();
		}
		return m_stats;
	}

private:
	void InitCfgAnalysis(const BlockList& blocks) {
		const size_t n = blocks.size();
		m_num_blocks   = n;
		m_block_idx.clear();
		if (n == 0) return;
		for (size_t i = 0; i < n; i++) {
			m_block_idx[blocks[i]] = i;
		}
		// Reachability from entry (blocks[0]).
		std::vector<uint8_t> reachable(n, 0);
		{
			std::vector<size_t> work {0};
			reachable[0] = 1;
			while (!work.empty()) {
				const size_t cur = work.back();
				work.pop_back();
				for (const auto* succ: blocks[cur]->ImmSuccessors()) {
					if (const auto it = m_block_idx.find(succ);
					    it != m_block_idx.end() && !reachable[it->second]) {
						reachable[it->second] = 1;
						work.push_back(it->second);
					}
				}
			}
		}
		// Iterative dominator bit-matrix: m_dom[i * n + j] == 1 iff block j dominates block i.
		m_dom.assign(n * n, 0);
		for (size_t i = 0; i < n; i++) {
			if (i == 0) {
				m_dom[0] = 1;
			} else if (reachable[i]) {
				std::fill_n(&m_dom[i * n], n, uint8_t {1});
			} else {
				m_dom[i * n + i] = 1;
			}
		}
		bool changed = true;
		while (changed) {
			changed = false;
			for (size_t i = 1; i < n; i++) {
				if (!reachable[i]) continue;
				std::vector<uint8_t> next(n, 1);
				bool                 any_pred = false;
				for (const auto* pred: blocks[i]->ImmPredecessors()) {
					const auto it = m_block_idx.find(pred);
					if (it == m_block_idx.end() || !reachable[it->second]) continue;
					any_pred = true;
					const size_t p = it->second;
					for (size_t k = 0; k < n; k++) {
						next[k] &= m_dom[p * n + k];
					}
				}
				if (!any_pred) {
					std::fill(next.begin(), next.end(), uint8_t {0});
				}
				next[i] = 1;
				for (size_t k = 0; k < n; k++) {
					if (m_dom[i * n + k] != next[k]) {
						m_dom[i * n + k] = next[k];
						changed          = true;
					}
				}
			}
		}
		// Precompute pairwise reachability m_reach[from * n + to] to verify loop invariance.
		m_reach.assign(n * n, 0);
		for (size_t src = 0; src < n; src++) {
			std::vector<size_t> work;
			for (const auto* succ: blocks[src]->ImmSuccessors()) {
				if (const auto it = m_block_idx.find(succ);
				    it != m_block_idx.end() && !m_reach[src * n + it->second]) {
					m_reach[src * n + it->second] = 1;
					work.push_back(it->second);
				}
			}
			while (!work.empty()) {
				const size_t cur = work.back();
				work.pop_back();
				for (const auto* succ: blocks[cur]->ImmSuccessors()) {
					if (const auto it = m_block_idx.find(succ);
					    it != m_block_idx.end() && !m_reach[src * n + it->second]) {
						m_reach[src * n + it->second] = 1;
						work.push_back(it->second);
					}
				}
			}
		}
	}

	bool ExecInvariantAtPhi(const Block* exec_block, const Block* phi_block) const {
		if (exec_block == nullptr || phi_block == nullptr || exec_block == phi_block) return false;
		const auto it_e = m_block_idx.find(exec_block);
		const auto it_p = m_block_idx.find(phi_block);
		if (it_e == m_block_idx.end() || it_p == m_block_idx.end()) return false;
		const size_t e = it_e->second;
		const size_t p = it_p->second;
		return m_dom[p * m_num_blocks + e] != 0 && m_reach[p * m_num_blocks + e] == 0;
	}

	// Whether whatever an inactive lane computes into `value` is discarded by every consumer,
	// directly or further on. `value` is computed from a sunk select, not the select itself.
	bool Discarded(Inst& value, const Value& exec) {
		const auto key = std::make_pair(&value, exec.TryInstruction());
		if (const auto found = m_memo.find(key); found != m_memo.end()) return found->second;
		if (m_in_progress.contains(key)) {
			m_used_cycle = true;
			return true;
		}
		if (m_dfs_depth == 0) {
			m_used_cycle = false;
			m_tentative.clear();
			m_query.clear();
		}
		// Results from earlier in this query: without them, once a cycle is seen nothing below is
		// memoized and shared value graphs are walked once per path (exponential; froze the game
		// translating big looped compute shaders). A false is exact; a true that leaned on an
		// in-progress key only matters if the root ends true, when every reachable key is true.
		if (const auto found = m_query.find(key); found != m_query.end()) return found->second;
		m_dfs_depth++;
		m_in_progress.insert(key);
		bool ok = true;
		for (const auto& use: value.Uses()) {
			if (!UseDiscards(use, exec, /*select_itself=*/false)) {
				ok = false;
				break;
			}
		}
		m_in_progress.erase(key);
		m_dfs_depth--;
		m_query[key] = ok;
		if (!m_used_cycle) {
			m_memo[key] = ok;
		} else if (m_dfs_depth == 0) {
			if (ok) {
				m_memo[key] = true;
				for (const auto& t: m_tentative) {
					m_memo[t] = true;
				}
			} else {
				m_memo[key] = false;
			}
			m_tentative.clear();
		} else if (ok) {
			m_tentative.push_back(key);
		}
		return ok;
	}

	static bool SameExec(const Value& a, const Value& b) { return a.Resolve() == b.Resolve(); }

	bool UseDiscards(const Use& use, const Value& exec, bool select_itself) {
		auto&      user = *use.user;
		const auto op   = user.GetOpcode();
		if (user.Parent() == nullptr) return Refuse("planning", user);
		if (op == ValueOpcode::Phi) {
			const auto* exec_inst = exec.TryInstruction();
			if (exec_inst == nullptr || !ExecInvariantAtPhi(exec_inst->Parent(), user.Parent())) {
				return Refuse(select_itself ? "direct-phi" : "derived-phi", user);
			}
			return Discarded(user, exec);
		}
		if (IsBarrierToSinking(op, m_is_compute)) return Refuse(select_itself ? "direct" : "derived", user);
		if (IsSelect(op)) {
			if (use.operand == 1 && ImpliesExec(user.Arg(0), exec)) return true;
			if (use.operand == 2 && select_itself && SameExec(user.Arg(0), exec)) return true;
			if (SameExec(user.Arg(0), exec)) return Refuse("derived-false-operand", user);
		}
		if (user.MayHaveSideEffects()) {
			// Memory operations carry their EXEC as the last operand.
			const auto last = user.NumArgs() - 1;
			if (user.NumArgs() > 1 && use.operand != last && user.Arg(last).GetType() == Type::U1 &&
			    ImpliesExec(user.Arg(last), exec)) {
				return true;
			}
			return Refuse("side-effect", user);
		}
		if (user.GetType() == Type::Void) return Refuse("void", user);
		return Discarded(user, exec);
	}

	void TrySink(Inst& select) {
		const auto exec = select.Arg(0).Resolve();
		if (exec.IsImmediate()) return; // constant selects fold elsewhere
		std::vector<Use> false_operands;
		for (const auto& use: select.Uses()) {
			if (!UseDiscards(use, exec, /*select_itself=*/true)) return;
			if (use.operand == 2 && IsSelect(use.user->GetOpcode()) &&
			    SameExec(use.user->Arg(0), exec)) {
				false_operands.push_back(use);
			}
		}
		const auto chosen = select.Arg(1);
		const auto old    = select.Arg(2);
		for (const auto& use: false_operands) {
			use.user->SetArg(use.operand, old);
		}
		select.ReplaceUsesWith(chosen);
		m_stats.sunk++;
	}

	// KYTY_DEBUG_SINK_REASONS=1: why selects stay, by the consumer that keeps them.
	bool Refuse(const char* why, const Inst& user) {
		if (m_report) {
			m_reasons[std::string(why) + " " + std::string(ValueOpcodeName(user.GetOpcode()))]++;
		}
		return false;
	}

	void PrintReasons() const {
		std::vector<std::pair<uint32_t, std::string>> sorted;
		for (const auto& [reason, count]: m_reasons) sorted.emplace_back(count, reason);
		std::ranges::sort(sorted, std::greater {});
		std::fprintf(stderr, "exec select sinking: selects=%u sunk=%u\n", m_stats.selects,
		             m_stats.sunk);
		for (size_t i = 0; i < sorted.size() && i < 16u; i++) {
			std::fprintf(stderr, "  kept by %6u %s\n", sorted[i].first, sorted[i].second.c_str());
		}
	}

	struct PairHash {
		size_t operator()(const std::pair<Inst*, Inst*>& key) const {
			return std::hash<Inst*>()(key.first) * 31u + std::hash<Inst*>()(key.second);
		}
	};

	std::unordered_map<const Block*, size_t>                    m_block_idx;
	size_t                                                      m_num_blocks = 0;
	std::vector<uint8_t>                                        m_dom;
	std::vector<uint8_t>                                        m_reach;
	std::unordered_map<std::pair<Inst*, Inst*>, bool, PairHash> m_memo;
	std::unordered_set<std::pair<Inst*, Inst*>, PairHash>       m_in_progress;
	std::unordered_map<std::pair<Inst*, Inst*>, bool, PairHash> m_query;
	std::vector<std::pair<Inst*, Inst*>>                        m_tentative;
	uint32_t                                                    m_dfs_depth  = 0;
	bool                                                        m_used_cycle = false;
	ExecSelectSinkingStats                                      m_stats;
	const bool m_is_compute = false;
	const bool m_report = KYTY_GETENV("KYTY_DEBUG_SINK_REASONS") != nullptr;
	std::map<std::string, uint32_t> m_reasons;
};

} // namespace

ExecSelectSinkingStats SinkExecSelects(const BlockList& blocks, bool is_compute) {
	return Sinking(is_compute).Run(blocks);
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
